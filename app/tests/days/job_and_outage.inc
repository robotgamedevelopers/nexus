// v1.0.80 Drivers::waitingInSession -> Hub::setWaiting -> refresh -> friends.
// One server, two real window engines. Each sees the same cursors. Friend
// changes ride on the next request and cannot start one on their own.
void job_and_outage(Day& d) {
    using Look = sync::CursorLook;
    namespace nc = engine::notice_channel;
    auto config = d.config;
    config.sync_client_id = "friend-window-b";
    config.roster_selection_path = (d.dir.path / "selection-b.bin").string();
    sync::MemoryChannelPair link;
    std::uint64_t name = 0;
    require(d.server->attach_window(link.server_side(), name).ok(), "second link");
    struct Detach {
        engine::UnifiedServerEngine& server;
        std::uint64_t name;
        ~Detach() { server.detach_window(name); }
    } guard{*d.server, name};
    engine::UnifiedWindowEngine other(config);
    require(other.open(&link.window_side()).ok(), "open second window");
    std::vector<std::uint8_t> rgba;
    std::uint64_t frame = 0;
    auto together = [&] {
        for (int i = 0; i < 12; ++i) {
            d.win->turn();
            auto* remote = d.server->window_sync(name);
            require(remote && remote->tick().is_ok(), "second link serving");
            require(other.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                              "", ++frame, 640, 360, rgba, 1.0f, nullptr, true).ok(), "second frame");
        }
        require(other.window_sync()->ready() && d.win->window_sync()->ready(), "both windows live");
    };
    together();
    const auto alpha = d.id("alpha"), beta = d.id("beta");
    other.show_session(beta);
    unsigned failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::cerr << (ok ? "PASS " : "FAIL ") << what << '\n';
        if (!ok) ++failures;
    };
    auto looks = [&](Look a, Look b) {
        together();
        for (auto* w : {&d.win->window(), &other}) {
            auto x = w->shell().cursor_for_session(alpha).state().look;
            auto y = w->shell().cursor_for_session(beta).state().look;
            std::cerr << "CURSORS " << sync::cursor_look_name(x) << ' ' << sync::cursor_look_name(y) << '\n';
            check(x == a && y == b, "both cursors");
        }
    };
    auto one = [](const Text& line, const Text& token) {
        return has(line, token) && line.find(token) == line.rfind(token);
    };
    auto news = [&](const Text& token, const Text& words) {
        d.send("alpha", token);
        std::cerr << "RIDER " << d.prompts.back() << '\n';
        check(one(d.prompts.back(), heading) && one(d.prompts.back(), words), "friend news once on the prompt");
        check(!has(day_view(*d.win, alpha), heading), "friend news private to driver");
    };
    auto alpha_is = [&](const Text& expected, const Text& pip) {
        const auto report = d.server->who("beta", "alpha");
        std::cerr << "WHO " << report << '\n';
        check(has(report, expected) && has(report, pip), "who agrees with the waiting cursor");
    };

    d.send("alpha", "READY_ALPHA");
    d.send("beta", "HOLD_BETA", true);
    require(has(d.status(R"({"action":"declare","what":"waiting for the compiler"})", "nexus_own"),
                "Declared own-1"), "one declaration");
    d.tick(2000);
    looks(Look::Pulse, Look::Pulse);
    alpha_is("alpha\tworking\tpips 1", "pip blue");
    d.host.inject_exit("beta", 9);
    require(d.win->pump_until([&] { return !d.busy("beta"); }), "beta's failed turn ended");
    d.tick(1200);  // After the friend reading, before the five-second automatic recovery.
    looks(Look::Pulse, Look::Red);
    check(has(d.who(), "beta\toffline\tdriver down"), "who sees beta down");
    check(d.prompts.size() == 2, "going offline starts no turn");
    news("READ_DOWN", "Beta offline (driver down)");
    // A friend's outage alone is no return for alpha (v1 Hub::returnSummary,
    // hub.cpp:6272). It gets one friend update, even on two turns before
    // beta recovers. The clock advances 1200 + 1500 + 1500 ms since exit.
    d.send("alpha", "STILL_DOWN");
    std::cerr << "FOLLOWUP " << d.prompts.back() << '\n';
    check(!has(d.prompts.back(), "Beta offline"), "no repeated outage while beta stays down");
    require(has(d.who(), "beta\toffline"), "the second reading precedes recovery");
    d.send("beta", "BACK_BETA");
    d.tick(2000);
    d.tick();
    looks(Look::Pulse, Look::Grey);
    check(has(d.who(), "beta\tidle"), "who sees beta back");
    check(d.prompts.size() == 5, "coming back starts no extra turn");
    news("READ_UP", "Beta is back online.");
    require(has(d.status(R"({"action":"release","id":"own-1"})", "nexus_own"), "Released own-1"), "released");
    d.tick(2000);
    looks(Look::Grey, Look::Grey);
    alpha_is("alpha\tidle\tpips 0", "pip grey");
    d.send("alpha", "NEXT_ALPHA");
    check(!has(d.prompts.back(), "Beta offline") && !has(d.prompts.back(), "back online"), "no repeat");
    d.tick(90000);
    together();
    for (auto* w : {&d.win->window(), &other}) {
        unsigned posted = 0;
        for (const auto& channel : w->notices().take()) {
            nc::Notice n;
            require(nc::decode(channel, n), "read notice");
            std::cerr << "NOTICE " << n.session << ' ' << n.withdraw << ' ' << n.title << ' ' << n.body << '\n';
            if (!n.withdraw) {
                ++posted;
                check(n.session == beta && n.title == "Beta has a question" && n.body == "Shall I continue?",
                      "only beta's question needs attention");
            }
        }
        check(posted == 1, "one question notification in this window");
    }
    check(d.prompts.size() == 7 && !d.busy("alpha") && !d.busy("beta"), "seven requests, no automatic extras");
    require(failures == 0, "job and outage checks");
}
