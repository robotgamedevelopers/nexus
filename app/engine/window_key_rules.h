// The engine's side of the game's key rules (scripts/views/window_rules.star). The rules decide everything, from the
// layer the window holds: a key rebound in it, or in the scripts, acts at the next press.
//
// Typing runs no rule: the chords the rules bind are asked for once for each layer and script version, and a key that is
// none of them, with no menu open, is not theirs. A layer the rules cannot read is not used: the last one they could
// read stays in force, and the shipped keys where there was none.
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
    bool close_menu = false;   // the menu closes first
};

class WindowKeyRules {
public:
    // Whether window.star event is to be asked about `chord`. True for every chord when the game names none (a game
    // without window_rules.star).
    bool window_binds(const starlark::StarlarkHost& game, const sync::WindowSync* win, const std::string& chord);

    // What `chord` does on an AI's tab, with its session menu open or not, and with another menu or a card open over it
    // (`modal_open`) or not. `chord` is key_chord's; an empty one is not theirs.
    SessionKeyAction session_key(const starlark::StarlarkHost& game, const sync::WindowSync* win,
                                 const std::string& chord, bool repeated, bool menu_open, bool modal_open);

    // The settings layer the keys are read with, as JSON: the window's, or the last the rules could read.
    const std::string& layer_json() const noexcept { return layer_json_; }

private:
    void refresh(const starlark::StarlarkHost& game, const sync::WindowSync* win);

    struct Seen {
        std::uint64_t scripts = 0;
        std::optional<std::uint64_t> layer;
        bool operator==(const Seen& other) const { return scripts == other.scripts && layer == other.layer; }
    };
    std::optional<Seen> seen_;
    std::string layer_json_ = "{}";
    bool known_ = false;   // the rules named their chords
    std::vector<std::string> window_, session_;
};

}  // namespace nexus::app::engine
