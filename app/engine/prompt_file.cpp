// A paste or a drop onto the shown prompt. The chip is listed before this returns. The bytes are read off the
// window's loop (v1.0.80 src/main.cpp filesRead, readPath, imagePng; src/frame_host.cpp loadAttachment).
#include "app/engine/engine.h"
#include "app/engine/prompt_file.h"
#include "app/engine/prompt_shot.h"
#include "app/engine/attachment_receive.h"
#include "app/engine/composer_checkpoint.h"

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
constexpr std::uint64_t kHoldChannelId = 0x4e584844;     // "NXHD"
constexpr char kImageSentence[] = "The clipboard image could not be read within the 32 MiB limit.";
constexpr char kClipboardFailed[] = "Could not read the clipboard.";
constexpr char kBadName[] = "Cannot attach a file with this filename.";
constexpr char kPngSignature[] = "\x89PNG\r\n\x1a\n";

std::string last_component(std::string_view path) {
#if defined(_WIN32)
    constexpr std::string_view kSeparators = "/\\";
#else
    constexpr std::string_view kSeparators = "/";       // a backslash is of the name, which is then refused, as in v1
#endif
    while (!path.empty() && kSeparators.find(path.back()) != path.npos) path.remove_suffix(1);
    const auto cut = path.find_last_of(kSeparators);
    if (cut != std::string_view::npos) path.remove_prefix(cut + 1);
    return std::string(path);
}

std::string could_not_read(const std::string& name) {
    return "Could not read " + name +
           " from the clipboard. Check that it is still there and readable, and paste it again.";
}

PromptFileNote stat_prompt_file(const PromptFileJob& job) {
    PromptFileNote note;
    note.work = PromptFileWork::Stat;
    note.load = job.load;
    note.order = job.order;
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


PromptFileSlot& UnifiedWindowEngine::prompt_file_slot() {
    if (!prompt_files_) prompt_files_ = std::make_unique<PromptFileSlot>();
    return *prompt_files_;
}

void UnifiedWindowEngine::prompt_file_note(std::uint64_t session, const std::string& text) {
    if (session == 0 || text.empty()) return;
    if (shell_.problem_lines().of(session).empty()) shell_.problem_lines().say(session, text);
    else shell_.problem_lines().say_too(session, text);
}

// What the 128 MiB is counted over: the files waiting in every prompt, those of messages not sent yet, and the reads under
// way (v1.0.80 src/attachments.cpp staged). The window's thread only.
std::uint64_t UnifiedWindowEngine::staged_attachment_bytes() const {
    std::uint64_t total = 0;
    each_attached([&](std::uint64_t, const std::vector<window::QuotedImageRef>& images) {
        for (const auto& image : images) total += window::quoted_bytes(image).size();
    });
    if (prompt_files_)
        for (const auto& [load, size] : prompt_files_->reserved) total += size;
    return total;
}

// Every image and file that waits in a prompt or is of a message not sent yet, by the session whose prompt has it when the
// window ends (kept_drafts).
void UnifiedWindowEngine::each_attached(
    const std::function<void(std::uint64_t, const std::vector<window::QuotedImageRef>&)>& with) const {
    const auto home = [&](std::uint64_t session) {
        const auto* page = new_page(session);
        const auto keeps = page == nullptr ? 0 : page->loads ? page->made : page->asked_from;
        return keeps != 0 ? keeps : session;
    };
    for (const auto& [session, draft] : shell_.composer_drafts())
        if (!draft.quoted_images.empty()) with(home(session), draft.quoted_images);
    for (const auto& [session, upload] : draft_uploads_) with(session, upload.images);
    for (const auto& [session, waiting] : after_uploads_)
        for (const auto& next : waiting)
            if (next.upload) with(home(session), next.upload->images);
    for (const auto& made : new_sessions_)
        for (const auto& one : made.entered)
            if (one.files) with(home(made.page), one.files->quoted_images);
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

// By the file's own number: its prompt can have become another session's meanwhile, as a new session's page does.
std::uint64_t UnifiedWindowEngine::session_loading(std::uint64_t load) const {
    if (load == 0) return 0;
    for (const auto& [session, draft] : shell_.composer_drafts())
        for (const auto& image : draft.quoted_images)
            if (image.file_load == load && image.file_state == window::QuotedFileState::Loading) return session;
    return 0;
}

void UnifiedWindowEngine::apply_prompt_file_read(PromptFileNote note) {
    if (prompt_files_) prompt_files_->reserved.erase(note.load);
    const auto session = session_loading(note.load);
    if (session == 0) return;   // removed, or cancelled by the lock
    for (auto& image : shell_.draft_for_session(session).quoted_images) {
        if (image.file_load != note.load) continue;
        image.file_load = 0;
        if (!note.error.empty()) {
            image.file_state = window::QuotedFileState::Failed;
            image.file_error = note.error;
        } else {
            image.file_state = window::QuotedFileState::Ready;
            image.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(note.bytes));
            image.header = window::inspect_image_header(*image.file_bytes);
        }
        return;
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
    note.order = job.order;
    note.known = true;
    note.size = size;
    note.job = std::move(job);
    hold_prompt_file_stat(std::move(note), false);
}

bool UnifiedWindowEngine::prompt_file_reserved_for_test(std::uint64_t load, std::uint64_t& size) const {
    if (!prompt_files_) return false;
    const auto found = prompt_files_->reserved.find(load);
    if (found == prompt_files_->reserved.end()) return false;
    size = found->second;
    return true;
}

void UnifiedWindowEngine::admit_prompt_file(PromptFileNote note, bool read_now) {
    if (session_loading(note.load) == 0) return;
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
        const auto dropped = window::composer::take_images(shell_.draft_for_session(sid), [](const window::QuotedImageRef& image) {
            return image.file_state == window::QuotedFileState::Loading;
        });
        for (const auto& image : dropped) {
            forget_prompt_file_load(image.file_load);
            if (prompt_files_) prompt_files_->reserved.erase(image.file_load);
            if (prompt_file_pool_) prompt_file_pool_->skip(image.file_load);
        }
    }
}

void UnifiedWindowEngine::apply_prompt_file_inbox() {
    drop_loading_prompt_files();
    std::vector<PromptFileNote> notes;
    if (prompt_file_pool_) notes = prompt_file_pool_->drain();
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
    // On every frame, not only when a size comes: a file whose own size never comes holds those after it for a second.
    release_held_prompt_file_stats(false);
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

// A drop on another tab is not the shown prompt's, nor was the strip a place to drop on in v1: nothing comes of it.
bool UnifiedWindowEngine::dropped_on_another_tab(const core::interface::Input& input) const {
    if (input.kind != core::interface::InputKind::drop) return false;
    const auto active = shell_.tab_strip().active_tab_id();
    const auto& tabs = shell_.rendered_tab_strip().tabs;
    return std::any_of(tabs.begin(), tabs.end(), [&](const auto& rect) {
        return rect.tab_id != active && input.x >= rect.x && input.y >= rect.y && input.x < rect.x + rect.w &&
               input.y < rect.y + rect.h;
    });
}

bool UnifiedWindowEngine::prompt_accepts_attachments(const core::interface::Input& input) const {
    if (!shell_.client_lock().draws_content() || dropped_on_another_tab(input)) return false;
    // Whatever covers the window takes its input (v1.0.80 src/view.cpp pickerInput).
    if (shell_.secret_dialog_covers() || shell_.help_open() || shell_.vault_card_open() || shell_.picker() != nullptr ||
        shell_.disconnected_holds() || shell_.archive_question_open())
        return false;
    // Its prompt is only coming: the file goes where the words typed for it go (take_early).
    if (prompt_is_coming()) return early_target() != 0;
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) return false;
    // A drop goes to the prompt that shows, wherever the keyboard is (v1.0.80 src/view.cpp:9942).
    if (input.kind == core::interface::InputKind::drop) return true;
    if (shell_.transcript_find_open() || shell_.transcript_control().find_open) return false;
    if (window_host_ && window_host_->frame_calls() != 0 &&
        (!window_host_->output().has_caret || window_host_->key_holder() != KeyHolder::Prompt))
        return false;
    return shell_.focused_composer_session() != 0;
}

// Words dropped on the window: the prompt has the keyboard, and they are pasted into it (v1.0.80 src/main.cpp droppedText).
// The prompt has it once neither the find bar nor a selection in the conversation asks for it (window_prompt.star).
void UnifiedWindowEngine::drop_text(const core::interface::Input& input) {
    auto& control = shell_.transcript_control();
    control.close_find();
    control.selected = false;
    shell_.focus_composer();
    core::interface::Input paste = input;
    paste.kind = core::interface::InputKind::paste;
    paste.files.clear();
    paste.image_bytes = 0;
    route_input(paste);
}

void UnifiedWindowEngine::take_clipboard(const core::interface::Input& input, core::platform::Handle image) {
    using core::interface::InputKind;
    // v1.0.80 src/frame_host.cpp: while locked, nothing is pasted or dropped. The handle is closed unread.
    if (!shell_.client_lock().draws_content()) return;
    if (dropped_on_another_tab(input)) return;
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

    const bool coming = prompt_is_coming();
    if (coming && !shell_.record_user_input(now_sec)) return;       // the lock was due
    const auto sid = coming ? early_target() : shown_session();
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

    // A dropped picture that is no file is nothing to v1; words beside it are a drop of words.
    if (input.kind == InputKind::drop && step == PromptFileStep::Image) {
        if (!input.text.empty()) drop_text(input);
        return;
    }

    switch (step) {
    case PromptFileStep::Failed:
        if (sid != 0) shell_.problem_lines().say(sid, kClipboardFailed);
        break;
    case PromptFileStep::Nothing:
        break;
    case PromptFileStep::Text:
        break;      // route_input's: the painter says what a paste of words is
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
            if (!fits(0)) {
                list(name, window::QuotedFileState::Failed, 0, kBudgetSentence);
                continue;
            }
            const auto id = slot.next++;
            const auto order = slot.next_order++;
            slot.order_of_load[id] = order;
            slot.awaiting[order] = now_sec;
            list(name, window::QuotedFileState::Loading, id, {});
            PromptFileJob job;
            job.load = id;
            job.name = name;
            job.path = path;
            job.order = order;
            job.work = PromptFileWork::Stat;
            queue_prompt_file(std::move(job));
        }
        break;
    }
    case PromptFileStep::Image: {
        if (sid == 0) break;
        const char* const kName = "pasted-image.png";
        if (input.image_bytes == 0 || input.image_bytes > kMaxAttachmentBytes) {
            list(kName, window::QuotedFileState::Failed, 0, kImageSentence);
            break;
        }
        const std::uint64_t reserve = kMaxAttachmentBytes;
        if (!fits(reserve)) {
            list(kName, window::QuotedFileState::Failed, 0, kBudgetSentence);
            break;
        }
        auto& slot = prompt_file_slot();
        const auto id = slot.next++;
        slot.reserved[id] = reserve;
        list(kName, window::QuotedFileState::Loading, id, {});
        PromptFileJob job;
        job.load = id;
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

// A long paste is a file too, over the same 128 MiB (v1.0.80 src/frame_host.cpp stageFile). Its text is the person's: it
// is kept on disk with the draft, as a file's bytes are not, but where that would leave no room there for what is typed.
void UnifiedWindowEngine::attach_pasted_text(std::uint64_t session, const std::string& text) {
    window::QuotedImageRef file;
    file.path = window::kPastedName;
    attach_bytes(session, std::move(file), text);
}

// A picture quoted from a reply is counted as a pasted one is (v1.0.80 src/view.cpp quoteImageIntoPrompt), and kept on disk
// as a long paste is.
void UnifiedWindowEngine::attach_quoted_image(std::uint64_t session, std::string path, std::string alt, const std::string& bytes) {
    window::QuotedImageRef image;
    image.path = std::move(path);
    image.alt = std::move(alt);
    attach_bytes(session, std::move(image), bytes);
}

void UnifiedWindowEngine::attach_bytes(std::uint64_t session, window::QuotedImageRef file, const std::string& text) {
    if (const auto staged = staged_attachment_bytes(); staged > kMaxStagedAttachmentBytes || text.size() > kMaxStagedAttachmentBytes - staged) {
        file.file_state = window::QuotedFileState::Failed;
        file.file_error = kBudgetSentence;
    } else {
        std::size_t on_disk = text.size();
        each_attached([&](std::uint64_t, const std::vector<window::QuotedImageRef>& images) {
            for (const auto& image : images) on_disk += image.original_bytes.size();
        });
        if (on_disk <= ComposerCheckpoint::kMaxBytes / 2) file.original_bytes.assign(text.begin(), text.end());
        else file.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(text.begin(), text.end());
        if (file.path != window::kPastedName) file.header = window::inspect_image_header(window::quoted_bytes(file));
    }
    shell_.end_prompt_history();
    shell_.draft_for_session(session).quoted_images.push_back(std::move(file));
}

bool UnifiedWindowEngine::holds_an_update() const {
    std::size_t bytes = 0;
    std::map<std::uint64_t, std::size_t> images;    // of each prompt, as the next window would have it
    bool loading = false;
    each_attached([&](std::uint64_t session, const std::vector<window::QuotedImageRef>& attached) {
        for (const auto& image : attached) {
            if (image.file_state == window::QuotedFileState::Failed) continue;
            loading = loading || image.file_state == window::QuotedFileState::Loading;
            bytes += window::quoted_bytes(image).size();
            ++images[session];
        }
    });
    return loading || bytes > window::kHandoverImageBytes ||
           std::any_of(images.begin(), images.end(), [](const auto& of) { return of.second > window::kHandoverImages; });
}

std::optional<core::interface::Channel> UnifiedWindowEngine::take_update_hold() {
    // A secret's card too: what is typed for it from then on would be the next window's prompt's.
    const bool holds = holds_an_update() || card_takes_keys();
    if (holds == update_hold_told_) return std::nullopt;
    update_hold_told_ = holds;
    return core::interface::Channel{core::interface::ChannelOp::data, kHoldChannelId, core::interface::kWindowHoldsChannel, {},
                                    {static_cast<std::uint8_t>(holds ? 1 : 0)}};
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
