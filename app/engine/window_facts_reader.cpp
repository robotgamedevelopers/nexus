#include "app/engine/window_facts_reader.h"

#include <utility>

namespace nexus::app::engine {

void WindowFactsReader::set_source(const sync::WindowSync* sync, bool locked) {
    const auto* next = locked ? nullptr : sync;
    if (next != sync_) {
        transcripts_.clear();
        clips_.clear();
    }
    sync_ = next;
    locked_ = locked;
    if (locked) clips_.clear();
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
        Decoded next;
        next.revision = revision;
        std::uint64_t of = 0;
        bool good = false;
        (void)record(sync::kKindSessionTranscript, key, [&](const std::uint8_t* data, std::size_t size) {
            good = sync::decode_synced_transcript(store::ByteSpan(data, size), of, next.open_turn_id, next.entries);
        });
        if (!good || of != session_id) return std::nullopt;
        held = transcripts_.insert_or_assign(session_id, std::move(next)).first;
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

}  // namespace nexus::app::engine
