#include "app/engine/window_facts_reader.h"

#include "app/engine/window_secrets.h"

#include "app/sync/prompt_outbox.h"
#include "app/sync/reply_image_id.h"
#include "core/window/clipboard_shortcut.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <thread>
#include <utility>

namespace nexus::app::engine {

void WindowFactsReader::set_source(const sync::WindowSync* sync, window::WindowShell& shell) {
    const bool locked = !shell.client_lock().draws_content();
    shell_ = locked ? nullptr : &shell;
    const auto* next = locked ? nullptr : sync;
    if (next != sync_) transcripts_.clear();
    sync_ = next;
}

namespace {

// Whether a transcript's sealed entries are the ones it had: a reply that grows moves its head and adds a piece of text,
// and no entry record.
bool same_sealed(const sync::TranscriptHead& was, const sync::TranscriptHead& now) {
    return was.sealed_count == now.sealed_count && was.entries_rev == now.entries_rev && was.view == now.view;
}

}  // namespace

// The unsealed tail alone, in place of the one held: what a chunk of a growing reply costs is its own text, not the
// conversation's.
bool WindowFactsReader::read_tail(const sync::TranscriptHead& head, Decoded& held) const {
    std::string growth;
    if (head.growth_pieces != 0 && (head.tail.empty() || !sync::read_transcript_growth(*sync_, head, growth))) return false;
    held.entries.resize(held.sealed);
    held.entries.insert(held.entries.end(), head.tail.begin(), head.tail.end());
    if (head.growth_pieces != 0) held.entries.back().text = std::move(growth);
    held.open_turn_id = head.open_turn_id;
    held.head = head;
    return true;
}

// The sealed entries that came or were sealed since the last read alone: a page of older ones, which v1 too asks for until it
// has them all, costs that page, and a new entry costs itself, however long the conversation is. False, and nothing changed,
// where one that was read is another now.
bool WindowFactsReader::read_changed(const sync::TranscriptHead& head, std::uint64_t first, Decoded& held) const {
    const auto& was = *held.head;
    if (was.view != head.view || first > held.first || head.sealed_count < was.sealed_count) return false;
    const auto session = head.session_id;
    if (!same_sealed(was, head)) {
        std::size_t i = 0;
        for (std::uint64_t seq = held.first; seq <= was.sealed_count; ++seq) {
            const auto version = sync_->record_version(sync::kKindSessionTranscriptEntry, sync::transcript_entry_key(session, seq));
            const bool read = i < held.sealed && held.entries[i].entry_seq == seq;
            if (version != (read ? held.versions[i] : 0)) return false;
            if (read) ++i;
        }
        if (i != held.sealed) return false;
    }
    std::vector<sync::SyncedTranscriptEntry> older, newer;
    std::vector<std::uint64_t> older_versions, newer_versions;
    const auto read = [&](std::uint64_t from, std::uint64_t to, auto& entries, auto& versions) {
        for (std::uint64_t seq = from; seq < to; ++seq) {
            const auto record = sync_->get(sync::kKindSessionTranscriptEntry, sync::transcript_entry_key(session, seq));
            if (!record) continue;      // left out by the view (hide mode)
            sync::SyncedTranscriptEntry entry;
            std::uint64_t of = 0;
            if (!sync::decode_transcript_entry(store::ByteSpan(record->value.data(), record->value.size()), of, entry) ||
                of != session || entry.entry_seq != seq) return false;
            entries.push_back(std::move(entry));
            versions.push_back(record->version);
            ++entries_decoded_;
        }
        return true;
    };
    if (!read(first, held.first, older, older_versions) || !read(was.sealed_count + 1, head.sealed_count + 1, newer, newer_versions)) return false;
    held.entries.resize(held.sealed);
    held.entries.insert(held.entries.end(), std::make_move_iterator(newer.begin()), std::make_move_iterator(newer.end()));
    held.entries.insert(held.entries.begin(), std::make_move_iterator(older.begin()), std::make_move_iterator(older.end()));
    held.versions.insert(held.versions.end(), newer_versions.begin(), newer_versions.end());
    held.versions.insert(held.versions.begin(), older_versions.begin(), older_versions.end());
    held.sealed = held.versions.size();
    held.sealed_revision = ++whole_reads_;
    return read_tail(head, held);
}

std::uint64_t WindowFactsReader::version(std::string_view kind, std::string_view key) const {
    return sync_ != nullptr ? sync_->record_version(kind, key) : 0;
}

bool WindowFactsReader::record(std::string_view kind, std::string_view key, const BytesFn& read) const {
    if (sync_ == nullptr || !read) return false;
    return sync_->read_record_span(
        kind, key,
        [](store::ByteSpan bytes, void* context) {
            (*static_cast<const BytesFn*>(context))(bytes.data(), bytes.size());
            return true;
        },
        const_cast<BytesFn*>(&read));
}

std::optional<TranscriptFacts> WindowFactsReader::transcript(std::uint64_t session_id) const {
    if (sync_ == nullptr || session_id == 0) return std::nullopt;
    const std::string key = std::to_string(session_id);
    const std::uint64_t version = sync_->record_version(sync::kKindSessionTranscript, key);
    if (version == 0) {
        transcripts_.erase(session_id);
        return std::nullopt;
    }
    // Older entries that come on request change no head: where the window starts is part of what was read.
    const std::uint64_t first = sync_->history_first(session_id), snapshots = sync_->snapshots_applied();
    auto held = transcripts_.find(session_id);
    if (held == transcripts_.end() || held->second.version != version || held->second.first != first ||
        held->second.snapshots != snapshots) {
        const auto record = sync_->get(sync::kKindSessionTranscript, key);
        if (!record) return std::nullopt;
        sync::TranscriptHead head;
        const bool kept = held != transcripts_.end() && held->second.head && held->second.snapshots == snapshots &&
                          sync::decode_transcript_head(store::ByteSpan(record->value.data(), record->value.size()), head) &&
                          (held->second.first == first && same_sealed(*held->second.head, head)
                               ? read_tail(head, held->second)
                               : held->second.versions.size() == held->second.sealed && read_changed(head, first, held->second));
        if (!kept) {
            Decoded next;
            next.sealed_revision = ++whole_reads_;
            if (!sync::read_replicated_session_transcript(*sync_, session_id, next.open_turn_id, next.entries)) {
                return std::nullopt;
            }
            if (sync::decode_transcript_head(store::ByteSpan(record->value.data(), record->value.size()), head) &&
                next.entries.size() >= head.tail.size()) {
                next.sealed = next.entries.size() - head.tail.size();
                next.head = head;
                entries_decoded_ += next.sealed;
                for (std::size_t i = 0; i < next.sealed; ++i) {
                    next.versions.push_back(sync_->record_version(
                        sync::kKindSessionTranscriptEntry, sync::transcript_entry_key(session_id, next.entries[i].entry_seq)));
                }
            }
            held = transcripts_.insert_or_assign(session_id, std::move(next)).first;
        }
        held->second.version = version;
        held->second.first = first;
        held->second.snapshots = snapshots;
        held->second.revision = ++reads_;
    }
    TranscriptFacts out;
    out.revision = held->second.revision;
    out.open_turn_id = held->second.open_turn_id;
    out.sealed_revision = held->second.sealed_revision;
    out.entries = &held->second.entries;
    return out;
}

bool WindowFactsReader::blob(std::string_view blob_id, const BytesFn& read) const {
    if (sync_ == nullptr || !read) return false;
    const auto bytes = sync_->get_blob(std::string(blob_id));
    if (!bytes) return false;
    read(bytes->data(), bytes->size());
    return true;
}

std::string WindowFactsReader::blob_refusal(std::string_view blob_id) const {
    if (sync_ == nullptr) return {};
    return sync_->blob_refusal(std::string(blob_id)).value_or(std::string());
}

ReplyImageHeld WindowFactsReader::reply_image(std::uint64_t session_id, std::string_view path,
                                               std::string_view alt) const {
    ReplyImageHeld out;
    if (shell_ == nullptr || sync_ == nullptr || session_id == 0) return out;
    const std::string blob_id = sync::reply_image_blob_id(session_id, path);
    const auto& slot = shell_->want_reply_image(blob_id, std::string(path), std::string(alt));
    if (slot.state == window::ReplyImageState::Refused) {
        out.state = ReplyImageHeld::State::Refused;
        out.refusal = slot.refusal_reason;
    } else if (slot.state == window::ReplyImageState::Shown) {
        out.state = ReplyImageHeld::State::Shown;
        out.data = slot.original_bytes.data();
        out.size = slot.original_bytes.size();
        out.version = slot.version;
        out.width_px = slot.header.width_px;
        out.height_px = slot.header.height_px;
    }
    return out;
}

bool WindowFactsReader::draft(std::uint64_t session_id, WindowDraft& out) const {
    if (shell_ == nullptr) return false;
    const auto& drafts = shell_->composer_drafts();
    const auto held = drafts.find(session_id);
    if (held == drafts.end()) return false;
    out = WindowDraft{held->second.text, held->second.caret, held->second.selection_anchor};
    return true;
}

bool WindowFactsReader::draft_image(std::uint64_t session_id, std::size_t index, const BytesFn& read) const {
    if (shell_ == nullptr || !read) return false;
    const auto& drafts = shell_->composer_drafts();
    const auto held = drafts.find(session_id);
    if (held == drafts.end() || index >= held->second.quoted_images.size()) return false;
    const auto& image = held->second.quoted_images[index];
    if (!image.original_bytes.empty()) {
        read(image.original_bytes.data(), image.original_bytes.size());
        return true;
    }
    const auto blob = sync_ != nullptr && !image.blob_id.empty() ? sync_->get_blob(image.blob_id) : std::nullopt;
    if (!blob && sync_ != nullptr && sync_->blob_refusal(image.blob_id)) return false;   // it will not come
    if (blob) read(blob->data(), blob->size());
    else read(nullptr, 0);      // still on its way
    return true;
}

const window::SentPicture* WindowFactsReader::sent_picture(std::uint64_t session_id, std::string_view line) const {
    return shell_ != nullptr ? shell_->sent_pictures().find(session_id, line) : nullptr;
}

std::string_view WindowFactsReader::sent_message(std::uint64_t session_id, const std::string& text) const {
    return shell_ != nullptr ? shell_->sent_pictures().shown(session_id, text) : std::string_view(text);
}

std::string_view WindowFactsReader::vault_text() const {
    return shell_ == nullptr || secrets_ == nullptr || !shell_->vault_card_open() ? std::string_view() : secrets_->vault_value();
}

std::string_view WindowFactsReader::secret_text() const {
    if (shell_ == nullptr || !shell_->secret_dialog_covers()) return {};
    return shell_->secret_dialog().card().pill.secret_bytes;
}

bool WindowEditsWriter::set_secret(std::string_view text) {
    if (shell_ == nullptr || !shell_->client_lock().draws_content() || !shell_->secret_dialog_covers()) return false;
    return shell_->secret_dialog().set_typed(text).is_ok();
}

bool WindowEditsWriter::set_draft(std::uint64_t session_id, const WindowDraft& draft) {
    if (shell_ == nullptr || session_id == 0 || !shell_->client_lock().draws_content()) return false;
    auto& held = shell_->draft_for_session(session_id);
    held.text = draft.text;
    held.caret = std::min(draft.caret, held.text.size());
    held.selection_anchor = std::min(draft.anchor, held.text.size());
    shell_->observe_prompt();
    return true;
}

std::shared_ptr<const terminals::TerminalView> WindowFactsReader::terminal(std::uint64_t tab) const {
    if (shell_ == nullptr || terminals_ == nullptr) return nullptr;
    const auto* held = terminals_->find(tab);
    return held != nullptr ? held->view : nullptr;
}

bool WindowEditsWriter::terminal_input(std::uint64_t tab, std::string_view bytes) {
    return shell_ != nullptr && terminals_ != nullptr && shell_->client_lock().draws_content() &&
           terminals_->input(tab, bytes);
}

bool WindowEditsWriter::terminal_resize(std::uint64_t tab, std::uint32_t columns, std::uint32_t rows) {
    return shell_ != nullptr && terminals_ != nullptr && shell_->client_lock().draws_content() &&
           terminals_->resize(tab, columns, rows);
}

bool WindowEditsWriter::copy_text(std::string_view text) {
    if (shell_ == nullptr || !shell_->client_lock().draws_content()) return false;
#if defined(__APPLE__)
    return core::window::write_native_clipboard_text(text);
#else
    (void)text;   // core's window has no clipboard to write to there yet (app/window/prompt_clipboard.h)
    return false;
#endif
}

bool WindowEditsWriter::copy(const WindowClip& clip) {
    if (shell_ == nullptr || !shell_->client_lock().draws_content()) return false;
#if defined(__APPLE__)
    const long count = core::window::write_native_clipboard(
        core::window::ClipboardContent{clip.text, clip.html, clip.image, clip.image_type});
    if (count == 0) return false;
    // The pixels follow off the frame's thread, added to this copy and to no later one (v1: src/clip_write.cpp).
    if (clip.decode) {
        std::thread([decode = clip.decode, count] {
            ClipPixels pixels;
            if (!decode(pixels)) {
                std::fprintf(stderr, "nexus: Copy Image: the image did not decode, so it is on the clipboard as its own "
                                     "bytes, HTML and words only\n");
                return;
            }
            (void)core::window::add_native_clipboard_pixels(count, pixels.rgba.data(), pixels.width, pixels.height);
        }).detach();
    }
    return true;
#else
    (void)clip;   // as copy_text
    return false;
#endif
}

bool WindowEditsWriter::hand_over(const std::string& id, WindowClip clip) {
    if (shell_ == nullptr || !shell_->client_lock().draws_content()) return false;
    clips_.insert_or_assign(id, std::move(clip));
    return true;
}

const WindowClip* WindowEditsWriter::clip(const std::string& id) const {
    const auto found = clips_.find(id);
    return found == clips_.end() ? nullptr : &found->second;
}

}  // namespace nexus::app::engine
