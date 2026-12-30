{
    namespace ci = nexus::core::interface;
    auto &shell = win->shell();
    const S stage = after ? "again" : "first";
    unsigned observations = 0;
    auto expect = [&](bool ok, const S &topic, const S &actual = {}) {
        ++observations;
        if (!ok) ++errors;
        std::cerr << (ok ? "OK " : "BAD ") << seed << " " << stage << " " << topic << " [" << actual << "]" << std::endl;
    };
    auto name = [&](unsigned sid) { return shell.session_menu_label(*win->window_sync(), sid, "unnamed"); };
    auto key = [&](std::uint32_t sym, std::uint32_t mods = 0) {
        ci::Input k;
        k.kind = ci::InputKind::key_down;
        k.key_sym = sym;
        k.modifiers = mods;
        win->window().route_input(k);
        k.kind = ci::InputKind::key_up;
        win->window().route_input(k);
    };
    auto type = [&](S text) {
        ci::Input t;
        t.kind = ci::InputKind::text;
        t.text = text;
        win->window().route_input(t);
    };
    auto command = [&](S text) {
        type(text);
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(win->window(), enter);
        require(win->window().flush_composer_checkpoint_for_test().ok(), "command saved");
        win->pump();
    };
    auto account_names = [&] {
        Lines names;
        for (const auto &ai : sync::read_replicated_ai_infos(*win->window_sync()))
            if (ai.ai == "ai-codex")
                for (const auto &account : ai.accounts) names.push_back(account.name);
        return names;
    };
    const Lines linked{"acct-codex", "acct-codex-2", "acct-codex-3", "acct-codex-4", "acct-codex-5"};
    advance(1000);
    if (const char* mode = std::getenv("MORNING_ARCHIVE")) {
#include "winter.inc"
    }
    expect(server.import_held() == !after, "hold");
    if (!after) expect(win->selected_session() == 2, "selected", std::to_string(win->selected_session()));
    auto draft = [&] { return shell.draft_for_session(5).text; };
    expect(draft() == half, "draft", draft());
    expect(win->window().window_layer().find("#ffcc00") != S::npos, "layer");
    expect(server.bus().board("ai-codex").find("Seeds to buy") != S::npos, "board");
    for (unsigned i = 0; i < 5; ++i) {
        S seat = seats[i];
        auto tab = win->tab("ai-" + seat);
        win->select(tab);
        win->pump();
        auto *live = shell.tab_sessions(tab.tab_id);
        expect(id(seat) == i+1 && live && live->size() == 2, seat + "_live", std::to_string(id(seat)));
        auto archive = sync::read_replicated_archived_sessions(*win->window_sync(), "ai-" + seat);
        expect(archive.size() == 1 && archive.front().session_id == i+11 && archive.front().name == label(i+11),
               seat + "_archived", archive.empty() ? "empty" : archive.front().name);
        for (unsigned row = 0; row < 2; ++row) {
            unsigned sid = 1 + i + row * 5;
            require(shell.select_session(tab.tab_id, sid, 0).is_ok(), "visit imported session");
            win->pump();
            live = shell.tab_sessions(tab.tab_id);
            S desc = std::to_string(sid);
            auto fact = sync::read_replicated_session_info(*win->window_sync(), sid);
            expect(live && std::find(live->begin(), live->end(), sid) != live->end() && fact &&
                   fact->ai == "ai-" + seat && fact->harness == seat && fact->account == acct(i, row) &&
                   (i || (fact->model == "sonnet" && fact->effort == "high")),
                   desc + "_facts", fact ? fact->account + " " + fact->model + " " + fact->effort : "missing");
            expect(name(sid) == (after && sid == 1 ? "July harvest" : label(sid)), desc + "_title", name(sid));
            expect(day_view(*win, sid).find(history_key(sid)) != S::npos, desc + "_history");
        }
        require(shell.select_session(tab.tab_id, i+1, 0).is_ok(), "back to main session");
        win->pump();
        if (!after) expect(io(seat).empty(), seat + "_held");
    }
    auto goal = sync::read_replicated_session_goal(*win->window_sync(), 6);
    expect(goal && goal->goal == old::kFixtureGoal, "goal", goal ? goal->goal : "none");
    auto &cut_ai = seats[seed-1], &child_ai = seats[seed%5], &peer = seats[(seed+1)%5],
         &queued = seats[(seed+2)%5], &timer_ai = seats[(seed+3)%5];
    const S again(migration::kV1InterruptedPrompt);
    if (!after) {
        win->select(win->tab("ai-codex"));
        win->pump();
        command("/account");
        std::cerr << "TRACE held accounts " << account_names().size() << " picker="
                  << (shell.picker() ? shell.picker()->kind : "none") << std::endl;
        key(0xff1b);
        win->pump();
        command("/load");
        const auto *menu = shell.picker();
        std::cerr << "TRACE held load " << (menu ? menu->kind + " " + menu->rows.substr(0, 200) : "none") << std::endl;
        expect(menu && menu->kind == "load" && menu->rows.find("\"12\"") != S::npos, "held_load");
        key(0xff1b);
        win->pump();
        write_fixture(state / engine::kImportGoFile, "");
        advance(1200);
        require(!server.import_held(), "move on after release and home comparison");
        check(cut_ai, "continue", [&]{ return writes(cut_ai, again) && idle(cut_ai); });
        check(child_ai, "child", [&]{ return writes(child_ai, again) && idle(child_ai); });
        check(peer, "three", [&]{ return writes(peer, "PEER_2_ROSES") && idle(peer); });
        check(queued, "queued", [&]{ return writes(queued, "QUEUED_BEANS") && idle(queued); });
        check(timer_ai, "overdue", [&]{ return writes(timer_ai, "DAWN_WATER") && idle(timer_ai); });
        // Keep the unfinished draft parked while the person talks to the same AI in its second session.
        for (const auto &seat : seats) {
            S token = "HELLO_MORNING_" + seat;
            if (seat != "muse") {
                prompt(seat, token);
            } else {
                auto tab = win->tab("ai-muse");
                win->select(tab);
                require(shell.select_session(tab.tab_id, 10, 0).is_ok(), "select the other Muse tab");
                win->pump();
                win->type_and_submit(win->tab("ai-muse"), token);
                check(seat, "second_muse", [&]{ return day_view(*win, 10).find("REPLY_") != S::npos; });
            }
        }
        win->select(win->tab("ai-claude"));
        win->pump();
#if defined(__APPLE__)
        key('f', ci::mod::super);
#else
        key('f', ci::mod::alt);
#endif
        win->pump();
        type(history_key(1));
        win->pump();
        const auto &find = shell.transcript_control();
        expect(find.find_open && find.total == 1, "search", find.query + " " + std::to_string(find.total));
        key(0xff1b);
        win->pump();
        const auto usage_before = win->window_sync()->command_checkpoint_range().last_sequence;
        command("/usage");
        expect(win->window_sync()->acked_command_watermark() > usage_before, "usage_ack");
        expect(shell.draft_for_session(1).text.empty() && idle("claude") && !writes("claude", "/usage"), "usage");
        command("/name July harvest");
        check("claude", "rename", [&]{ return name(1) == "July harvest"; });
        command("/model");
        auto models = sync::read_replicated_model_catalog(*win->window_sync(), "claude", "acct-claude");
        expect(shell.picker() && shell.picker()->kind == "model" && models &&
               std::any_of(models->models.begin(), models->models.end(), [](const auto &m) { return m.id == "sonnet"; }),
               "model_picker", models ? std::to_string(models->models.size()) : "absent");
        key(0xff1b);
        win->pump();
        win->select(win->tab("ai-codex"));
        win->pump();
        for (const S pick : {"account", "load"}) {
            command("/" + pick);
            auto *picker = shell.picker();
            std::cerr << "PICK " << pick << " " << (picker ? picker->kind + " " + picker->value + " " + picker->rows.substr(0, 230) : "none") << std::endl;
            expect(picker && picker->kind == pick, "picker_" + pick);
            if (pick == "account")
                expect(account_names() == linked, "account_list", std::to_string(account_names().size()));
            if (picker && pick == "load")
                std::cerr << "TRACE archive " << picker->value << " rows=" <<
                    sync::read_replicated_archived_sessions(*win->window_sync(), "ai-codex").size() << std::endl;
            key(0xff1b);
            win->pump();
        }
        for (unsigned i = 0; i < 5; ++i) {
            auto listed = sync::read_replicated_archived_sessions(*win->window_sync(), "ai-" + seats[i]);
            expect(listed.size() == 1 && listed.front().session_id == i+11, seats[i]+"_released_archive_id");
            expect(listed.size() == 1 && listed.front().name == label(i+11),
                   seats[i]+"_released_archive_name", listed.empty() ? "empty" : listed.front().name);
        }
        expect(!writes(cut_ai, "LATER_WATER"), "not_early");
        for (int minute = 1; minute <= 60; ++minute) {
            advance(minute == 1 ? 57800 : 60000);
            if (minute == 30)
                check(cut_ai, "later", [&]{ return writes(cut_ai, "LATER_WATER") && idle(cut_ai); });
        }
    } else {
        advance(60000);
        win->pump();
    }
    const auto frames = io(peer);
    expect(frames.find("PEER_0_ROSES") < frames.find("PEER_1_ROSES") &&
           frames.find("PEER_1_ROSES") < frames.find("PEER_2_ROSES"), "order");
    expect(!writes(cut_ai,"CUT_ROSES"), "original_not_repeated");
    auto once = [&](S seat, S token) {
        auto n = writes(seat, token);
        expect(n == 1, seat + "_" + token, std::to_string(n));
    };
    once(cut_ai, again);
    once(child_ai, again);
    for (unsigned i = 0; i < 3; ++i) once(peer, "PEER_" + std::to_string(i) + "_ROSES");
    once(queued, "QUEUED_BEANS");
    once(queued, file_path);
    expect(contents(fs::path(snap(queued)->config.project_dir) / file_path) == old::kSeedsFile, "file_bytes");
    once(timer_ai, "DAWN_WATER");
    once(cut_ai, "LATER_WATER");
    for (const auto &seat : seats) {
        once(seat, "HELLO_MORNING_" + seat);
        expect(idle(seat), seat + "_settled");
    }
    expect(account_names() == linked, "all_accounts", std::to_string(account_names().size()));
    expect(draft() == half && !writes("muse", half), "draft_still_unsent", draft());
    require(win->window().flush_composer_checkpoint_for_test().ok(), "parked draft");
    win.reset();
    server.stop();
    std::cerr << "MORNING " << seed << " " << stage << " observations=" << observations << " errors=" << errors << std::endl;
    return errors ? 1 : 0;
}
