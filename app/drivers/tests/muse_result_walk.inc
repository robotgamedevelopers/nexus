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
        bool sent = r.submit("PROMPT " + child, false);
        for (int i = 0; sent && i < 12 && r.snap().open_turn == 0; ++i) sent = r.poll();    // a fresh host starts first
        if (!step("submit", sent) || r.starts.size() < static_cast<std::size_t>(n)) return false;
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
    // The stop ends the host with the turn, or at rest.
    if (scenario == 1 && (!ready(1) || !finish(1) || !stop_and_lift())) return false;
    if (scenario == 2 && (!stop_and_lift() || !ready(1) || !finish(1))) return false;
    if (scenario >= 3 && (!finish(1) || !stop_and_lift())) return false;
    if (scenario < 1 || scenario > 5 || r.mgr->driver_pid("s") > 0 || !spawn(2)) return false;
    if (scenario == 5 && !ready(2)) return false;
    if (!finish(2) || (scenario == 4 && !hold()) || (scenario != 5 && !ready(2))) return false;
    return step("ownbegins", r.say(r.started("own-1")));
}
