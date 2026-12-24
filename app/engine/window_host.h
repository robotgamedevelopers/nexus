// The window engine's side of its painter (app/engine/window_painter.h; roadmap row 4.3): it calls the game, gives the
// painter what the game made, and carries out what the game answers.
//
// The game's two calls are frame and event of scripts/views/window.star, the only module of the game the engine names.
//
//   frame(state, layer) gives {"theme", "view"}. It is called only when the window's state (app/engine/window_state.h),
//   the settings layer or a script changed since the last call: a still window and an animation's frames call nothing.
//   When it fails, or the engine refuses its tree, the last good window stays drawn with one line naming the error
//   (window.star with_error); with a layer that does not resolve, or that gives what the engine refuses, the window is
//   drawn with the last layer that did, or with v1's own settings before there was one.
//
//   A call refused for time (the script's EvalLimits) is not a broken script: the last good window stays, with no line,
//   and the game is asked again on the next frame. The third such refusal in a row is said as any other failure is.
//
//   event(state, event, layer) gives a list of actions (app/engine/window_actions.h). It is called for what an element
//   says happened (a tab chosen, a link pressed) and for a key press that no element took.
//
// The order an input goes: something hand-drawn that is over the window has it first (a menu, a dialog, the lock); then
// the elements and Prax's kit; then, for a key, the game's bindings, and then the node with the keyboard; and what is
// left is the hand-drawn window's (the caller's), until its pieces are ported.
#pragma once

#include "app/engine/window_facts_reader.h"
#include "app/engine/window_painter.h"
#include "app/starlark/starlark.h"
#include "app/sync/sync.h"
#include "app/window/window_shell.h"
#include "core/interface/interface.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::engine {

class UnifiedWindowEngine;

inline constexpr char kWindowViewModule[] = "scripts/views/window.star";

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
        const std::string* layer_json = nullptr;   // the settings layer, for a test; null: the one the sync holds
        std::string script_error;                  // why the last edit of the scripts was not taken, empty for none
        std::uint64_t scripts = 0;                 // changes whenever the scripts in force do
        double time_s = 0.0;                       // the window's clock, in real seconds
    };

    // Draws the whole window over `rgba`, which holds the hand-drawn picture of the same size (the game's `legacy` node
    // shows it). False, with the reason in `error`, when the window was not drawn: the hand-drawn picture is left.
    bool paint(const Context& context, std::uint32_t width_px, std::uint32_t height_px, float scale,
               std::vector<std::uint8_t>& rgba, std::string& error);

    // Whether the window took the input; what it does not take is the hand-drawn window's.
    bool input(const Context& context, const core::interface::Input& input);

    // The caret and the cursor the window asks for, as of the last frame or input.
    WindowOutput output() const { return painter_->output(); }

    // Whether an animation is running.
    bool wants_frame(double time_s) const { return painter_->wants_frame(time_s); }

    // How often the game has been called, for the tests of cost.
    std::uint64_t frame_calls() const noexcept { return frame_calls_; }
    std::uint64_t event_calls() const noexcept { return event_calls_; }

private:
    struct Good {
        std::string theme, view, layer;
    };

    // The game's frame for the state, over `layer`, given to the painter; false with why, from either.
    bool draw_with(const Context& context, const std::string& layer, Good& out, std::string& why);
    bool refresh(const Context& context, std::string& error);
    // A call of the game that was refused because its time ran out. Twice running that says nothing of the script, and the
    // window stays as it is and asks again; the third time in a row it is a script that is too slow.
    bool late(bool ok, const std::string& why);
    // Says a failure on stderr, once for as long as it lasts, not on each change of the state meanwhile.
    void say(const char* what, const std::string& why);
    bool call(const Context& context, const char* fn, const std::string& args, std::string& out) const;
    // Gives the game each event and carries out its actions; `asked` counts them.
    void dispatch(const Context& context, const WindowPainter::Events& events);
    // One event's actions, as the game's JSON; false when the call failed.
    bool ask(const Context& context, const std::string& event, std::string& actions);
    void act(const Context& context, const std::string& actions);

    std::shared_ptr<WindowPainter> painter_;
    WindowFactsReader facts_;
    WindowEditsWriter edits_;
    float width_ = 0.0f, height_ = 0.0f;   // the last frame's size, logical px

    // What the last frame call was made with.
    bool called_ = false;
    std::string state_, layer_ = "{}", script_error_, event_error_;
    std::uint64_t scripts_ = 0;
    std::uint64_t layer_version_ = 0;
    std::string drawn_event_error_;

    Good good_;                 // the last frame the game made and the engine took, with nothing hand-drawn over it
    bool painted_ = false;      // the last frame drawn is the window's, not the hand-drawn picture alone
    bool drawable_ = false;     // the painter holds a tree for the state as it is
    std::string failure_;       // why not
    int late_ = 0;              // calls of frame refused for time, in a row
    std::string said_;          // what say() last said, empty once it is over
    std::vector<std::uint8_t> frame_;
    std::uint64_t frame_calls_ = 0;
    std::uint64_t event_calls_ = 0;
};

}  // namespace nexus::app::engine
