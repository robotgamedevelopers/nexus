// A paste or a drop onto the shown prompt. The chip is listed before this returns. The bytes are read off the
// window's loop (v1.0.80 src/main.cpp filesRead, readPath, imagePng; src/frame_host.cpp loadAttachment).
#include "app/engine/engine.h"
#include "app/engine/prompt_file.h"
#include "app/engine/prompt_shot.h"
#include "app/engine/attachment_receive.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

constexpr char kSizeSentence[] = "Paste individual files up to 32 MiB each.";
constexpr char kBudgetSentence[] = "Attachments support 128 MiB staged at once: send or remove some first.";
constexpr char kImageSentence[] = "The clipboard image could not be read within the 32 MiB limit.";
constexpr char kClipboardFailed[] = "Could not read the clipboard.";
constexpr char kBadName[] = "Cannot attach a file with this filename.";
constexpr char kPngSignature[] = "\x89PNG\r\n\x1a\n";

std::string last_component(std::string_view path) {
    while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.remove_suffix(1);
    const auto cut = path.find_last_of("/\\");
    if (cut != std::string_view::npos) path.remove_prefix(cut + 1);
    return std::string(path);
}

std::string could_not_read(const std::string& name) {
    return "Could not read " + name +
           " from the clipboard. Check that it is still there and readable, and paste it again.";
}

bool read_source(const PromptDropBody& body, const std::string& name, std::string& out, std::string& error) {
    out.clear();
    if (body.directory || (body.known_size && body.size > kMaxAttachmentBytes)) {
        error = kSizeSentence;
        return false;
    }
    if (body.fd < 0 || !body.known_size || body.size == 0 || body.size > kMaxAttachmentBytes) {
        error = could_not_read(name);
        return false;
    }
    const auto n = static_cast<std::size_t>(body.size);
    std::string bytes(n, '\0');
    std::size_t filled = 0;
#if defined(_WIN32)
    const auto handle = reinterpret_cast<HANDLE>(body.fd);
    if (::SetFilePointer(handle, 0, nullptr, FILE_BEGIN) == INVALID_SET_FILE_POINTER &&
        ::GetLastError() != NO_ERROR) {
        error = could_not_read(name);
        return false;
    }
    while (filled < n) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(n - filled, 1u << 20));
        if (!::ReadFile(handle, bytes.data() + filled, want, &got, nullptr) || got == 0) {
            error = could_not_read(name);
            return false;
        }
        filled += got;
    }
    char extra = 0;
    DWORD more = 0;
    if (::ReadFile(handle, &extra, 1, &more, nullptr) && more > 0) {
        error = could_not_read(name);
        return false;
    }
#else
    while (filled < n) {
        const ssize_t got = ::pread(static_cast<int>(body.fd), bytes.data() + filled, n - filled,
                                    static_cast<off_t>(filled));
        if (got < 0) {
            if (errno == EINTR) continue;
            error = could_not_read(name);
            return false;
        }
        if (got == 0) {
            error = could_not_read(name);
            return false;
        }
        filled += static_cast<std::size_t>(got);
    }
    char extra = 0;
    for (;;) {
        const ssize_t more = ::pread(static_cast<int>(body.fd), &extra, 1, static_cast<off_t>(n));
        if (more < 0) {
            if (errno == EINTR) continue;
            error = could_not_read(name);
            return false;
        }
        if (more > 0) {
            error = could_not_read(name);
            return false;
        }
        break;
    }
#endif
    out = std::move(bytes);
    return true;
}

PromptFileResult run_prompt_file_job(const PromptFileJob& job,
                                     const std::function<std::uint64_t()>& ready_bytes) {
    PromptFileResult result;
    result.load = job.load;
    result.session = job.session;
    if (job.is_image) {
        const bool sized = job.image && job.image->valid() && job.image_bytes > 0 &&
                           job.image_bytes <= kMaxAttachmentBytes;
        std::string bytes;
        bool ok = sized;
        if (ok) {
            bytes.resize(static_cast<std::size_t>(job.image_bytes));
            std::size_t filled = 0;
            while (filled < bytes.size()) {
                std::size_t got = 0;
                const auto read =
                    core::platform::read_some(*job.image, bytes.data() + filled, bytes.size() - filled, got);
                if (!read.ok() || got == 0 || got > bytes.size() - filled) {
                    ok = false;
                    break;
                }
                filled += got;
            }
            ok = ok && filled == bytes.size() && !bytes.empty();
        }
        if (!ok) {
            result.error = kImageSentence;
            return result;
        }
        const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
        PromptShot shot;
        if (bytes.size() >= sizeof(kPngSignature) - 1 &&
            std::memcmp(data, kPngSignature, sizeof(kPngSignature) - 1) == 0) {
            shot = prompt_shot(data, bytes.size(), nullptr, 0, 0, 0);
        } else {
            result.error = kImageSentence;
            return result;
        }
        if (!shot.ok || shot.bytes.empty() || shot.bytes.size() > kMaxAttachmentBytes) {
            result.error = shot.failed.empty() ? std::string(kImageSentence) : shot.failed;
            return result;
        }
        result.bytes = std::move(shot.bytes);
        return result;
    }

    // Size and kind first. Nothing is read until those are known, and a reserve waits its turn in drop order.
    bool directory = false;
    bool known = false;
    std::uint64_t size = 0;
    const bool from_source = job.source.body && job.source.body->path == job.path;
    if (from_source && job.source.body->directory) {
        directory = true;
    } else if (from_source && job.source.body->fd >= 0 && job.source.body->known_size) {
        known = true;
        size = job.source.body->size;
    } else if (core::platform::directory_exists(job.path)) {
        directory = true;
    } else {
        const auto sized_ok = core::platform::file_size(job.path, size);
        if (sized_ok.ok()) known = true;
    }

    if (job.order != 0 && job.gate) {
        std::unique_lock<std::mutex> turn(job.gate->mu);
        job.gate->cv.wait(turn, [&] { return job.gate->admit == job.order; });
        turn.unlock();
        const std::uint64_t ready = ready_bytes ? ready_bytes() : 0;
        turn.lock();
        const auto refuse = [&](std::string sentence) {
            result.error = std::move(sentence);
            ++job.gate->admit;
            job.gate->cv.notify_all();
        };
        if (directory || (known && size > kMaxAttachmentBytes)) {
            refuse(kSizeSentence);
            return result;
        }
        if (!known) {
            refuse(could_not_read(job.name));
            return result;
        }
        std::uint64_t held = ready;
        for (const auto& reserved : job.gate->reserved) held += reserved.second;
        const auto budget = static_cast<std::uint64_t>(kMaxStagedAttachmentBytes);
        if (held > budget || size > budget - held) {
            refuse(kBudgetSentence);
            return result;
        }
        job.gate->reserved[job.load] = size;
        ++job.gate->admit;
        job.gate->cv.notify_all();
        turn.unlock();
    } else if (directory || (known && size > kMaxAttachmentBytes)) {
        result.error = kSizeSentence;
        return result;
    } else if (!known) {
        result.error = could_not_read(job.name);
        return result;
    }

    if (from_source && job.source.body && job.source.body->fd >= 0 && known && !directory) {
        std::string bytes;
        std::string error;
        if (!read_source(*job.source.body, job.name, bytes, error)) {
            result.error = std::move(error);
            return result;
        }
        result.bytes.assign(bytes.begin(), bytes.end());
        return result;
    }
    std::string bytes;
    const auto read = core::platform::read_file(job.path, kMaxAttachmentBytes, bytes);
    if (!read.ok() || bytes.empty() || bytes.size() > kMaxAttachmentBytes) {
        result.error = read.code == core::platform::Code::too_long ? std::string(kSizeSentence)
                                                                  : could_not_read(job.name);
        return result;
    }
    if (known && bytes.size() != size) {
        result.error = could_not_read(job.name);
        return result;
    }
    result.bytes.assign(bytes.begin(), bytes.end());
    return result;
}

}  // namespace

PromptDropBody::~PromptDropBody() {
#if defined(_WIN32)
    if (fd != -1) ::CloseHandle(reinterpret_cast<HANDLE>(fd));
#else
    if (fd >= 0) ::close(static_cast<int>(fd));
#endif
}

PromptDropSource::PromptDropSource(std::string path) {
    auto held = std::make_shared<PromptDropBody>();
    held->path = std::move(path);
#if defined(_WIN32)
    const HANDLE handle = ::CreateFileA(held->path.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        held->fd = reinterpret_cast<std::intptr_t>(handle);
        BY_HANDLE_FILE_INFORMATION info{};
        if (::GetFileInformationByHandle(handle, &info)) {
            if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                held->directory = true;
            } else {
                ULARGE_INTEGER sized;
                sized.LowPart = info.nFileSizeLow;
                sized.HighPart = info.nFileSizeHigh;
                held->known_size = true;
                held->size = sized.QuadPart;
            }
        }
    }
#else
    const int opened = ::open(held->path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (opened >= 0) {
        held->fd = opened;
        struct stat st {};
        if (::fstat(opened, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                held->directory = true;
            } else if (S_ISREG(st.st_mode) && st.st_size >= 0) {
                held->known_size = true;
                held->size = static_cast<std::uint64_t>(st.st_size);
            }
        }
    }
#endif
    body = std::move(held);
}

PromptFileSlot& UnifiedWindowEngine::prompt_file_slot() {
    if (!prompt_files_) prompt_files_ = std::make_unique<PromptFileSlot>();
    return *prompt_files_;
}

void UnifiedWindowEngine::prompt_file_note(std::uint64_t session, const std::string& text) {
    if (session == 0 || text.empty()) return;
    if (shell_.problem_lines().of(session).empty()) shell_.problem_lines().say(session, text);
    else shell_.problem_lines().say_too(session, text);
}

std::uint64_t UnifiedWindowEngine::bytes_staged_without_reserve() const {
    std::uint64_t total = 0;
    for (const auto& draft : shell_.composer_drafts()) {
        for (const auto& image : draft.second.quoted_images) {
            if (image.file_state == window::QuotedFileState::Ready) total += image.original_bytes.size();
        }
    }
    for (const auto& upload : draft_uploads_) {
        for (const auto& file : upload.second.files) total += file.bytes.size();
    }
    return total;
}

std::uint64_t UnifiedWindowEngine::staged_attachment_bytes() const {
    std::uint64_t total = bytes_staged_without_reserve();
    if (prompt_files_ && prompt_files_->gate) {
        std::lock_guard<std::mutex> hold(prompt_files_->gate->mu);
        for (const auto& reserved : prompt_files_->gate->reserved) total += reserved.second;
    }
    return total;
}

bool UnifiedWindowEngine::prompt_files_loading() const {
    for (const auto& draft : shell_.composer_drafts()) {
        for (const auto& image : draft.second.quoted_images) {
            if (image.file_state == window::QuotedFileState::Loading) return true;
        }
    }
    return false;
}

void UnifiedWindowEngine::queue_prompt_file(PromptFileJob job) {
    auto& slot = prompt_file_slot();
    const bool manual = cfg_.async_jobs_manual_executor || cfg_.frame_time_override != nullptr;
    if (manual) {
        slot.queued.push_back(std::move(job));
        return;
    }
    auto inbox = slot.inbox;
    std::thread([inbox, job = std::move(job), ready = std::function<std::uint64_t()>([this] {
                     return bytes_staged_without_reserve();
                 })]() mutable {
        auto result = run_prompt_file_job(job, ready);
        std::lock_guard<std::mutex> hold(inbox->mu);
        inbox->done.push_back(std::move(result));
    }).detach();
}

void UnifiedWindowEngine::apply_prompt_file_inbox() {
    if (!prompt_files_) return;
    std::vector<PromptFileResult> done;
    {
        std::lock_guard<std::mutex> hold(prompt_files_->inbox->mu);
        done.swap(prompt_files_->inbox->done);
    }
    for (auto& result : done) {
        if (prompt_files_->gate) {
            std::lock_guard<std::mutex> reserved(prompt_files_->gate->mu);
            prompt_files_->gate->reserved.erase(result.load);
        }
        if (result.session == 0) continue;
        auto& draft = shell_.draft_for_session(result.session);
        for (auto& image : draft.quoted_images) {
            if (image.file_load != result.load || image.file_state != window::QuotedFileState::Loading) continue;
            if (!result.error.empty()) {
                image.file_state = window::QuotedFileState::Failed;
                image.original_bytes.clear();
                image.file_error = result.error;
                image.file_load = 0;
                prompt_file_note(result.session, result.error);
            } else {
                image.file_state = window::QuotedFileState::Ready;
                image.original_bytes = std::move(result.bytes);
                image.header = window::inspect_image_header(image.original_bytes);
                image.file_error.clear();
                image.file_load = 0;
            }
            break;
        }
    }
}

void UnifiedWindowEngine::finish_prompt_files(AnimationClock::Clock::time_point now) {
    (void)now;
    if (!prompt_files_) return;
    std::vector<PromptFileJob> queued;
    queued.swap(prompt_files_->queued);
    const auto ready = [this] { return bytes_staged_without_reserve(); };
    for (const auto& job : queued) {
        auto result = run_prompt_file_job(job, ready);
        std::lock_guard<std::mutex> hold(prompt_files_->inbox->mu);
        prompt_files_->inbox->done.push_back(std::move(result));
    }
    queued.clear();
    apply_prompt_file_inbox();
}

void UnifiedWindowEngine::take_clipboard(const core::interface::Input& input, core::platform::Handle image,
                                         PromptDropSource source) {
    using core::interface::InputKind;
    // v1.0.80 src/frame_host.cpp: while locked, nothing is pasted or dropped. The handle is closed unread.
    if (!shell_.client_lock().draws_content()) return;
    // A drop on another tab's rect is that tab's. It does not attach here and it does not insert the text.
    if (input.kind == InputKind::drop) {
        const auto shown = shown_session();
        for (const auto& rect : shell_.rendered_tab_strip().tabs) {
            const bool inside = input.x >= rect.x && input.y >= rect.y && input.x < rect.x + rect.w &&
                                input.y < rect.y + rect.h;
            if (!inside) continue;
            const auto* tab = shell_.tab_strip().find_tab(rect.tab_id);
            if (tab != nullptr && tab->session_id != 0 && tab->session_id != shown) return;
        }
    }
    apply_prompt_file_inbox();
    const auto input_at = cfg_.frame_time_override ? cfg_.frame_time_override(input_frame_seq_)
                                                   : AnimationClock::Clock::now();
    const double now_sec = std::chrono::duration<double>(input_at.time_since_epoch()).count();
    shell_.archive_lit_session(0);

    const auto step = prompt_file_step(input.read_failed, !input.files.empty(), input.image_bytes > 0,
                                       !input.text.empty());
    const bool paste = input.kind == InputKind::paste;
    if (paste && (step == PromptFileStep::Failed || step == PromptFileStep::Files || step == PromptFileStep::Image)) {
        const auto* shown = shell_.tab_strip().active_tab();
        if (shown != nullptr && shown->group == window::TabGroup::Ai)
            shell_.problem_lines().person_acted(shown->session_id);
    }

    const auto sid = shown_session();
    bool ended = false;
    auto history = [&] {
        if (ended) return;
        shell_.end_prompt_history();
        ended = true;
    };
    auto list = [&](std::string name, window::QuotedFileState state, std::uint64_t load, std::string error) {
        history();
        window::QuotedImageRef ref;
        ref.path = std::move(name);
        ref.file_state = state;
        ref.file_load = load;
        ref.file_error = std::move(error);
        shell_.draft_for_session(sid).quoted_images.push_back(std::move(ref));
    };
    auto fits = [&](std::uint64_t reserve) {
        const std::uint64_t budget = kMaxStagedAttachmentBytes;
        const std::uint64_t staged = staged_attachment_bytes();
        return staged <= budget && reserve <= budget - staged;
    };

    // A dropped picture that is not a file is not pasted-image.png. Text on that drop is still pasted.
    if (input.kind == InputKind::drop && input.files.empty() && input.image_bytes > 0 &&
        step == PromptFileStep::Image) {
        if (!input.text.empty()) (void)shell_.insert_committed_text(input.text, now_sec);
        checkpoint_composers();
        return;
    }

    switch (step) {
    case PromptFileStep::Failed:
        if (sid != 0) shell_.problem_lines().say(sid, kClipboardFailed);
        break;
    case PromptFileStep::Nothing:
        break;
    case PromptFileStep::Text:
        if (!input.text.empty()) (void)shell_.insert_committed_text(input.text, now_sec);
        break;
    case PromptFileStep::Files: {
        if (sid == 0) break;
        auto& slot = prompt_file_slot();
        for (const std::string& path : input.files) {
            const std::string name = last_component(path);
            if (!attachment_name_ok(name)) {
                prompt_file_note(sid, kBadName);
                continue;
            }
            // An unknown size reserves nothing while the chip is only listed. The job stats off this loop,
            // then reserves the true size or refuses, in the order the files were given.
            // This call does not stat the path: the window loop does not wait on a disk.
            const bool from_source = source.body && source.body->path == path;
            if (!fits(0)) {
                list(name, window::QuotedFileState::Failed, 0, kBudgetSentence);
                prompt_file_note(sid, kBudgetSentence);
                continue;
            }
            const auto id = slot.next++;
            const auto order = slot.next_order++;
            list(name, window::QuotedFileState::Loading, id, {});
            PromptFileJob job;
            job.load = id;
            job.session = sid;
            job.name = name;
            job.path = path;
            job.order = order;
            job.gate = slot.gate;
            if (from_source) job.source = source;
            queue_prompt_file(std::move(job));
        }
        break;
    }
    case PromptFileStep::Image: {
        if (sid == 0) break;
        const char* const kName = "pasted-image.png";
        if (input.image_bytes == 0 || input.image_bytes > kMaxAttachmentBytes) {
            list(kName, window::QuotedFileState::Failed, 0, kImageSentence);
            prompt_file_note(sid, kImageSentence);
            break;
        }
        const std::uint64_t reserve = kMaxAttachmentBytes;
        if (!fits(reserve)) {
            list(kName, window::QuotedFileState::Failed, 0, kBudgetSentence);
            prompt_file_note(sid, kBudgetSentence);
            break;
        }
        auto& slot = prompt_file_slot();
        const auto id = slot.next++;
        {
            std::lock_guard<std::mutex> hold(slot.gate->mu);
            slot.gate->reserved[id] = reserve;
        }
        list(kName, window::QuotedFileState::Loading, id, {});
        PromptFileJob job;
        job.load = id;
        job.session = sid;
        job.name = kName;
        job.is_image = true;
        job.image_bytes = input.image_bytes;
        job.image = std::make_shared<core::platform::Handle>(std::move(image));
        queue_prompt_file(std::move(job));
        break;
    }
    }
    checkpoint_composers();
}

}  // namespace nexus::app::engine
