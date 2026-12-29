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
           s->config.account + "|" + s->config.effort + "|" + s->config.account_home;
};
auto pulse = [&] {
    for (int i = 0; i < 32; ++i) { advance(50); usleep(3000); }
};
auto draft = [&](const S &seat, unsigned p) { return tag("WRITING_" + seat, p); };
const bool queued_file = scenario == "queuedfile";
const bool receipt = scenario == "receipt";
const bool large_text = scenario == "text";
const bool screenshot = scenario == "screenshot";
const bool upload = scenario == "upload";
const bool attachment = scenario == "files" || scenario == "ready" || upload || large_text || screenshot;
const bool waiting = scenario == "waiting";
// A new account gets the old conversation as context (session_account.cpp,
// summary_of). Check the quote and the request separately, even in one frame.
auto first_request_once = [&](const S &seat) {
    const S key = start_key(seat);
    if (!receipt || seat != "codex") return writes(seat, key) == 1;
    const S quoted = "The person: " + key;
    const S end = "[nexus: the prompt follows.]";
    std::istringstream stream(io(seat));
    S line;
    unsigned prompts = 0, summaries = 0;
    while (std::getline(stream, line)) {
        auto marker = line.find(end);
        auto pos = line.find(quoted);
        if (pos != S::npos && marker != S::npos && pos < marker &&
            line.find("continues in a fresh harness session") < pos) {
            ++summaries;
            line.erase(pos, quoted.size());
        }
        prompts += static_cast<unsigned>(copies(line, key));
    }
    std::cerr << "CONTEXT requests=" << prompts << " summaries=" << summaries << std::endl;
    return prompts == 1 && summaries == 1;
};
auto record = [&](unsigned n) {
    for (const auto &seat : order) {
        const auto prior = contents(flag(seat, "identity"));
        verify(seat, "same_identity", !prior.empty() && note(seat) == prior &&
               win->tab("ai-" + seat).session_id == id(seat));
        verify(seat, "first_once", copies(view(seat), start_key(seat)) == 1 && first_request_once(seat));
        const auto text = draft(seat, n);
        const auto &dft = win->shell().draft_for_session(id(seat));
        if (upload && seat == a)
            verify(seat, "unsent_upload", dft.held_text == text && !writes(seat, text));
        else
            verify(seat, "draft", dft.text == text && !writes(seat, text));
    }
};
auto bytes_for = [&](unsigned n) -> S {
    if (large_text) return tag("TEXT", n) + S(5000, 't');
    if (screenshot) return S(kRed.begin(), kRed.end());
    return tag("FILE", n);
};
const S path = (state / "minutes.txt").string();
const S account = a + "-fixture";
if (phase_no == 0) {
    for (const auto &seat : order) {
        require(prompt(seat, start_key(seat)), "first prompt failed");
    }
    if (receipt) {
        send("claude", "/model sonnet high");
        send("codex", "/account altcodex");
        advance(1000);
        require(check("codex", "explicit_choices", [&] {
            return snap("claude")->config.model.find("sonnet") != S::npos &&
                   snap("codex")->config.account == "altcodex";
        }), "settings accepted before shutdown");
    }
    for (const auto &seat : order) {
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
    } else if (queued_file) {
        check(a, "queued_file_runs", [&] { return idle(a) && writes(a, tag("SENT", last)) == 1; });
        for (unsigned n = 0; n < phase_no; ++n) {
            const auto key = tag("SENT", n);
            const auto placed = contents(flag(a, tag("placed", n)));
            const auto data = fs::path(snap(a)->config.project_dir) / placed;
            verify(a, "queued_file_present", !placed.empty() && contents(data) == bytes_for(n));
            std::istringstream records(io(a));
            S line;
            unsigned pairs = 0;
            while (std::getline(records, line))
                if (line.find(key) != S::npos && line.find(placed) != S::npos) ++pairs;
            verify(a, "queued_file_once", pairs == 1 && writes(a, key) == 1 && copies(view(a), key) == 1 &&
                   writes(a, tag("BUSY", n)) == 1);
        }
    } else if (receipt) {
        for (unsigned n = 0; n < phase_no; ++n)
            verify(a, "ack_replayed_once", writes(a, tag("ACK", n)) == 1 && copies(view(a), tag("ACK", n)) == 1);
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
            kept = S(bytes.begin(), bytes.end()) == bytes_for(last);
        }
        std::cerr << "CHIPS " << chips.size() << " issue="
                  << !win->shell().problem_lines().of(id(a)).empty() << std::endl;
        // V1 stores the words, but omits unsent file-backed chips from cold
        // drafts. A plain-text paste and an accepted queue entry must survive.
        const bool omitted = !large_text && chips.empty();
        verify(a, "paste_bytes", kept || omitted);
        if (omitted) std::cerr << "OMITTED " << scenario << " " << a << " phase=" << phase_no << std::endl;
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
    // Start a fresh fixture on the return leg only after recording this omission.
    if (missing_file && phase_no < 2) {
        win->select(win->tab("ai-" + a));
        auto &dft = win->shell().draft_for_session(id(a));
        dft = {};
    }
    pulse();
    if (receipt) {
        for (unsigned n = 0; n < phase_no; ++n)
            verify(a, "still_single_ack", writes(a, tag("ACK", n)) == 1);
    }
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
    } else if (queued_file) {
        require(hold(a, tag("BUSY", phase_no)), "parent before file");
        const auto key = tag("SENT", phase_no);
        write_fixture(path, bytes_for(phase_no));
        ci::Input paste;
        paste.kind = ci::InputKind::paste;
        paste.files = {path};
        paste.text = path;
        win->window().route_input(paste);
        win->window().finish_prompt_files({});
        const auto &files = win->shell().draft_for_session(id(a)).quoted_images;
        require(files.size() == 1 && window::ready_image(files.front()), "file ready to send");
        win->type_and_submit(win->tab("ai-" + a), key);
        require(check(a, "server_has_file", [&] {
            auto *s = snap(a);
            return s->open_turn && s->queue.size() == 1 && s->queue.front().text.find(key) != S::npos &&
                   !writes(a, key) && win->window_sync()->pending_command_count() == 0;
        }), "server accepted the queued file prompt");
        const auto &body = snap(a)->queue.front().text;
        auto begin = body.find("incoming/");
        auto end = body.find("/minutes.txt");
        require(begin != S::npos && end != S::npos && end > begin, "the queue names the placed file");
        const auto placed = body.substr(begin, end + S("/minutes.txt").size() - begin);
        require(contents(fs::path(snap(a)->config.project_dir) / placed) == bytes_for(phase_no), "original bytes on disk");
        write_fixture(flag(a, tag("placed", phase_no)), placed);
        fs::remove(path); // Only the placed copy can serve the request now.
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
        if (receipt && seat == a) continue;
        win->select(win->tab("ai-" + seat));
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = draft(seat, phase_no);
        win->window().route_input(text);
        require(win->shell().draft_for_session(id(seat)).text == text.text, "draft in correct tab");
    }
    if (receipt) {
        const auto word = tag("ACK", phase_no);
        const auto before = win->window_sync()->acked_command_watermark();
        touch(a, "hold");
        day_submit(*win, a, word, false);
        win->render_once();
        // The server has committed this prompt but the window still needs the ACK.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!writes(a, word) && std::chrono::steady_clock::now() < until) {
            server.pump_sync();
            (void)server.tick_bus();
            (void)server.drain_async_completions();
            usleep(1000);
        }
        require(snap(a)->open_turn && writes(a, word) == 1 &&
                win->window_sync()->pending_command_count() == 1 &&
                win->window_sync()->acked_command_watermark() == before, "one unacknowledged prompt");
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = draft(a, phase_no);
        win->window().route_input(text);
        require(win->shell().draft_for_session(id(a)).text == text.text, "typing behind unacknowledged prompt");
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
        write_fixture(path, bytes_for(phase_no));
        ci::Input paste;
        paste.kind = ci::InputKind::paste;
        if (screenshot) {
            int fd = ::open(path.c_str(), O_RDONLY);
            require(fd >= 0, "synthetic clipboard");
            paste.image_bytes = kRed.size();
            namespace cp = nexus::core::platform;
            win->window().take_clipboard(paste, cp::Handle(static_cast<cp::native_handle>(fd)));
        } else {
            if (!large_text) paste.files = {path};
            paste.text = large_text ? bytes_for(phase_no) : path;
            win->window().route_input(paste);
        }
        if (!large_text) require(win->window().holds_an_update(), "file in progress");
        if (scenario != "files") {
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
    // A normal quit uses the window's own writer and destructor. For a hard cut,
    // pin the last completed disk checkpoint so the loss boundary is explicit.
    if (kill) require(win->window().flush_composer_checkpoint_for_test().ok(), "persist the five composers");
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
