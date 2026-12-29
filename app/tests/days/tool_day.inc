{
    auto settle = [&](unsigned ms = 1200) {
        advance(ms);
        for (int i = 0; i < 32; ++i) {
            advance(5);
            usleep(2000);
        }
    };
    auto record = [&](const S &stage) {
        write_fixture(state / ("wire-" + stage), io(a));
        write_fixture(state / ("view-" + stage), view(a));
    };
    cfg.window_painter = window_prax::make_prax_painter();
    reopen();
    // Synthetic value in this run's throwaway store only. The stand-in runner
    // returns a fixed sentence without executing a program or reading its env.
    vault::PqIdentity fixture;
    require(server.vault().load_local_identity("server", fixture).ok(), "fixture identity");
    require(server.vault().accept_secret("server", "GH_TOKEN",
        vault::SecretBytes(std::string_view("made-up-tool-day-value")), fixture).ok(), "fixture value");
    std::ofstream(state / "sender") << id(b);
    prompt(a, "FIRST_PROMPT");
    prompt(b, "OTHER_TAB");
    settle();
    record("reply");
    // Production seat binding and JSON-RPC dispatch. The wire transport and
    // all executables behind the broker are test doubles.
    hold(a, "CHECK_TOOLS");
    std::ifstream requests(state / "requests");
    std::ofstream answers(state / "answers");
    S line;
    while (std::getline(requests, line)) {
        auto pending = std::make_shared<std::promise<S>>();
        auto result = pending->get_future();
        auto now = server.seat_endpoints()->send_virtual_request(std::to_string(id(a)), false, line,
            [pending](S answer) { pending->set_value(std::move(answer)); });
        if (now.empty()) {
            for (int i = 0; i < 600; ++i) {
                server.drain_async_completions();
                if (result.wait_for(std::chrono::milliseconds(2)) == std::future_status::ready) {
                    now = result.get();
                    break;
                }
                win->pump(1);
            }
        }
        answers << (now.empty() ? "null" : now) << std::endl;
    }
    finish(a);
    settle();
    write_fixture(state / "recipient", io(b));
    // Refusal of a perfectly ordinary sentence must not mask the independent
    // notice checks. Use another message with a separate ID as a control.
    const S prose = R"day(I checked the report. Source: "if (ready) report(42);" Done.)day";
    try {
        day_timer(server, id(a), "DAY_NOTE " + day_words());
    } catch (const std::exception &e) {
        std::cerr << "BAD " << a << " timer/prose " << e.what() << std::endl;
    }
    settle(2000);
    record("note");
    day_timer(server, id(a), "DAY_TIMER " + prose);
    settle(2000);
    check(a, "timer", [&] { return idle(a) && writes(a, "DAY_TIMER"); });
    record("timer");
    bus::ScheduleRequest timer;
    timer.from_session = id(a);
    timer.subject = "Check notes";
    timer.body = "DAY_REPEAT " + prose;
    timer.every = "5m";
    timer.key = "notes";
    const auto scheduled = server.bus().schedule(timer);
    require(scheduled.status.ok, "set repeating timer");
    settle(300000);
    check(a, "repeat", [&] { return idle(a) && writes(a, "DAY_REPEAT"); });
    require(server.bus().cancel_wake("ai-" + a, scheduled.id).ok, "cancel repeating timer");
    record("repeat");
    const auto target = "nexus-ai-" + a + "-" + std::to_string(id(a));
    day_mail(server, "ai-" + b, target, "DAY_PEER " + prose);
    settle();
    check(a, "peer", [&] { return idle(a) && writes(a, "DAY_PEER"); });
    record("peer");
    // A send dispatches immediately when the seat is free. Stage all three
    // behind the same bus hold, then release them together at an idle seat.
    require(server.bus().hold_for_person("ai-" + a).ok, "defer dispatch");
    for (int i = 1; i <= 3; ++i)
        day_mail(server, "ai-" + b, "ai-" + a, "DAY_BATCH_" + std::to_string(i) + " " + prose);
    for (int i = 1; i <= 3; ++i)
        require(!writes(a, "DAY_BATCH_" + std::to_string(i)), "batch still waiting");
    require(server.bus().prompted_by_person("ai-" + a).ok, "release dispatch");
    settle();
    check(a, "batch", [&] { return idle(a) && writes(a, "DAY_BATCH_3"); });
    record("batch");
    auto command = [&](const S &cmd, const S &stage) {
        try {
            if (stage == "account") {
                // Account choice is a window action, not a raw slash prompt.
                win->select(win->tab("ai-" + a));
                nexus::core::interface::Input input;
                input.kind = nexus::core::interface::InputKind::text;
                input.text = cmd;
                win->window().route_input(input);
                nexus::core::interface::Input enter;
                enter.kind = nexus::core::interface::InputKind::key_down;
                enter.key_sym = 13;
                send_with_enter(win->window(), enter);
                win->pump(2);
            } else {
                send(a, cmd);
            }
            settle(3000);
            check(a, stage, [&] { return idle(a); });
            if (stage == "account")
                check(a, "changed", [&] { return snap(a) && snap(a)->config.account == "alt" + a; });
            if (stage != "goal") {
                send(a, "AFTER_" + stage);
                settle();
                check(a, "next_" + stage, [&] { return idle(a) && writes(a, "AFTER_" + stage); });
            }
        } catch (const std::exception &e) {
            std::cerr << "EXCEPTION " << stage << " " << e.what() << std::endl;
            ++errors;
        }
        record(stage);
    };
    command("/compact", "compact");
    command("/account alt" + a, "account");
    // v2's driver restart and the window-only restart of v1 are distinct.
    const auto pid = [&] { return server.drivers().driver_pid(std::to_string(id(a))); };
    const auto old_driver = pid();
    command("/restart", "restart");
    check(a, "new_process", [&] { return pid() > 0 && pid() != old_driver; });
    const auto replacement = pid();
    reopen();
    settle();
    check(a, "window_reconnect", [&] {
        return pid() == replacement && writes(a, "AFTER_restart") == 1 &&
               view(a).find("AFTER_restart") != S::npos;
    });
    command("/goal DAY_GOAL", "goal");
    check(a, "goal_recorded", [&] {
        auto goal = sync::read_replicated_session_goal(*win->window_sync(), id(a));
        return goal && goal->goal == "DAY_GOAL";
    });
    settle(301000);
    record("later");
    send(a, "/stop");
    settle();
    hold(a, "DAY_PARENT");
    touch(a, "delegate");
    check(a, "child", [&] { return snap(a) && snap(a)->child_count == 1; });
    record("child");
    win.reset();
    server.stop();
    fs::remove(flag(a, "hold"));
    clock.advance(10000);
    require(server.open().ok(), "cold reopen");
    win = std::make_unique<Desktop>(server, cfg);
    settle(10000);
    check(a, "continue_after_restart", [&] {
        return idle(a) && writes(a, "The session was interrupted. Please continue") == 1;
    });
    record("recovery");
    send(a, "AFTER_CHILD");
    settle();
    check(a, "returned", [&] { return idle(a) && writes(a, "AFTER_CHILD"); });
    record("ended");
    std::cerr << "FLOW " << a << " errors=" << errors << std::endl;
    return errors ? 1 : 0;
}
