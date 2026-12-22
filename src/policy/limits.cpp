#include "policy/limits.h"

#include <cmath>
#include <memory>
#include <string_view>

#include "pr/json.h"

namespace nexus::policy {
namespace {
PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

std::string range(std::uint64_t low, std::uint64_t high) {
    return "from " + std::to_string(low) + " to " + std::to_string(high);
}

// A whole number in [0, 2^53): what a JSON number holds exactly.
bool whole(PrJson* d, PrJsonValueIndex v, std::uint64_t& out) {
    if (prJsonKind(d, v) != PrJsonKind_Number) return false;
    const double n = prJsonNumber(d, v, -1);
    if (!(n >= 0) || n > 9007199254740991.0 || std::floor(n) != n) return false;
    out = static_cast<std::uint64_t>(n);
    return true;
}
}  // namespace

const std::vector<LimitKey>& limitKeys() {
    static const std::vector<LimitKey> keys{
        {"new_limit_ms", &ServerLimits::newLimitMs, 1000, 3600000},
        {"probe_ms", &ServerLimits::probeMs, 1000, 600000},
        {"probes_at_once", &ServerLimits::probesAtOnce, 1, 32},
        {"not_ready_recheck_ms", &ServerLimits::notReadyRecheckMs, 1000, 86400000},
        {"ready_recheck_ms", &ServerLimits::readyRecheckMs, 1000, 86400000},
        {"login_check_ms", &ServerLimits::loginCheckMs, 60000, 86400000},
        {"signin_deadline_ms", &ServerLimits::signInDeadlineMs, 10000, 3600000},
        {"signin_kill_grace_ms", &ServerLimits::signInKillGraceMs, 100, 60000},
        {"signin_helper_ms", &ServerLimits::signInHelperMs, 100, 60000},
        {"signin_replay_ms", &ServerLimits::signInReplayMs, 100, 60000},
        {"bus_delivery_timeout_ms", &ServerLimits::busDeliveryTimeoutMs, 1000, 120000},
        {"bus_retry_ms", &ServerLimits::busRetryMs, 100, 60000},
        {"bus_refused_retry_cap_ms", &ServerLimits::busRefusedRetryCapMs, 1000, 600000},
        // nova-bus's own clean exit takes up to 4 s (bus_listener.cpp): a shorter wait kills a hook still releasing.
        {"bus_release_wait_ms", &ServerLimits::busReleaseWaitMs, 4000, 60000},
        {"max_recoveries", &ServerLimits::maxRecoveries, 0, 100},
        {"recovery_window_ms", &ServerLimits::recoveryWindowMs, 1000, 86400000},
        {"max_failed_starts", &ServerLimits::maxFailedStarts, 1, 100},
        {"hello_ms", &ServerLimits::helloMs, 1000, 300000},
        {"stop_ms", &ServerLimits::stopMs, 1000, 300000},
        {"end_grace_ms", &ServerLimits::endGraceMs, 0, 60000},
        {"term_grace_ms", &ServerLimits::termGraceMs, 0, 60000},
        {"limit_refusal_grace_ms", &ServerLimits::limitRefusalGraceMs, 0, 60000},
        // Under Claude Code's own MCP limit (25,000 tokens), so no harness puts a nexus answer where the wall hides it.
        {"tool_answer_bytes", &ServerLimits::toolAnswerBytes, 4096, 98304},
        {"tool_head_bytes", &ServerLimits::toolHeadBytes, 512, 98304},
        {"tool_spill_file_bytes", &ServerLimits::toolSpillFileBytes, 65536, 1ull << 30},
        {"tool_spill_keep", &ServerLimits::toolSpillKeep, 1, 1000},
        {"child_stall_ms", &ServerLimits::childStallMs, 60000, 86400000},
        {"turn_stall_ms", &ServerLimits::turnStallMs, 60000, 86400000},
        {"turn_stall_messages", &ServerLimits::turnStallMessages, 1, 1000},
    };
    return keys;
}

bool parseServerLimits(const std::string& json, ServerLimits& out, std::string& why) {
    why.clear();
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!prJsonParse(d, pr(json), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        why = "server_limits must be an object of named whole numbers (docs/policy.md, \"Server timers and limits\")";
        return false;
    }
    ServerLimits next;
    for (auto i = prJsonFirst(d, 0); i != kPrJsonMissing; i = prJsonAfter(d, 0, i)) {
        const auto name = prJsonString(d, i);
        const std::string key(name.data, name.size);
        bool known = key == kBackoffKey;
        for (const auto& k : limitKeys()) known = known || key == k.name;
        if (!known) {
            why = "server_limits has the key \"" + key + "\", which this build does not know (docs/policy.md lists them)";
            return false;
        }
    }
    for (const auto& k : limitKeys()) {
        const auto v = prJsonMember(d, 0, pr(k.name));
        if (v == kPrJsonMissing) continue;
        std::uint64_t n = 0;
        if (!whole(d, v, n)) {
            why = std::string("server_limits \"") + k.name + "\" must be a whole number " + range(k.low, k.high);
            return false;
        }
        if (n < k.low || n > k.high) {
            why = std::string("server_limits \"") + k.name + "\" is " + std::to_string(n) + ", outside " +
                range(k.low, k.high) + "; it is refused, not clamped";
            return false;
        }
        next.*(k.field) = n;
    }
    const auto list = prJsonMember(d, 0, pr(kBackoffKey));
    if (list != kPrJsonMissing) {
        const std::string what = std::string("server_limits \"") + kBackoffKey + "\"";
        if (prJsonKind(d, list) != PrJsonKind_Array || prJsonCount(d, list) == 0 || prJsonCount(d, list) > kBackoffMaxLength) {
            why = what + " must be a list of 1 to " + std::to_string(kBackoffMaxLength) + " whole numbers of milliseconds";
            return false;
        }
        next.recoveryBackoffMs.clear();
        for (std::uint32_t i = 0; i < prJsonCount(d, list); ++i) {
            std::uint64_t n = 0;
            if (!whole(d, prJsonElement(d, list, i), n) || n > kBackoffMaxMs) {
                why = what + " holds an entry that is not a whole number " + range(0, kBackoffMaxMs) +
                    "; it is refused, not clamped";
                return false;
            }
            next.recoveryBackoffMs.push_back(n);
        }
    }
    if (next.toolHeadBytes > next.toolAnswerBytes) {
        why = "server_limits \"tool_head_bytes\" is " + std::to_string(next.toolHeadBytes) + ", more than " +
            "\"tool_answer_bytes\" (" + std::to_string(next.toolAnswerBytes) + "): the head of a large answer must fit "
            "in one answer; it is refused, not clamped";
        return false;
    }
    out = std::move(next);
    return true;
}

std::string toolAnswerEnv(const ServerLimits& l) {
    return "answer=" + std::to_string(l.toolAnswerBytes) + ",head=" + std::to_string(l.toolHeadBytes) +
        ",file=" + std::to_string(l.toolSpillFileBytes) + ",keep=" + std::to_string(l.toolSpillKeep);
}

bool LimitsSource::reload(std::string& why, bool& changed) {
    changed = false;
    why.clear();
    std::string answer = read_ ? read_(why) : std::string("{}");
    ServerLimits next;
    if (!why.empty() || !parseServerLimits(answer, next, why)) {
        if (why.empty()) why = "the server policy gave no answer for server_limits";
        if (say_ && why != lastWhy_) say_(why);
        lastWhy_ = why;
        return false;
    }
    lastWhy_.clear();
    if (!(next == limits_)) {
        limits_ = std::move(next);
        ++generation_;
        changed = true;
    }
    return true;
}

const ServerLimits& LimitsSource::get(std::uint64_t now) {
    if (!tried_ || now >= nextAt_) {
        tried_ = true;
        std::string why;
        bool changed = false;
        reload(why, changed);
        nextAt_ = now + rereadMs_;
    }
    return limits_;
}

}  // namespace nexus::policy
