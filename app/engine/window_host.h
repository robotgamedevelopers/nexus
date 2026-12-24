// The window engine's side of its painter (app/engine/window_painter.h; roadmap row 4.3): it calls the game, gives the
// painter what the game made, and carries out what the game answers.
//
// The game's two calls are frame and event of scripts/views/window.star, the only module of the game the engine names.
//
//   frame(state, layer) gives {"theme", "view"}. It is called only when the window's state (app/engine/window_state.h),
//   the settings layer or a script changed since the last call: a still window and an animation's frames call nothing.
//   When it fails, or the engine refuses its tree, the last good window stays drawn with one line naming the error
//   (window.star with_error); a layer that does not resolve is drawn as the last layer that did.
//
//   event(state, event, layer) gives a list of actions (app/engine/window_actions.h). It is called for what an element
//   says happened (a tab chosen, a link pressed) and for a key press that no element took.
//
// The order an input goes: something hand-drawn that is over the window has it first (a menu, a dialog, the lock); then
// the elements and Prax's kit; then, for a key, the game's bindings, and then the node with the keyboard; and what is
// left is the hand-drawn window's (the caller's), until its pieces are ported.
#pragma once

#include "app/engine/window_actions.h"
#include "app/engine/window_facts_reader.h"
#include "app/engine/window_painter.h"
#include "app/engine/window_state.h"
#include "app/starlark/starlark.h"
#include "app/sync/sync.h"
#include "app/window/window_shell.h"
#include "core/interface/interface.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class UnifiedWindowEngine;

inline constexpr char kWindowViewModule[] = "scripts/views/window.star";

// The settings of the layer this window's sync holds, as JSON; {} for none.
std::string window_layer_json(const sync::WindowSync* sync);

class WindowHost {
public:
    explicit WindowHost(std::shared_ptr<WindowPainter> painter) : painter_(std::move(painter)) {}

    // What a frame or an input is of.
    struct Context {
        Context(window::WindowShell& of_shell, const starlark::StarlarkHost& of_game) : shell(of_shell), game(of_game) {}
        window::WindowShell& shell;
        const starlark::StarlarkHost& game;
        sync::WindowSync* sync = nullptr;          // null: no server yet
        UnifiedWindowEngine* engine = nullptr;     // for the actions that need it
        const OpenUrl* open_url = nullptr;         // what opens a link, null for none
        std::string version;                       // this nexus's own, as the window says it
        std::string home;                          // the window's own directory, empty for none
        std::string script_error;                  // why the last edit of the scripts was not taken, empty for none
        std::uint64_t scripts = 0;                 // changes whenever the scripts in force do
        double time_s = 0.0;                       // the window's clock, in real seconds
        std::optional<WindowCalendar> calendar;    // the person's date and time, none for a window that shows no clock
        std::optional<WindowNotch> notch;          // the camera housing over the window
    };

    // Draws the whole window over `rgba`, which holds the hand-drawn picture of the same size (the game's `legacy` node
    // shows it). False, with the reason in `error`, when the window was not drawn: the hand-drawn picture is left.
    bool paint(const Context& context, std::uint32_t width_px, std::uint32_t height_px, float scale,
               std::vector<std::uint8_t>& rgba, std::string& error);

    // Whether the window took the input; what it does not take is the hand-drawn window's.
    bool input(const Context& context, const core::interface::Input& input);

    // Whether an animation is running.
    bool wants_frame(double time_s) const { return painter_->wants_frame(time_s); }

    // How often the game has been called, for the tests of cost.
    std::uint64_t frame_calls() const noexcept { return frame_calls_; }
    std::uint64_t event_calls() const noexcept { return event_calls_; }

private:
    bool refresh(const Context& context, std::string& error);
    bool call(const Context& context, const char* fn, const std::string& args, std::string& out) const;
    // Gives the game each event and carries out its actions; `asked` counts them.
    void dispatch(const Context& context, const WindowPainter::Events& events);
    // One event's actions, as the game's JSON; false when the call failed.
    bool ask(const Context& context, const std::string& event, std::string& actions);
    void act(const Context& context, const std::string& actions);

    std::shared_ptr<WindowPainter> painter_;
    WindowFactsReader facts_;
    float width_ = 0.0f, height_ = 0.0f;   // the last frame's size, logical px

    // What the last frame call was made with.
    bool called_ = false;
    std::string state_, layer_ = "{}", script_error_, event_error_;
    std::uint64_t scripts_ = 0;
    std::uint64_t layer_version_ = 0;
    std::string drawn_event_error_;

    struct Good {
        std::string theme, view, layer;
    };
    Good good_;                 // the last frame the game made and the engine took, unlocked
    bool drawable_ = false;     // the painter holds a tree for the state as it is
    std::string failure_;       // why not
    std::vector<std::uint8_t> frame_;
    std::uint64_t frame_calls_ = 0;
    std::uint64_t event_calls_ = 0;
};

}  // namespace nexus::app::engine
