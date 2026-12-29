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
#include <mutex>
#include <string>
#include <system_error>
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

static bool (*g_prompt_file_read_admitted)(const std::string&, const std::string&, std::uint64_t, std::string&, std::string&) =
    nullptr;

namespace {

constexpr char kSizeSentence[] = "Paste individual files up to 32 MiB each.";
constexpr char kBudgetSentence[] = "Attachments support 128 MiB staged at once: send or remove some first.";
// How long a stat may be missing before a later file is admitted ahead of it. Frame time, not a wall clock.
constexpr double kStatPassSec = 1.0;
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
    if (body.fd < 0 || !body.known_size || body.size > kMaxAttachmentBytes) {
        error = could_not_read(name);
        return false;
    }
    if (body.size == 0) {
        out.clear();
        return true;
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

PromptFileNote stat_prompt_file(const PromptFileJob& job) {
    PromptFileNote note;
    note.work = PromptFileWork::Stat;
    note.load = job.load;
    note.session = job.session;
    note.order = job.order;
    const bool from_source = job.source.body && job.source.body->path == job.path;
    if (from_source && job.source.body->directory) {
        note.directory = true;
        return note;
    }
    if (from_source && job.source.body->fd >= 0 && job.source.body->known_size) {
        note.known = true;
        note.size = job.source.body->size;
        return note;
    }
    if (core::platform::directory_exists(job.path)) {
        note.directory = true;
        return note;
    }
    std::uint64_t size = 0;
    const auto sized_ok = core::platform::file_size(job.path, size);
    if (sized_ok.ok()) {
        note.known = true;
        note.size = size;
    }
    return note;
}

bool read_followed_file(const std::string& path, const std::string& name, std::uint64_t admitted, std::string& bytes,
                        std::string& error) {
    bytes.clear();
#if defined(_WIN32)
    const auto read = core::platform::read_file(path, kMaxAttachmentBytes, bytes);
    if (!read.ok() || bytes.size() > kMaxAttachmentBytes) {
        error = read.code == core::platform::Code::too_long ? std::string(kSizeSentence) : could_not_read(name);
        bytes.clear();
        return false;
    }
#else
    if (path.empty() || path.find('\0') != std::string::npos) {
        error = could_not_read(name);
        return false;
    }
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) {
        error = could_not_read(name);
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        ::close(fd);
        error = could_not_read(name);
        return false;
    }
    if (static_cast<std::uint64_t>(st.st_size) > kMaxAttachmentBytes) {
        ::close(fd);
        error = kSizeSentence;
        return false;
    }
    const auto n = static_cast<std::size_t>(st.st_size);
    bytes.assign(n, '\0');
    std::size_t filled = 0;
    while (filled < n) {
        const ssize_t got = ::read(fd, bytes.data() + filled, n - filled);
        if (got < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            error = could_not_read(name);
            bytes.clear();
            return false;
        }
        if (got == 0) break;
        filled += static_cast<std::size_t>(got);
    }
    char extra = 0;
    ssize_t more = 0;
    do {
        more = ::read(fd, &extra, 1);
    } while (more < 0 && errno == EINTR);
    ::close(fd);
    if (filled != n || more != 0) {
        error = could_not_read(name);
        bytes.clear();
        return false;
    }
#endif
    if (bytes.size() != static_cast<std::size_t>(admitted)) {
        error = could_not_read(name);
        bytes.clear();
        return false;
    }
    return true;
}

PromptFileNote read_prompt_file(PromptFileJob job) {
    PromptFileNote note;
    note.work = PromptFileWork::Read;
    note.load = job.load;
    note.session = job.session;
    note.order = job.order;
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
            note.error = kImageSentence;
            return note;
        }
        const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
        PromptShot shot;
        if (bytes.size() >= sizeof(kPngSignature) - 1 &&
            std::memcmp(data, kPngSignature, sizeof(kPngSignature) - 1) == 0) {
            shot = prompt_shot(data, bytes.size(), nullptr, 0, 0, 0);
        } else {
            note.error = kImageSentence;
            return note;
        }
        if (!shot.ok || shot.bytes.empty() || shot.bytes.size() > kMaxAttachmentBytes) {
            note.error = shot.failed.empty() ? std::string(kImageSentence) : shot.failed;
            return note;
        }
        note.bytes = std::move(shot.bytes);
        return note;
    }

    const bool from_source = job.source.body && job.source.body->path == job.path;
    if (from_source && job.source.body->fd >= 0 && job.source.body->known_size && !job.source.body->directory) {
        std::string bytes;
        std::string error;
        if (!read_source(*job.source.body, job.name, bytes, error)) {
            note.error = std::move(error);
            return note;
        }
        note.bytes.assign(bytes.begin(), bytes.end());
        return note;
    }
    std::string bytes;
    std::string error;
    if (!read_followed_file(job.path, job.name, job.admitted_size, bytes, error)) {
        note.error = std::move(error);
        return note;
    }
    note.bytes.assign(bytes.begin(), bytes.end());
    return note;
}


struct PromptFileReadAdmittedRegister {
    PromptFileReadAdmittedRegister() { g_prompt_file_read_admitted = &read_followed_file; }
};
const PromptFileReadAdmittedRegister g_prompt_file_read_admitted_register{};

}  // namespace

bool prompt_file_read_admitted(const std::string& path, const std::string& name, std::uint64_t admitted,
                               std::string& bytes, std::string& error) {
    return g_prompt_file_read_admitted(path, name, admitted, bytes, error);
}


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
            if (image.file_state == window::QuotedFileState::Ready)
                total += image.file_bytes ? image.file_bytes->size() : image.original_bytes.size();
        }
    }
    for (const auto& upload : draft_uploads_) {
        for (const auto& file : upload.second.files) total += file.payload().size();
    }
    return total;
}

std::uint64_t UnifiedWindowEngine::staged_attachment_bytes() const {
    std::uint64_t total = bytes_staged_without_reserve();
    if (prompt_files_) {
        for (const auto& reserved : prompt_files_->reserved) total += reserved.second;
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

bool UnifiedWindowEngine::prompt_files_are_manual() const {
    return !cfg_.prompt_file_threaded_reads &&
           (cfg_.async_jobs_manual_executor || cfg_.frame_time_override != nullptr);
}

std::shared_ptr<PromptFilePool> UnifiedWindowEngine::prompt_file_readers() {
    if (!prompt_file_pool_) prompt_file_pool_ = std::make_shared<PromptFilePool>();
    return prompt_file_pool_;
}

void UnifiedWindowEngine::fail_prompt_file_job(const PromptFileJob& job) {
    PromptFileNote note;
    note.load = job.load;
    note.session = job.session;
    note.error = could_not_read(job.name.empty() ? std::string("A file") : job.name);
    apply_prompt_file_read(std::move(note));
}

void UnifiedWindowEngine::queue_prompt_file(PromptFileJob job) {
    auto& slot = prompt_file_slot();
    if (prompt_files_are_manual()) {
        slot.queued.push_back(std::move(job));
        return;
    }
    if (!prompt_file_readers()->enqueue(job)) fail_prompt_file_job(job);
}

bool UnifiedWindowEngine::prompt_file_still_loading(std::uint64_t session, std::uint64_t load) const {
    if (session == 0 || load == 0) return false;
    const auto& drafts = shell_.composer_drafts();
    const auto found = drafts.find(session);
    if (found == drafts.end()) return false;
    for (const auto& image : found->second.quoted_images) {
        if (image.file_load == load && image.file_state == window::QuotedFileState::Loading) return true;
    }
    return false;
}

void UnifiedWindowEngine::apply_prompt_file_read(PromptFileNote note) {
    if (prompt_files_) prompt_files_->reserved.erase(note.load);
    if (!prompt_file_still_loading(note.session, note.load)) return;
    auto& draft = shell_.draft_for_session(note.session);
    for (auto& image : draft.quoted_images) {
        if (image.file_load != note.load || image.file_state != window::QuotedFileState::Loading) continue;
        if (!note.error.empty()) {
            image.file_state = window::QuotedFileState::Failed;
            image.original_bytes.clear();
            image.file_error = note.error;
            image.file_load = 0;
            prompt_file_note(note.session, note.error);
        } else {
            image.file_state = window::QuotedFileState::Ready;
            image.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(note.bytes));
            image.original_bytes.clear();
            image.header = window::inspect_image_header(*image.file_bytes);
            image.file_error.clear();
            image.file_load = 0;
        }
        break;
    }
}

double UnifiedWindowEngine::prompt_file_now_sec() const {
    const auto at = cfg_.frame_time_override ? cfg_.frame_time_override(input_frame_seq_)
                                             : AnimationClock::Clock::now();
    return std::chrono::duration<double>(at.time_since_epoch()).count();
}

void UnifiedWindowEngine::forget_prompt_file_load(std::uint64_t load) {
    if (!prompt_files_ || load == 0) return;
    const auto found = prompt_files_->order_of_load.find(load);
    if (found == prompt_files_->order_of_load.end()) return;
    const auto order = found->second;
    prompt_files_->order_of_load.erase(found);
    prompt_files_->awaiting.erase(order);
    prompt_files_->held.erase(order);
}

void UnifiedWindowEngine::hold_prompt_file_stat(PromptFileNote note, bool read_now) {
    auto& slot = prompt_file_slot();
    const auto order = note.order;
    slot.held.insert_or_assign(order, std::move(note));
    release_held_prompt_file_stats(read_now);
}

void UnifiedWindowEngine::release_held_prompt_file_stats(bool read_now) {
    if (!prompt_files_) return;
    auto& slot = *prompt_files_;
    const double now = prompt_file_now_sec();
    for (;;) {
        bool blocked = false;
        std::uint64_t block_order = 0;
        for (const auto& waiting : slot.awaiting) {
            if (slot.held.find(waiting.first) != slot.held.end()) continue;
            if (now - waiting.second >= kStatPassSec) continue;
            blocked = true;
            block_order = waiting.first;
            break;
        }
        if (slot.held.empty()) break;
        const auto next = slot.held.begin()->first;
        if (blocked && next >= block_order) break;
        PromptFileNote note = std::move(slot.held.begin()->second);
        slot.held.erase(slot.held.begin());
        slot.awaiting.erase(note.order);
        slot.order_of_load.erase(note.load);
        admit_prompt_file(std::move(note), read_now);
    }
    for (auto it = slot.awaiting.begin(); it != slot.awaiting.end();) {
        if (slot.held.find(it->first) == slot.held.end() && now - it->second >= kStatPassSec)
            it = slot.awaiting.erase(it);
        else
            ++it;
    }
}

void UnifiedWindowEngine::deliver_prompt_file_stat_for_test(std::uint64_t load, std::uint64_t size) {
    auto& slot = prompt_file_slot();
    PromptFileJob job;
    bool found = false;
    for (auto it = slot.queued.begin(); it != slot.queued.end(); ++it) {
        if (it->load != load || it->work != PromptFileWork::Stat) continue;
        job = std::move(*it);
        slot.queued.erase(it);
        found = true;
        break;
    }
    if (!found) return;
    PromptFileNote note;
    note.work = PromptFileWork::Stat;
    note.load = job.load;
    note.session = job.session;
    note.order = job.order;
    note.known = true;
    note.size = size;
    note.job = std::move(job);
    hold_prompt_file_stat(std::move(note), false);
}

void UnifiedWindowEngine::pump_prompt_file_stats_for_test() { release_held_prompt_file_stats(false); }

bool UnifiedWindowEngine::prompt_file_reserved_for_test(std::uint64_t load, std::uint64_t& size) const {
    if (!prompt_files_) return false;
    const auto found = prompt_files_->reserved.find(load);
    if (found == prompt_files_->reserved.end()) return false;
    size = found->second;
    return true;
}

void UnifiedWindowEngine::admit_prompt_file(PromptFileNote note, bool read_now) {
    if (!prompt_file_still_loading(note.session, note.load)) return;
    auto& slot = prompt_file_slot();
    if (note.directory || (note.known && note.size > kMaxAttachmentBytes)) {
        note.error = kSizeSentence;
        note.bytes.clear();
        apply_prompt_file_read(std::move(note));
        return;
    }
    if (!note.known) {
        note.error = could_not_read(note.job.name);
        note.bytes.clear();
        apply_prompt_file_read(std::move(note));
        return;
    }
    auto fits = [&](std::uint64_t reserve) {
        const std::uint64_t budget = kMaxStagedAttachmentBytes;
        const std::uint64_t staged = staged_attachment_bytes();
        return staged <= budget && reserve <= budget - staged;
    };
    if (!fits(note.size)) {
        note.error = kBudgetSentence;
        note.bytes.clear();
        apply_prompt_file_read(std::move(note));
        return;
    }
    slot.reserved[note.load] = note.size;
    note.job.work = PromptFileWork::Read;
    note.job.admitted_size = note.size;
    if (read_now) {
        apply_prompt_file_read(read_prompt_file(std::move(note.job)));
        return;
    }
    if (prompt_files_are_manual()) {
        prompt_files_->queued.push_back(std::move(note.job));
        return;
    }
    if (!prompt_file_readers()->enqueue(note.job)) fail_prompt_file_job(note.job);
}

void UnifiedWindowEngine::drop_loading_prompt_files() {
    if (shell_.client_lock().draws_content()) return;
    std::vector<std::uint64_t> sessions;
    for (const auto& draft : shell_.composer_drafts()) {
        const bool loading = std::any_of(draft.second.quoted_images.begin(), draft.second.quoted_images.end(),
                                          [](const window::QuotedImageRef& image) {
                                              return image.file_state == window::QuotedFileState::Loading;
                                          });
        if (loading) sessions.push_back(draft.first);
    }
    for (const auto sid : sessions) {
        auto& draft = shell_.draft_for_session(sid);
        std::vector<window::QuotedImageRef> kept;
        kept.reserve(draft.quoted_images.size());
        for (auto& image : draft.quoted_images) {
            if (image.file_state != window::QuotedFileState::Loading) {
                kept.push_back(std::move(image));
                continue;
            }
            if (image.file_load != 0) {
                forget_prompt_file_load(image.file_load);
                if (prompt_files_) prompt_files_->reserved.erase(image.file_load);
                if (prompt_file_pool_) prompt_file_pool_->skip(image.file_load);
            }
        }
        draft.quoted_images = std::move(kept);
    }
}

void UnifiedWindowEngine::apply_prompt_file_inbox() {
    drop_loading_prompt_files();
    std::vector<PromptFileNote> notes;
    if (prompt_file_pool_) notes = prompt_file_pool_->drain();
    std::vector<PromptFileResult> done;
    if (prompt_files_) {
        std::lock_guard<std::mutex> hold(prompt_files_->inbox->mu);
        done.swap(prompt_files_->inbox->done);
    }
    std::vector<PromptFileNote> stats;
    std::vector<PromptFileNote> reads;
    for (auto& note : notes) {
        if (note.work == PromptFileWork::Stat) stats.push_back(std::move(note));
        else reads.push_back(std::move(note));
    }
    std::stable_sort(stats.begin(), stats.end(),
                     [](const PromptFileNote& a, const PromptFileNote& b) { return a.order < b.order; });
    for (auto& note : reads) apply_prompt_file_read(std::move(note));
    for (auto& note : stats) hold_prompt_file_stat(std::move(note), false);
    for (auto& result : done) {
        PromptFileNote note;
        note.work = PromptFileWork::Read;
        note.load = result.load;
        note.session = result.session;
        note.error = std::move(result.error);
        note.bytes = std::move(result.bytes);
        apply_prompt_file_read(std::move(note));
    }
}

void UnifiedWindowEngine::finish_prompt_files(AnimationClock::Clock::time_point now) {
    (void)now;
    drop_loading_prompt_files();
    if (prompt_files_are_manual()) {
        if (!prompt_files_) return;
        std::vector<PromptFileJob> queued;
        queued.swap(prompt_files_->queued);
        for (auto& job : queued) {
            if (job.is_image || job.work == PromptFileWork::Read) {
                apply_prompt_file_read(read_prompt_file(std::move(job)));
                continue;
            }
            auto note = stat_prompt_file(job);
            note.job = std::move(job);
            hold_prompt_file_stat(std::move(note), true);
        }
        return;
    }
    if (!prompt_file_pool_) return;
    auto pool = prompt_file_pool_;
    for (;;) {
        apply_prompt_file_inbox();
        bool idle = false;
        bool pending = false;
        {
            std::lock_guard<std::mutex> hold(pool->mu);
            const bool quiet = pool->notes.empty() && pool->busy == 0;
            idle = quiet && (pool->queue.empty() || pool->live == 0);
            pending = !pool->notes.empty();
        }
        if (idle) break;
        if (pending) continue;
        // The wait runs on this thread, never on the window's.
        std::thread side([pool] { pool->wait_until_progress(); });
        side.join();
    }
}

void UnifiedWindowEngine::dismiss_newest_prompt_file(std::uint64_t session) {
    if (session == 0) return;
    auto& draft = shell_.draft_for_session(session);
    if (draft.quoted_images.empty()) return;
    const auto load = draft.quoted_images.back().file_load;
    if (prompt_files_ && load != 0) {
        forget_prompt_file_load(load);
        prompt_files_->reserved.erase(load);
    }
    window::composer::remove_newest_image(draft);
    if (load != 0 && prompt_file_pool_) prompt_file_pool_->skip(load);
}

bool UnifiedWindowEngine::prompt_accepts_attachments(const core::interface::Input& input) const {
    if (!shell_.client_lock().draws_content()) return false;
    if (shell_.secret_dialog_covers() || shell_.help_open() || shell_.picker() != nullptr ||
        shell_.disconnected_holds())
        return false;
    if (shell_.transcript_find_open() || shell_.transcript_control().find_open || shell_.archive_question_open())
        return false;
    if (window_host_ && window_host_->frame_calls() != 0 &&
        (!window_host_->output().has_caret || window_host_->key_holder() != KeyHolder::Prompt))
        return false;
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) return false;
    if (input.kind == core::interface::InputKind::drop) return true;
    return shell_.focused_composer_session() != 0;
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
            if (tab != nullptr && tab->session_id != 0 && tab->session_id != shown) {
                prompt_file_note(shown != 0 ? shown : tab->session_id, "A file was dropped on another tab.");
                return;
            }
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
            slot.order_of_load[id] = order;
            slot.awaiting[order] = now_sec;
            list(name, window::QuotedFileState::Loading, id, {});
            PromptFileJob job;
            job.load = id;
            job.session = sid;
            job.name = name;
            job.path = path;
            job.order = order;
            job.work = PromptFileWork::Stat;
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
        slot.reserved[id] = reserve;
        list(kName, window::QuotedFileState::Loading, id, {});
        PromptFileJob job;
        job.load = id;
        job.session = sid;
        job.name = kName;
        job.is_image = true;
        job.work = PromptFileWork::Read;
        job.image_bytes = input.image_bytes;
        job.image = std::make_shared<core::platform::Handle>(std::move(image));
        queue_prompt_file(std::move(job));
        break;
    }
    }
    checkpoint_composers();
}

void PromptFilePool::ensure_started() {
    std::lock_guard<std::mutex> hold(mu);
    if (started || stopping) return;
    started = true;
    auto self = shared_from_this();
    for (int i = 0; i < kReaders; ++i) {
        if (spawn_limit >= 0 && spawned >= spawn_limit) break;
        try {
            threads.emplace_back([self] {
                self->reader();
                std::lock_guard<std::mutex> done(self->mu);
                ++self->exited;
                self->cv.notify_all();
            });
            ++live;
            ++spawned;
        } catch (const std::system_error&) {
            break;
        }
    }
}

bool PromptFilePool::enqueue(PromptFileJob job) {
    ensure_started();
    {
        std::lock_guard<std::mutex> hold(mu);
        if (stopping || live == 0) return false;
        queue.push_back(std::move(job));
    }
    cv.notify_all();
    return true;
}

void PromptFilePool::set_spawn_limit_for_test(int limit) {
    std::lock_guard<std::mutex> hold(mu);
    spawn_limit = limit;
}

void PromptFilePool::skip(std::uint64_t load) {
    {
        std::lock_guard<std::mutex> hold(mu);
        skipped.insert(load);
    }
    cv.notify_all();
}

std::vector<PromptFileNote> PromptFilePool::drain() {
    std::lock_guard<std::mutex> hold(mu);
    std::vector<PromptFileNote> out;
    out.swap(notes);
    return out;
}

void PromptFilePool::shutdown() {
    {
        std::lock_guard<std::mutex> hold(mu);
        stopping = true;
        queue.clear();
    }
    cv.notify_all();
    for (auto& thread : threads) {
        if (thread.joinable()) thread.detach();
    }
    threads.clear();
}

void PromptFilePool::wait_until_exited() {
    std::unique_lock<std::mutex> hold(mu);
    cv.wait(hold, [&] { return exited == spawned; });
}

void PromptFilePool::wait_until_progress() {
    std::unique_lock<std::mutex> hold(mu);
    cv.wait(hold, [&] { return stopping || !notes.empty() || live == 0 || (queue.empty() && busy == 0); });
}

void PromptFilePool::reader() {
    for (;;) {
        PromptFileJob job;
        {
            std::unique_lock<std::mutex> hold(mu);
            cv.wait(hold, [&] { return stopping || !queue.empty(); });
            if (stopping) break;
            job = std::move(queue.front());
            queue.pop_front();
            if (skipped.count(job.load) != 0) {
                cv.notify_all();
                continue;
            }
            ++busy;
        }
        PromptFileNote note;
        if (job.work == PromptFileWork::Read || job.is_image) {
            note = read_prompt_file(std::move(job));
        } else {
            note = stat_prompt_file(job);
            note.job = std::move(job);
        }
        {
            std::lock_guard<std::mutex> hold(mu);
            --busy;
            if (!stopping) notes.push_back(std::move(note));
            cv.notify_all();
        }
    }
    std::lock_guard<std::mutex> hold(mu);
    --live;
    cv.notify_all();
}

}  // namespace nexus::app::engine
