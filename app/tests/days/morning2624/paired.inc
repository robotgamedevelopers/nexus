// Two independent composers on the same imported AI. The first carries a
// clipboard image, the second submits text only. No real accounts or files.
const bool paused = scenario != "running" && scenario != "change";
const S other_line = "FROM_B_" + suffix;
const S other_draft = "PARKED_B_" + suffix;
const S png = "pasted-image.png";
const S data(kRed.begin(), kRed.end());
const auto keep = [&](engine::UnifiedWindowEngine& w) {
    require(w.flush_composer_checkpoint_for_test().ok(), "window saved");
};
auto picture = [&] {
    const auto path = state / "clipboard.png";
    write_fixture(path, data);
    const int fd = ::open(path.c_str(), O_RDONLY);
    require(fd >= 0, "read synthetic clipboard");
    ci::Input in;
    in.kind = ci::InputKind::paste;
    in.image_bytes = data.size();
    namespace cp = nexus::core::platform;
    win->window().take_clipboard(in, cp::Handle(static_cast<cp::native_handle>(fd)));
};
auto queued_on = [&](unsigned sid, const S& word) {
    std::vector<sync::PromptOutboxRecord> rows;
    require(sync::waiting_prompts(server.store(), rows).is_ok(), "read waiting prompts");
    return std::count_if(rows.begin(), rows.end(), [&](const auto& row) {
        return row.session_id == std::to_string(sid) && contains(row.prompt, word);
    });
};
auto trace = [&](const S& at) {
    snapshot(at);
    std::cerr << "PAIR " << scenario << " " << seat << " " << at
              << " A=" << writes(seat, token) << " B=" << writes(seat, other_line)
              << " png=" << writes(seat, png) << " kept=" << shell.draft_for_session(field).text
              << " queued=" << queued_on(winter, token) << "/" << queued_on(winter, other_line)
              << " dir=" << session(winter)->config.project_dir << " instance=" << session(winter)->config.instance
              << " uploads=" << win->window().draft_upload_pending(winter)
              << " issue=[" << shell.problem_lines().of(winter) << "]" << std::endl;
};
auto ready = [&] {
    const auto& images = shell.draft_for_session(shell.focused_composer_session()).quoted_images;
    return images.size() == 1 && window::ready_image(images.front());
};
require(session(field) && session(winter), "both imported sessions");
require(server.import_held() == (!after || paused), "hold across cold open");
if (!after) {
    if (!paused) {
        release();
        require(check(seat, "primary_ready", [&] { return idle(seat) && !io(seat).empty(); }), "first seat settled");
    }
    if (scenario == "change") {
        // A second choice for this AI, with a different session id.
        require(win->window().send_session_action(sync::kCmdSessionClose, seed).is_ok(), "archive Garden");
        require(win->pump_until([&] {
            return sync::read_replicated_archived_sessions(*win->window_sync(), "ai-" + seat).size() == 2;
        }), "two choices");
    }
    auto second = cfg;
    second.window_painter = window_prax::make_prax_painter();
    second.sync_client_id = "winter-second";
    second.roster_selection_path = (state / "b-selection").string();
    second.composer_checkpoint_path = (state / "b-composer").string();
    sync::MemoryChannelPair link;
    std::uint64_t channel = 0;
    require(server.attach_window(link.server_side(), channel).ok(), "another server connection");
    struct Detach {
        engine::UnifiedServerEngine& server;
        std::uint64_t channel;
        ~Detach() { server.detach_window(channel); }
    } guard{server, channel};
    engine::UnifiedWindowEngine b(second);
    require(b.open(&link.window_side()).ok(), "second window");
    std::vector<std::uint8_t> rgba;
    std::uint64_t frame = 0;
    auto pump = [&](bool both = true) {
        if (both) win->turn();
        else (void)server.tick_bus();
        auto* remote = server.window_sync(channel);
        require(remote && remote->tick().is_ok(), "second link serving");
        require(b.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                      "", ++frame, 640, 360, rgba, 1.0f, nullptr, true).ok(), "second frame");
    };
    for (int i = 0; i != 12; ++i) pump();
    b.show_session(field);
    auto tab = win->tab("ai-" + seat);
    win->select(tab);
    require(shell.select_session(tab.tab_id, field, 0).is_ok(), "Field in first");
    for (int i = 0; i != 14; ++i) pump();
    require(b.window_sync()->ready() && b.shell().focused_composer_session() == field &&
            win->selected_session() == field, "both on Field");
    auto type_b = [&](const S& words) {
        ci::Input t;
        t.kind = ci::InputKind::text;
        t.text = words;
        b.route_input(t);
    };
    auto pick = [&](engine::UnifiedWindowEngine& w) {
        ci::Input k;
        k.kind = ci::InputKind::key_down;
        k.key_sym = 'l';
#if defined(__APPLE__)
        k.modifiers = ci::mod::super;
#else
        k.modifiers = ci::mod::alt;
#endif
        w.route_input(k);
        k.kind = ci::InputKind::key_up;
        w.route_input(k);
        const auto* menu = w.shell().picker();
        return menu && menu->kind == "load" && contains(menu->rows, label(winter));
    };
    type(draft);
    type_b(other_draft);
    keep(win->window());
    keep(b);
    require(shell.draft_for_session(field).text == draft &&
            b.shell().draft_for_session(field).text == other_draft, "two separate drafts before opening the picker");
    require(pick(win->window()) && pick(b), "Winter in both lists");
    if (scenario == "change") {
        require(contains(shell.picker()->rows, label(seed)) && shell.point_picker(std::to_string(seed)), "A points to Garden");
        require(b.shell().point_picker(std::to_string(winter)), "B points to Winter");
    }
    ci::Input ret;
    ret.kind = ci::InputKind::key_down;
    ret.key_sym = 0xff0d;
    b.route_input(ret);
    ret.kind = ci::InputKind::key_up;
    b.route_input(ret);
    type_b(other_line);
    ret.kind = ci::InputKind::key_down;
    ret.key_sym = 13;
    send_with_enter(b, ret);
    if (scenario == "stale" || scenario == "listed") {
        for (int i = 0; i < 24; ++i) pump(scenario == "listed");
        require(queued_on(winter, other_line) == 1 && shell.picker(), "B already done, A still choosing");
    }
    key(0xff0d);
    require(!shell.picker() && win->selected_session() != field, "first selection takes focus");
    if (scenario == "listed") require(win->selected_session() == winter, "already open on this link");
    if (scenario == "again" || scenario == "change") {
        const auto first_page = win->selected_session();
        if (scenario == "again") {
#if defined(__APPLE__)
            key('w', ci::mod::super);
#else
            key('w', ci::mod::alt);
#endif
            require(win->selected_session() == field, "closed the pending page");
        }
        require(pick(win->window()) && shell.point_picker(std::to_string(winter)), "next choice is Winter");
        key(0xff0d);
        require(win->selected_session() != first_page && win->selected_session() != field, "new page in front");
    }
    const auto page = win->selected_session();
    const auto seq = win->window_sync()->command_checkpoint_range().last_sequence;
    picture();
    if (scenario != "later") win->window().finish_prompt_files({});
    type(token);
    require(shell.draft_for_session(page).text == token, "caption typed on chosen page");
    const bool offered = pick(win->window());
    std::cerr << "REPEAT " << scenario << " " << seat << " offered=" << offered << std::endl;
    if (offered) {
        require(shell.point_picker(std::to_string(winter)), "choose Winter again");
        key(0xff0d);
    } else if (shell.picker()) key(0xff1b);
    expect(win->selected_session() == page && !shell.picker(), "same_page");
    expect(win->window_sync()->command_checkpoint_range().last_sequence == seq, "one_load_in_A");
    if (scenario == "later") {
        for (int i = 0; i != 14; ++i) pump();
        win->window().finish_prompt_files({});
    }
    require(ready(), "picture on chosen page");
    enter();
    for (int i = 0; i != 160; ++i) {
        pump();
        if (i >= 16 && !win->window_sync()->pending_command_count() && !b.window_sync()->pending_command_count() &&
            !win->window().draft_upload_pending(winter) &&
            (paused ? queued_on(winter, token) && queued_on(winter, other_line)
                    : writes(seat, token) && writes(seat, other_line) && !session(winter)->open_turn)) break;
        if (i > 16) usleep(2000);
    }
    trace("both");
    expect(win->selected_session() == winter && b.shell().focused_composer_session() == winter, "focus_both");
    expect(b.shell().draft_for_session(field).text == other_draft, "B_draft");
    keep(b);
    keep(win->window());
}
expect(shell.draft_for_session(field).text == draft, "A_draft");
expect(win->selected_session() == winter, "Winter_in_view");
if (paused) {
    trace(after ? "cold" : "pre_quit");
    expect(!writes(seat, token) && !writes(seat, other_line) && !writes(seat, png), "no_early_send");
    expect(queued_on(winter, token) == 1 && queued_on(winter, other_line) == 1 && queued_on(winter, png) == 1 &&
           pending(winter) == 1 && pending(field) == 0, "saved_on_Winter");
    if (after) release();
}
if (!paused || after) {
    if (!after || paused) check(seat, "delivered", [&] {
        return writes(seat, token) && writes(seat, other_line) && !session(winter)->open_turn && session(winter)->queue.empty();
    });
    advance(3000);
    trace("final");
    for (const auto& word : {token, other_line}) {
        expect(writes(seat, word) == 1 && seen(winter, word) == 1 && !seen(field, word), "Winter_only", word);
        if (!after || paused) expect(wire(winter, word) == 1 && wire(field, word) == 0, "Winter_driver", word);
    }
    std::istringstream log(io(seat));
    S line;
    unsigned photo = 0;
    while (std::getline(log, line)) if (contains(line, token) && contains(line, png)) ++photo;
    expect(photo == 1 && !writes(seat, draft) && !writes(seat, other_draft), "one_photo_no_drafts");
    const auto incoming = fs::path(session(winter)->config.project_dir) / "incoming";
    unsigned files = 0;
    if (fs::is_directory(incoming))
        for (const auto& dir : fs::directory_iterator(incoming))
            if (fs::is_regular_file(dir.path() / png) && contents(dir.path() / png) == data) ++files;
    expect(files == 1, "one_intact_png", std::to_string(files));
}
keep(win->window());
win.reset();
server.stop();
std::cerr << "PAIRED " << scenario << " " << seat << " " << stage << " observations=" << observations
          << " errors=" << errors << std::endl;
return errors ? 1 : 0;
