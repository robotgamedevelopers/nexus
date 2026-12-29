// A -> B -> A with no handover blob. After each launch inspect the old
// work before adding anything. Keep mock wire logs outside the store.
namespace ci = nexus::core::interface;
const bool kill = update_case.find("-kill-") != S::npos;
auto tag = [&](S key, unsigned n) { return key + "_" + std::to_string(n) + suffix; };
auto verify = [&](const S &seat, const S &key, bool ok) {
    std::cerr << (ok ? "PASS " : "FAIL ") << key << " " << seat << " phase=" << phase_no << std::endl;
    if (!ok) { ++errors; show(seat); }
};
auto note = [&](const S &seat) {
    auto s = snap(seat);
    require(s != nullptr, "missing seat " + seat);
    return std::to_string(id(seat)) + "|" + s->config.ai_name + "|" + s->config.model + "|" +
           s->config.account + "|" + s->config.effort;
};
auto pulse = [&] {
    for (int i = 0; i < 32; ++i) { advance(50); usleep(3000); }
};
auto draft = [&](const S &seat, unsigned p) { return tag("WRITING_" + seat, p); };
auto record = [&](unsigned n) {
    for (const auto &seat : order) {
        const auto prior = contents(flag(seat, "identity"));
        verify(seat, "same_identity", !prior.empty() && note(seat) == prior);
        verify(seat, "first_once", copies(view(seat), start_key(seat)) == 1 && writes(seat, start_key(seat)) == 1);
        const auto text = draft(seat, n);
        const auto &dft = win->shell().draft_for_session(id(seat));
        verify(seat, "draft", dft.text == text && !writes(seat, text));
    }
};
const bool attachment = scenario == "files" || scenario == "ready";
const S path = (state / "minutes.txt").string();
const S account = a + "-fixture";
if (phase_no == 0) {
    for (const auto &seat : order) {
        require(prompt(seat, start_key(seat)), "first prompt failed");
        write_fixture(flag(seat, "identity"), note(seat));
    }
} else {
    const unsigned last = phase_no - 1;
    pulse();
    record(last);
    if (scenario == "work") {
        const auto active = tag("ACTIVE", last), queued = tag("QUEUED", last);
        check(a, "queue_runs", [&] { return idle(a) && writes(a, queued) == 1; });
        verify(a, "words_once", writes(a, active) == 1 && copies(view(a), active) == 1 &&
               writes(a, queued) == 1 && copies(view(a), queued) == 1);
        verify("claude", "no_stale_children", snap("claude")->child_count == 0);
        check(b, "timer_once", [&] { return idle(b) && writes(b, tag("TIMER", last)) == 1; });
        for (unsigned n = 0; n < phase_no; ++n)
            verify(a, "still_once", writes(a, tag("ACTIVE", n)) == 1 && writes(a, tag("QUEUED", n)) == 1 &&
                   writes(b, tag("TIMER", n)) == 1);
    } else if (scenario == "limit") {
        // One originally refused attempt, one authorized continuation, never a third.
        check("claude", "reset_retry", [&] { return idle("claude") && writes("claude", tag("LIMIT", last)) == 2; });
        for (unsigned n = 0; n < phase_no; ++n)
            verify("claude", "one_retry", writes("claude", tag("LIMIT", n)) == 2 &&
                   copies(view("claude"), tag("LIMIT", n)) == 1);
    } else if (attachment) {
        const auto &chips = win->shell().draft_for_session(id(a)).quoted_images;
        bool kept = chips.size() == 1;
        if (kept) {
            const auto &bytes = window::quoted_bytes(chips.front());
            kept = S(bytes.begin(), bytes.end()) == tag("FILE", last);
        }
        verify(a, "paste_bytes", kept);
    } else if (scenario == "login") {
        verify(a, "no_inherited_worker", !started && !server.secrets()->hub().sign_ins().live(account));
    }
    // Release each recovered draft explicitly. Never submit a file prompt with its file absent.
    for (const auto &seat : order) {
        if (attachment && seat == a) continue;
        if (win->shell().draft_for_session(id(seat)).text != draft(seat, last)) continue;
        win->select(win->tab("ai-" + seat));
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(win->window(), enter);
        check(seat, "release_draft", [&] { return idle(seat) && writes(seat, draft(seat, last)) == 1; });
    }
    if (attachment) {
        win->select(win->tab("ai-" + a));
        auto &dft = win->shell().draft_for_session(id(a));
        dft = {};
    }
    pulse();
    for (const auto &seat : order) {
        if (attachment && seat == a) continue;
        for (unsigned n = 0; n < phase_no; ++n)
            verify(seat, "still_one_submission", writes(seat, draft(seat, n)) == 1 &&
                   copies(view(seat), draft(seat, n)) == 1);
    }
}
if (phase_no < 2) {
    if (scenario == "work") {
        require(hold(a, tag("ACTIVE", phase_no)), "open reply");
        send(a, tag("QUEUED", phase_no));
        require(check(a, "confirmed_queue", [&] {
            return snap(a)->open_turn && snap(a)->queue.size() == 1 && !writes(a, tag("QUEUED", phase_no));
        }), "need a waiting prompt");
        if (a != "claude") require(hold("claude", tag("PARENT", phase_no)), "open parent");
        touch("claude", "startchild");
        require(check("claude", "child_running", [&] { return snap("claude")->child_count == 1; }), "child");
    } else if (scenario == "limit") {
        const auto word = tag("LIMIT", phase_no);
        require(hold("claude", word), "open limited turn");
        fs::remove(flag("claude", "hold"));
        const S packet = R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":)" +
            std::to_string(clock.now_ms() / 1000 + 3600) + "}}\n" +
            R"({"type":"result","subtype":"success","is_error":true,"result":"limit reached","session_id":"day-claude-claude"})" "\n";
        auto pid = server.drivers().driver_pid(std::to_string(id("claude")));
        auto path_to_packet = flag("claude", "limit-" + std::to_string(pid));
        write_fixture(path_to_packet.string() + ".tmp", packet);
        fs::rename(path_to_packet.string() + ".tmp", path_to_packet);
        require(check("claude", "limit_wait", [&] {
            auto s = snap("claude");
            return s->limit.waits == drivers::SessionSnapshot::Limit::Waits::Left &&
                !s->open_turn && s->queue.size() == 1 && writes("claude", word) == 1;
        }), "refused request must actually wait");
    } else if (scenario == "login") {
        server.secrets()->hub().report_signed_in(account, false);
        win->pump();
        win->select(win->tab("ai-" + a));
        win->window().secrets()->sign_in(id(a), account, a);
        require(check(a, "half_signed_in", [&] { return started == 1; }), "sign-in worker started");
    }
    for (const auto &seat : order) {
        win->select(win->tab("ai-" + seat));
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = draft(seat, phase_no);
        win->window().route_input(text);
        require(win->shell().draft_for_session(id(seat)).text == text.text, "draft in correct tab");
    }
    if (attachment) {
        win->select(win->tab("ai-" + a));
        write_fixture(path, tag("FILE", phase_no));
        ci::Input paste;
        paste.kind = ci::InputKind::paste;
        paste.files = {path};
        paste.text = path;
        win->window().route_input(paste);
        require(win->window().holds_an_update(), "file in progress");
        if (scenario == "ready") {
            win->window().finish_prompt_files({});
            require(!win->window().holds_an_update(), "file has finished");
        }
    }
    if (scenario == "work") day_timer(server, id(b), tag("TIMER", phase_no));
    require(win->window().flush_composer_checkpoint_for_test().ok(), "persist the five composers");
    write_fixture(state / ("report" + std::to_string(phase_no)), std::to_string(errors));
    if (kill) {
        std::cerr << "KILL " << cfg.build_id << std::endl;
        std::raise(SIGKILL);
        return 101;
    }
}
win.reset();
server.stop();
if (scenario == "login" && !kill && phase_no < 2)
    verify(a, "cancel_worker", cancelled == 1);
write_fixture(state / ("report" + std::to_string(phase_no)), std::to_string(errors));
std::cerr << "QUIT " << cfg.build_id << " errors=" << errors << std::endl;
return 0;
