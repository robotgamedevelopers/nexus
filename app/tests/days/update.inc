// A -> B -> A with no handover blob. After each launch inspect the old
// work before adding anything. Keep mock wire logs outside the store.
namespace ci = nexus::core::interface;
const bool kill = update_case.find("-kill-") != S::npos;
auto tag = [&](S key, unsigned n) { return key + "_" + std::to_string(n) + suffix; };
auto verify = [&](const S &seat, const S &key, bool ok) {
    std::cerr << (ok ? "PASS " : "FAIL ") << key << " " << seat << " phase=" << phase_no << std::endl;
    if (!ok) { ++errors; if (win) show(seat); }
};
auto note = [&](const S &seat) {
    auto s = snap(seat);
    if (!s) throw std::runtime_error("missing seat " + seat);
    return std::to_string(id(seat)) + "|" + s->config.ai_name + "|" + s->config.model + "|" +
           s->config.account + "|" + s->config.effort;
};
auto pulse = [&] {
    for (int i = 0; i < 32; ++i) { advance(50); usleep(3000); }
};
auto draft = [&](const S &seat, unsigned p) { return tag("WRITING_" + seat, p); };
const bool upload = scenario == "upload";
const bool attachment = scenario == "files" || scenario == "ready" || upload;
const bool waiting = scenario == "waiting";
auto record = [&](unsigned n) {
    for (const auto &seat : order) {
        const auto prior = contents(flag(seat, "identity"));
        verify(seat, "same_identity", !prior.empty() && note(seat) == prior);
        verify(seat, "first_once", copies(view(seat), start_key(seat)) == 1 && writes(seat, start_key(seat)) == 1);
        const auto text = draft(seat, n);
        const auto &dft = win->shell().draft_for_session(id(seat));
        if (upload && seat == a)
            verify(seat, "unsent_upload", dft.held_text == text && !writes(seat, text));
        else
            verify(seat, "draft", dft.text == text && !writes(seat, text));
    }
};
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
    bool missing_file = false;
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
    } else if (scenario == "child") {
        auto *children = win->shell().agents_for_session(id(a));
        verify(a, "no_lingering_child", !snap(a)->child_count && (!children || !children->child_count));
        for (unsigned n = 0; n < phase_no; ++n)
            verify(a, "parent_once", writes(a, tag("PARENT", n)) == 1 && copies(view(a), tag("PARENT", n)) == 1);
    } else if (scenario == "limit" || waiting) {
        if (waiting) {
            verify(a, "before_reset", writes(a, tag("LIMIT", last)) == 1 && snap(a)->queue.size() == 1 &&
                   !snap(a)->open_turn && snap(a)->credits.out());
            advance(3605000);
            pulse();
        }
        // One originally refused attempt, one authorized continuation, never a third.
        check(a, "reset_retry", [&] { return idle(a) && writes(a, tag("LIMIT", last)) == 2; });
        for (unsigned n = 0; n < phase_no; ++n)
            verify(a, "one_retry", writes(a, tag("LIMIT", n)) == 2 &&
                   copies(view(a), tag("LIMIT", n)) == 1);
    } else if (attachment) {
        const auto &chips = win->shell().draft_for_session(id(a)).quoted_images;
        bool kept = chips.size() == 1;
        if (kept) {
            const auto &bytes = window::quoted_bytes(chips.front());
            kept = S(bytes.begin(), bytes.end()) == tag("FILE", last);
        }
        std::cerr << "CHIPS " << chips.size() << " issue="
                  << !win->shell().problem_lines().of(id(a)).empty() << std::endl;
        verify(a, "paste_bytes", kept);
        missing_file = !kept;
    } else if (scenario == "login") {
        verify(a, "no_inherited_worker", !started);
        std::cerr << "LOGIN offer=" << server.secrets()->hub().sign_ins().live(account) << std::endl;
    }
    // Release each recovered draft explicitly. Never submit a file prompt with its file absent.
    for (const auto &seat : order) {
        if (missing_file && seat == a) continue;
        const auto &saved = win->shell().draft_for_session(id(seat));
        if (saved.text != draft(seat, last) && saved.held_text != draft(seat, last)) continue;
        win->select(win->tab("ai-" + seat));
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(win->window(), enter);
        check(seat, "release_draft", [&] { return idle(seat) && writes(seat, draft(seat, last)) == 1; });
    }
    if (missing_file) {
        win->select(win->tab("ai-" + a));
        auto &dft = win->shell().draft_for_session(id(a));
        dft = {};
    }
    pulse();
    for (const auto &seat : order) {
        if (missing_file && seat == a) continue;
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
    } else if (scenario == "child") {
        require(hold(a, tag("PARENT", phase_no)), "live parent");
        touch(a, "delegate");
        require(check(a, "live_child", [&] {
            auto *children = win->shell().agents_for_session(id(a));
            return snap(a)->open_turn && snap(a)->child_count == 1 && children && children->child_count == 1;
        }), "one running child before shutdown");
    } else if (scenario == "limit" || waiting) {
        const auto word = tag("LIMIT", phase_no);
        require(hold(a, word), "open limited turn");
        fs::remove(flag(a, "hold"));
        const auto packet = std::to_string(base / 1000 + 7200 * phase_no + (waiting ? 10800 : 3600));
        auto pid = server.drivers().driver_pid(std::to_string(id(a)));
        auto path_to_packet = flag(a, "usage-" + std::to_string(pid));
        write_fixture(path_to_packet.string() + ".tmp", packet);
        fs::rename(path_to_packet.string() + ".tmp", path_to_packet);
        require(check(a, "limit_wait", [&] {
            auto s = snap(a);
            return s->limit.waits == drivers::SessionSnapshot::Limit::Waits::Left &&
                !s->open_turn && s->queue.size() == 1 && writes(a, word) == 1;
        }), "refused request must actually wait");
    }
    for (const auto &seat : order) {
        win->select(win->tab("ai-" + seat));
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = draft(seat, phase_no);
        win->window().route_input(text);
        require(win->shell().draft_for_session(id(seat)).text == text.text, "draft in correct tab");
    }
    if (scenario == "login") {
        server.secrets()->hub().report_signed_in(account, false);
        win->pump();
        win->select(win->tab("ai-" + a));
        win->window().secrets()->sign_in(id(a), account, a);
        require(check(a, "half_signed_in", [&] { return started == 1; }), "sign-in worker started");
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
        if (scenario == "ready" || upload) {
            win->window().finish_prompt_files({});
            require(!win->window().holds_an_update(), "file has finished");
            const auto &chips = win->shell().draft_for_session(id(a)).quoted_images;
            require(chips.size() == 1 && window::ready_image(chips.front()), "one ready file");
            if (upload) {
                ci::Input enter;
                enter.kind = ci::InputKind::key_down;
                enter.key_sym = 13;
                send_with_enter(win->window(), enter);
                require(win->shell().draft_for_session(id(a)).quoted_images.empty() && !writes(a, draft(a, phase_no)), "upload started before sending");
            }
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
