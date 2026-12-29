// v1.0.80 src/server/drivers.cpp:3078-3110. Person's queue discarded,
// peer mail kept. Stop the server on the first pass that performs the restart.
const S target = seats.at(seed - 311);
const S admin = seats.at((seed - 310) % 5);
const S peer = seats.at((seed - 309) % 5);
const S name = "ai-" + target;
const S sid = std::to_string(id(target));
const S request = "RUNNING" + suffix;
const S picture = words(target);
const S draft = "UNSENT" + suffix;
const S ended = "ai-" + admin + " restarted you (nexus_bus_status restart)";
const S drop = "1 queued prompt(s) of the person's dropped";
const Lines letters = {"FIRST_LETTER" + suffix, "SECOND_LETTER" + suffix, "THIRD_LETTER" + suffix};
auto queued_picture = [&] {
    auto *s = snap(target);
    return s && s->queue.size() == 1 && !s->queue.front().is_peer &&
           s->queue.front().text.find(picture) != S::npos && s->queue.front().text.find("incoming/") != S::npos;
};
auto audit = [&](const S &when) {
    std::cerr << "SCENE " << target << " " << when << " original=" << writes(target, request)
              << " picture=" << writes(target, picture) << " draft=" << writes(target, draft)
              << " restart=" << writes(target, ended) << " drop=" << writes(target, drop)
              << " visible_drop=" << copies(view(target), drop) << " letters=";
    for (const auto &word : letters) std::cerr << writes(target, word);
    std::cerr << " errors=" << errors << std::endl;
};
if (!after) {
    hold(admin, "PLEASE_RESTART" + suffix);
    hold(target, request);
    auto old = server.drivers().driver_pid(sid);
    require(old > 0 && snap(target)->open_turn, "friend working");
    const auto prior_turn = snap(target)->open_turn;
    paste(target);
    submit(target);
    require(check(target, "submitted_picture", queued_picture), "picture must actually be queued");
    keys::Input in;
    in.kind = keys::InputKind::text;
    in.text = draft;
    win->window().route_input(in);
    require(win->window().flush_composer_checkpoint_for_test().ok(), "draft checkpoint");
    require(win->shell().draft_for_session(id(target)).text == draft, "separate unsent draft");
    // Hold dispatch long enough to give the three independent messages one
    // arrival boundary. End the hold before the admin asks, with no poll.
    require(server.bus().hold_for_person(name).ok, "batch mail");
    for (const auto &word : letters) day_mail(server, "ai-" + peer, name, word);
    require(server.bus().prompted_by_person(name).ok, "release mail");
    for (const auto &word : letters)
        require(!writes(target, word) && day_mail_status(server, word).find("QUEUED") != S::npos, "mail waiting");
    write_fixture(flag(target, "sid"), sid);
    S line = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":{"action":"restart","name":")" +
             name + R"("}}})";
    auto pending = std::make_shared<std::promise<S>>();
    auto result = pending->get_future();
    auto now = server.seat_endpoints()->send_virtual_request(std::to_string(id(admin)), false, line,
        [pending](S answer) { pending->set_value(std::move(answer)); });
    for (int i = 0; now.empty() && i < 1000; ++i) {
        server.drain_async_completions();
        if (result.wait_for(std::chrono::milliseconds(2)) == std::future_status::ready)
            now = result.get();
    }
    std::cerr << "ADMIN " << target << " " << now.substr(0, 850) << std::endl;
    require(now.find("Restarting " + name) != S::npos && now.find(drop) != S::npos, "admin told");
    require(queued_picture() && snap(target)->open_turn && server.drivers().driver_pid(sid) == old,
            "restart not yet run");
    audit("before");
    (void)server.tick_bus();
    audit("one_tick");
    // The same tick can start the new driver and open a turn for waiting
    // peer mail. Require the old driver and turn gone, not an idle friend.
    auto *s = snap(target);
    require(s && server.drivers().driver_pid(sid) != old && s->open_turn != prior_turn, "old driver and turn gone");
    for (const auto &queued : s->queue)
        require(queued.text.find(picture) == S::npos, "picture survived the restart");
    std::cerr << "BOUNDARY " << target << " old=" << prior_turn << " now=" << s->open_turn << std::endl;
    win.reset();
    server.stop();
    return errors ? 1 : 0;
}
require(contents(flag(target, "sid")) == sid, "same friend's session");
// The default transcript hides bus entries. Show them for both desktop reads.
win->shell().set_hide_mode(false);
advance(2000);
check(target, "mail_complete", [&] {
    if (!idle(target)) return false;
    for (const auto &word : letters)
        if (writes(target, word) != 1 || day_mail_status(server, word).find("DELIVERED") == S::npos) return false;
    return true;
});
advance(3000);
audit("back");
auto intact = [&] {
    return writes(target, request) == 1 && !writes(target, picture) && !writes(target, draft) &&
           win->shell().draft_for_session(id(target)).text == draft && !queued_picture();
};
check(target, "drop_and_draft", intact);
check(target, "notice", [&] { return writes(target, ended) == 1 && writes(target, drop) == 1; });
check(target, "wire_order", [&] {
    const auto log = io(target);
    return log.find(letters[0]) < log.find(letters[1]) && log.find(letters[1]) < log.find(letters[2]);
});
auto once = [&] {
    const auto log = view(target);
    for (const auto &word : letters)
        if (writes(target, word) != 1 || copies(view(target), word) != 1) return false;
    return log.find(letters[0]) < log.find(letters[1]) && log.find(letters[1]) < log.find(letters[2]);
};
check(target, "once_in_order", once);
reopen();
win->shell().set_hide_mode(false);
advance(40000);
check(target, "settled", [&] { return once() && intact() && idle(target) && writes(target, ended) == 1; });
audit("settled");
win.reset();
server.stop();
return errors ? 1 : 0;
