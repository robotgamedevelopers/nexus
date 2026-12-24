#include "app/engine/window_facts_reader.h"

#include "app/sync/prompt_outbox.h"
#include "app/sync/reply_image_id.h"

#include <utility>

namespace nexus::app::engine {

void WindowFactsReader::set_source(const sync::WindowSync* sync, bool locked, window::WindowShell* shell) {
    const auto* next = locked ? nullptr : sync;
    if (next != sync_) {
        transcripts_.clear();
        clips_.clear();
    }
    sync_ = next;
    shell_ = locked ? nullptr : shell;
    locked_ = locked;
    if (locked) clips_.clear();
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
    const std::uint64_t revision = sync_->record_version(sync::kKindSessionTranscript, key);
    if (revision == 0) {
        transcripts_.erase(session_id);
        return std::nullopt;
    }
    auto held = transcripts_.find(session_id);
    if (held == transcripts_.end() || held->second.revision != revision) {
        const auto record = sync_->get(sync::kKindSessionTranscript, key);
        if (!record) return std::nullopt;
        sync::TranscriptHead head;
        const bool kept = held != transcripts_.end() && held->second.head &&
                          sync::decode_transcript_head(store::ByteSpan(record->value.data(), record->value.size()), head) &&
                          same_sealed(*held->second.head, head) && read_tail(head, held->second);
        if (!kept) {
            Decoded next;
            if (!sync::read_replicated_session_transcript(*sync_, session_id, next.open_turn_id, next.entries)) {
                return std::nullopt;
            }
            if (sync::decode_transcript_head(store::ByteSpan(record->value.data(), record->value.size()), head) &&
                next.entries.size() >= head.tail.size()) {
                next.sealed = next.entries.size() - head.tail.size();
                next.head = head;
            }
            held = transcripts_.insert_or_assign(session_id, std::move(next)).first;
        }
        held->second.revision = revision;
    }
    TranscriptFacts out;
    out.revision = held->second.revision;
    out.open_turn_id = held->second.open_turn_id;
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

void WindowFactsReader::hand_over(const std::string& id, WindowClip clip) const {
    if (!locked_) clips_.insert_or_assign(id, std::move(clip));
}

const WindowClip* WindowFactsReader::clip(const std::string& id) const {
    const auto found = clips_.find(id);
    return found == clips_.end() ? nullptr : &found->second;
}

ReplyImageFacts WindowFactsReader::reply_image(std::uint64_t session_id, std::string_view path,
                                               std::string_view alt) const {
    ReplyImageFacts out;
    if (shell_ == nullptr || sync_ == nullptr || session_id == 0) return out;
    const std::string blob_id = sync::reply_image_blob_id(session_id, path);
    const auto& slot = shell_->want_reply_image(blob_id, std::string(path), std::string(alt));
    if (slot.state == window::ReplyImageState::Refused) {
        out.state = ReplyImageFacts::State::Refused;
        out.refusal = slot.refusal_reason;
    } else if (slot.state == window::ReplyImageState::Shown) {
        out.state = ReplyImageFacts::State::Shown;
        out.data = slot.original_bytes.data();
        out.size = slot.original_bytes.size();
        out.version = slot.version;
        out.width_px = slot.header.width_px;
        out.height_px = slot.header.height_px;
    }
    return out;
}

}  // namespace nexus::app::engine
