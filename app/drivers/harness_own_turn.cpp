// HarnessAdapter where a JSON-RPC harness's calls and turns cross nexus's (Codex, Grok, Muse), as v1's rpc driver keeps
// them apart (drivers/rpc/nexus_rpc/driver.py, backends.py):
//   - every answer is its call's (driver.py:472-503): a steer the harness refuses is given back as whose words it was, and
//     fails no turn; the answer to a stop says nothing of the turn;
//   - the turn's end waits for the answers to the steers written into it (steered_end, driver.py:1098-1141);
//   - a turn the harness begins itself is the wake's (codex_idle, muse_idle), held until the session manager adopts it or
//     a prompt crosses it;
//   - a Codex AI gets its agents' results in full, in a wake once none runs, or ahead of the prompt that comes first
//     (codex_prompt, codex_gather).
// The model is models/HarnessOwnTurn.tla, bound to this code by tests/own_turn_walk.cpp.
#include "adapters.h"

#include "harness_wake.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {

// Whether the event ends the open turn.
bool ends_turn(const proto::DriverMessage& event, std::uint64_t turn) {
    if (const auto* done = std::get_if<proto::Done>(&event)) return done->turn == turn;
    if (const auto* error = std::get_if<proto::Error>(&event)) return error->turn == turn;
    return false;
}

bool about_agent(Harness harness, const JsonValue& params) {
    const JsonValue* item = params.get("item");
    if (item == nullptr || !item->is_object()) return false;
    if (harness == Harness::Codex) {
        const auto type = item->get_str("type");
        return type == "subAgentActivity" || type == "collabAgentToolCall";
    }
    const auto kind = item->get_str("kind");
    // The call that starts one with it, in its order: a child is told from a failed spawn by the calls open when it is seen
    // (muse_spawns.h).
    return kind == "subagent" || kind == "reminderChild" || (kind == "toolCall" && item->get_str("tool") == "subagent_spawn");
}

}  // namespace

// The answer to a steer or a stop: true when it was one, and it is no event of any turn. Grok's own session/prompt answer
// can end a turn on another call's id, so what it says of a steer it took is read on (feed_line).
bool HarnessAdapter::take_call_answer(const JsonValue& doc) {
    if (harness_ != Harness::Codex && harness_ != Harness::Muse && harness_ != Harness::Grok &&
        harness_ != Harness::Antigravity)
        return false;
    if (doc.get("method") != nullptr) return false;
    const auto id = doc.get_u64("id");
    if (!id || *id == p0_req_id_) return false;
    if (stop_calls_.erase(*id) != 0) return true;
    if (harness_ == Harness::Antigravity) return false;  // its steers are prompts with ids of their own kind
    const auto call = steer_calls_.find(*id);
    if (call == steer_calls_.end()) return false;
    const JsonValue* error = doc.get("error");
    const bool refused = error != nullptr && !error->is_null();
    if (!refused && harness_ == Harness::Grok) return false;
    if (refused) {
        agent_request_log_.push_back("the harness did not take a message into the turn (code " +
                                     std::to_string(error->get_i64("code").value_or(0)) + "): it goes to the next");
        give_back_refused(call->second);
    } else {
        const std::uint64_t steer_id = call->second;
        steer_texts_.erase(steer_id);
        if (in_flight_steers_.erase(steer_id) != 0) {
            delivered_steers_.push_back(steer_id);
        }
    }
    steer_calls_.erase(call);
    return true;
}

// Codex: the answer to turn/start names the turn that took the prompt, a new one or its own that ran (backends.py:1851-1857).
// A refusal ends the wait as well: the turn ends with it (read_vendor_line).
void HarnessAdapter::take_turn_start_answer(const JsonValue& doc, std::uint64_t active_turn) {
    if (harness_ != Harness::Codex || active_turn == 0 || p0_req_id_ == 0 || doc.get_u64("id") != p0_req_id_) return;
    codex_joining_ = false;
    const JsonValue* result = doc.get("result");
    const JsonValue* turn = result ? result->get("turn") : nullptr;
    const std::string id = turn && turn->is_object() ? turn->get_str("id").value_or("") : std::string();
    if (id.empty()) return;
    if (!held_end_.empty() && held_end_id_ != id) {
        // The turn that ended meanwhile was Codex's own, and did not take the prompt.
        held_end_.clear();
        held_end_id_.clear();
        turn_active_ = true;
    }
    if (id != codex_last_closed_id_) codex_turn_id_ = id;
}

void HarnessAdapter::close_harness_turn(const std::string& id) {
    if (harness_ == Harness::Codex) {
        codex_last_closed_id_ = id;
        codex_turn_id_.clear();
        codex_text_.clear();
        codex_error_notice_.reset();
        codex_images_.reset();
    } else if (harness_ == Harness::Muse) {
        muse_closed_turn_id_ = id;
        muse_turn_id_.clear();
        muse_reply_turn_id_.clear();
        muse_early_replies_.clear();
        muse_retry_status_.reset();
        muse_open_items_.clear();
        muse_spawns_.turn_ended();
    }
    own_turn_ids_.erase(id);
    if (own_turn_id_ == id) own_turn_id_.clear();
}

bool HarnessAdapter::take_own_turn_line(std::string_view method, const JsonValue& params, std::string_view line,
                                        std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out) {
    if ((harness_ != Harness::Codex && harness_ != Harness::Muse) || vendor_sid_.empty()) return false;
    if (params.get_str(harness_ == Harness::Codex ? "threadId" : "sessionId") != vendor_sid_) return false;
    std::string id = params.get_str("turnId").value_or("");
    if (const JsonValue* turn = params.get("turn"); turn && turn->is_object()) id = turn->get_str("id").value_or(id);
    if (const JsonValue* item = params.get("item"); id.empty() && item && item->is_object())
        id = item->get_str("turnId").value_or("");
    if (id.empty()) return false;
    const bool started = method == "turn/started";
    const bool completed = method == "turn/completed";
    // The agents are counted as the harness reports them, whatever turn is held or dropped: an agent's end comes on its own
    // thread, or after that turn, and is read at once (grok_own_line likewise).
    if (about_agent(harness_, params)) return false;

    if (claude_own_turn_quelled_ && id == own_turn_id_) {
        if (!completed) return true;
        claude_own_turn_quelled_ = false;
        claude_prompt_waits_ = false;
        close_harness_turn(id);
        if (std::exchange(claude_quelled_ends_turn_, false) && active_turn != 0) {
            proto::Done done;
            done.turn = active_turn;
            done.outcome = proto::Outcome::Stopped;
            events_out.push_back(std::move(done));
        }
        return true;
    }
    if (active_turn != 0 && held_end_.empty()) {
        if (own_turn_ids_.count(id) == 0) return false;
        if (started && harness_ == Harness::Muse) muse_reply_turn_id_ = id;  // no answer of nexus's names this one
        if (!completed || claude_own_ends_ == 0) return false;
        // A turn of the harness's own that a prompt crossed ends inside the open one.
        if (--claude_own_ends_ == 0) claude_prompt_waits_ = false;
        (void)seal_text_block(active_turn, events_out);
        close_harness_turn(id);
        return true;
    }
    // No turn of nexus's runs in the harness: what comes is its own.
    if (started) {
        if (id == codex_last_closed_id_ || id == muse_closed_turn_id_ || id == held_end_id_) return true;
        own_turn_id_ = id;
        own_turn_ids_.insert(id);
        claude_own_turn_quelled_ = false;
        claude_own_result_held_ = false;
        claude_own_turn_lines_.emplace_back(line);
        if (active_turn == 0) wake_at_rest(events_out);
        return true;
    }
    if (id != own_turn_id_ || claude_own_result_held_) return false;
    claude_own_turn_lines_.emplace_back(line);
    if (completed) {
        claude_own_result_held_ = true;
        ++claude_own_results_held_;
    }
    return true;
}

// The turn that opens takes what waited: the harness's own turns (begin_turn_context), and the results it is given.
void HarnessAdapter::begin_past_own_turns() {
    if (std::exchange(own_turn_taken_, false)) return;  // adopted: no prompt is written, so nothing goes with it
    const bool runs = !claude_own_turn_lines_.empty() && !claude_own_result_held_;
    claude_own_ends_ = claude_own_results_held_;
    if (harness_ == Harness::Codex) {
        codex_joining_ = runs || claude_own_turn_quelled_;
        if (claude_own_turn_quelled_) codex_turn_id_ = own_turn_id_;  // the rest of it is the open turn's, if it joins
        claude_own_turn_quelled_ = false;
        claude_prompt_waits_ = false;
    } else {
        if (runs) ++claude_own_ends_;
        claude_prompt_waits_ = runs || claude_own_turn_quelled_;
    }
    claude_quelled_ends_turn_ = false;
    claude_crossed_lines_ = std::exchange(claude_own_turn_lines_, {});
    claude_own_result_held_ = false;
    claude_own_results_held_ = 0;
    codex_agents_.results_given();
    muse_results_.clear();
}

std::string HarnessAdapter::with_codex_results(std::string_view prompt) const {
    if (harness_ != Harness::Codex || codex_agents_.results().empty()) return std::string(prompt);
    const std::string given = codex_agents_.in_full();
    // The wake's own prompt is only their summary: the turn has the results alone (codex_prompt, backends.py:1826-1829).
    const std::string summary = codex_agents_.summary();
    if (prompt.size() >= summary.size() && prompt.substr(prompt.size() - summary.size()) == summary)
        return std::string(prompt.substr(0, prompt.size() - summary.size())) + given;
    return given + "\n\n---\n\n" + std::string(prompt);
}

bool HarnessAdapter::take_codex_agent_line(std::string_view method, const JsonValue& params, std::uint64_t active_turn,
                                           std::vector<proto::DriverMessage>& events_out) {
    if (harness_ != Harness::Codex) return false;
    const std::string turn = params.get_str("turnId").value_or("");
    // A turn of Codex's own that runs is no replay, whether the manager has adopted it yet or not.
    const bool own = !turn.empty() && turn == own_turn_id_ && own_turn_running();
    const bool stale = !own && (active_turn == 0 || (!turn.empty() && (turn == codex_last_closed_id_ ||
                                                     (!codex_turn_id_.empty() && turn != codex_turn_id_))));
    const CodexAgents::Change change = codex_agents_.on_notification(vendor_sid_, method, params, stale);
    // A final report from the interrupted turn can name a running agent, even one
    // first seen now. Count it, but keep its result cancelled until a new assignment.
    if (change.taken && active_turn != 0 && active_turn == codex_stopped_turn_) codex_agents_.stop_results();
    bool changed = false;
    for (const auto& m : change.marks) {
        if (m.running) {
            changed = active_children_.count(m.agent) == 0 || changed;
            record_child_start(m.agent, m.path, m.model, m.effort);
        } else {
            changed = record_child_end(m.agent) || changed;
        }
    }
    if (changed) events_out.push_back(make_child_agents_msg());
    if (change.taken && active_turn == 0) wake_at_rest(events_out);
    return change.taken;
}

const std::string& HarnessAdapter::muse_interrupt_turn_id() const {
    if (own_turn_running()) return own_turn_id_;
    if (!muse_reply_turn_id_.empty()) return muse_reply_turn_id_;
    return muse_turn_id_;
}

// Child count, result and wake may arrive in three separate reads. Remember which
// results the person stopped even after a sibling lifts the session-wide stop.
void HarnessAdapter::stop_child_results(std::uint64_t open_turn) {
    if (harness_ == Harness::Codex) {
        codex_stopped_turn_ = open_turn;
        codex_agents_.stop_results();
    }
    if (harness_ != Harness::Muse && harness_ != Harness::Grok) return;
    if (harness_ == Harness::Muse) {
        const auto& parent = muse_interrupt_turn_id();
        if (!parent.empty()) stopped_muse_parent_ids_.insert(parent);
    }
    for (const auto& child : active_children_) stopped_result_ids_.insert(child.first);
    for (const auto& result : muse_results_) stopped_result_ids_.insert(result.first);
    // One summary can cover several results. Each still has its own prompt id.
    stopped_result_ids_.insert(grok_pending_results_.begin(), grok_pending_results_.end());
    grok_pending_results_.clear();
    if (grok_wake_count_ != 0) {
        grok_wake_results_.clear();
        grok_wake_count_ = 0;
        claude_hand_over_ms_.reset();
    }
    // Grok can start the result turn before answering its parent's prompt. Drop
    // its buffered lines now, before that answer can release the wake.
    if (harness_ == Harness::Grok && !grok_wake_said_ && !claude_own_turn_lines_.empty()) quell_own_turn();
}

void HarnessAdapter::retask_muse_child(const JsonValue& item) {
    const auto call = item.get_str("itemId");
    const auto args = item.get_str("args");
    if (!call || call->empty() || !args || stopped_muse_parent_ids_.count(muse_reply_turn_id_) != 0) return;
    JsonValue input;
    if (!parse_json(*args, input).is_ok()) return;
    const auto target = input.get_str("subagent_id");
    if (!target) return;
    const auto child = muse_child_items_.find(*target);
    if (child == muse_child_items_.end() || !muse_retask_calls_.insert(*call).second) return;

    // Muse keeps naming the original spawning turn in the reused child item.
    const auto& key = child->second;
    muse_retask_parents_[key] = muse_reply_turn_id_;
    stopped_result_ids_.erase(key);
    muse_seen_result_ids_.erase(key);
    muse_results_.erase(std::remove_if(muse_results_.begin(), muse_results_.end(),
        [&](const auto& result) { return result.first == key; }), muse_results_.end());
}

void HarnessAdapter::note_muse_result(std::uint64_t active_turn, const JsonValue& item) {
    if (item.get_str("kind") != "subagent" || item.get_str("controlStatus") != "resultReady") return;
    const auto first_of = [](const JsonValue* from, std::initializer_list<const char*> keys) {
        for (const char* key : keys) {
            if (auto v = from ? from->get_str(key) : std::nullopt; v && !v->empty()) return *v;
        }
        return std::string();
    };
    // Keep result identity even when the parent still runs. Only idle results add summary text.
    std::string row;
    if (active_turn == 0) {
        std::string name = first_of(&item, {"role", "subagentId"});
        if (name.empty()) name = "sub-agent";
        std::string said = first_of(item.get("result"), {"summary", "text", "errorKind"});
        if (said.empty()) said = "no result text";
        row = name + ": " + said;
    }
    const std::string key = item.get_str("itemId").value_or("");
    for (auto& [known, words] : muse_results_) {
        if (known == key) {
            if (!row.empty()) words = std::move(row);
            return;
        }
    }
    // Later reports may refine a pending result, but cannot start a second batch for it.
    if (muse_seen_result_ids_.insert(key).second) muse_results_.emplace_back(key, std::move(row));
}

// At rest, with something for the AI: the turn the harness began itself, or Codex agents' results once none runs.
void HarnessAdapter::wake_at_rest(std::vector<proto::DriverMessage>& events_out) const {
    if (harness_ != Harness::Codex && harness_ != Harness::Muse) return;
    if (!claude_own_turn_lines_.empty()) {
        if (harness_ == Harness::Codex) {
            events_out.push_back(proto::Wake{"Codex started a turn to continue its goal."});
            return;
        }
        std::vector<std::string> lines;
        bool eligible = false;
        for (const auto& [id, words] : muse_results_) {
            if (stopped_result_ids_.count(id)) continue;
            eligible = true;
            if (!words.empty()) lines.push_back(words);
        }
        const bool stopped = !eligible && !muse_results_.empty();
        events_out.push_back(proto::Wake{wake_summary(lines, lines.size()), stopped});
    } else if (harness_ == Harness::Codex && live_children() == 0 && !codex_agents_.results().empty() &&
               !claude_own_turn_quelled_) {
        events_out.push_back(proto::Wake{codex_agents_.summary()});
    }
}

// The turn's end goes out once every steer written into it is answered, and with it what waits for the AI at rest.
void HarnessAdapter::settle_turn_end(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out,
                                     std::uint64_t now_ms) {
    if (active_turn == 0 ||
        (harness_ != Harness::Codex && harness_ != Harness::Muse && harness_ != Harness::Grok))
        return;
    const auto end = std::find_if(events_out.begin(), events_out.end(),
                                  [&](const proto::DriverMessage& e) { return ends_turn(e, active_turn); });
    const bool end_now = end != events_out.end();
    if (end_now) {
        if (held_end_.empty()) held_end_since_ms_ = now_ms;
        held_end_.assign(std::make_move_iterator(end), std::make_move_iterator(events_out.end()));
        events_out.erase(end, events_out.end());
        held_end_id_ = harness_ == Harness::Muse ? muse_closed_turn_id_ : codex_last_closed_id_;
    }
    // An answer to a call nexus never made fails the turn there and then (v1 driver.py:539-540).
    const bool at_once = end_now && std::exchange(stray_answer_, false);
    if (at_once) {
        // Nobody reads the steers' answers any more: each goes back as whose words it was.
        while (!steer_texts_.empty()) give_back_refused(steer_texts_.begin()->first);
        codex_joining_ = false;
    }
    if (held_end_.empty() || steers_unanswered() != 0) return;
    for (auto& e : held_end_) events_out.push_back(std::move(e));
    held_end_.clear();
    held_end_id_.clear();
    wake_at_rest(events_out);
}

}  // namespace nexus::app::drivers
