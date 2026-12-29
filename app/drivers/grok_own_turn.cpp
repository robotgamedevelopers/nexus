// A turn Grok begins itself, to give the AI what its background sub-agents finished (v1.0.80 backends.py grok_idle
// 3061-3086, grok_result_started 2491-2495, _acp_prompt 2647-2662).
//
// Grok says it with _x.ai/queue/changed naming the prompt it runs, and ends it with a turn_completed of that prompt_id
// (drivers/rpc/fixtures/grok-1.0.88-subagent-after-turn.json). It is the wake's turn, kept by the state Claude's own
// turns use (adapters.h, "Claude begins a turn of its own"): its lines are held until the manager adopts them, or are
// given to a prompt of nexus's that crossed it, which then waits for its end. models/GrokOwnTurn.tla.
#include "adapters.h"
#include "harness_wake.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {
namespace {

constexpr std::string_view kQueueChanged = "_x.ai/queue/changed";
constexpr std::string_view kNotification = "_x.ai/session_notification";
constexpr std::string_view kPromptComplete = "_x.ai/session/prompt_complete";
constexpr std::string_view kResultPrompt = "subagent-completed-";

std::string finished_text(const JsonValue& update) {
    for (const char* key : {"output", "error", "status"}) {
        if (auto said = update.get_str(key); said && !said->empty()) return *said;
    }
    return "no result text";
}

} // namespace

void HarnessAdapter::note_grok_finished(const JsonValue& update, const std::string& child, bool idle) {
    // Grok begins a turn for this one: it says so, or (an older Grok, which says nothing) it ended between turns. Once a
    // child, however often Grok reports it.
    const auto will_wake = update.get_bool("will_wake");
    if (!(will_wake == true || (idle && !update.get("will_wake")))) return;
    if (!grok_woken_children_.insert(child).second) return;
    if (stopped_result_ids_.count(child)) return;
    grok_pending_results_.insert(child);
    ++grok_wake_count_;
    if (grok_wake_results_.size() < kWakeMaxLines) grok_wake_results_.push_back(child + ": " + finished_text(update));
    claude_hand_over_ms_ = claude_fed_ms_;
}

proto::Wake HarnessAdapter::take_grok_wake() {
    claude_hand_over_ms_.reset();
    return proto::Wake{wake_summary(std::exchange(grok_wake_results_, {}), std::exchange(grok_wake_count_, 0))};
}

bool HarnessAdapter::grok_own_line(std::string_view line, std::string_view method, const JsonValue& params,
                                   std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out) {
    if (vendor_sid_.empty() || params.get_str("sessionId") != vendor_sid_) return false;
    const JsonValue* update = params.get("update");
    if (update && !update->is_object()) update = nullptr;
    const std::string kind =
        update && method == kNotification ? update->get_str("sessionUpdate").value_or("") : std::string();
    // The sub-agents are counted as Grok reports them, whatever turn is held (v1 update(): agents.update first).
    if (kind == "subagent_spawned" || kind == "subagent_finished" || method == "_x.ai/models/update") return false;

    const bool ends = kind == "turn_completed";
    const std::string prompt = ends ? update->get_str("prompt_id").value_or("")
                               : method == kPromptComplete ? params.get_str("promptId").value_or("")
                                                           : std::string();
    const bool own_end = ends && grok_own_ids_.count(prompt) != 0;

    // A queued prompt first replays completed turns it crossed. Their ends
    // belong to those turns, even while a later cancelled one is still running.
    if (claude_own_turn_quelled_ && claude_own_ends_ == 0) {
        // The own turn the manager dropped goes nowhere, up to its end, also past the open of a turn whose prompt waits.
        if (!own_end) return prompt.empty() || grok_own_ids_.count(prompt) != 0;
        grok_own_ids_.erase(prompt);
        claude_own_turn_quelled_ = false;
        claude_prompt_waits_ = false;
        if (active_turn == 0 || !std::exchange(claude_quelled_ends_turn_, false)) return true;
        end_grok_own_turn(*update, active_turn, events_out);
        return true;
    }

    const bool holding = !claude_own_turn_lines_.empty() && !claude_own_result_held_;
    const std::string running = method == kQueueChanged ? params.get_str("runningPromptId").value_or("") : std::string();
    // Between turns any prompt Grok runs is its own (v1 grok_idle); inside one, only a result's: the open turn's prompt
    // is announced the same way, and one of Grok's own can begin before that prompt is reached or its answer is read.
    const bool begins = !running.empty() && grok_own_ids_.count(running) == 0 &&
                        (active_turn == 0 || running.rfind(kResultPrompt, 0) == 0);
    if (begins || holding) {
        // The end of another prompt than the held one is the open turn's own.
        if (!begins && !prompt.empty() && grok_own_ids_.count(prompt) == 0) return false;
        const bool first = claude_own_turn_lines_.empty();
        bool stopped_result = false;
        if (begins) {
            grok_own_ids_.insert(running);
            if (running.rfind(kResultPrompt, 0) == 0) {
                const auto child = running.substr(kResultPrompt.size());
                grok_pending_results_.erase(child);
                stopped_result = stopped_result_ids_.erase(child) != 0;
            }
            // Done can open a queued prompt before the manager reads the wake.
            // Keep this result out of the held lines entirely. The queued prompt
            // still waits for the cancelled turn to finish before writing.
            if (stopped_result && active_turn != 0) {
                claude_own_turn_quelled_ = true;
                return true;
            }
        }
        claude_own_turn_lines_.emplace_back(line);
        claude_own_result_held_ = own_end;
        if (own_end) ++claude_own_results_held_;
        if (first) {
            grok_wake_said_ = active_turn == 0;
            if (grok_wake_said_) events_out.push_back(stopped_result ? proto::Wake{"", true} : take_grok_wake());
        }
        return true;
    }

    if (method == kQueueChanged) return true;  // the held turn's first line, replayed, or the queue's news
    if (own_end) {
        grok_own_ids_.erase(prompt);
        (void)seal_text_block(active_turn, events_out);
        if (active_turn == 0) return true;
        if (claude_own_ends_ > 0) {
            // It ended inside the turn that crossed it: after the last, Grok is given that turn's prompt.
            if (--claude_own_ends_ == 0 && !claude_own_turn_quelled_) claude_prompt_waits_ = false;
            return true;
        }
        end_grok_own_turn(*update, active_turn, events_out);
        return true;
    }
    return false;
}

void HarnessAdapter::end_grok_own_turn(const JsonValue& update, std::uint64_t active_turn,
                                       std::vector<proto::DriverMessage>& events_out) {
    (void)seal_text_block(active_turn, events_out);
    turn_active_ = false;
    active_mcp_calls_.clear();
    proto::Done done;
    done.turn = active_turn;
    done.outcome = update.get_str("stop_reason") == "cancelled" ? proto::Outcome::Stopped : proto::Outcome::Ok;
    if (const JsonValue* usage = update.get("usage"); usage && usage->is_object()) {
        proto::Usage u;
        if (acp_prompt_usage(*usage, u)) done.usage = u;
    }
    events_out.push_back(std::move(done));
}

void HarnessAdapter::grok_wake_after_turn(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out) {
    // Grok began its own turn before the open one's answer was read: it is the wake's as soon as that one is over.
    if (claude_own_turn_lines_.empty() || grok_wake_said_) return;
    const bool over = active_turn == 0 ||
                      std::any_of(events_out.begin(), events_out.end(), [&](const proto::DriverMessage& m) {
                          if (const auto* done = std::get_if<proto::Done>(&m)) return done->turn == active_turn;
                          const auto* error = std::get_if<proto::Error>(&m);
                          return error && error->turn == active_turn;
                      });
    if (!over) return;
    grok_wake_said_ = true;
    events_out.push_back(take_grok_wake());
}

} // namespace nexus::app::drivers
