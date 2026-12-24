// The window's own sync replica as the elements of its painter read it (app/engine/window_element_facts.h).
//
// Locked, it answers as if there were nothing. A transcript is decoded once for each version of its record and kept, by
// session, until the window locks or its server changes.
#pragma once

#include "app/engine/window_element_facts.h"
#include "app/sync/session_cursor.h"
#include "app/sync/sync.h"
#include "app/sync/transcript_log.h"
#include "app/window/window_shell.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class WindowFactsReader final : public WindowFacts {
public:
    // The replica to read (null: none yet), whether the window is locked, and the shell whose image cache asks the
    // server for what a reply names; set before each frame and each input.
    void set_source(const sync::WindowSync* sync, bool locked, window::WindowShell* shell = nullptr);

    std::uint64_t version(std::string_view kind, std::string_view key) const override;
    bool record(std::string_view kind, std::string_view key, const BytesFn& read) const override;
    std::optional<TranscriptFacts> transcript(std::uint64_t session_id) const override;
    bool blob(std::string_view blob_id, const BytesFn& read) const override;
    std::string blob_refusal(std::string_view blob_id) const override;
    void hand_over(const std::string& id, WindowClip clip) const override;

    // What an element handed over under `id`, or null; and letting all of it go.
    const WindowClip* clip(const std::string& id) const;
    void forget_clips() const { clips_.clear(); }
    ReplyImageFacts reply_image(std::uint64_t session_id, std::string_view path, std::string_view alt) const override;

private:
    struct Decoded {
        std::uint64_t revision = 0;
        std::uint64_t open_turn_id = 0;
        std::vector<sync::SyncedTranscriptEntry> entries;
        std::size_t sealed = 0;                      // how many of them are sealed, before the head's tail
        std::optional<sync::TranscriptHead> head;    // none for a transcript kept whole in one record
    };
    bool read_tail(const sync::TranscriptHead& head, Decoded& held) const;
    const sync::WindowSync* sync_ = nullptr;
    bool locked_ = false;
    mutable std::map<std::string, WindowClip> clips_;
    window::WindowShell* shell_ = nullptr;   // null: locked, or none
    mutable std::map<std::uint64_t, Decoded> transcripts_;   // by session; dropped when locked or the server changes
};

}  // namespace nexus::app::engine
