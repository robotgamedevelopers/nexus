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
    prompt(a, "FIRST_PROMPT");
    prompt(b, "OTHER_TAB");
    settle();
    record("reply");
    // Production seat binding and JSON-RPC dispatch. The wire transport and
    // all executables behind the broker are test doubles.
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
    settle();
    // Refusal of a perfectly ordinary sentence must not mask the independent
    // notice checks. Use another message with a separate ID as a control.
    const S prose = R"day(I checked the report. Source: "if (ready) report(42);" Done.)day";
    try {
        day_timer(server, id(a), "DAY_NOTE " + day_words());
    } catch (const std::exception &e) {
        std::cerr << "BAD " << a << " timer/prose " << e.what() << std::endl;
        ++errors;
    }
    settle(2000);
    record("note");
    day_timer(server, id(a), "DAY_TIMER " + prose);
    settle(2000);
    check(a, "timer", [&] { return idle(a) && writes(a, "DAY_TIMER"); });
    record("timer");
    const auto target = "nexus-ai-" + a + "-" + std::to_string(id(a));
    day_mail(server, "ai-" + b, target, "DAY_PEER " + prose);
    settle();
    check(a, "peer", [&] { return idle(a) && writes(a, "DAY_PEER"); });
    record("peer");
    for (int i = 1; i <= 3; ++i)
        day_mail(server, "ai-" + b, "ai-" + a, "DAY_BATCH_" + std::to_string(i) + " " + prose);
    settle();
    check(a, "batch", [&] { return idle(a) && writes(a, "DAY_BATCH_3"); });
    record("batch");
    auto command = [&](const S &cmd, const S &stage) {
        try {
            send(a, cmd);
            settle(3000);
            check(a, stage, [&] { return idle(a); });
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
    command("/restart", "restart");
    command("/goal DAY_GOAL", "goal");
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
    send(a, "AFTER_CHILD");
    settle();
    check(a, "returned", [&] { return idle(a) && writes(a, "AFTER_CHILD"); });
    record("ended");
    return errors ? 1 : 0;
}
