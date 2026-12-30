// The prompt's keys, from the press to the server (v1.0.80 src/view.cpp promptKey, src/frame_host.cpp submit, takeQueue
// and showCut). The game says which chord is whose and what a press does (scripts/views/window_prompt.star, whose rules
// are the LOCKED table of docs/ui-configuration.md); its actions come back through app/engine/window_actions.cpp to the
// functions here. What is held, sent and refused is app/window/composer.h.
//
// Everything the person sees changes on the press: the server's answer comes later and only settles it.
#include "app/engine/engine.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_host.h"
#include "app/engine/window_keys.h"
#include "app/engine/window_secrets.h"
#include "app/engine/window_sounds.h"
#include "app/engine/window_state.h"
#include "app/starlark/json_lite.h"
#include "app/sync/session_action.h"
#include "app/window/quoted_image_codec.h"
#include "app/sync/session_info.h"

#include <cstdio>
#include <set>
#include <sstream>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;
namespace composer = window::composer;

constexpr char kPromptModule[] = "scripts/views/window_prompt.star";

const char* json_bool(bool value) { return value ? "true" : "false"; }

}  // namespace

std::uint64_t UnifiedWindowEngine::shown_session() const {
    const auto* tab = shell_.tab_strip().active_tab();
    if (!shell_.client_lock().draws_content() || tab == nullptr || tab->group != window::TabGroup::Ai) return 0;
    return tab->session_id;
}

// What the game binds in the prompt, asked again when the layer or the scripts changed, so that typing runs no rule. A
// layer the rules cannot read leaves the shipped keys standing.
void UnifiedWindowEngine::read_prompt_chords() {
    const std::uint64_t layer = win_sync_ ? win_sync_->record_version(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey) : 0;
    const std::pair<std::uint64_t, std::uint64_t> seen{starlark_->live_generation(), layer};
    if (prompt_chords_seen_ == seen) return;
    prompt_chords_seen_ = seen;
    const auto names = [](const jl::JsonValue& value, std::map<std::string, std::string>& out) {
        out.clear();
        if (const auto* object = value.as_object())
            for (const auto& [chord, name] : *object)
                if (const auto* text = name.as_string()) out[chord] = *text;
    };
    const std::string platform = std::string(",\"") + key_platform_name(kHostKeyPlatform) + "\"]";
    for (const auto& settings : {window_layer(), std::string("{}")}) {
        const auto sends = starlark_->call(kPromptModule, "prompt_chords", "[" + settings + platform);
        const auto edits = starlark_->call(kPromptModule, "edit_chords", "[" + settings + platform);
        jl::JsonValue sent, edited;
        std::string why = sends.error + edits.error;
        if (sends.ok && edits.ok && jl::parse_json(sends.result_json, sent, why) && jl::parse_json(edits.result_json, edited, why) &&
            sent.as_object() != nullptr && edited.as_object() != nullptr && edited.as_object()->count("chords") != 0 &&
            edited.as_object()->count("repeats") != 0) {
            names(sent, prompt_chords_);
            names(edited.as_object()->at("chords"), prompt_edit_chords_);
            prompt_repeats_.clear();
            if (const auto* list = edited.as_object()->at("repeats").as_array())
                for (const auto& name : *list)
                    if (const auto* text = name.as_string()) prompt_repeats_.insert(*text);
            return;
        }
        std::fprintf(stderr, "nexus window: the prompt's keys: %s\n", why.c_str());
    }
}

// The game's name for `chord` in the prompt, empty for a key that is not the prompt's.
std::string UnifiedWindowEngine::prompt_key_name(const std::string& chord) {
    if (chord.empty() || !starlark_) return {};
    read_prompt_chords();
    const auto found = prompt_chords_.find(chord);
    return found == prompt_chords_.end() ? std::string() : found->second;
}

bool UnifiedWindowEngine::prompt_edit_key(const core::interface::Input& input) {
    const auto sid = shell_.focused_composer_session();
    // Where the Prax window is drawn, the prompt has the keyboard only while a caret shows, and the find bar, while it is
    // open, has a caret of its own.
    if (sid == 0 || !starlark_ || input.composing || shell_.transcript_find_open() || shell_.transcript_control().find_open ||
        (window_host_ && window_host_->frame_calls() != 0 &&
         (!window_host_->output().has_caret || window_host_->key_holder() != KeyHolder::Prompt))) return false;
    read_prompt_chords();
    const auto found = prompt_edit_chords_.find(key_chord(input));
    if (found == prompt_edit_chords_.end()) return false;
    const std::string& name = found->second;
    if (name == "remove_image") {
        auto& draft = shell_.draft_for_session(sid);
        if (draft.quoted_images.empty() || draft.caret != 0 || draft.selection_anchor != 0) return false;
        if (!input.repeated) dismiss_newest_prompt_file(sid);
        return true;
    }
    if (input.repeated && prompt_repeats_.count(name) == 0) return shell_.browsing_prompts();
    return shell_.recall_prompt(name == "older");
}

bool UnifiedWindowEngine::prompt_key(const std::string& key, double now_sec) {
    const auto sid = shown_session();
    if (sid == 0 || !starlark_) return false;
    shell_.end_prompt_history();
    const auto& draft = shell_.draft_for_session(sid);
    const auto text = composer::body(draft);
    const bool waits = !composer::blank(text) || composer::holds(draft);
    // A send key with anything typed or held takes the conversation to its end, where it will stand (v1.0.80 src/view.cpp
    // promptKey, followEndTab).
    if (key != "clear" && (!text.empty() || !draft.held_text.empty())) {
        shell_.transcript_for_session(sid).jump_to_latest();
        if (shell_.transcript_control().session() == sid) shell_.transcript_control().ask("bottom");
    }

    std::size_t queued = 0;
    bool busy = false;
    if (win_sync_) {
        std::vector<std::string> prompts;
        if (const auto held = win_sync_->get(sync::kKindSessionPromptQueue, std::to_string(sid));
            held && sync::decode_session_prompt_queue(held->value, prompts)) queued = prompts.size();
        // Whether the AI works is the server's word, never what a press shows ahead of it.
        const auto phase = win_sync_->ready() ? sync::LinkPhase::Connected : sync::LinkPhase::Connecting;
        const auto served = sync::replicated_cursor_of(*win_sync_, sid, phase, 0);
        busy = served == sync::CursorState::Busy || served == sync::CursorState::Working;
    }
    // A full send counts what is still on its way too: the take goes after it.
    // One message's files are on their way at a time, whichever conversation it is in: any other waits, as in v1
    // (src/frame_host.cpp:2222).
    const bool uploading = !draft_uploads_.empty();
    if (key == "Command+Enter" && !sending_bubbles(sid).empty()) ++queued;

    // /logout asks first, naming the account it signs out: the link, and the shown session's confirmed account.
    std::string account;
    if (win_sync_) {
        if (const auto info = sync::read_replicated_session_info(*win_sync_, sid)) account = info->account;
    }
    std::string state = "{\"key\":" + jl::json_escape(key) + ",\"text\":" + jl::json_escape(text);
    state += std::string(",\"linked\":") + json_bool(win_sync_ != nullptr && win_sync_->ready());
    state += std::string(",\"account\":") + jl::json_escape(account);
    state += std::string(",\"held\":") + json_bool(composer::holds(draft));
    state += std::string(",\"busy\":") + json_bool(busy) + ",\"queued\":" + std::to_string(queued);
    state += std::string(",\"waits\":") + json_bool(waits);
    state += std::string(",\"uploading\":") + json_bool(uploading) + ",\"not_loaded\":" + jl::json_escape(image_not_loaded(draft));
    state += std::string(",\"sign_in\":") + json_bool(sign_in_takes_send());
    const auto* front = shell_.tab_strip().active_tab();
    state += ",\"ai\":" + jl::json_escape(front->title) + ",\"accounts\":" + window_sections::linked_accounts_json(win_sync_.get(), front->title);
    state += std::string(",\"too_long\":") + json_bool(composer::over_limit(draft));
    state += std::string(",\"cards\":") + json_bool(shell_.painter_cards()) + "}";
    const auto said = call_view(kPromptModule, "prompt_actions", "[" + state + "," + window_layer() + "]");
    if (!said.ok) {
        // The press does nothing and the person's words stay where they are.
        std::fprintf(stderr, "nexus window: the prompt's rules failed: %s\n", said.error.c_str());
        return false;
    }
    const auto ran = run_window_actions(WindowActionContext{shell_, now_sec, win_sync_.get(), this, nullptr, nullptr, terminal_tabs_.get()}, said.result_json);
    for (const auto& why : ran.refused) std::fprintf(stderr, "nexus window: %s\n", why.c_str());
    checkpoint_composers();
    return true;
}

void UnifiedWindowEngine::nudge_shown() {
    const auto sid = shown_session();
    if (sid == 0) return;
    (void)shell_.cursor_for_session(sid).on_nudge(false);
    shell_.nudge_scanner(sid);      // the working bar flashes and sweeps again from its left
    auto& draft = shell_.draft_for_session(sid);
    if (composer::blank(composer::body(draft))) composer::clear_text(draft);   // spaces alone are nothing typed
}

void UnifiedWindowEngine::hold_draft() {
    if (const auto sid = shown_session(); sid != 0) (void)composer::hold(shell_.draft_for_session(sid));
}

void UnifiedWindowEngine::clear_prompt() {
    const auto sid = shown_session();
    if (sid == 0) return;
    (void)composer::clear(shell_.draft_for_session(sid));
}

void UnifiedWindowEngine::clear_draft() {
    const auto sid = shown_session();
    if (sid == 0) return;
    auto& draft = shell_.draft_for_session(sid);
    // Up brings it back, as it does a command that was sent.
    if (!composer::blank(draft.text)) shell_.remember_slash_submission(sid, shell_.prompt_history_position(sid), draft.text);
    composer::clear_text(draft);
}

// Command-Backspace and Command-Delete (v1.0.80 src/view.cpp ClearComposer). The draft, what is held above it, and the
// files still above the prompt all leave. A message already sent, whose files are still going up, stays on its way, and so
// does a command waiting behind those files. A goal the AI is working at is stopped: /goal clear goes straight to the
// server while it is there, and a line saying so when it is not.
void UnifiedWindowEngine::clear_composer(double /*now_sec*/) {
    const auto sid = shown_session();
    if (sid == 0) return;
    shell_.end_prompt_history();
    auto& draft = shell_.draft_for_session(sid);
    const bool had = composer::unsent(draft);
    if (win_sync_) {
        if (const auto goal = sync::read_replicated_session_goal(*win_sync_, sid); goal && !goal->goal.empty()) {
            if (win_sync_->ready()) {
                // Nobody typed it, so Up does not bring it back. It does not wait for a file that is already on its way.
                entering_for_him_ = true;
                (void)send_prompt(sid, "/goal clear", shell_.prompt_history_position(sid));
                entering_for_him_ = false;
            } else {
                shell_.problem_lines().say(sid, "Reconnect to the server to stop this goal. It may still be running.");
            }
        }
    }
    composer::clear(shell_.draft_for_session(sid));
    if (had) {
        std::string why;
        (void)sounds().play("discard", why);
    }
    checkpoint_composers();
}

bool UnifiedWindowEngine::request_logout(const std::string& account, std::string& why) {
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai || tab->session_id == 0 || account.empty()) {
        why = "no conversation is shown";
        return false;
    }
    shell_.request_logout_question(tab->tab_id, tab->session_id, account);
    clear_prompt();   // asking clears the draft, and the question carries the account from here on
    return true;
}

void UnifiedWindowEngine::prompt_notice(const std::string& text) {
    if (const auto sid = shown_session(); sid != 0) shell_.problem_lines().say_too(sid, text);
}

void UnifiedWindowEngine::enter_command(const std::string& text, double now_sec) {
    const auto sid = shown_session();
    if (sid == 0) return;
    shell_.end_prompt_history();
    auto& draft = shell_.draft_for_session(sid);
    const auto kept = draft;
    draft.text = text;
    draft.quoted_text_blocks.clear();
    draft.caret = draft.selection_anchor = text.size();
    // Nobody typed it, so Up does not bring it back (v1.0.80 src/view.cpp submitPromptKey, which a pick does not go through).
    entering_for_him_ = true;
    (void)prompt_key("Enter", now_sec);
    entering_for_him_ = false;
    // The typed part alone is put back: a command takes nothing of what is held. One that could not go stays typed where
    // nothing else was, as if the person had entered it.
    if (kept.text.empty() && kept.quoted_text_blocks.empty()) return;
    auto& after = shell_.draft_for_session(sid);
    after.text = kept.text;
    after.quoted_text_blocks = kept.quoted_text_blocks;
    after.caret = kept.caret;
    after.selection_anchor = kept.selection_anchor;
    checkpoint_composers();
}

void UnifiedWindowEngine::act_refused(std::uint64_t session_id, const std::string& command, const std::string& why) {
    shell_.problem_lines().say(session_id, view_words(kPromptModule, "act_refused_text",
                             "[" + jl::json_escape(command) + "," + jl::json_escape(why) + "," +
                                 json_bool(win_sync_ != nullptr && win_sync_->ready()) + "]"));
}

void UnifiedWindowEngine::command_ran(bool remember) {
    const auto sid = shown_session();
    if (sid == 0) return;
    auto& draft = shell_.draft_for_session(sid);
    if (remember) shell_.remember_slash_submission(sid, shell_.prompt_history_position(sid), draft.text);
    composer::clear_text(draft);
    checkpoint_composers();
}

void UnifiedWindowEngine::take_queue() {
    const auto sid = shown_session();
    if (sid == 0) return;
    // A message whose files are still on their way is taken once it is sent.
    if (const auto up = draft_uploads_.find(sid); up != draft_uploads_.end()) {
        up->second.take_after = true;
        return;
    }
    if (const auto sent = send_session_action(sync::kCmdSessionTakeQueue, sid); !sent.is_ok()) {
        std::fprintf(stderr, "nexus window: could not take the queue: %s\n", sent.message.c_str());
    }
}

// Everything held and typed, and the images with it, as one message.
void UnifiedWindowEngine::submit_active_draft(bool interrupt) {
    const auto sid = shown_session();
    if (sid == 0) return;
    auto& draft = shell_.draft_for_session(sid);
    if (composer::has_ready_image(draft)) {
        if (begin_draft_send_with_images(sid, interrupt)) checkpoint_composers();
        return;
    }
    auto text = composer::take(draft);
    if (composer::blank(text)) return;
    if (send_prompt(sid, std::move(text), std::nullopt) && interrupt) take_queue();
    checkpoint_composers();
}

// The draft alone: a command, or a prompt where holding is off. What is held stays. `after_files`: a command that goes
// after a message whose files are still on their way.
void UnifiedWindowEngine::send_draft(bool after_files) {
    const auto sid = shown_session();
    if (sid == 0) return;
    // A line after a quoted text is no command: the two are one message.
    if (!active_draft_is_slash_command() || !shell_.draft_for_session(sid).quoted_text_blocks.empty()) {
        submit_active_draft();
        return;
    }
    auto& draft = shell_.draft_for_session(sid);
    const auto text = draft.text;
    if (take_window_command(sid)) return;
    // /quiet and /loud are the window's own: never sent, whatever is on its way.
    if (const auto refused = sounds_->command(text)) {
        if (!refused->empty()) {
            prompt_notice(*refused);
            return;
        }
        shell_.remember_slash_submission(sid, shell_.prompt_history_position(sid), text);
        composer::clear_text(draft);
        checkpoint_composers();
        return;
    }
    const bool with_images = composer::has_ready_image(draft) && !goal_set_text(text).empty();   // a goal takes its images with it
    // On the page of a session on its way everything waits in one line, in the order pressed (session_life.cpp).
    if (after_files && !draft_uploads_.empty() && new_page(sid) == nullptr) {
        AfterUpload next{text, shell_.prompt_history_position(sid), std::nullopt, entering_for_him_};
        if (with_images && !(next.upload = take_draft_with_images(sid))) return;
        composer::clear_text(draft);
        next.pressed = ++after_upload_presses_;
        after_uploads_[sid].push_back(std::move(next));
        checkpoint_composers();
        return;
    }
    if (with_images) {
        if (begin_draft_send_with_images(sid, false)) checkpoint_composers();
        return;
    }
    std::istringstream words(text);
    std::string command;
    words >> command;
    if (command == "/stop") cancel_uploads();     // whatever stands after it, it is a stop (workspace.star)
    if (send_prompt(sid, text, shell_.prompt_history_position(sid))) composer::clear_text(shell_.draft_for_session(sid));
    checkpoint_composers();
}

// One prompt on its way, its bubble shown from here on. Refused here (no server): its words are held again, or, for a
// command, stay typed; and the window says why.
bool UnifiedWindowEngine::send_prompt(std::uint64_t sid, std::string text, std::optional<std::uint64_t> slash_position) {
    if (auto* page = new_page(sid)) {   // its session is on its way: this waits for it (session_life.cpp)
        NewSession::Entered one;
        one.text = std::move(text);
        one.slash_position = slash_position;
        one.for_him = entering_for_him_;
        page->entered.push_back(std::move(one));
        return true;
    }
    std::uint64_t seq = 0;
    const auto result = submit_session_prompt(std::to_string(sid), text, &seq);
    if (!result.is_ok()) {
        shell_.problem_lines().say(sid, view_words(kPromptModule, "refused_text", "[" + jl::json_escape(result.message) + "]"));
        if (!slash_position) composer::hold_again(shell_.draft_for_session(sid), pressed_now(), std::move(text));
        return false;
    }
    if (!slash_position) {
        shell_.press_prompt(sid, seq);
        shell_.own_prompt_sent(sid);
    } else if (!goal_set_text(text).empty()) {
        shell_.own_prompt_sent(sid);    // a goal's words show as the person's, and its cue has sounded
    }
    if (entering_for_him_) entered_for_him_.insert(seq);
    sent_prompts_.sent({seq, sid, std::move(text), slash_position, false});
    return true;
}

void UnifiedWindowEngine::apply_draft_submission_results() {
    if (!win_sync_) return;
    for (const auto& sent : sent_prompts_.unanswered()) {
        const auto result = win_sync_->take_command_result(sent.id);
        if (!result) continue;
        auto back = sent_prompts_.answered(sent.id, result->accepted);
        if (!result->accepted) entered_for_him_.erase(sent.id);
        shell_.pressed_for_session(sent.session).answered(*result);
        if (!result->accepted) {
            if (!sent.slash_position || !goal_set_text(sent.text).empty()) shell_.own_prompt_refused(sent.session);
            if (back) {
                auto& draft = shell_.draft_for_session(sent.session);
                // A goal's words are the person's to the AI: held, where something was typed since.
                if (back->slash_position && !draft.text.empty() && !goal_set_text(back->text).empty()) back->slash_position.reset();
                composer::take_back(draft, std::move(*back));
                came_back(sent.session);
            }
            const std::string reason(result->payload.begin(), result->payload.end());
            shell_.problem_lines().say(
                sent.session, view_words(kPromptModule, "refused_text", "[" + jl::json_escape(reason) + "]"));
            continue;
        }
        if (!sent.slash_position) continue;
        if (entered_for_him_.erase(sent.id) == 0)
            shell_.remember_slash_submission(sent.session, *sent.slash_position, sent.text, goal_set_text(sent.text));
        // /signin was the person's press for the account of this tab: this window signs it in.
        if (secrets_ && asks_for_sign_in(starlark_.get(), sent.text)) {
            const auto info = sync::read_replicated_session_info(*win_sync_, sent.session);
            if (info) secrets_->sign_in(sent.session, info->account, info->harness);
        }
    }
}

// The bubbles of what the state heard now shows itself, after the shell has read that state.
void UnifiedWindowEngine::settle_sent_prompts() {
    std::set<std::uint64_t> sessions;
    for (const auto& sent : sent_prompts_.all()) sessions.insert(sent.session);
    for (const auto sid : sessions) sent_prompts_.settle(sid, shell_.pressed_for_session(sid).outgoing());
    shell_.sent_pictures().settle([&](std::uint64_t sid, const std::string& marker) {
        for (const auto& text : sending_bubbles(sid))
            if (text.find(marker) != std::string::npos) return true;
        return false;
    });
}

std::vector<std::string> UnifiedWindowEngine::sending_bubbles(std::uint64_t session_id) const {
    auto out = sent_prompts_.bubbles(session_id);
    if (const auto up = draft_uploads_.find(session_id); up != draft_uploads_.end()) out.push_back(up->second.shown);
    if (const auto waiting = after_uploads_.find(session_id); waiting != after_uploads_.end())
        for (const auto& next : waiting->second)
            if (!next.position || !goal_set_text(next.text).empty()) out.push_back(next.upload ? next.upload->shown : next.text);
    if (const auto* page = new_page(session_id)) {
        for (const auto& one : page->entered) {
            auto text = one.files ? composer::body(*one.files) : one.text;
            if (one.act.empty() && (!one.slash_position || !goal_set_text(text).empty()) && !text.empty()) out.push_back(std::move(text));
        }
    }
    return out;
}

void UnifiedWindowEngine::cancel_uploads() {
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr) return;
    // On the page of a session on its way nothing has gone yet: what was entered there is in the prompt again, held, or the
    // stop would be done before a message whose files take longer, which would end it (session_life.cpp fill_new_session).
    if (auto* page = new_page(tab->session_id)) take_back_entered(*page);
    bool dropped = false;
    const auto cancel = [&](std::uint64_t sid) {
        if (draft_uploads_.erase(sid) != 0) shell_.pressed_for_session(sid).drop(window::PressedPrompts::kUnsent);
        const auto waiting = after_uploads_.find(sid);
        if (waiting == after_uploads_.end()) return;
        // The person's words are in the prompt again, held, with their files, in the order pressed, beside what is typed
        // there now (the stop itself may be); a command is cancelled.
        auto& draft = shell_.draft_for_session(sid);
        for (auto& next : waiting->second) {
            if (next.position && goal_set_text(next.text).empty()) {
                dropped = true;
                continue;
            }
            composer::hold_again(draft, pressed_now(), std::move(next.text),
                                 next.upload ? std::move(next.upload->images) : std::vector<window::QuotedImageRef>{});
        }
        after_uploads_.erase(waiting);
        checkpoint_composers();
    };
    cancel(tab->session_id);
    if (const auto* sessions = shell_.tab_sessions(tab->tab_id))
        for (const auto sid : *sessions) cancel(sid);
    if (dropped) prompt_notice(view_words(kPromptModule, "cancelled_text", "[" + jl::json_escape(tab->title) + "]"));
}

// What is kept of each session's prompt on disk: a message whose files are still going is not sent,
// so it is kept as it was before its press, held.
std::map<std::uint64_t, window::DraftState> UnifiedWindowEngine::kept_drafts() const {
    auto drafts = shell_.composer_drafts();
    for (const auto& [sid, up] : draft_uploads_) {
        auto& draft = drafts[sid];
        composer::hold_again(draft, up.order, up.typed, up.images);
    }
    for (const auto& [sid, waiting] : after_uploads_)
        for (const auto& next : waiting) take_back_waiting(drafts[sid], next);
    // A window that starts again knows of no page: what was entered there is kept where the person came from, or in the
    // session that is loaded.
    for (const auto& made : new_sessions_) {
        auto page = drafts.extract(made.page);
        if (const auto home = made.loads ? made.made : made.asked_from; made.on_page && home != 0)
            give_back_page(made, drafts[home], page.empty() ? window::DraftState{} : std::move(page.mapped()));
    }
    for (auto& [sid, draft] : drafts) window::leave_out_files(draft, false);
    return drafts;
}

}  // namespace nexus::app::engine
