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

#include "app/window/sent_pictures.h"
#include "app/engine/window_clip.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {
struct SyncedTranscriptEntry;   // app/sync/session_cursor.h
}

namespace nexus::app::terminals {
struct TerminalView;            // app/terminals/terminal_view.h
}

namespace nexus::app::engine {

// One session's transcript as the window's sync holds it. `revision` changes whenever anything of it does.
struct TranscriptFacts {
    std::uint64_t revision = 0;
    std::uint64_t open_turn_id = 0;   // the turn that is still growing, 0 for none
    const std::vector<sync::SyncedTranscriptEntry>* entries = nullptr;   // never null in an answer
    // Changes when a whole entry does, and not when a reply grows; 0 when that is not known.
    std::uint64_t sealed_revision = 0;
};

// An image a reply names by its path, as the window has it so far.
struct ReplyImageHeld {
    enum class State : std::uint8_t { Asking, Shown, Refused };
    State state = State::Asking;
    std::string refusal;                   // refused: the server's code (and detail), which the game words
    const std::uint8_t* data = nullptr;    // shown: the file's own bytes
    std::size_t size = 0;
    std::uint64_t version = 0;             // shown: another when its bytes came again, as from a rewritten file
    std::uint32_t width_px = 0, height_px = 0;
};

// A session's draft as its composer holds it: its typed text, and the caret and the selection's other end, in bytes.
struct WindowDraft {
    std::string text;
    std::size_t caret = 0;
    std::size_t anchor = 0;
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
    // The image a reply of `session_id` names by `path`. Asking is what has the server asked: call it for each image
    // drawn, in every frame that draws it, and one no frame has drawn for a while may be let go.
    virtual ReplyImageHeld reply_image(std::uint64_t session_id, std::string_view path, std::string_view alt) const {
        (void)session_id; (void)path; (void)alt;
        return {};
    }
    // What is typed so far in the open secret dialog, for its field alone (elements/card.h secret_field): the dialog's own
    // bytes, borrowed until the next edit. Empty while locked, and when no dialog is open. Never copied, logged or given
    // to the game.
    virtual std::string_view secret_text() const { return {}; }
    // The vault entry the person opened, for the pill that shows it while it is pressed; the same rules.
    virtual std::string_view vault_text() const { return {}; }
    // The window's own directory on this machine, for what an element keeps there (a page's own storage); empty: it
    // keeps nothing past this run.
    virtual std::string home() const { return {}; }
    // The screen of the server's terminal that tab `tab` shows; null when it shows none yet. The same pointer is the same
    // screen.
    virtual std::shared_ptr<const terminals::TerminalView> terminal(std::uint64_t tab) const { (void)tab; return nullptr; }
    // A session's draft; false when it has none.
    virtual bool draft(std::uint64_t session_id, WindowDraft& out) const { (void)session_id; (void)out; return false; }
    // The file's bytes of the image at `index` of those that go with a session's draft, borrowed for the call; none
    // while they are still on their way. False for no such image.
    virtual bool draft_image(std::uint64_t session_id, std::size_t index, const BytesFn& read) const {
        (void)session_id; (void)index; (void)read;
        return false;
    }
    // The image this window sent with a message of `session_id` that names it on `line`: null for none it still holds.
    // Good until the next input.
    virtual const window::SentPicture* sent_picture(std::uint64_t session_id, std::string_view line) const {
        (void)session_id; (void)line;
        return nullptr;
    }
    // How a message sent as `text` reads: an image's path as the name it was sent under. Good while `text` is.
    virtual std::string_view sent_message(std::uint64_t session_id, const std::string& text) const { (void)session_id; return text; }
};

// What an element writes itself, on the input that asks for it: what is too long, or comes too often, for the game (a
// keystroke must not call Starlark). Everything else an element does is an event the game answers (Frame::emit). Each
// returns false, and does nothing, while the window is locked.
class WindowEdits {
public:
    virtual ~WindowEdits() = default;

    // The session's draft is now this; its caret and anchor are held within its text. Its quoted images and blocks stay.
    virtual bool set_draft(std::uint64_t session_id, const WindowDraft& draft) { (void)session_id; (void)draft; return false; }
    // What is typed in the open secret dialog is now this; false, and unchanged, when it cannot hold it.
    virtual bool set_secret(std::string_view text) { (void)text; return false; }
    // What was typed into the terminal of tab `tab`, as its program reads it, and its view's new size in cells.
    virtual bool terminal_input(std::uint64_t tab, std::string_view bytes) { (void)tab; (void)bytes; return false; }
    virtual bool terminal_resize(std::uint64_t tab, std::uint32_t columns, std::uint32_t rows) {
        (void)tab; (void)columns; (void)rows;
        return false;
    }
    // Puts plain text on the system's clipboard; false where the window cannot yet.
    virtual bool copy_text(std::string_view text) { (void)text; return false; }
    // Puts a copy on the system's clipboard in every flavour it has: its text, its HTML, an image's own bytes. False
    // where the window cannot, or the system refused.
    virtual bool copy(const WindowClip& clip) { (void)clip; return false; }
    // Text or an image for an action to put into the draft (window_clip.h), under the id the
    // element's event names it by; kept until that event's actions are done.
    virtual bool hand_over(const std::string& id, WindowClip clip) { (void)id; (void)clip; return false; }
};

// The part of the window that is still drawn by hand (app/window/widget_renderer.*), whole, as RGBA8 in the frame's own
// size: the game's `legacy` node shows the piece of it that its own box covers. Gone with piece Z.
struct LegacyPicture {
    const std::uint8_t* rgba = nullptr;   // width_px * 4 bytes a row; null for none
    std::uint32_t width_px = 0;
    std::uint32_t height_px = 0;
};

}  // namespace nexus::app::engine
