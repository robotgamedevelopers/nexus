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
constexpr std::size_t kMaxHeldLines = 4096;                  // v1 driver.py MAX_PENDING_EVENTS
constexpr std::uint64_t kDroppedTurnWaitMs = 15'000;

std::string finished_text(const JsonValue& update) {
    for (const char* key : {"output", "error", "status"}) {
        if (auto said = update.get_str(key); said && !said->empty()) return *said;
    }
    return "no result text";
}

std::string first_characters(std::string s, std::size_t limit) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xc0) != 0x80 && n++ == limit) {
            s.resize(i);
            break;
        }
    }
    return s;
}

} // namespace

void HarnessAdapter::note_grok_finished(const JsonValue& update, const std::string& child, bool idle) {
    // Grok begins a turn for this one: it says so, or (an older Grok, which says nothing) it ended between turns. Once a
    // child, however often Grok reports it.
    const auto will_wake = update.get_bool("will_wake");
    if (!(will_wake == true || (idle && !update.get("will_wake")))) return;
    if (!grok_woken_children_.insert(child).second) return;
    ++grok_wake_count_;
    if (grok_wake_results_.size() < kWakeMaxLines) {
        // Its start alone is kept, one character more than the wake shows, so that the wake says it was cut.
        grok_wake_results_.push_back(first_characters(child + ": " + finished_text(update), kWakeMaxChars + 1));
    }
    claude_hand_over_ms_ = claude_fed_ms_;
}

std::string HarnessAdapter::take_grok_wake() {
    claude_hand_over_ms_.reset();
    return wake_summary(std::exchange(grok_wake_results_, {}), std::exchange(grok_wake_count_, 0));
}

bool HarnessAdapter::grok_own_apart(const JsonValue& params) const {
    return grok_own_ids_.count(params.get_str("promptId").value_or("")) != 0 &&
           (claude_own_turn_quelled_ || claude_own_ends_ > 0 || !claude_own_turn_lines_.empty());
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

    if (claude_own_turn_quelled_) {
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
    const bool begins = !running.empty() && grok_seen_ids_.count(running) == 0 &&
                        (active_turn == 0 || running.rfind(kResultPrompt, 0) == 0);
    const bool new_prompt = !running.empty() && grok_seen_ids_.insert(running).second;
    if (begins || holding) {
        // The end of another prompt than the held one is the open turn's own.
        if (!begins && !prompt.empty() && grok_own_ids_.count(prompt) == 0) return false;
        if (claude_own_turn_lines_.size() >= kMaxHeldLines) {
            quell_own_turn();
            if (active_turn == 0) return true;
            proto::Error error;
            error.turn = active_turn;
            error.code = proto::ErrorCode::Harness;
            error.cause = "The harness sent too many pending notifications.";
            events_out.push_back(std::move(error));
            return true;
        }
        const bool first = claude_own_turn_lines_.empty();
        if (begins) grok_own_ids_.insert(running);
        claude_own_turn_lines_.emplace_back(line);
        claude_own_result_held_ = own_end;
        if (own_end) ++claude_own_results_held_;
        // One that begins in a stopped turn is told to stop too, as the prompt behind it is (below).
        if (begins && active_turn != 0 && grok_stop_said_)
            agent_replies_.push_back(encode_stop(0, active_turn, vendor_sid_));
        if (first) {
            grok_wake_said_ = active_turn == 0;
            if (grok_wake_said_) events_out.push_back(proto::Wake{take_grok_wake()});
        }
        return true;
    }

    if (method == kQueueChanged) {
        // The held turn's first line, replayed; or the open turn's prompt begins. A cancel ends only what runs when it
        // comes (drivers/rpc/fixtures/grok-1.0.92-goal-pause.json), so one that began after the stop is told again.
        if (new_prompt && active_turn != 0 && grok_stop_said_)
            agent_replies_.push_back(encode_stop(0, active_turn, vendor_sid_));
        return true;
    }
    if (own_end) {
        grok_own_ids_.erase(prompt);
        (void)seal_text_block(active_turn, events_out);
        if (active_turn == 0) return true;
        if (claude_own_ends_ > 0) {
            // It ended inside the turn that crossed it: after the last, Grok is given that turn's prompt.
            if (--claude_own_ends_ == 0) claude_prompt_waits_ = false;
            grok_used_up_.reset();  // answered: the credits are back
            proto::Usage used;
            if (const JsonValue* usage = update->get("usage"); usage && acp_prompt_usage(*usage, used)) {
                proto::MeterUpdate meter;
                meter.usage = used;
                meter.prompt_ended = true;
                events_out.push_back(std::move(meter));
            }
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
    proto::Usage used;
    const JsonValue* counts = update.get("usage");
    const bool counted = counts && counts->is_object() && acp_prompt_usage(*counts, used);
    if (auto refused = std::exchange(grok_completion_refusal_, std::nullopt)) {
        // Its completion said the account is out or throttled (v1 acp_update, which reads an adopted turn's too).
        if (counted) {
            proto::MeterUpdate meter;
            meter.usage = used;
            meter.prompt_ended = true;
            events_out.push_back(std::move(meter));
        }
        refused->turn = active_turn;
        if (!hold_grok_refusal(*refused, nullptr, claude_fed_ms_)) events_out.push_back(std::move(*refused));
        return;
    }
    grok_used_up_.reset();  // answered: the credits are back
    proto::Done done;
    done.turn = active_turn;
    done.outcome = update.get_str("stop_reason") == "cancelled" ? proto::Outcome::Stopped : proto::Outcome::Ok;
    if (counted) done.usage = used;
    events_out.push_back(std::move(done));
}

void HarnessAdapter::grok_after_line(bool answers_prompt, std::uint64_t active_turn,
                                     std::vector<proto::DriverMessage>& events_out) {
    bool over = active_turn == 0;
    for (const auto& m : events_out) {
        if (const auto* done = std::get_if<proto::Done>(&m)) over = over || done->turn == active_turn;
        if (const auto* error = std::get_if<proto::Error>(&m); error && active_turn != 0 && error->turn == active_turn) {
            over = true;
            // Failed by something other than its prompt's answer: Grok still runs that prompt, or the turn of its own.
            if (!answers_prompt) host_spent_ = true;
        }
    }
    // Grok began its own turn before the open one's answer was read: it is the wake's as soon as that one is over.
    if (!over || host_spent_ || claude_own_turn_lines_.empty() || grok_wake_said_) return;
    grok_wake_said_ = true;
    events_out.push_back(proto::Wake{take_grok_wake()});
}

void HarnessAdapter::end_dropped_turn_wait(std::uint64_t active_turn, std::uint64_t now_ms,
                                           std::vector<proto::DriverMessage>& events_out) {
    // The open turn waits only so long for the end of an own turn that was dropped and told to stop. Its prompt is then
    // written: Grok queues prompts itself, so the worst of it is that it is answered after that turn. A turn stopped
    // before its prompt was written has nothing to wait for, and ends.
    const bool dropped = claude_own_turn_quelled_ && (claude_prompt_waits_ || claude_quelled_ends_turn_);
    if (active_turn == 0 || !(dropped || grok_stopped_unsent_)) {
        grok_waits_since_ms_.reset();
        return;
    }
    if (!grok_waits_since_ms_ || now_ms < *grok_waits_since_ms_) grok_waits_since_ms_ = now_ms;
    if (now_ms - *grok_waits_since_ms_ < kDroppedTurnWaitMs) return;
    grok_waits_since_ms_.reset();
    claude_prompt_waits_ = false;
    claude_quelled_ends_turn_ = false;
    const bool stopped = std::exchange(grok_stopped_unsent_, false);
    // One that was shown until the stop may still end: until it does, it is a dropped one like any other.
    claude_own_turn_quelled_ = stopped && !dropped;
    if (!claude_own_turn_quelled_) grok_own_ids_.clear();
    if (stopped) {
        turn_active_ = false;
        events_out.push_back(proto::Done{active_turn, proto::Outcome::Stopped, std::nullopt, std::nullopt});
    }
}

} // namespace nexus::app::drivers
