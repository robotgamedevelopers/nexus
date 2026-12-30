// The window engine's side of its painter (app/engine/window_painter.h; roadmap row 4.3): it calls the game, gives the
// painter what the game made, and carries out what the game answers.
//
// The game's two calls are frame and event of scripts/views/window.star, the only module of the game the engine names.
//
//   frame(state, layer) gives {"theme", "view"}. It is called only when the window's state (app/engine/window_state.h),
//   the settings layer or a script changed since the last call: a still window and an animation's frames call nothing.
//   When it fails, or the engine refuses its tree, the last good window stays drawn, with nothing in it that says so:
//   the log says why; with a layer that does not resolve, or that gives what the engine refuses, the window is
//   drawn with the last layer that did, or with v1's own settings before there was one.
//
//   event(state, event, layer) gives a list of actions (app/engine/window_actions.h). It is called for what an element
//   says happened (a tab chosen, a link pressed) and for a key press that no element took and the key rules bind
//   (app/engine/window_key_rules.h): typing calls nothing.
//   Under one of its cards the game is asked about every key, except that a key that may type a character is never told
//   to it while a secret's card is open or the window is locked (window_keys.h key_may_type).
//
// Who gets a key, a text or a paste is said by one order, in key_order.h, and asked here once an input: the lock, help, a
// secret's field, a card, the lost server's card, a menu, the page, the find bar, the terminal, the prompt, the window.
// Its holder alone is told of it. What a key that pressed a button types or repeats goes nowhere (kept_key.h).
//
// Within that, an input goes to the elements and Prax's kit first; then, for a key, to the game's bindings, and then to the
// node with the keyboard; and what is left is the hand-drawn window's (the caller's), until its pieces are ported.
#pragma once

#include "app/engine/key_order.h"
#include "app/engine/kept_key.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_facts_reader.h"
#include "app/engine/window_key_rules.h"
#include "app/engine/window_painter.h"
#include "app/engine/window_state.h"
#include "app/starlark/starlark.h"
#include "app/sync/sync.h"
#include "app/window/window_shell.h"
#include "core/interface/interface.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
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
        const OpenUrl* open_url = nullptr;         // what opens a link, null for none
        std::string version;                       // this nexus's own, as the window says it
        std::string home;                          // the window's own directory, empty for none
        WindowTerminals* terminals = nullptr;      // null: no server
        const std::string* layer_json = nullptr;   // the settings layer in force (window_layer.h); null: the shipped settings
        std::string script_error;                  // why the last edit of the scripts was not taken, empty for none
        std::uint64_t scripts = 0;                 // changes whenever the scripts in force do
        double time_s = 0.0;                       // the window's clock, in real seconds
        std::optional<WindowCalendar> calendar;    // the person's date and time, none for a window that shows no clock
        std::optional<WindowNotch> notch;          // the camera housing over the window
        WindowComfort comfort;                     // what the system says of moving pictures
        std::optional<WindowLinkElsewhere> elsewhere;   // the link to a server on another machine
    };

    // Who has the keys, as of the last frame or input (key_order.h).
    KeyHolder key_holder() const noexcept { return order_.holder(); }
    // Another number whenever what is typed goes somewhere else: another holder, tab or session.
    std::uint32_t text_epoch() const noexcept { return text_epoch_; }
    // Whose the last key, text or paste was; none when nobody was given it.
    std::optional<KeyHolder> key_given() const noexcept { return given_; }

    // Where the frame goes, when the caller can take more than pixels in memory.
    struct Target {
        enum class Drawn : std::uint8_t { Pixels, Surface, Unchanged };
        const FrameSurface* surface = nullptr;   // for the GPU, if the painter has one (draws_on_gpu); null: pixels
        float headroom = 1.0f, potential_headroom = 1.0f;
        bool may_skip = false;                   // the last frame is still on the screen: say Unchanged and draw nothing
        Drawn drawn = Drawn::Pixels;             // out
    };

    // Draws the whole window over `rgba`, which holds the hand-drawn picture of the same size (the game's `legacy` node
    // shows it). False, with the reason in `error`, when the window was not drawn: the hand-drawn picture is left.
    bool paint(const Context& context, std::uint32_t width_px, std::uint32_t height_px, float scale,
               std::vector<std::uint8_t>& rgba, std::string& error, Target* target = nullptr);
    bool draws_on_gpu() const { return painter_->draws_on_gpu(); }

    // Whether the window took the input; what it does not take is the hand-drawn window's.
    bool input(const Context& context, const core::interface::Input& input);

    // The caret and the cursor the window asks for, as of the last frame or input.
    WindowOutput output() const { return painter_->output(); }

    // Whether an animation is running.
    bool wants_frame(double time_s) const { return painter_->wants_frame(time_s); }

    // How often the game has been called, for the tests of cost.
    std::uint64_t frame_calls() const noexcept { return frame_calls_; }
    // Whether the last frame was the painter's, not the hand-drawn picture alone.
    bool painted() const noexcept { return painted_; }
    std::uint64_t event_calls() const noexcept { return event_calls_; }
    // Whether the window shown is the last good one because a script failed since.
    bool stands_in() const noexcept { return stands_in_; }
    // The lines written to stderr of what failed: one a cause, however often the window is
    // drawn while it lasts; one that was over (a frame drew) and comes back is said again.
    std::uint64_t lines_said() const noexcept { return lines_said_; }

private:
    struct Good {
        std::string theme, view, layer;
    };

    // The game's frame for the state, over `layer`, given to the painter; false with why, from either.
    bool draw_with(const Context& context, const std::string& layer, Good& out, std::string& why);
    bool refresh(const Context& context, std::string& error);
    // Says a failure on stderr, once for as long as it lasts, not on each change of the state meanwhile.
    void say(const char* cause, const char* what, const std::string& why);
    bool call(const Context& context, const char* fn, const std::string& args, std::string& out) const;
    // Gives the game each event and carries out its actions; `asked` counts them.
    void dispatch(const Context& context, const WindowPainter::Events& events);
    // One event's actions, as the game's JSON; false when the call failed.
    // `layer` is the settings layer it is asked with, the one that is drawn for null.
    bool ask(const Context& context, const std::string& event, std::string& actions, const std::string* layer = nullptr);
    void act(const Context& context, const std::string& actions);
    bool rescue_key(const Context& context, const core::interface::Input& input);
    bool locked_input(const Context& context, const core::interface::Input& input);

    // What is open now, and the holder of the keys told to the painter.
    KeysOpen keys_open(const Context& context) const;
    void order_keys(const Context& context);

    std::shared_ptr<WindowPainter> painter_;
    KeyOrder order_;        // who gets a key: the only place that says
    std::optional<KeyHolder> given_;
    std::uint32_t text_epoch_ = 0;
    std::pair<std::uint64_t, std::uint64_t> typed_tab_{};   // the tab and session it goes to
    WindowKeyRules keys_;   // which keys the game is asked about
    WindowFactsReader facts_;
    WindowEditsWriter edits_;
    double last_input_s_ = -100.0;         // when the person last typed or pressed (v1.0.80 src/view.h lastInput)
    float width_ = 0.0f, height_ = 0.0f;   // the last frame's size, logical px

    // What the last frame call was made with.
    bool called_ = false;
    std::string state_, layer_ = "{}", script_error_, event_error_;
    std::uint64_t scripts_ = 0;
    std::string drawn_event_error_;

    std::string drawn_layer_ = "{}";   // the settings layer the painter's tree was made with, a card's too
    Good good_;                 // the last frame the game made and the engine took, with nothing hand-drawn over it
    bool stands_in_ = false;    // the painter was given good_ again, for what failed
    bool painted_ = false;      // the last frame drawn is the window's, not the hand-drawn picture alone
    bool held_ = false;         // the Disconnected card was over the page at the last frame
    bool covered_ = false;      // a card was over the page at the last frame
    bool painted_locked_ = false;   // and it was the lock's
    bool drawable_ = false;     // the painter holds a tree for the state as it is
    std::string failure_;       // why not
    bool mac_mode_ = true;      // the game's: a PC keyboard's text fields edit as a Mac's (window_edit_keys.h)
    std::map<std::string, std::string> said_;   // what say() last said of each cause, until it is over
    KeptKey kept_key_;          // the key that pressed a button, until it is let go
    std::vector<std::uint8_t> frame_;

    // What the last frame drawn was drawn from: with all of it the same, and no animation running, the next is the same.
    struct Drawn {
        std::uint32_t width_px = 0, height_px = 0;
        float scale = 0.0f, headroom = 0.0f, potential_headroom = 0.0f;
        std::uint64_t frame_calls = 0, synced = 0, uncounted = 0, drafts = 0, terminals = 0;
        WindowComfort comfort;
        bool operator==(const Drawn& o) const noexcept {
            return width_px == o.width_px && height_px == o.height_px && scale == o.scale && headroom == o.headroom &&
                   potential_headroom == o.potential_headroom && frame_calls == o.frame_calls && synced == o.synced &&
                   uncounted == o.uncounted && drafts == o.drafts && terminals == o.terminals &&
                   comfort.reduced_motion == o.comfort.reduced_motion && comfort.saving_power == o.comfort.saving_power &&
                   comfort.overlay_scrollbars == o.comfort.overlay_scrollbars && comfort.offscreen == o.comfort.offscreen;
        }
    };
    Drawn drawn_{};
    std::vector<std::uint8_t> drawn_legacy_;   // the hand-drawn picture under it
    bool drawn_moving_ = false;                // an animation was running in it, so its last step may be still to draw
    bool touched_ = true;                      // an input, or something that covers the window, came since
    std::uint64_t frame_calls_ = 0;
    std::uint64_t event_calls_ = 0;
    std::uint64_t lines_said_ = 0;
};

}  // namespace nexus::app::engine
