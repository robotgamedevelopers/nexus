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
#include "app/sync/session_action.h"
#include "app/sync/transcript_log.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;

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

drivers::Status UnifiedServerEngine::finish_close(const std::string& sid, std::uint64_t id) {
    const auto archived = bus_->archive_session(id);
    if (!archived.ok) return drivers::Status::failed(archived.message);
    published_activity_.erase(id);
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
        const auto moved = drivers_->set_account(sid, {*own, {}, {}, {}, true});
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
    // One home an AI has for a harness, whatever account it uses there (provision_primary_drivers).
    return drivers::SessionSnapshot::NextAccount{
        account, *harness, binary->second,
        state_path("harness/" + std::string(drivers::harness_name(*harness)) + "/" + ai), {}, {},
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
                        ",\"runs\":" + (account_launch(ai, name) ? "true" : "false") + "}";
        }
    }
    const std::string args = "[{\"ai\":" + jl::json_escape(ai) + ",\"current\":" + jl::json_escape(snap->shown_account()) +
                             ",\"own\":" + jl::json_escape(seat_account(ai)) + ",\"choice\":" + jl::json_escape(choice) + ",\"accounts\":[" + accounts + "]}]";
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
    if (account.empty()) return drivers::Status::ok();       // the one it has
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
    return drivers_->set_account(sid, {*launch, notice, text("go_on"), request, false, email_end}, now_ms);
}

sync::Status UnifiedWindowEngine::load_session(std::uint64_t session_id) {
    const auto sent = send_session_action(sync::kCmdSessionLoad, session_id);
    // The tab in front shows it once it is open; a later pick replaces this one.
    if (sent.is_ok()) loading_ = LoadingSession{shell_.tab_strip().active_tab_id(), session_id};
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

std::string UnifiedWindowEngine::new_session_failed(const std::string& why) {
    const auto called = starlark_ ? starlark_->call("scripts/views/session_labels.star", "new_session_failed",
                                                    "[" + jl::json_escape(why) + "]")
                                  : starlark::CallResult{};
    jl::JsonValue value;
    std::string error;
    if (called.ok && jl::parse_json(called.result_json, value, error) && value.as_string()) return *value.as_string();
    return why;
}

sync::Status UnifiedWindowEngine::new_session(const std::string& name) {
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) {
        return sync::Status::make(sync::Code::Refused, "a new session is an AI's: none of its tabs is in front");
    }
    if (!open_ || !win_sync_ || awaiting_window_handover_) return sync::Status::make(sync::Code::Closed, "window disconnected");
    sync::NewSessionRequest asked;
    asked.ai = tab->title;
    if (tab->session_id != 0) asked.like = std::to_string(tab->session_id);
    asked.name = name;
    asked.opening = opening_prompt();
    // One on its way for the tab is the one they get (v1 src/sync/tab_sessions.cpp).
    if (std::any_of(new_sessions_.begin(), new_sessions_.end(), [&](const auto& n) { return n.tab_id == tab->tab_id; }))
        return sync::Status::ok();
    std::uint64_t seq = 0;
    const auto sent = win_sync_->send_command(sync::kCmdSessionNew, sync::encode_new_session_payload(asked), &seq);
    if (sent.is_ok()) new_sessions_.push_back({tab->tab_id, tab->session_id, seq, {}});
    return sent;
}

void UnifiedWindowEngine::apply_new_session_results() {
    for (auto it = new_sessions_.begin(); it != new_sessions_.end();) {
        std::string failed;
        if (it->request.empty()) {
            const auto result = win_sync_->take_command_result(it->command_seq);
            if (!result) {
                ++it;
                continue;
            }
            (result->accepted ? it->request : failed).assign(result->payload.begin(), result->payload.end());
        }
        if (failed.empty()) {
            const auto made = win_sync_->get("roster", "created:" + it->request);
            const auto refused = win_sync_->get("roster", "failed:" + it->request);
            if (!made && !refused) {
                ++it;
                continue;
            }
            if (made) {
                // Shown as a loaded one is, once the tab's list has it. The last one asked for wins.
                std::uint64_t id = 0;
                if (sync::parse_canonical_session_id(std::string(made->value.begin(), made->value.end()), id)) {
                    loading_ = LoadingSession{it->tab_id, id};
                    show_loaded_session(it->tab_id);
                }
            } else {
                failed.assign(refused->value.begin(), refused->value.end());
            }
        }
        if (!failed.empty() && it->asked_from != 0)
            shell_.problem_lines().say(it->asked_from, new_session_failed(failed));
        it = new_sessions_.erase(it);
    }
}

void UnifiedWindowEngine::show_loaded_session(std::uint64_t tab_id) {
    if (!loading_) return;
    const auto* sessions = shell_.tab_sessions(tab_id);
    if (sessions == nullptr || std::find(sessions->begin(), sessions->end(), loading_->session_id) == sessions->end()) return;
    // Its own AI's tab, whichever was in front; no cue, the pick had its own.
    if (auto* tab = shell_.tab_strip().find_tab_mut(tab_id); tab != nullptr && tab_id == loading_->tab_id) {
        tab->session_id = loading_->session_id;
        tab->working_agents = 0;
        tab->unread_count = 0;
    }
    loading_.reset();
}

void UnifiedWindowEngine::wire_session_archive() {
    shell_.set_session_archive_handlers(
        [this](std::uint64_t tab_id, std::uint64_t asked) -> std::optional<window::SessionArchiveTarget> {
            const auto* tab = shell_.tab_strip().find_tab(tab_id);
            const auto* open = shell_.tab_sessions(tab_id);
            if (!win_sync_ || tab == nullptr || tab->group != window::TabGroup::Ai || open == nullptr) return std::nullopt;
            const auto id = asked != 0 ? asked : tab->session_id;
            if (id == 0 || std::find(open->begin(), open->end(), id) == open->end()) return std::nullopt;
            // Work in it is what the person or another AI said; v1 sync::archivesWithoutAsking: the prompt a new session
            // opens with, shown nowhere, and the AI's answer to it are none. It is read from what the server sent, for the
            // session may be one lit in the menu that no tab shows; one that is not all here, by its history or because
            // hide mode keeps other AIs' messages back, is asked about.
            bool dirty = !sending_bubbles(id).empty();
            if (const auto held = win_sync_->get(sync::kKindSessionTranscript, std::to_string(id))) {
                using Kind = sync::SyncedTranscriptKind;
                std::uint64_t turn = 0;
                std::vector<sync::SyncedTranscriptEntry> entries;
                sync::TranscriptHead head;
                const bool read = sync::read_replicated_session_transcript(*win_sync_, id, turn, entries) &&
                                  sync::decode_transcript_head(store::ByteSpan(held->value.data(), held->value.size()), head);
                const auto sealed = static_cast<std::uint64_t>(std::count_if(
                    entries.begin(), entries.end(), [&](const auto& e) { return e.entry_seq <= head.sealed_count; }));
                dirty = dirty || !read || sealed < head.sealed_count || win_sync_->history_first(id) > 1 ||
                        std::any_of(entries.begin(), entries.end(), [](const auto& e) {
                            return e.kind == Kind::Person || e.kind == Kind::Bus || e.peer;
                        });
            }
            std::vector<std::string> prompts;
            if (const auto held = win_sync_->get(sync::kKindSessionPromptQueue, std::to_string(id));
                held && sync::decode_session_prompt_queue(held->value, prompts)) dirty = dirty || !prompts.empty();
            return window::SessionArchiveTarget{id, sync::read_replicated_session_name(*win_sync_, id), dirty};
        },
        [this](std::uint64_t, std::uint64_t session_id) {
            const auto sent = send_session_action(sync::kCmdSessionClose, session_id);
            if (!sent.is_ok()) std::fprintf(stderr, "nexus window: could not archive the session: %s\n", sent.message.c_str());
            return sent.is_ok();
        });
}

}  // namespace nexus::app::engine
