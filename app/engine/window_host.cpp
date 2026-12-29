#include "app/engine/window_host.h"
#include "app/engine/window_terminals.h"

#include "app/broker/json.h"
#include "app/broker/ui_tool.h"
#include "app/engine/engine.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_edit_keys.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_keys.h"
#include "app/engine/window_state.h"
#include "app/starlark/json_lite.h"

#include <cstdio>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

// The game's frame: its theme and its tree, each as JSON.
bool read_frame(const std::string& json, std::string& theme_json, std::string& view_json, bool& mac_mode, std::string& error) {
    jl::JsonValue value;
    if (!jl::parse_json(json, value, error)) return false;
    const auto* object = value.as_object();
    if (object == nullptr || object->count("theme") == 0 || object->count("view") == 0) {
        error = "the game's frame has no theme or view";
        return false;
    }
    theme_json = jl::json_dump(object->at("theme"));
    view_json = jl::json_dump(object->at("view"));
    const auto mac = object->find("mac_mode");
    mac_mode = mac == object->end() || !(mac->second == jl::JsonValue(false));
    return true;
}

constexpr const char* kLayerNotDrawn = "the settings layer is not drawn, the last good one is";
constexpr const char* kLastGoodShown = "the last good window is shown";

bool is_escape(const core::interface::Input& input) { return key_name(input) == "Escape"; }

// Whether a card covers the window: the lock, the secret dialog, the archive question, help, a picker. The game draws each
// (scripts/views/window_cards.star, window_pickers.star); where it cannot, the hand-drawn one shows, of those that have one.
bool hand_drawn_covers(const window::WindowShell& shell) {
    return !shell.client_lock().draws_content() || shell.secret_dialog_covers() || shell.archive_question_open() ||
           shell.help_open() || shell.vault_card_open() || shell.picker() != nullptr;
}

}  // namespace

bool WindowHost::call(const Context& c, const char* fn, const std::string& args, std::string& out) const {
    const auto result = c.game.call(kWindowViewModule, fn, args);
    out = result.ok ? result.result_json : result.error;
    return result.ok;
}

bool WindowHost::draw_with(const Context& c, const std::string& layer, Good& out, std::string& why) {
    std::string json;
    ++frame_calls_;
    if (!call(c, "frame", "[" + state_ + "," + layer + "]", json)) {
        why = json;
        return false;
    }
    out.layer = layer;
    return read_frame(json, out.theme, out.view, mac_mode_, why) && painter_->show(out.theme, out.view, why);
}

void WindowHost::say(const char* cause, const char* what, const std::string& why) {
    std::string& said = said_[cause];
    if (said == why) return;
    std::fprintf(stderr, "nexus window: %s: %s\n", what, why.c_str());
    ++lines_said_;
    said = why;
}

bool WindowHost::refresh(const Context& c, std::string& error) {
    facts_.set_source(c.sync, c.shell);
    facts_.set_secrets(c.engine != nullptr ? c.engine->secrets() : nullptr);
    facts_.set_home(c.home);
    edits_.set_target(c.shell);
    edits_.set_terminals(c.terminals);
    facts_.set_terminals(c.terminals);
    c.shell.settle_picker();
    const auto* front = c.shell.tab_strip().active_tab();
    c.shell.transcript_control().follow(front != nullptr ? front->tab_id : 0,
                                        front != nullptr && front->group == window::TabGroup::Ai ? front->session_id : 0);
    if (const auto& cut = c.shell.prompt_notes().cut()) {
        const auto session = cut->session;
        // Read, not opened for writing: that counts as an edit, which would be drawn and written to the drafts' file.
        const auto& drafts = std::as_const(c.shell).composer_drafts();
        const auto held = drafts.find(session);
        c.shell.prompt_notes().settle(held != drafts.end() ? held->second.text : std::string());
    }
    std::string state = window_state_json(WindowStateInput{
        c.shell, c.sync, width_, height_, c.calendar, c.notch, c.elsewhere,
        c.engine != nullptr ? c.engine->secrets() : nullptr, c.version,
        c.engine != nullptr ? c.engine->shown_sending() : std::vector<std::string>{}, c.terminals});
    if (called_ && (c.layer_json == nullptr || *c.layer_json == layer_) && c.scripts == scripts_ &&
        c.script_error == script_error_ && event_error_ == drawn_event_error_ && state == state_) {
        error = failure_;
        return drawable_;
    }
    if (c.layer_json != nullptr) layer_ = *c.layer_json;
    if (c.scripts != scripts_) event_error_.clear();   // an edited script is not judged by the last one's failure
    called_ = true;
    scripts_ = c.scripts;
    script_error_ = c.script_error;
    drawn_event_error_ = event_error_;
    state_ = std::move(state);

    Good made;
    std::string failure;
    bool ok = draw_with(c, layer_, made, failure);
    if (!ok) {
        // The layer does not resolve, or gives the window what the engine refuses (a text size out of its range): the
        // last one that drew, and v1's own settings before there is one.
        const std::string last = good_.layer.empty() ? "{}" : good_.layer;
        std::string again;
        if (last != layer_ && draw_with(c, last, made, again)) {
            ok = true;
            say("layer", kLayerNotDrawn, failure);
        }
    } else {
        said_.erase("layer");
    }
    if (ok) said_.erase("frame");
    if (c.script_error.empty()) said_.erase("edit");
    if (event_error_.empty()) said_.erase("event");
    const char* const cause = !ok ? "frame" : !c.script_error.empty() ? "edit" : "event";
    const bool covered = hand_drawn_covers(c.shell);
    if (ok && covered && !event_error_.empty()) {
        // A card whose script cannot answer it would hold the window for good: the hand-drawn one answers instead.
        ok = false;
        failure = event_error_;
        say("card", "the open card is drawn by hand, its script failed", failure);
    } else {
        said_.erase("card");
    }
    // Whose cards the person sees: the hand-drawn window's where the game has none to show, and the game's once it is
    // drawn (paint).
    if (!ok) {
        // The help sheet, the vault's pages and a picker have no hand-drawn one to stand in: they close, or would come and go with each frame.
        if (c.shell.help_open()) c.shell.set_help(false);
        c.shell.close_picker();
        c.shell.set_vault_card(false);
        c.shell.set_painter_cards(false);
    }
    if (ok) {
        drawn_layer_ = made.layer;
        failure = !c.script_error.empty() ? c.script_error : event_error_;
        // The tree of a covered window is never the one a failing script falls back to, nor has it room for the line.
        if (!covered) good_ = std::move(made);
        if (covered || failure.empty()) {
            drawable_ = true;
            failure_.clear();
            return true;
        }
    }
    if (covered || good_.view.empty()) {
        // The last good window would draw over what covers it, and name a tab on a locked one: the hand-drawn picture is
        // what shows. A locked window keeps nothing of the conversation either.
        if (!c.shell.client_lock().draws_content()) painter_->forget();
        drawable_ = false;
        failure_ = failure;
        error = failure_;
        return false;
    }
    say(cause, kLastGoodShown, failure);
    drawn_layer_ = good_.layer;
    std::string shown, why;
    if (!call(c, "with_error", "[" + good_.view + "," + jl::json_escape(failure) + "," + good_.layer + "]", shown) ||
        !painter_->show(good_.theme, shown, why)) {
        (void)painter_->show(good_.theme, good_.view, why);   // not even the line can be shown
    }
    drawable_ = true;
    failure_.clear();
    return true;
}

bool WindowHost::ask(const Context& c, const std::string& event, std::string& actions, const std::string* layer) {
    ++event_calls_;
    if (call(c, "event", "[" + state_ + "," + event + "," + (layer != nullptr ? *layer : drawn_layer_) + "]", actions)) {
        event_error_.clear();
        return true;
    }
    event_error_ = actions;
    return false;
}

void WindowHost::act(const Context& c, const std::string& actions) {
    const auto result = run_window_actions(WindowActionContext{c.shell, c.time_s, c.sync, c.engine, &edits_, c.open_url, c.terminals}, actions);
    for (const auto& why : result.refused) std::fprintf(stderr, "nexus window: %s\n", why.c_str());
}

void WindowHost::dispatch(const Context& c, const WindowPainter::Events& events) {
    const auto lock = c.shell.client_lock().state();
    for (const auto& event : events) {
        // What was said before the window locked is not acted on after, nor the lock card's own press once it is open.
        if (c.shell.client_lock().state() != lock) return;
        std::string actions, error;
        if (ask(c, event, actions)) act(c, actions);
        // The state and the tree follow at once: the next event, and the next input, meet the window as it is now.
        (void)refresh(c, error);
    }
    edits_.forget_clips();
}

KeysOpen WindowHost::keys_open(const Context& c) const {
    const auto& shell = c.shell;
    // The painter's parts, while its window is what shows.
    KeysOpen open = painted_ ? painter_->keys_open() : KeysOpen{};
    open.set(KeyHolder::Lock, !shell.client_lock().draws_content());
    open.set(KeyHolder::Secret, shell.secret_dialog_covers());
    open.set(KeyHolder::Help, shell.help_open());
    open.set(KeyHolder::Card, shell.archive_question_open() || shell.vault_card_open());
    open.set(KeyHolder::Lost, shell.disconnected_holds());
    open.set(KeyHolder::Picker, shell.picker() != nullptr);
    open.set(KeyHolder::HandMenu, shell.hand_menu_open());
    const auto* tab = shell.tab_strip().active_tab();
    open.set(KeyHolder::Terminal, tab != nullptr && tab->group == window::TabGroup::Terminal);
    open.set(KeyHolder::Prompt, shell.focused_composer_session() != 0);
    return open;
}

void WindowHost::order_keys(const Context& c) {
    const auto* tab = c.shell.tab_strip().active_tab();
    const std::pair<std::uint64_t, std::uint64_t> typed_tab{tab != nullptr ? tab->tab_id : 0, tab != nullptr ? tab->session_id : 0};
    bool moved = typed_tab != typed_tab_;
    typed_tab_ = typed_tab;
    // Twice at most: a field that has the keyboard again claims the keys then.
    for (int pass = 0; pass < 2; ++pass) {
        const auto lost = order_.update(keys_open(c));
        painter_->keys_go_to(order_.holder());
        if (!lost) break;
        moved = true;
        // What an input method had not finished in the prompt goes with the keys.
        if (*lost == KeyHolder::Prompt) c.shell.clear_composing_text();
    }
    if (moved) {
        ++text_epoch_;
        touched_ = true;   // core is told with a frame
    }
}

bool WindowHost::paint(const Context& c, std::uint32_t width_px, std::uint32_t height_px, float scale,
                       std::vector<std::uint8_t>& rgba, std::string& error, Target* target) {
    const bool shown = std::exchange(painted_, false);
    painted_locked_ = false;
    if (target != nullptr) target->drawn = Target::Drawn::Pixels;
    if (rgba.size() < static_cast<std::size_t>(width_px) * height_px * 4u || width_px == 0 || height_px == 0) {
        error = "the frame is smaller than its size";
        return false;
    }
    const float ratio = scale > 0.0f ? scale : 1.0f;
    width_ = static_cast<float>(width_px) / ratio;
    height_ = static_cast<float>(height_px) / ratio;
    const bool drawable = refresh(c, error);
    painted_ = shown;
    order_keys(c);
    painted_ = false;
    // What the page held (a press, the keyboard) goes when something comes over it; a card of the game's keeps its own.
    const bool covered = hand_drawn_covers(c.shell);
    if (!drawable || (covered && (!covered_ || !c.shell.painter_cards()))) {
        painter_->cancel(c.time_s, true, true);
        touched_ = true;
    }
    covered_ = covered;
    // Under the Disconnected card the tab keeps no press and no keyboard.
    const bool held = c.shell.disconnected_holds();
    if (held && !held_) {
        painter_->cancel(c.time_s, true, true);
        touched_ = true;
    }
    held_ = held;
    if (!drawable) {
        c.shell.set_menus_painted(false);
        return false;
    }
    const Drawn now{width_px, height_px, ratio, target != nullptr ? target->headroom : 1.0f,
                    target != nullptr ? target->potential_headroom : 1.0f, frame_calls_,
                    c.sync != nullptr ? c.sync->applied_seq() : 0, c.sync != nullptr ? c.sync->uncounted_arrivals() : 0,
                    c.shell.composer_revision(), c.terminals != nullptr ? c.terminals->seen() : 0, c.comfort};
    if (target != nullptr && target->may_skip && shown && !touched_ && now == drawn_ && rgba == drawn_legacy_ &&
        !drawn_moving_ && !painter_->wants_frame(c.time_s)) {
        target->drawn = Target::Drawn::Unchanged;
        painted_ = true;
        painted_locked_ = !c.shell.client_lock().draws_content();
        return true;
    }
    WindowPaint paint;
    paint.facts = &facts_;
    paint.edits = &edits_;
    paint.legacy = LegacyPicture{rgba.data(), width_px, height_px};
    paint.time_s = c.time_s;
    paint.width_px = width_px;
    paint.height_px = height_px;
    paint.scale = ratio;
    paint.comfort = c.comfort;
    paint.last_input_s = last_input_s_;
    paint.rgba = &frame_;
    paint.headroom = now.headroom;
    paint.potential_headroom = now.potential_headroom;
    WindowPainter::Events events;
    if (target != nullptr && target->surface != nullptr && painter_->draws_on_gpu()) {
        paint.surface = target->surface;
        painted_ = painter_->paint(paint, events, error);
        if (painted_) {
            target->drawn = Target::Drawn::Surface;
        } else if (!painter_->draws_on_gpu()) {
            std::fprintf(stderr, "nexus window: drawn on the CPU from here on: %s\n", error.c_str());
            paint.surface = nullptr;
        }
    }
    if (!painted_ && paint.surface == nullptr) painted_ = painter_->paint(paint, events, error);
    drawn_ = now;
    drawn_moving_ = painter_->wants_frame(c.time_s);
    touched_ = target == nullptr || !events.empty();   // a picture drawn for something else is not what is on the screen
    if (target != nullptr) drawn_legacy_ = rgba;
    if (painted_ && paint.surface == nullptr) rgba.swap(frame_);
    painted_locked_ = painted_ && !c.shell.client_lock().draws_content();
    // Under something hand-drawn that covers it the tree has no menu, and it is the painter's again once that goes.
    if (!painted_ || !hand_drawn_covers(c.shell)) c.shell.set_menus_painted(painted_ && painter_->draws_menus());
    // A card that was not drawn has no input: the hand-drawn window has its own again, drawn and answered there.
    c.shell.set_painter_cards(painted_);
    if (!painted_) {
        c.shell.close_picker();     // nor does it come back over what the person went on to do
        c.shell.set_vault_card(false);
    }
    dispatch(c, events);
    return painted_;
}

// A locked window's: its one card's press and the keys that type nothing (a password typed blindly is told to nobody), and
// nothing of the rest. The game may only ask for what the table lets a locked window do (window_actions.cpp): ask the
// system to unlock. Whatever it answers, the hand-drawn window gets nothing, unless it is what shows.
bool WindowHost::locked_input(const Context& c, const core::interface::Input& input) {
    using core::interface::InputKind;
    std::string error;
    const bool drawn = refresh(c, error) && painted_locked_;
    if (!drawn) {
        painter_->cancel(c.time_s, true, true);
        return false;
    }
    WindowPainter::Events events;
    if (input.kind == InputKind::pointer_down) {
        (void)painter_->input(input, c.time_s, events);
        dispatch(c, events);
        painter_->cancel(c.time_s, true, true);   // the press is over: nothing holds it once the window opens
    } else if (input.kind == InputKind::key_down && !input.composing && !key_may_type(input)) {
        std::string actions;
        if (ask(c, window_key_event_json(input), actions)) act(c, actions);
        (void)refresh(c, error);
    }
    return event_error_.empty();   // a script that failed on it: the hand-drawn lock has this input too, and the next
}

bool WindowHost::rescue_key(const Context& c, const core::interface::Input& input) {
    const std::string chord = key_chord(input);
    if (chord == "Escape" || chord == "Command+Escape") return true;
    return keys_.session_key(c.game, layer_, chord, input.repeated, false, false).what == SessionKeyAction::Do::Stop;
}

bool WindowHost::input(const Context& c, const core::interface::Input& input) {
    using core::interface::InputKind;
    using HeaderInput = window::WindowShell::HeaderInput;
    // v1.0.80 src/main.cpp:1309: a key, text (a paste is one here) and a press, and no pointer passing by.
    if (input.kind == InputKind::key_down || input.kind == InputKind::text || input.kind == InputKind::paste ||
        input.kind == InputKind::pointer_down) {
        last_input_s_ = c.time_s;
    }
    touched_ = true;
    // First of all, the lock is asked for its time: a window idle past it locks now, before an element could write what
    // was typed or copy what was selected. Then nothing of the painter's runs with what a locked window could read.
    (void)c.shell.header_input(c.time_s, HeaderInput::Passing);
    facts_.set_source(c.sync, c.shell);
    facts_.set_secrets(c.engine != nullptr ? c.engine->secrets() : nullptr);
    edits_.set_target(c.shell);
    edits_.set_terminals(c.terminals);
    facts_.set_terminals(c.terminals);
    if (input.kind == InputKind::resize) return false;
    // The text of a key that pressed a button goes nowhere, whatever that press opened, closed or gave the keyboard to.
    // So do its repeats (kept_key.h).
    if (input.kind == InputKind::key_down && kept_key_.down(input.key_sym, input.repeated)) return true;
    if (input.kind == InputKind::text && kept_key_.text(input.text, input.composing)) return true;
    if (input.kind == InputKind::key_up) kept_key_.up(input.key_sym);
    if (input.kind == InputKind::focus) kept_key_.forget();
    if (input.kind == InputKind::focus) {
        // The window lost the focus: a press it held is cancelled (a drag goes back) and its hover leaves. The
        // hand-drawn window hears of it too.
        if (!input.focused) {
            painter_->cancel(c.time_s, false, false);
            order_.let_go();
        }
        return false;
    }
    // Read live, not from the last frame: a hand-drawn menu, popup, question or dialog opened since, or the lock, has
    // every input (the painter lets go of a press it held). So has the hand-drawn window while it is what shows.
    std::string error;
    // Who gets a key is settled here, once: its holder and nobody else, and for one whose press was another's, nobody.
    const bool keyed = input.kind == InputKind::key_down || input.kind == InputKind::key_up ||
                       input.kind == InputKind::text || input.kind == InputKind::paste;
    bool fresh = false;   // the tree is of the state as it is
    // Whose the session menu is goes by the tree in force, which this input may be the first to meet (a window unlocked,
    // or a script edited, since the last frame).
    const auto whose_menu = [&](bool drawn) {
        if (drawn && !hand_drawn_covers(c.shell)) c.shell.set_menus_painted(painter_->draws_menus());
    };
    if (keyed) {
        fresh = painted_ && c.shell.client_lock().draws_content() && refresh(c, error);
        whose_menu(fresh);
        order_keys(c);
    }
    const KeyHolder holder = order_.holder();
    KeyOrder::Route route;
    if (keyed) {
        route = order_.route(input);
        given_ = route.deliver ? std::optional(holder) : std::nullopt;
    }
    if (!route.deliver && !route.bindings) return true;
    if (!c.shell.client_lock().draws_content()) return locked_input(c, input);
    // The Disconnected card stands over the hand-drawn window's menus too.
    const bool lost = c.shell.disconnected_holds() && !hand_drawn_covers(c.shell);
    const bool drawn = painted_ && (fresh || refresh(c, error));
    if (!keyed) whose_menu(drawn);
    if (!drawn || (!lost && !c.shell.tab_header_input_clear())) {
        painter_->cancel(c.time_s, true, !painted_ || hand_drawn_covers(c.shell));
        return false;
    }
    // Under one of the game's cards nothing else of the window has input: what the card leaves goes nowhere.
    const bool card = hand_drawn_covers(c.shell) && c.shell.painter_cards();
    // Under the Disconnected card the strip works, and the keys the game lets by; the tab has nothing.
    const bool held = !card && c.shell.disconnected_holds();
    // Escape during a drag cancels the drag (the kit's own rule) and goes no further. A drag of the page's is the page's.
    if (input.kind == InputKind::key_down && is_escape(input) && painter_->holds_press()) {
        painter_->cancel(c.time_s, false, false);
        return true;
    }

    // What the person does through the window is their activity, through the lock as a click is (window_shell.h
    // header_input); a pointer that only passes over it, and a release, are not.
    const bool key = input.kind == InputKind::key_down || input.kind == InputKind::text || input.kind == InputKind::paste ||
                     input.kind == InputKind::scroll;
    const auto act_kind = input.kind == InputKind::pointer_down ? HeaderInput::Press : key ? HeaderInput::Key : HeaderInput::Passing;
    WindowPainter::Events events;
    bool taken = route.deliver && painter_->input(input, c.time_s, events);
    // A key its menu or picker let by, or one that opened a menu.
    const bool menu = holder == KeyHolder::Picker || holder == KeyHolder::SessionMenu || holder == KeyHolder::ImageMenu;
    if (keyed) order_keys(c);
    if (taken && input.kind == InputKind::key_down && order_.holder() == KeyHolder::SessionMenu) order_.adopt(input);
    if (!taken && input.kind == InputKind::key_down && !input.composing) {
        dispatch(c, std::exchange(events, {}));
        std::string actions;
        // A card's keys are the ones its own script knows, not the bindings'; and what is typed for a secret is its
        // field's alone.
        const bool bound = !card && keys_.window_binds(c.game, layer_, key_chord(input));   // reads the layer in force too
        const bool asked = card ? !(c.shell.secret_dialog_covers() && key_may_type(input))
                                : held || bound;
        if (asked && ask(c, window_key_event_json(input), actions, card ? nullptr : &keys_.layer_json()) &&
            actions != "[]" && actions != "null") {
            if (c.shell.header_input(c.time_s, act_kind)) act(c, actions);
            (void)refresh(c, error);
            return true;
        }
        if (card && !event_error_.empty()) {
            // Its script failed: the hand-drawn window has the card, and this key; help, a page of the vault or a picker closes and keeps it.
            const bool closes = c.shell.help_open() || c.shell.vault_card_open() || c.shell.picker() != nullptr;
            (void)refresh(c, error);
            return closes;
        }
        // A key it lets by, with no action of its own here yet, is the hand-drawn window's. While the script fails, those
        // that must always go: a stop, wherever it is bound, and Escape. The strip is still clicked.
        if (held && event_error_.empty()) return false;
        if (held) return !rescue_key(c, input);
    }
    // What is typed is the holder's alone: never what a menu did not want, nor a held key of another's.
    if (!taken && keyed && (!route.deliver || (menu && order_.holder() == holder))) {
        dispatch(c, events);
        return true;
    }
    if (!taken && !held && !menu && (input.kind == InputKind::key_down || input.kind == InputKind::text || input.kind == InputKind::paste)) {
        // A text field's editing keys are a Mac's by position on every keyboard, unless ui_flags.mac_mode is off.
        const EditKey edit = input.kind == InputKind::key_down ? edit_key(input, mac_mode_) : EditKey{};
        auto as = input;
        if (edit.what == EditKey::Do::Rewrite) as.modifiers = edit.modifiers;
        if (edit.what != EditKey::Do::Drop) taken = painter_->focused_input(as, c.time_s, events);
        if (taken && input.kind == InputKind::key_down && painter_->keeps_text()) kept_key_.pressed(input.key_sym);
    }
    if (!taken) {
        dispatch(c, events);
        return card || held;
    }
    // A lock that refuses it (idle too long) takes nothing the person chose, and a press asks to unlock.
    if (!c.shell.header_input(c.time_s, act_kind)) {
        painter_->cancel(c.time_s, false, true);
        return true;
    }
    dispatch(c, events);
    return true;
}

}  // namespace nexus::app::engine
