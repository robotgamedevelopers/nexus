// A session's life and its account, as the person changes them (app/sync/session_action.h): Command-W's archive, the
// load that undoes it, and the account a session runs on. v1.0.80 src/sync/hub.cpp Hub::apply (Close), closeSession,
// blankSlate, loadSession and set.
//
// Each is carried out after its commit, and done again whole when a crash cut it short: every step here changes nothing
// the second time. The order is what makes that safe (app/engine/models/EngineSessionLife.tla):
//   - the AI's last session is closed only once a fresh one is there for it, so an AI is never without a session;
//   - a close ends the driver, lists the person's prompts that waited and hands other AIs' to a session that stays,
//     before the session leaves; what waits for it in the bus follows (BusEngine::archive_session);
//   - what shows it is closed last, and at open for a close that was cut short there.
// Every word said is the game's (scripts/policy/session_life.star, scripts/policy/account_choice.star).
#include "app/engine/engine.h"
#include "app/engine/ui_layer_store.h"
#include "app/starlark/json_lite.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"
#include "app/sync/transcript_log.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;
namespace composer = nexus::app::window::composer;

// The numbers of the pages of sessions on their way: above any the server gives, and exact in a script's number too.
constexpr std::uint64_t kNewPages = std::uint64_t{1} << 52;

bool local_session_of(const bus::SessionEndpoint& s, const std::string& ai) {
    return s.instance == "local" && s.ai_name == ai;
}

}  // namespace

std::string UnifiedServerEngine::unsent_heading() {
    const auto called = starlark_ ? starlark_->call("scripts/policy/session_life.star", "unsent_heading", "[]")
                                  : starlark::CallResult{};
    jl::JsonValue value;
    std::string why;
    if (called.ok && jl::parse_json(called.result_json, value, why) && value.as_string()) return *value.as_string();
    std::fprintf(stderr, "nexus engine: session_life.star gave no heading: %s\n", called.ok ? why.c_str() : called.error.c_str());
    return "Not sent:";     // the prompts themselves are said whatever the script does
}

sync::Status UnifiedServerEngine::may_load_session(const std::string& sid, const store::Transaction& tx) const {
    const auto refused = [](const char* why) { return sync::Status::make(sync::Code::Refused, why); };
    if (!cfg_.local_roster_window) return refused("session.load requires a trusted local window");
    const auto* snap = drivers_ ? drivers_->session(sid) : nullptr;
    if (snap == nullptr) return sync::Status::make(sync::Code::NotFound, "no archived session " + sid);
    const auto& ai = snap->config.ai_name;
    if (!cfg_.allow_window_prompt || !cfg_.allow_window_prompt(sid, ai) ||
        std::find(roster_ais_.begin(), roster_ais_.end(), ai) == roster_ais_.end()) {
        return refused("this window cannot load that session");
    }
    const auto routes = window_prompt_routes(&tx);
    const bool known = std::any_of(routes.sessions.begin(), routes.sessions.end(), [&](const auto& s) {
        return std::to_string(s.id) == sid && local_session_of(s, ai);
    });
    return known ? sync::Status::ok() : sync::Status::make(sync::Code::NotFound, "no archived session " + sid);
}

drivers::Status UnifiedServerEngine::load_session(const std::string& sid) {
    const auto* snap = drivers_->session(sid);
    if (snap == nullptr) return drivers::Status::not_found("no archived session " + sid);
    const std::string ai = snap->config.ai_name;
    if (window_session_allowed(sid, window_prompt_routes()) && !snap->closed) return drivers::Status::ok();    // open already
    if (!snap->closed) {
        // Archived by something other than a close here: what its driver left is cleaned all the same.
        if (const auto cleaned = drivers_->set_aside_session(sid, unsent_heading()); !cleaned.is_ok()) return cleaned;
    }
    // An account taken off the AI while the session was away, or a session an import brought with no program to run:
    // its AI's own account.
    const std::string shown = drivers_->session(sid)->shown_account();
    if (!account_linked(ai, shown)) {
        const auto own = account_launch(ai, seat_account(ai));
        if (!own) return drivers::Status::refused("the account " + shown + " is no longer " + ai + "'s, and nothing runs its own");
        if (const auto moved = drivers_->set_account(sid, {*own, {}, {}, {}, false}); !moved.is_ok()) return moved;
    } else if (const auto launch = account_launch(ai, shown); launch && drivers_->session(sid)->config.binary.empty()) {
        auto config = drivers_->session(sid)->config;
        config.binary = launch->binary;
        if (config.account_home.empty()) config.account_home = launch->account_home;
        if (config.project_dir.empty()) config.project_dir = state_path("work/" + ai);
        if (const auto filled = drivers_->create_or_update_session(config); !filled.is_ok()) return filled;
    }
    // An archived one has not had what every open session takes at the server's open. Before anything is put in its directory.
    if (launch_settings_) {
        auto config = drivers_->session(sid)->config;
        launch_settings_(config);
        if (const auto taken = drivers_->create_or_update_session(config); !taken.is_ok()) return taken;
    }
    const auto restored = bus_->restore_session(std::stoull(sid), ai);
    if (!restored.ok) return drivers::Status::failed(restored.message);
    if (const auto back = drivers_->take_back_session(sid); !back.is_ok()) return back;
    const auto listed = publish_roster_sessions();
    return listed.is_ok() ? drivers::Status::ok() : drivers::Status::failed(listed.message());
}

drivers::Status UnifiedServerEngine::close_session(const std::string& sid) {
    if (!cfg_.local_roster_window) return drivers::Status::refused("session.close requires a trusted local window");
    const auto* snap = drivers_->session(sid);
    if (snap == nullptr) return drivers::Status::not_found("no session " + sid);
    const std::string ai = snap->config.ai_name;
    const std::uint64_t id = std::stoull(sid);
    // The AI's open session with the lowest id but this one, as its mail's next inbox; 0 for none.
    const auto heir = [&] {
        std::uint64_t lowest = 0;
        const auto routes = window_prompt_routes();
        for (const auto& s : routes.sessions) {
            if (s.id != id && !s.archived && local_session_of(s, ai) && (lowest == 0 || s.id < lowest)) lowest = s.id;
        }
        return lowest;
    };
    if (heir() == 0) {
        if (roster_session_template(ai, sid) == nullptr) {
            return drivers::Status::refused("the last session of " + ai + " stays open: no other can be made for it");
        }
        // Closing an AI's last session is its blank slate: the AI is stopped, as by /stop, and has a fresh session.
        const auto stopped = bus_->stop_by_person(bus::ascii_lower(ai));
        if (!stopped.ok) return drivers::Status::failed(stopped.message);
        if (cursor_) {
            if (const auto cleared = cursor_->blank_slate(ai); !cleared.is_ok()) {
                return drivers::Status::failed(cleared.message);
            }
        }
        drop_declarations(ai);
        if (const auto made = make_session_like(ai, sid); !made.is_ok()) return drivers::Status::failed(made.message());
    }
    const std::uint64_t next = heir();
    if (next == 0) return drivers::Status::failed("no fresh session was made for " + ai);
    // A stopped AI's session holds what it is handed until the person prompts, and so does one that waits for him after a
    // restart. One that holds already is left alone: a restart still starting would be given up.
    const auto* takes = drivers_->session(std::to_string(next));
    const bool holds = takes != nullptr && (takes->stopped_by_person || takes->await_person);
    if (!holds && (bus_->stopped(bus::ascii_lower(ai)) || bus_->awaiting_person(bus::ascii_lower(ai)))) {
        if (const auto held = drivers_->blank_slate(std::to_string(next)); !held.is_ok()) return held;
    }
    if (const auto aside = drivers_->set_aside_session(sid, unsent_heading(), std::to_string(next)); !aside.is_ok()) {
        return aside;
    }
    if (const auto gone = finish_close(sid, id); !gone.is_ok()) return gone;
    const auto listed = publish_roster_sessions();
    return listed.is_ok() ? drivers::Status::ok() : drivers::Status::failed(listed.message());
}

bool UnifiedServerEngine::waits_on_own_work(const drivers::SessionSnapshot& snap, std::uint64_t sid) const {
    if (snap.closed || !cursor_->is_open(sid)) return false;
    const std::string ai = bus::ascii_lower(snap.config.ai_name);
    const auto here = [&](std::uint64_t set_in) {
        return set_in == sid || ((set_in == 0 || !cursor_->is_open(set_in)) && cursor_->primary_of(snap.config.ai_name) == sid);
    };
    for (const jobs::OwnedEntry& own : owned_ledger_->entries()) {
        // A claim nexus made for the AI (origin) is no declaration of its own. Numbers are own-<n>, given in order.
        if (!own.origin.empty() || bus::ascii_lower(own.owner) != ai || !here(own.session)) continue;
        if (snap.declared_before == 0 || own.number() >= snap.declared_before) return true;
    }
    return bus_->waits_on_own_wake(ai, here);
}

drivers::Status UnifiedServerEngine::finish_close(const std::string& sid, std::uint64_t id) {
    const auto archived = bus_->archive_session(id);
    if (!archived.ok) return drivers::Status::failed(archived.message);
    published_activity_.erase(id);
    if (attention_) attention_->closed(id);
    if (!cursor_->is_open(id)) return drivers::Status::ok();
    const auto gone = cursor_->close_session(id);
    return gone.is_ok() ? drivers::Status::ok() : drivers::Status::failed("session " + sid + ": " + gone.message);
}

drivers::Status UnifiedServerEngine::settle_closed_sessions() {
    const auto state = bus_->snapshot();
    for (const auto& s : state.sessions) {
        if (!s.archived || s.instance != "local") continue;
        const auto sid = std::to_string(s.id);
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr) continue;
        // One an import brought: nothing of nexus's may start it until the person loads it.
        if (!snap->closed) {
            if (const auto aside = drivers_->set_aside_session(sid, unsent_heading()); !aside.is_ok()) return aside;
        }
        if (cursor_->is_open(s.id)) {
            if (const auto gone = finish_close(sid, s.id); !gone.is_ok()) return gone;
        }
    }
    return drivers::Status::ok();
}

void UnifiedServerEngine::settle_accounts() {
    for (const auto& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        const std::string ai = snap->config.ai_name;
        // One chosen before the server went is taken here, so that it starts with its AI's settings as they are now.
        if (snap->next_account && account_linked(ai, snap->shown_account())) {
            if (const auto taken = drivers_->take_chosen_account(sid); !taken.is_ok()) {
                std::fprintf(stderr, "nexus-server: session %s: its chosen account waits: %s\n", sid.c_str(),
                             taken.message().c_str());
            }
        }
        const std::string shown = snap->shown_account();
        if (shown.empty() || snap->closed || snap->config.harness == drivers::Harness::Mock ||
            std::find(roster_ais_.begin(), roster_ais_.end(), ai) == roster_ais_.end() ||
            (account_linked(ai, shown) && account_launch(ai, shown))) {
            continue;
        }
        const auto own = account_launch(ai, seat_account(ai));
        if (!own || own->account == shown) continue;
        const auto moved = drivers_->set_account(sid, {*own, {}, {}, {}, true}, bus_clock_ ? bus_clock_->now_ms() : 0);
        std::fprintf(stderr, "nexus-server: session %s (%s): account %s -> %s%s%s\n", sid.c_str(), ai.c_str(), shown.c_str(),
                     own->account.c_str(), moved.is_ok() ? "" : ": ", moved.is_ok() ? "" : moved.message().c_str());
    }
}

bool UnifiedServerEngine::account_linked(const std::string& ai, const std::string& account) const {
    const auto at = std::find(roster_ais_.begin(), roster_ais_.end(), ai);
    if (at == roster_ais_.end()) return false;
    if (account == seat_account(ai)) return true;
    const auto i = static_cast<std::size_t>(at - roster_ais_.begin());
    return i < roster_account_lists_.size() &&
           std::find(roster_account_lists_[i].begin(), roster_account_lists_[i].end(), account) !=
               roster_account_lists_[i].end();
}

std::string UnifiedServerEngine::state_path(const std::string& below) const {
    std::error_code error;
    const auto root = std::filesystem::absolute(cfg_.state_dir, error);
    return ((error ? std::filesystem::path(cfg_.state_dir) : root) / below).string();
}

std::optional<drivers::SessionSnapshot::NextAccount> UnifiedServerEngine::account_launch(const std::string& ai,
                                                                                         const std::string& account) const {
    const auto known = std::find_if(roster_account_records_.begin(), roster_account_records_.end(),
                                    [&](const auto& a) { return a.name == account; });
    if (known == roster_account_records_.end()) return std::nullopt;
    const auto harness = drivers::parse_harness(known->provider);
    const auto binary = driver_binaries_.find(known->provider);
    if (!harness || binary == driver_binaries_.end()) return std::nullopt;
    const auto ai_now = launch_roster_.ais.find(ai);
    const bool limited = ai_now == launch_roster_.ais.end() ||
                         roster_limited(ai_now->second.settings, launch_roster_.subscriptions, account);
    // The account's own home of the AI's, as at every open (provision_primary_drivers).
    return drivers::SessionSnapshot::NextAccount{
        account, *harness, binary->second,
        home_of_account(launch_roster_.state_dir, launch_roster_, *harness, ai, account), {}, {},
        limited, known->billing == migration::V1Billing::Api};
}

drivers::Status UnifiedServerEngine::choose_account(const std::string& sid, const std::string& choice,
                                                    const std::string& request, std::uint64_t now_ms) {
    const auto* snap = drivers_->session(sid);
    if (!request.empty() && snap->account_request == request) return drivers::Status::ok();    // done, and cut short after
    const std::string ai = snap->config.ai_name;
    // What the game judges the choice by: the AI's accounts in the order ais.json links them.
    std::string accounts;
    const auto i = static_cast<std::size_t>(std::find(roster_ais_.begin(), roster_ais_.end(), ai) - roster_ais_.begin());
    if (i < roster_account_lists_.size()) {
        for (const auto& name : roster_account_lists_[i]) {
            const auto known = std::find_if(roster_account_records_.begin(), roster_account_records_.end(),
                                            [&](const auto& a) { return a.name == name; });
            if (known == roster_account_records_.end()) continue;
            accounts += std::string(accounts.empty() ? "" : ",") + "{\"name\":" + jl::json_escape(name) +
                        ",\"label\":" + jl::json_escape(known->label) + ",\"email\":" + jl::json_escape(known->email) +
                        ",\"harness\":" + jl::json_escape(known->provider) +
                        ",\"subscription\":" +
                        (std::find(launch_roster_.subscriptions.begin(), launch_roster_.subscriptions.end(), name) != launch_roster_.subscriptions.end() ? "true" : "false") +
                        ",\"runs\":" + (account_launch(ai, name) ? "true" : "false") + "}";
        }
    }
    const std::string args = "[{\"ai\":" + jl::json_escape(ai) + ",\"current\":" + jl::json_escape(snap->shown_account()) +
                             ",\"choice\":" + jl::json_escape(choice) + ",\"accounts\":[" + accounts + "]}]";
    const auto called = starlark_ ? starlark_->call("scripts/policy/account_choice.star", "choose_account", args)
                                  : starlark::CallResult{};
    jl::JsonValue value;
    std::string why = called.error;
    if (!called.ok || !jl::parse_json(called.result_json, value, why) || !value.as_object()) {
        // Unlike a model, a wrong account spends somebody's credits: with no answer nothing is changed.
        return drivers::Status::refused("account_choice.star gave no answer: " + why);
    }
    const auto text = [&](const char* name) -> std::string {
        const auto found = value.as_object()->find(name);
        const auto* s = found == value.as_object()->end() ? nullptr : found->second.as_string();
        return s ? *s : std::string();
    };
    if (const auto refused = text("refused"); !refused.empty()) return drivers_->append_answer(sid, refused);
    const auto account = text("account");
    const auto by_itself = value.as_object()->find("auto");
    const bool pinned = by_itself == value.as_object()->end() || !(by_itself->second == jl::JsonValue(true));
    if (account.empty()) return drivers_->pin_account(sid, pinned);     // the one it has
    const auto launch = account_linked(ai, account) ? account_launch(ai, account) : std::nullopt;
    if (!launch) return drivers::Status::refused("account_choice.star chose an account that is not one of " + ai + "'s");
    const auto notice = text("notice");
    const auto known = std::find_if(roster_account_records_.begin(), roster_account_records_.end(),
                                    [&](const auto& a) { return a.name == account; });
    // Where the email ends in the notice; with none, where the account's label starts: the window knows a switch by it (v1
    // Hub::switchNotice).
    std::size_t email_end = 0;
    if (known != roster_account_records_.end()) {
        const std::string& email = known->email;
        const auto at = notice.rfind(!email.empty() ? email : known->label.empty() ? known->name : known->label);
        if (at != std::string::npos) email_end = at + email.size();
    }
    const auto chosen = drivers_->set_account(sid, {*launch, notice, text("go_on"), request, false, email_end, false, pinned}, now_ms);
    if (chosen.is_ok()) account_chosen(sid);    // the person's own switch asks what is left of it
    return chosen;
}

sync::Status UnifiedWindowEngine::load_session(std::uint64_t session_id) {
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) {
        return sync::Status::make(sync::Code::Refused, "a session is loaded in its AI's tab: none is in front");
    }
    if (!open_ || !win_sync_ || awaiting_window_handover_) return sync::Status::make(sync::Code::Closed, "window disconnected");
    auto* page = new_page(tab->session_id);
    if (tab->session_id == session_id || (page != nullptr && page->loads && page->made == session_id)) return sync::Status::ok();
    // Another window has loaded it meanwhile: a pick like any other.
    if (const auto* open = shell_.tab_sessions(tab->tab_id); open != nullptr && std::find(open->begin(), open->end(), session_id) != open->end()) {
        const auto shown = shell_.select_session(tab->tab_id, session_id, 0.0);
        return shown.is_ok() ? sync::Status::ok() : sync::Status::make(sync::Code::Refused, shown.message());
    }
    NewSession made;
    const auto sent = win_sync_->send_command(
        sync::kCmdSessionLoad, sync::encode_session_action_payload({std::to_string(session_id), {}}), &made.command_seq);
    if (!sent.is_ok()) return sent;
    if (page != nullptr) leave_new_page(*page, "left");
    made.loads = true;
    made.made = session_id;
    show_new_page(std::move(made));
    return sent;
}

std::string UnifiedWindowEngine::opening_prompt() {
    std::string settings = "{}";
    if (const auto record = win_sync_->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey)) {
        broker::JsonValue layer;
        std::string error;
        const auto document = ui_layer_store::record_text(*record);
        if (document && broker::parse_json(*document, layer, error)) {
            if (const auto* own = layer.find("settings"); own && own->is_object()) settings = broker::ui_json(*own);
        }
    }
    const auto called = starlark_ ? starlark_->call("scripts/views/session_labels.star", "opening_prompt", "[" + settings + "]")
                                  : starlark::CallResult{};
    jl::JsonValue value;
    std::string why = called.error;
    if (called.ok && jl::parse_json(called.result_json, value, why) && value.as_string()) return *value.as_string();
    std::fprintf(stderr, "nexus window: no opening prompt for a new session: %s\n", why.c_str());
    return {};
}

sync::Status UnifiedWindowEngine::new_session(const std::string& name) {
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) {
        return sync::Status::make(sync::Code::Refused, "a new session is an AI's: none of its tabs is in front");
    }
    if (!open_ || !win_sync_ || awaiting_window_handover_) return sync::Status::make(sync::Code::Closed, "window disconnected");
    sync::NewSessionRequest asked;
    asked.ai = tab->title;
    // The one on its way whose page is in view is the one they get (v1 src/sync/tab_sessions.cpp); a load's page is no
    // new session, and is left (v1 Mirror::newOnItsWay).
    auto* page = new_page(tab->session_id);
    if (page != nullptr && !page->loads) return sync::Status::ok();
    const auto from = page != nullptr ? page->asked_from : tab->session_id;
    if (from != 0) asked.like = std::to_string(from);
    asked.name = name;
    std::uint64_t seq = 0;
    const auto sent = win_sync_->send_command(sync::kCmdSessionNew, sync::encode_new_session_payload(asked), &seq);
    if (!sent.is_ok()) return sent;
    if (page != nullptr) leave_new_page(*page, "left");
    NewSession made;
    made.command_seq = seq;
    made.opening = opening_prompt();
    show_new_page(std::move(made));
    return sent;
}

// The page of the session asked for, in the tab in front, at the press.
void UnifiedWindowEngine::show_new_page(NewSession made) {
    const auto* tab = shell_.tab_strip().active_tab();
    made.tab_id = tab->tab_id;
    made.asked_from = tab->session_id < kNewPages ? tab->session_id : 0;
    made.page = kNewPages + ++pages_;
    auto* shown = shell_.tab_strip().find_tab_mut(made.tab_id);
    shown->session_id = made.page;
    shown->working_agents = 0;
    shown->unread_count = 0;
    std::vector<std::uint64_t> sessions{made.page};
    if (const auto* open = shell_.tab_sessions(made.tab_id)) {
        std::copy_if(open->begin(), open->end(), std::back_inserter(sessions), [](auto id) { return id < kNewPages; });
    }
    (void)shell_.set_tab_sessions(made.tab_id, std::move(sessions));
    new_sessions_.push_back(std::move(made));
}

sync::Status UnifiedWindowEngine::close_shown_session(bool confirmed) {
    const auto sid = shown_session();
    if (sid == 0) return sync::Status::make(sync::Code::Refused, "the tab shows no session");
    const auto cue = [&] {
        if (!confirmed) (void)shell_.sounds().raise(window::sound_event::kSessionClosed, shell_.client_lock().draws_content());
    };
    if (auto* page = new_page(sid)) {
        page->closed = true;
        leave_new_page(*page, "closed");
        cue();
        return sync::Status::ok();
    }
    const auto* open = shell_.tab_sessions(shell_.tab_strip().active_tab_id());
    if (!confirmed && (open == nullptr || open->size() < 2)) {
        enter_command("/clear", 0.0);
        return sync::Status::ok();
    }
    const auto sent = send_session_action(sync::kCmdSessionClose, sid);
    if (sent.is_ok()) cue();
    return sent;
}

UnifiedWindowEngine::NewSession* UnifiedWindowEngine::new_page(std::uint64_t session_id) {
    const auto at = std::find_if(new_sessions_.begin(), new_sessions_.end(),
                                 [&](const auto& n) { return n.on_page && n.page == session_id; });
    return at == new_sessions_.end() ? nullptr : &*at;
}

namespace {

// A typed stop, whatever stands after it (scripts/views/workspace.star).
bool is_stop(const std::string& text) {
    std::istringstream words(text);
    std::string command;
    words >> command;
    return command == "/stop";
}

// What stood in one prompt, after what stands in the other.
void join_draft(window::DraftState& to, window::DraftState from, std::uint64_t order) {
    if (!composer::unsent(to)) {
        to = std::move(from);
        return;
    }
    const auto typed = composer::body(from);
    composer::hold_again(to, order, std::move(from.held_text), std::move(from.quoted_images));
    if (typed.empty()) return;
    if (!to.text.empty()) to.text += "\n";
    to.text += typed;
    to.caret = to.selection_anchor = to.text.size();
}

}  // namespace

// Nothing entered on the page is lost: each entry is held, in order, after what an earlier stop gave back there and before
// what was held or typed since; and all of that comes after the draft.
void UnifiedWindowEngine::give_back_page(const NewSession& made, window::DraftState& to, window::DraftState page) const {
    for (const auto& one : made.entered) {
        if (one.files) {
            auto message = *one.files;
            (void)composer::hold(message);
            composer::hold_again(page, pressed_now(), std::move(message.held_text), std::move(message.quoted_images));
        } else if (one.act.empty() && !(one.slash_position && is_stop(one.text))) {     // a stop is nobody's words
            composer::hold_again(page, pressed_now(), one.text);
        }
    }
    join_draft(to, std::move(page), pressed_now());
}

void UnifiedWindowEngine::take_back_entered(NewSession& made) {
    NewSession words;
    std::vector<NewSession::Entered> stay;      // a setting, and a command that is no goal: nothing the AI works at
    for (auto& one : std::exchange(made.entered, {})) {
        const bool command = one.act.empty() ? one.slash_position && goal_set_text(one.text).empty() : one.act != sync::kCmdSessionTakeQueue;
        if (one.act == sync::kCmdSessionTakeQueue) continue;    // of what is taken back
        (command ? stay : words.entered).push_back(std::move(one));
    }
    made.entered = std::move(stay);
    auto& draft = shell_.draft_for_session(made.page);
    auto typed = std::exchange(draft, {});
    give_back_page(words, draft, std::move(typed));
    checkpoint_composers();
}

void UnifiedWindowEngine::came_back(std::uint64_t session_id) {
    std::uint64_t in = 0;
    for (const auto& tab : shell_.tab_strip().tabs()) {
        const auto* sessions = shell_.tab_sessions(tab.tab_id);
        if (sessions != nullptr && std::find(sessions->begin(), sessions->end(), session_id) != sessions->end()) in = tab.tab_id;
    }
    came_back_[session_id] = in;
}

void UnifiedWindowEngine::show_what_came_back() {
    if (came_back_.empty() || !win_sync_) return;
    for (auto it = came_back_.begin(); it != came_back_.end();) {
        const auto sid = it->first;
        auto& draft = shell_.draft_for_session(sid);
        if (!composer::unsent(draft)) {
            it = came_back_.erase(it);
            continue;
        }
        const auto* tab = shell_.tab_strip().find_tab(it->second);
        if (it->second == 0) {
            const auto& tabs = shell_.tab_strip().tabs();
            const auto its = std::find_if(tabs.begin(), tabs.end(), [&](const auto& t) {
                if (t.group != window::TabGroup::Ai) return false;
                const auto closed = sync::read_replicated_archived_sessions(*win_sync_, t.title);
                return std::any_of(closed.begin(), closed.end(), [&](const auto& s) { return s.session_id == sid; });
            });
            if (its != tabs.end()) tab = &*its;
        }
        if (shell_.in_a_tab(sid) || tab == nullptr || tab->session_id == 0) {
            ++it;
            continue;
        }
        const auto to = tab->session_id;
        const auto why = shell_.problem_lines().of(sid);
        join_draft(shell_.draft_for_session(to), std::exchange(draft, {}), pressed_now());
        if (!why.empty()) shell_.problem_lines().say_too(to, why);
        it = came_back_.erase(it);
        checkpoint_composers();
    }
}

// `end`: "left", "closed" or "refused". The tab shows the session it came from, or the one picked meanwhile, and that one
// has what was entered, held (v1 src/sync/mirror.cpp leaveNewPage, src/frame_host.cpp sendAfterCreate).
void UnifiedWindowEngine::leave_new_page(NewSession& made, const char* end) {
    made.on_page = false;
    auto page = std::exchange(shell_.draft_for_session(made.page), {});
    std::vector<std::uint64_t> sessions;
    if (const auto* open = shell_.tab_sessions(made.tab_id)) {
        std::copy_if(open->begin(), open->end(), std::back_inserter(sessions), [&](auto id) { return id != made.page; });
    }
    if (auto* tab = shell_.tab_strip().find_tab_mut(made.tab_id); tab != nullptr && tab->session_id == made.page &&
        std::find(sessions.begin(), sessions.end(), made.asked_from) != sessions.end()) {
        tab->session_id = made.asked_from;
        tab->working_agents = 0;
        tab->unread_count = 0;
    }
    if (!sessions.empty()) (void)shell_.set_tab_sessions(made.tab_id, std::move(sessions));
    const auto* tab = shell_.tab_strip().find_tab(made.tab_id);
    const auto to = tab != nullptr && tab->session_id != made.page ? tab->session_id : made.asked_from;
    const bool entered = std::any_of(made.entered.begin(), made.entered.end(), [](const auto& one) { return one.act.empty(); });
    if (to != 0) {
        give_back_page(made, shell_.draft_for_session(to), std::move(page));
        if (entered) shell_.problem_lines().say_too(to, view_words("scripts/views/session_labels.star", "new_page_given_back",
                                                                   "[" + jl::json_escape(end) + "]"));
    }
    made.entered.clear();
    checkpoint_composers();
    checkpoint_roster_selection();
}

void UnifiedWindowEngine::fill_new_session(NewSession& made) {
    made.on_page = false;
    const auto sid = made.made;
    if (auto* tab = shell_.tab_strip().find_tab_mut(made.tab_id); tab != nullptr) tab->session_id = sid;
    shell_.picker_follows(made.page, sid);
    auto page = std::exchange(shell_.draft_for_session(made.page), {});
    // What stood unsent in a loaded session's prompt goes with nothing that was entered on the page.
    auto own = std::exchange(shell_.draft_for_session(sid), {});
    if (!made.opening.empty()) {
        if (const auto sent = send_session_action(sync::kCmdSessionOpening, sid, made.opening); !sent.is_ok())
            std::fprintf(stderr, "nexus window: %s: %s\n", sync::kCmdSessionOpening, sent.message.c_str());
    }
    for (auto& one : std::exchange(made.entered, {})) {
        // One message's files go at a time, whichever conversation it is in: while some are on their way, or wait for that,
        // what came after waits behind them (send_after_uploads).
        const auto going = draft_uploads_.find(sid);
        const auto behind = after_uploads_.find(sid);
        const bool waits = !draft_uploads_.empty() || behind != after_uploads_.end();
        const auto put_behind = [&](AfterUpload next) {
            next.pressed = ++after_upload_presses_;
            after_uploads_[sid].push_back(std::move(next));
        };
        if (one.act == sync::kCmdSessionTakeQueue && behind != after_uploads_.end() && behind->second.back().upload) {
            behind->second.back().upload->take_after = true;
        } else if (one.act == sync::kCmdSessionTakeQueue && going != draft_uploads_.end()) {
            going->second.take_after = true;
        } else if (!one.act.empty()) {
            if (const auto sent = send_session_action(one.act.c_str(), sid, one.text); !sent.is_ok())
                std::fprintf(stderr, "nexus window: %s: %s\n", one.act.c_str(), sent.message.c_str());
        } else if (one.files) {
            // A message that cannot go stays in the prompt, held.
            join_draft(shell_.draft_for_session(sid), std::move(*one.files), pressed_now());
            AfterUpload next;
            if (waits && (next.upload = take_draft_with_images(sid))) {
                next.upload->take_after = one.interrupt;
                next.text = next.upload->typed;     // the person's again if it does not go (take_back_waiting)
                put_behind(std::move(next));
            } else if (waits || !begin_draft_send_with_images(sid, one.interrupt)) {
                (void)composer::hold(shell_.draft_for_session(sid));
            }
        } else if (waits && !(one.slash_position && is_stop(one.text))) {     // a stop waits for nobody's files
            AfterUpload next;
            next.text = std::move(one.text);
            next.position = one.slash_position;
            next.entered_for_him = one.for_him;
            put_behind(std::move(next));
        } else {
            entering_for_him_ = one.for_him;
            if (!send_prompt(sid, one.text, one.slash_position) && one.slash_position)
                composer::type_again(shell_.draft_for_session(sid), std::move(one.text));
            entering_for_him_ = false;
        }
    }
    // Then the session's own words are in its prompt again, in sight, with what was typed on the page after them.
    auto& draft = shell_.draft_for_session(sid);
    join_draft(own, std::move(draft), pressed_now());
    join_draft(own, std::move(page), pressed_now());
    draft = std::move(own);
    std::vector<std::uint64_t> sessions = *shell_.tab_sessions(made.tab_id);
    sessions.erase(std::remove(sessions.begin(), sessions.end(), made.page), sessions.end());
    (void)shell_.set_tab_sessions(made.tab_id, std::move(sessions));
    checkpoint_composers();
    checkpoint_roster_selection();      // no key may come before the person quits: it is the one in view then, too
}

void UnifiedWindowEngine::apply_new_session_results() {
    for (auto it = new_sessions_.begin(); it != new_sessions_.end();) {
        std::string failed;
        // Another session was picked, or the tab went.
        if (const auto* tab = shell_.tab_strip().find_tab(it->tab_id); it->on_page && (tab == nullptr || tab->session_id != it->page)) leave_new_page(*it, "left");
        if (!it->answered) {
            const auto result = win_sync_->take_command_result(it->command_seq);
            if (!result) {
                ++it;
                continue;
            }
            it->answered = true;
            sync::SubmitPromptAck ack;
            if (!result->accepted) {
                failed.assign(result->payload.begin(), result->payload.end());
                if (failed.empty()) failed = "refused";
            } else if (it->loads) {
                if (sync::decode_submit_prompt_ack(store::ByteSpan(result->payload.data(), result->payload.size()), ack)) it->place = ack.enqueue_seq;
            } else {
                it->request.assign(result->payload.begin(), result->payload.end());
            }
        }
        if (failed.empty() && it->made == 0) {
            const auto made = win_sync_->get("roster", "created:" + it->request);
            const auto refused = win_sync_->get("roster", "failed:" + it->request);
            if (!made && !refused) {
                ++it;
                continue;
            }
            if (made) {
                (void)sync::parse_canonical_session_id(std::string(made->value.begin(), made->value.end()), it->made);
            } else {
                failed.assign(refused->value.begin(), refused->value.end());
            }
        }
        if (failed.empty() && it->made != 0) {
            // Once the tab's list has it.
            const auto* open = shell_.tab_sessions(it->tab_id);
            const bool listed = open != nullptr && std::find(open->begin(), open->end(), it->made) != open->end();
            const auto gone = [&] {     // closed by another window before this one heard of it
                // An archived session is in that list until its load is done, and stays there when it could not be.
                if (it->loads) {
                    return it->place != 0 && sync::read_prompts_applied(*win_sync_, it->made) >= it->place &&
                           !win_sync_->get("roster", "session:" + std::to_string(it->made));
                }
                const auto* tab = shell_.tab_strip().find_tab(it->tab_id);
                const auto closed = sync::read_replicated_archived_sessions(*win_sync_, tab != nullptr ? tab->title : std::string());
                return std::any_of(closed.begin(), closed.end(), [&](const auto& s) { return s.session_id == it->made; });
            };
            if (!listed && open != nullptr && !gone()) {
                ++it;
                continue;
            }
            if (!listed && it->on_page) {
                if (it->loads && it->asked_from != 0) act_refused(it->asked_from, sync::kCmdSessionLoad, "the server could not load it");
                leave_new_page(*it, it->loads ? "refused" : "closed");
            }
            // Loaded again after its page was closed, it is the person's again (v1 Mirror::apply).
            const auto wanted_again = [&] {
                const auto* tab = shell_.tab_strip().find_tab(it->tab_id);
                return it->loads && ((tab != nullptr && tab->session_id == it->made) ||
                                     std::any_of(new_sessions_.begin(), new_sessions_.end(), [&](const auto& other) {
                                         return other.on_page && other.loads && other.made == it->made;
                                     }));
            };
            if (it->on_page) {
                fill_new_session(*it);
            } else if (it->closed && (listed || !it->loads) && !wanted_again()) {
                if (const auto sent = send_session_action(sync::kCmdSessionClose, it->made); !sent.is_ok())
                    std::fprintf(stderr, "nexus window: could not archive the session: %s\n", sent.message.c_str());
            }
        } else if (it->on_page) {
            // What was entered stays held. The reason is logged and shown as well when the server gave one,
            // including the session limit.
            if (it->loads && it->asked_from != 0) act_refused(it->asked_from, sync::kCmdSessionLoad, failed);
            leave_new_page(*it, "refused");
            if (it->loads) {
                std::fprintf(stderr, "nexus window: the server declined %s: %s\n", sync::kCmdSessionLoad, failed.c_str());
            } else if (!failed.empty()) {
                std::fprintf(stderr, "nexus window: a new session was refused: %s\n", failed.c_str());
                if (it->asked_from != 0) shell_.problem_lines().say_too(it->asked_from, failed);
            }
        }
        it = new_sessions_.erase(it);
    }
}

void UnifiedWindowEngine::wire_session_archive() {
    shell_.set_session_archive_handlers(
        [this](std::uint64_t tab_id, std::uint64_t asked) -> std::optional<window::SessionArchiveTarget> {
            const auto* tab = shell_.tab_strip().find_tab(tab_id);
            const auto* open = shell_.tab_sessions(tab_id);
            if (!win_sync_ || tab == nullptr || tab->group != window::TabGroup::Ai || open == nullptr) return std::nullopt;
            const auto id = asked != 0 ? asked : tab->session_id;
            // The page of a session on its way: gone at the press, nothing asked (v1 src/frame_host.cpp closeNewSession).
            if (auto* page = new_page(id)) {
                page->closed = true;
                leave_new_page(*page, "closed");
                (void)shell_.sounds().raise(window::sound_event::kSessionClosed, shell_.client_lock().draws_content());
                return std::nullopt;
            }
            if (id == 0 || std::find(open->begin(), open->end(), id) == open->end()) return std::nullopt;
            // Work in it is what the person or another AI said; v1 sync::archivesWithoutAsking: the prompt a new session
            // opens with, shown nowhere, and the AI's answer to it are none. It is read from what the server sent, for the
            // session may be one lit in the menu that no tab shows; one that is not all here, by its history or because
            // hide mode keeps other AIs' messages back, is asked about.
            const std::string opening = opening_prompt();
            bool first_own = true;
            const auto own_words = [&](const std::string& text) {
                const bool was = first_own;
                first_own = false;
                return !(was && !opening.empty() && text == opening);
            };
            bool dirty = false;
            if (const auto held = win_sync_->get(sync::kKindSessionTranscript, std::to_string(id))) {
                using Kind = sync::SyncedTranscriptKind;
                std::uint64_t turn = 0;
                std::vector<sync::SyncedTranscriptEntry> entries;
                sync::TranscriptHead head;
                const bool read = sync::read_replicated_session_transcript(*win_sync_, id, turn, entries) &&
                                  sync::decode_transcript_head(store::ByteSpan(held->value.data(), held->value.size()), head);
                const auto sealed = static_cast<std::uint64_t>(std::count_if(
                    entries.begin(), entries.end(), [&](const auto& e) { return e.entry_seq <= head.sealed_count; }));
                dirty = dirty || !read || sealed < head.sealed_count || win_sync_->history_first(id) > 1;
                for (const auto& e : entries) {
                    if (e.kind == Kind::CommandNotice || e.kind == Kind::Ai || e.kind == Kind::Tool) continue;
                    if (e.kind == Kind::Person && !e.peer) {
                        if (own_words(e.text)) dirty = true;
                        continue;
                    }
                    dirty = true;
                }
            }
            for (const auto& text : sending_bubbles(id))
                if (own_words(text)) dirty = true;
            std::vector<std::string> prompts;
            if (const auto held = win_sync_->get(sync::kKindSessionPromptQueue, std::to_string(id));
                held && sync::decode_session_prompt_queue(held->value, prompts))
                for (const auto& text : prompts)
                    if (own_words(text)) dirty = true;
            if (starlark_) {
                const auto flags = starlark_->call("scripts/views/window_config.star", "client_config",
                                                    "[" + window_layer() + "]");
                jl::JsonValue value;
                std::string error;
                const auto* obj = flags.ok && jl::parse_json(flags.result_json, value, error) ? value.as_object() : nullptr;
                const auto* ui = obj && obj->count("ui_flags") ? obj->at("ui_flags").as_object() : nullptr;
                const bool ask = !ui || !ui->count("archive_clean_session_without_asking") ||
                                 ui->at("archive_clean_session_without_asking") == jl::JsonValue(true);
                if (!ask) dirty = true;
            }
            const bool only = open->size() < 2;
            return window::SessionArchiveTarget{id, sync::read_replicated_session_name(*win_sync_, id), dirty, only};
        },
        [this](std::uint64_t tab_id, std::uint64_t session_id) {
            const auto* listed = shell_.tab_sessions(tab_id);
            if (listed == nullptr || listed->size() < 2) {
                enter_command("/clear", 0.0);
                return true;
            }
            const auto sent = send_session_action(sync::kCmdSessionClose, session_id);
            if (!sent.is_ok()) std::fprintf(stderr, "nexus window: could not archive the session: %s\n", sent.message.c_str());
            return sent.is_ok();
        });
}

}  // namespace nexus::app::engine
