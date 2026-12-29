// Each seat has a fresh store, then a separate process reopens that store.
const S seat = seed == 401 ? "grok" : "antigravity";
const S base_model = seed == 401 ? "grok-4.7" : "gemini-4-carbon";
const S alternate = seed == 401 ? "grok-4.7-build-fast" : "gemini-4-hydrogen";
auto pid = [&] { return server.drivers().driver_pid(std::to_string(id(seat))); };
auto chosen = [&](const S &model, const S &effort) {
    auto s = snap(seat);
    return s && s->config.model == model && s->config.effort == effort;
};
auto actual = [&](const S &token, const S &model, const S &effort) {
    check(seat, "wire_" + token, [&] {
        std::istringstream stream(io(seat));
        S prev, line;
        while (std::getline(stream, line)) {
            if (line.find(token) != S::npos)
                return prev == "EFFECTIVE " + model + " " + effort &&
                       line.find("session/prompt") != S::npos && writes(seat, token) == 1;
            prev = line;
        }
        return false;
    });
};
auto turn_on = [&](const S &token, const S &model, const S &effort) {
    advance(2000);
    prompt(seat, token);
    actual(token, model, effort);
};
const auto sid_path = flag(seat, "original");
if (!after) {
    std::ofstream(sid_path) << id(seat);
    turn_on("ACP_FIRST", base_model, "high");
    send(seat, "/model " + alternate);
    check(seat, "idle_model", [&] { return snap(seat) && snap(seat)->config.model == alternate; });
    turn_on("ACP_IDLE_MODEL", alternate, "high");
    send(seat, "/effort low");
    check(seat, "idle_effort", [&] { return chosen(alternate, "low"); });
    turn_on("ACP_IDLE_EFFORT", alternate, "low");
    advance(2000);
    hold(seat, "ACP_HELD");
    actual("ACP_HELD", alternate, "low");
    require(snap(seat) != nullptr, "held session");
    const auto running = snap(seat)->open_turn;
    const auto original = pid();
    const auto sets = writes(seat, "SET ");
    auto uninterrupted = [&] {
        return running && snap(seat) && snap(seat)->open_turn == running && pid() == original &&
               sets == writes(seat, "SET ");
    };
    send(seat, "/model " + base_model);
    // v1.0.80 src/sync/hub.cpp:3132 clears the effort when the model changes.
    check(seat, "mid_model", [&] { return uninterrupted() && chosen(base_model, ""); });
    send(seat, "/effort medium");
    advance(1500);
    check(seat, "mid_effort", [&] { return uninterrupted() && chosen(base_model, "medium"); });
    finish(seat);
    turn_on("ACP_NEXT", base_model, "medium");
    send(seat, "/model " + alternate);
    check(seat, "different_model_clears_effort", [&] { return chosen(alternate, ""); });
    turn_on("ACP_DEFAULT_EFFORT", alternate, "high");
    send(seat, "/effort medium");
    send(seat, "/model " + alternate);
    check(seat, "same_model_keeps_effort", [&] { return chosen(alternate, "medium"); });
    turn_on("ACP_KEEP_EFFORT", alternate, "medium");
    const auto old = pid();
    send(seat, "/restart");
    advance(1500);
    check(seat, "restart", [&] {
        return pid() > 0 && pid() != old && idle(seat) && snap(seat)->await_person &&
               view(seat).find("ready for your next prompt") != S::npos && chosen(alternate, "medium");
    });
    turn_on("ACP_RESTARTED", alternate, "medium");
    // Persist an unused choice before quitting.
    send(seat, "/effort low");
    check(seat, "before_quit", [&] { return chosen(alternate, "low"); });
} else {
    check(seat, "restored", [&] {
        return contents(sid_path) == std::to_string(id(seat)) && chosen(alternate, "low") && idle(seat);
    });
    turn_on("ACP_REOPENED", alternate, "low");
    reopen();
    advance(3000);
    check(seat, "no_replay", [&] {
        return chosen(alternate, "low") && idle(seat) && writes(seat, "EFFECTIVE ") == 9 &&
               writes(seat, "ACP_HELD") == 1 && writes(seat, "ACP_REOPENED") == 1;
    });
}
win.reset();
server.stop();
std::cerr << "ACP " << seat << (after ? " reopened" : " day") << " errors=" << errors << std::endl;
return errors ? 1 : 0;
