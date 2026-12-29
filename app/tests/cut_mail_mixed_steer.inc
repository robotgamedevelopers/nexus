// 8104 steers the open turn. 8105 cuts that turn before the mail arrives,
// leaving a real recovery prompt at the front of the driver's queue.
bool mixed_steer(World& w, bool repeated) {
    const auto fail = [repeated](const char* why) {
        std::fprintf(stderr, "cut mail %d: %s\n", repeated ? 8105 : 8104, why);
        return false;
    };
    if (!w.first_open() ||
        !w.mgr->submit_prompt(w.sid, "open the recipient turn", nullptr, false, w.clock.now_ms()).is_ok())
        return fail("cannot start Mock");
    w.settle();
    const auto turn = w.mgr->session(w.sid)->open_turn;
    if (!turn || w.prompts.size() != 1) return fail("expected a single open turn");
    if (repeated) {
        if (!w.restart(false)) return fail("cannot recover the interrupted turn");
        const auto& queued = w.mgr->session(w.sid)->queue;
        if (queued.size() != 1 || !queued.front().is_wake) return fail("expected one recovery wake");
    }
    w.prompts.clear();
    w.wire_sizes.clear();
    w.mock_writes.clear();
    w.observations.clear();
    if (!w.bus->set_duty("wren", bus::Duty::Off).ok) return fail("cannot hold the batch");
    const std::array<std::string, 2> bodies{
        "MIX1END " + std::string(600 * 1024, 'a'), "MIX2END " + std::string(600 * 1024, 'b')};
    std::vector<std::string> ids;
    for (const auto& body : bodies) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "large peer";
        req.body = body;
        const auto sent = w.bus->send(req);
        if (!sent.status.ok || sent.message_id.empty()) return fail("individual peer body refused");
        ids.push_back(sent.message_id);
    }
    if (repeated) {
        bus::ScheduleRequest timer;
        timer.from_session = w.to;
        timer.to = "wren";
        timer.subject = "self";
        timer.body = "MIX3END";
        timer.in = "5m";
        const auto receipt = w.bus->schedule(timer);
        if (!receipt.status.ok) return fail("cannot schedule the last item");
        ids.push_back(receipt.id + "@" + std::to_string(receipt.due_at_ms));
        // Fire on time. An overdue one-shot would be promoted ahead of both peers.
        w.clock.advance(5 * 60 * 1000);
        if (w.bus->tick() != 1) return fail("the self wake did not fire once");
    }
    // Available lets the recovery and its queued successor finish before
    // the remaining peer and self wake can enter a single immediate write.
    if (!w.prompts.empty() || !w.observations.empty() ||
        !w.bus->set_duty("wren", repeated ? bus::Duty::Available : bus::Duty::On).ok)
        return fail("mail escaped before dispatch");
    if (!repeated) mixed_checkpoint(w);
    const auto first = w.bus->dispatch_session(w.to);
    if (!first.status.ok || first.delivered_messages != 1 || first.attempted_messages != (repeated ? 6u : 3u))
        return fail("expected one accepted singleton after the rejected batches");
    if (repeated) mixed_checkpoint(w);
    const auto state = w.bus->snapshot();
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto msg = std::find_if(state.messages.begin(), state.messages.end(),
                                      [&](const auto& row) { return row.id == ids[i]; });
        if (msg == state.messages.end() || msg->replay_order != 0 ||
            msg->stage != (i == 0 ? bus::MessageStage::Delivered : bus::MessageStage::Queued) ||
            (msg->attempt != 0) != (i == 0))
            return fail("the first handoff must leave the suffix on the bus");
    }
    w.settle();
    if (repeated) {
        for (int i = 0; i < 2; ++i) {
            proto::Done done;
            done.turn = w.mgr->session(w.sid)->open_turn;
            if (!done.turn) return fail("expected the recovery wake then the queued peer");
            done.outcome = proto::Outcome::Ok;
            w.host.enqueue_stdout_all(proto::encode_driver_message(done));
            w.settle();
        }
    } else {
        const auto* s = w.mgr->session(w.sid);
        if (s->open_turn != turn || !s->pending_steers.empty() || s->turn_gives.size() != 2 ||
            s->turn_gives.front() == s->turn_gives.back())
            return fail("expected two distinct steers on the original turn");
    }
    const std::size_t offset = repeated ? 1 : 0;
    if (w.prompts.size() != offset + bodies.size()) return fail("unexpected number of writes");
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        if (w.prompts[i + offset].find(bodies[i]) == std::string::npos) return fail("incomplete or misplaced body");
    }
    const auto final_state = w.bus->snapshot();
    for (const auto& id : ids) {
        const auto msg = std::find_if(final_state.messages.begin(), final_state.messages.end(),
                                      [&](const auto& row) { return row.id == id; });
        if (msg == final_state.messages.end() || msg->stage != bus::MessageStage::Delivered ||
            msg->attempt == 0 || msg->replay_order != 0)
            return fail("original receipt missing after the split");
    }
    return true;
}
