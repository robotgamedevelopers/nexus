// A fresh desktop and store per scenario, with a second process after each cut.
using Wait = drivers::SessionSnapshot::Limit::Waits;
const S who = "claude";
const S sid = std::to_string(id(who));
const S word = (seed == 101 ? "FIRST_LIMIT" : "WORK_LIMIT") + suffix;
const S other = "SECOND_TAB" + suffix;
const S retry = "Continue the unfinished request below";
auto current = [&] { return snap(who); };
const bool back_to_default = seed == 131 || seed == 132;
const bool fable = back_to_default || seed == 108 || seed == 109 || seed == 115 || seed == 117 || seed == 119 || seed == 121 || seed == 123;
const bool single = seed == 103 || seed == 104 || seed == 111;
const bool stop = seed == 104;
const bool two = seed == 105;
const bool typed = seed == 106 || seed == 107 || seed == 109 || seed == 110 || seed == 111;
const bool probe = seed >= 200;
const S packet = R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":")" +
                 S(fable ? "seven_day_fable" : "five_hour") +
                 R"(","resetsAt":1700003600}})" "\n" +
                 R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached","session_id":"day-claude-claude"})" "\n";
auto trace = [&](S where) {
    auto s = current();
    std::cerr << "REPORT " << seed << " " << where << " account=" << s->config.account
              << " pinned=" << s->account_pinned << " model=" << s->config.model << " open=" << s->open_turn << " queue=" << s->queue.size()
              << " wait=" << static_cast<int>(s->limit.waits) << " out=" << s->credits.out()
              << " writes=" << writes(who, word) << " retries=" << writes(who, retry)
              << " continue=" << writes(who, "Please continue") << " shown=" << copies(view(who), word) << std::endl;
    show(who);
};
auto pulse = [&](unsigned n) {
    while (n--) { advance(50); usleep(2000); }
};
S second;
if (!after) {
    if (fable) {
        auto config = current()->config;
        config.model = "fable";
        require(server.drivers().create_or_update_session(config).is_ok(), "fable fixture");
    }
    if (seed == 112) {
        win.reset();
        require(server.store().transact([](store::Transaction &tx) {
            return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{1});
        }).is_ok(), "import hold");
        server.stop();
        require(server.open().ok() && server.import_held(), "reopen held");
        win = std::make_unique<Desktop>(server, cfg);
        const Lines requests{"FIRST_WAIT", "SECOND_WAIT", "THIRD_WAIT"};
        for (const auto &text : requests) {
            send(who, text);
            advance(250);
        }
        auto verify = [&] {
            auto held = win->window_sync()->get(sync::kKindSessionPromptQueue, sid);
            Lines texts;
            return held && sync::decode_session_prompt_queue(held->value, texts) && texts == requests &&
                   !current()->driver_alive && !writes(who, "WAIT");
        };
        check(who, "three_held", verify);
        win.reset();
        server.stop();
        require(server.open().ok() && server.import_held(), "still held");
        win = std::make_unique<Desktop>(server, cfg);
        check(who, "three_after_reopen", verify);
        write_fixture(state / engine::kImportGoFile, "");
        advance(1200);
        check(who, "three_delivered", [&] {
            const auto wire = io(who);
            return !server.import_held() && idle(who) &&
                   wire.find(requests[0]) < wire.find(requests[1]) && wire.find(requests[1]) < wire.find(requests[2]) &&
                   std::all_of(requests.begin(), requests.end(), [&](const S &w) {
                       return writes(who, w) == 1 && copies(view(who), w) == 1;
                   });
        });
        trace("lifted");
        std::cerr << "END 112 errors=" << errors << " steps=0" << std::endl;
        return errors ? 1 : 0;
    }
    if (seed != 101 && !probe) prompt(who, "INTRO" + suffix);
    if (two) {
        std::uint64_t next = 0;
        require(server.bus().open_session("ai-claude", next, {}, "local", true).ok, "sibling");
        auto config = current()->config;
        second = config.session_id = std::to_string(next);
        require(server.drivers().create_or_update_session(config).is_ok(), "sibling driver");
        require(second != sid, "distinct sessions");
    }
    if (seed == 101) {
        write_fixture(flag(who, "packet"), packet);
        touch(who, "immediate");
        send(who, word);
    } else {
        hold(who, word);
        check(who, "streaming", [&] {
            const S v = view(who);
            return v.find(word) != S::npos && v.find("is in progress", v.find(word)) != S::npos;
        });
        if (two) {
            require(server.drivers().submit_prompt(second, other, nullptr, false, clock.now_ms()).is_ok(), "second submit");
            check(who, "both_open", [&] {
                return current()->open_turn && server.drivers().session(second)->open_turn && writes(who, other) == 1;
            });
        }
        if (probe) {
            write_fixture(state / "seq", std::to_string(server.store().seq()));
        }
    }
}
unsigned step = 0;
auto watch = server.store().watch({"driver_session", sid}, [&](const store::WatchBatch &batch) {
    for (const auto &ev : batch.events) {
        drivers::SessionSnapshot s;
        if (ev.key != sid || !drivers::decode_session_record(ev.value, s).is_ok()) continue;
        ++step;
        std::cerr << "MOVE " << step << " " << s.config.account << " wait=" << static_cast<int>(s.limit.waits)
                  << " pinned=" << s.account_pinned << " next=" << bool(s.next_account) << " turn=" << s.open_turn << " q=" << s.queue.size() << std::endl;
        if (!after && probe && seed == 200 + step) std::raise(SIGKILL);
    }
});
if (!after && seed != 101) {
    if (seed >= 118 && seed <= 130) {
#include "timing.inc"
    }
    auto refuse = [&](const S &target) {
        auto pid = server.drivers().driver_pid(target);
        require(pid > 0, "active mock");
        auto path = flag(who, "limit-" + std::to_string(pid));
        write_fixture(path.string() + ".tmp", packet);
        fs::rename(path.string() + ".tmp", path);
    };
    if (back_to_default) {
        const auto turn = current()->open_turn;
        require(turn && current()->config.model == "fable", "Fable running");
        // The empty model is the harness default. With no catalog also
        // exercise typing the literal name, separately from that setting.
        if (seed == 131)
            require(win->window().send_session_action(sync::kCmdSessionSetModel, id(who), "").is_ok(),
                    "send empty model");
        else
            send(who, "/model default");
        require(win->pump_until([&] {
            return current()->open_turn == turn && (current()->config.model.empty() ||
                   (seed == 132 && current()->config.model == "default"));
        }), "default accepted while the Fable reply is open");
        trace("during_reply");
    }
    if (seed >= 113 && seed <= 117) {
        send(who, seed == 113 ? "/account claude-fixture" :
                  seed == 116 ? "/account altclaude" : seed == 117 ? "/model opus high" : "/model sonnet high");
        check(who, "command_during_reply", [&] {
            return current()->open_turn &&
                   (seed == 113 || seed == 116 ? current()->account_pinned :
                    current()->config.model.find(seed == 117 ? "opus" : "sonnet") != S::npos);
        });
        trace("during_reply");
    }
    fs::remove(flag(who, "hold"));
    refuse(sid);
    if (two) refuse(second);
    if (typed || two) {
        // Deliver the terminal events together before the next engine choice.
        for (unsigned i = 0; i < 400; ++i) {
            if (current()->open_turn) (void)server.drivers().poll_session(sid, 0, clock.now_ms());
            if (two && server.drivers().session(second)->open_turn)
                (void)server.drivers().poll_session(second, 0, clock.now_ms());
            if (!current()->open_turn && (!two || !server.drivers().session(second)->open_turn)) break;
            usleep(1000);
        }
        trace("choosing");
        require(current()->limit.chooses(), "waiting for the choice");
        if (typed) {
            const S cmd = seed == 106 ? "/account altclaude" : seed == 110 ? "/account claude-fixture" : "/model sonnet high";
            // The view is already on this tab. Avoid a selection pump that would
            // finish the move before the keystrokes reached the window.
            namespace ci = nexus::core::interface;
            ci::Input input;
            input.kind = ci::InputKind::text;
            input.text = cmd;
            win->window().route_input(input);
            ci::Input enter;
            enter.kind = ci::InputKind::key_down;
            enter.key_sym = 13;
            send_with_enter(win->window(), enter);
            require(win->window_sync()->tick().is_ok(), "push typed command");
            win->pump(3);
            trace("typed");
        }
    }
}
pulse(36);
if (after) {
    advance(6000);
    pulse(32);
}
trace("settled");
if (single) {
    check(who, "waiting", [&] { return current()->limit.waits == Wait::Left && current()->queue.size() == 1 &&
                                             !current()->open_turn && writes(who, word) == 1; });
    if (stop) send(who, "/stop");
    advance(3601000);
    pulse(32);
    trace("reset");
    check(who, "at_reset", [&] { return idle(who) && writes(who, word) == (stop ? 1U : 2U) &&
                                         (!stop || server.bus().stopped("ai-claude")); });
} else if (seed == 110 || seed == 113) {
    check(who, "manual_pin", [&] { return current()->config.account == "claude-fixture" && current()->account_pinned; });
} else if (after) {
    check(who, "resume_after_kill", [&] { return idle(who) && writes(who, retry) <= 1 &&
            (writes(who, retry) + writes(who, "Please continue") >= 1) && copies(view(who), word) == 1; });
} else {
    check(who, "moved", [&] { return current()->config.account == (fable ? "claude-fixture" : "altclaude") &&
                                        idle(who) && writes(who, word) == 2 && copies(view(who), word) == 1; });
    if (seed == 106 || seed == 116) check(who, "named_backup", [&] { return current()->account_pinned; });
    if (two) {
        const auto *s = server.drivers().session(second);
        check(who, "both_retried", [&] { return s && s->config.account == "altclaude" && !s->open_turn &&
                                                  writes(who, other) == 2 && writes(who, retry) == 2; });
    }
    if (seed == 107 || seed == 109 || seed == 114 || seed == 115)
        check(who, "typed_model", [&] { return current()->config.model.find("sonnet") != S::npos; });
    if (seed == 117) check(who, "chosen_opus", [&] { return current()->config.model == "opus"; });
    if (back_to_default) {
        const auto wire = io(who);
        const auto opus = wire.find(R"("model":"opus")");
        const auto again = wire.find(retry);
        std::cerr << "REPORT " << seed << " opus_before_retry=" << (opus < again)
                  << " notices=" << copies(view(who), "Switched to Opus") << std::endl;
        check(who, "default_fallback", [&] {
            return current()->config.model == "opus" && opus < again && writes(who, retry) == 1 &&
                   copies(view(who), "Switched to Opus") == 1 && !writes(who, "Please continue");
        });
    }
    if (seed == 108) check(who, "fallback", [&] { return current()->config.model == "opus"; });
}
server.store().unwatch(watch);
trace("end");
if (after) {
    std::istringstream lines(io(who));
    S line;
    while (std::getline(lines, line)) {
        auto token = line.find("Please continue");
        if (token != S::npos)
            std::cerr << "RESUMED " << seed << " original_in_context=" << (line.find(word) != S::npos)
                      << " explicit_retry=" << (line.find(retry) != S::npos) << std::endl;
    }
}
std::cerr << "END " << seed << " errors=" << errors << " steps=" << step << std::endl;
return errors ? 1 : 0;
