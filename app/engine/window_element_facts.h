// What an element of the Prax window reads itself: the long data (a transcript's text, a terminal's bytes, an image's
// bytes) that never goes through the game's Starlark (docs/ui-customization.md; PORT.md, "State").
//
// The painter (app/window_prax) holds this interface alone; the engine's reader of the window's own sync replica
// (app/engine/window_facts_reader.h) is what it is in production, and a test hands an element made-up facts by deriving
// from it. While the window is locked the reader answers as if there were nothing, so no element can draw or keep the
// conversation. A borrowed pointer or reference is good until the next frame or input.
//
// To carry a new long datum: a virtual here with an empty default, and its answer in window_facts_reader.cpp.
#pragma once

#include "app/engine/window_clip.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {
struct SyncedTranscriptEntry;   // app/sync/session_cursor.h
}

namespace nexus::app::engine {

// One session's transcript as the window's sync holds it. `revision` changes whenever anything of it does.
struct TranscriptFacts {
    std::uint64_t revision = 0;
    std::uint64_t open_turn_id = 0;   // the turn that is still growing, 0 for none
    const std::vector<sync::SyncedTranscriptEntry>* entries = nullptr;   // never null in an answer
};

// An image a reply names by its path, as the window has it so far.
struct ReplyImageFacts {
    enum class State : std::uint8_t { Asking, Shown, Refused };
    State state = State::Asking;
    std::string refusal;                   // refused: the server's code (and detail), which the game words
    const std::uint8_t* data = nullptr;    // shown: the file's own bytes
    std::size_t size = 0;
    std::uint64_t version = 0;             // shown: another when its bytes came again, as from a rewritten file
    std::uint32_t width_px = 0, height_px = 0;
};

class WindowFacts {
public:
    using BytesFn = std::function<void(const std::uint8_t* data, std::size_t size)>;

    virtual ~WindowFacts() = default;

    // The version of the synced record (kind, key), which changes with it; 0 when there is none. An element compares it
    // with the one it last read, and reads the record again only when it differs.
    virtual std::uint64_t version(std::string_view kind, std::string_view key) const { (void)kind; (void)key; return 0; }
    // Calls `read` once with the record's bytes, borrowed for the call; false (and no call) when there is none. The
    // sync's lock is held meanwhile: `read` asks nothing more of the facts.
    virtual bool record(std::string_view kind, std::string_view key, const BytesFn& read) const {
        (void)kind; (void)key; (void)read;
        return false;
    }
    // The transcript of a session, decoded once for each revision; nullopt when the window holds none.
    virtual std::optional<TranscriptFacts> transcript(std::uint64_t session_id) const {
        (void)session_id;
        return std::nullopt;
    }
    // A blob the window's sync has fetched (an image's bytes), borrowed for the call; false when it has not.
    virtual bool blob(std::string_view blob_id, const BytesFn& read) const { (void)blob_id; (void)read; return false; }
    // Why the server refused a blob (a code, which the game words); empty for no refusal.
    virtual std::string blob_refusal(std::string_view blob_id) const { (void)blob_id; return {}; }
    // The one thing that goes the other way: text or an image for the clipboard or the draft (window_clip.h), under the
    // id the element's event names it by. Kept until that event's actions are done.
    virtual void hand_over(const std::string& id, WindowClip clip) const { (void)id; (void)clip; }
    // The image a reply of `session_id` names by `path`. Asking is what has the server asked: call it for each image
    // drawn, in every frame that draws it, and one no frame has drawn for a while may be let go.
    virtual ReplyImageFacts reply_image(std::uint64_t session_id, std::string_view path, std::string_view alt) const {
        (void)session_id; (void)path; (void)alt;
        return {};
    }
};

// The part of the window that is still drawn by hand (app/window/widget_renderer.*), whole, as RGBA8 in the frame's own
// size: the game's `legacy` node shows the piece of it that its own box covers. Gone with piece Z.
struct LegacyPicture {
    const std::uint8_t* rgba = nullptr;   // width_px * 4 bytes a row; null for none
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
};

}  // namespace nexus::app::engine
