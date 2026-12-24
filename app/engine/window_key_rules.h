// The engine's side of the game's key rules (scripts/views/window_rules.star) for the session menu and the running turn:
// a chord (app/engine/window_keys.h) in, what the window does out. The rules decide everything, from the layer the
// window holds: a key rebound in it, or in the scripts, acts at the next press.
//
// Typing runs no rule: the chords the rules bind are asked for once for each layer and script version, and a key that
// is none of them, with no menu open, is not theirs. A layer the rules cannot read leaves the shipped keys standing.
#pragma once

#include "app/starlark/starlark.h"
#include "app/sync/sync.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct SessionKeyAction {
    enum class Do : std::uint8_t {
        NotTheirs,   // the key goes on to the window
        Taken,       // taken, and it does nothing
        Step,        // the session menu opens, or its light moves, `by` one row, round the ends with `wrap`
        Pick,        // the lit session is shown
        Close,       // the menu closes
        Stop,        // the shown session's turn is stopped
    };
    Do what = Do::NotTheirs;
    int by = 0;
    bool wrap = true;
};

class WindowKeyRules {
public:
    // What `chord` does on an AI's tab, with its session menu open or not, and with another menu or a card open over it
    // (`modal_open`) or not. `chord` is key_chord's; an empty one is not theirs.
    SessionKeyAction session_key(const starlark::StarlarkHost& game, const sync::WindowSync* win,
                                 const std::string& chord, bool repeated, bool menu_open, bool modal_open);

private:
    struct Seen {
        std::uint64_t scripts = 0;
        std::optional<std::uint64_t> layer;
        bool operator==(const Seen& other) const { return scripts == other.scripts && layer == other.layer; }
    };
    std::optional<Seen> seen_;
    std::string layer_json_ = "{}";
    std::vector<std::string> chords_;
};

}  // namespace nexus::app::engine
