// Each scenario supplies only the harness inputs. The walk records the manager's
// state at every boundary, including the interval between a stop and its lift.
bool play_muse_results(rpc_rig::Rig& r, int scenario, const std::function<void(const char*)>& record) {
    const auto step = [&](const char* op, bool ok) {
        if (ok) record(op);
        return ok;
    };
    const auto begin = [&](int n) {
        const std::string child = std::to_string(n);
        const std::string turn = "mine-" + child;
        if (!step("submit", r.submit("PROMPT " + child, false)) || r.starts.size() < static_cast<std::size_t>(n))
            return false;
        return step("minebegins", r.say(r.start_answer(r.starts[n - 1].id, turn)) && r.say(r.started(turn)));
    };
    const auto spawn = [&](int n) {
        if (!begin(n)) return false;
        const std::string child = std::to_string(n);
        const std::string turn = "mine-" + child;
        return step("agentstarts", r.say(
            R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"root","item":{"itemId":"c)" + child +
            R"(","kind":"subagent","subagentId":"subagent-)" + child +
            R"(","revision":2,"status":"inProgress","controlStatus":"running","agentPath":"main/spark/)" + child +
            R"(","turnId":")" + turn + R"("}}})"));
    };
    const auto ready = [&](int n) {
        const std::string child = std::to_string(n);
        return step(n == 1 ? "agentends1" : "agentends2", r.say(
            R"({"jsonrpc":"2.0","method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c)" + child +
            R"(","kind":"subagent","subagentId":"subagent-)" + child +
            R"(","revision":4,"status":"inProgress","controlStatus":"resultReady","role":"spark",)" +
            R"("result":{"summary":"RESULT-)" + child + R"("},"turnId":"mine-)" + child + R"("}}})"));
    };
    const auto finish = [&](int n) {
        return step("mineends", r.say(r.completed("mine-" + std::to_string(n))) && r.poll());
    };
    const auto stop_and_lift = [&] {
        return step("stop", r.mgr->blank_slate("s").is_ok() && r.poll()) &&
               step("lift", r.mgr->end_stop_by_person("s", r.now += 10).is_ok() && r.poll());
    };
    const auto hold = [&] {
        if (!step("submit", r.submit("PROMPT 3", false)) || r.starts.size() < 3) return false;
        return step("minerefused", r.say(R"({"jsonrpc":"2.0","id":)" + r.starts[2].id +
                    R"(,"error":{"code":-32000,"message":"rate limit","data":{"resetsAt":)" +
                    std::to_string(r.now / 1000 + 100) + "}}}") && r.poll());
    };

    if (!spawn(1)) return false;
    switch (scenario) {
        case 1:
            if (!ready(1) || !finish(1) || !stop_and_lift()) return false;
            break;
        case 2:
            if (!stop_and_lift() || !ready(1) || !finish(1)) return false;
            break;
        case 3:
            if (!finish(1) || !stop_and_lift() || !ready(1)) return false;
            break;
        case 5:
            if (!finish(1) || !ready(1) || !stop_and_lift()) return false;
            break;
        case 4:
        case 6:
        case 7:
            if (!finish(1) || !stop_and_lift() || !spawn(2)) return false;
            if (scenario != 6 && !finish(2)) return false;
            if (scenario == 7 && !hold()) return false;
            if (!ready(1) || !ready(2)) return false;
            if (scenario == 6 && !finish(2)) return false;
            break;
        case 8:
        case 9:
            // Both mixed orders from the native regression: one result while
            // the fresh parent runs, the other after its completion.
            if (!finish(1) || !stop_and_lift() || !spawn(2)) return false;
            if (!ready(scenario == 8 ? 2 : 1) || !finish(2) || !ready(scenario == 8 ? 1 : 2)) return false;
            break;
        case 10:
        case 11: {
            // The same child still names mine-1. A running update on its own
            // must not release the stop, even during a fresh prompt.
            if (!step("stop", r.mgr->blank_slate("s").is_ok() && r.poll()) || !finish(1) ||
                !step("lift", r.mgr->end_stop_by_person("s", r.now += 10).is_ok() && r.poll()) || !begin(2))
                return false;
            if (scenario == 10 && !step("retask", r.say(
                R"({"jsonrpc":"2.0","method":"item/completed","params":{"sessionId":"root","item":{"itemId":"send",)"
                R"("turnId":"mine-2","revision":2,"kind":"toolCall","status":"completed","tool":"subagent_send_message",)"
                R"("callId":"call-send","args":"{\"command_id\":\"send-new\",\"subagent_id\":\"subagent-1\",)"
                R"(\"message\":\"Do the new work\"}"}}})"))) return false;
            if (!step("running", r.say(
                R"({"jsonrpc":"2.0","method":"item/updated","params":{"sessionId":"root","item":{"itemId":"c1",)"
                R"("turnId":"mine-1","revision":3,"kind":"subagent","status":"inProgress","controlStatus":"running",)"
                R"("subagentId":"subagent-1","childSessionId":"child"}}})")) || !finish(2) || !ready(1))
                return false;
            break;
        }
        default:
            return false;
    }
    return step("ownbegins", r.say(r.started("own-1")));
}
