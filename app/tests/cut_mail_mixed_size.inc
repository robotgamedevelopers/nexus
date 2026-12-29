// Each body fits Mock on its own. Joined, even the bodies alone exceed its line limit.
bool mixed_size(World& w, bool replay) {
    if (!w.first_open()) return false;
    w.settle();
    if (!replay && !w.bus->set_duty("wren", bus::Duty::Off).ok) return false;

    const std::array<std::string, 2> bodies{
        "MIX1END " + std::string(600 * 1024, 'a'), "MIX2END " + std::string(600 * 1024, 'b')};
    std::array<std::string, 2> ids;
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        bus::SendRequest req;
        req.from_session = w.from;
        req.to = "wren";
        req.subject = "size";
        req.body = bodies[i];
        const auto receipt = w.bus->send(req);
        if (!receipt.status.ok || receipt.message_id.empty()) return false;
        ids[i] = receipt.message_id;
        if (replay) w.settle();
    }
    if (ids[0] == ids[1]) return false;
    constexpr auto person = "MIX3END";
    if (replay) {
        const auto* s = w.mgr->session(w.sid);
        if (!s || !s->open_turn || s->turn_gives.size() != 2 || w.prompts.size() != 2 ||
            w.prompts[0].find(bodies[0]) == std::string::npos || w.prompts[1].find(bodies[1]) == std::string::npos ||
            !w.mgr->submit_prompt(w.sid, person, nullptr, false, w.clock.now_ms()).is_ok()) return false;
    } else if (!w.prompts.empty() || !w.bus->set_duty("wren", bus::Duty::Available).ok) {
        return false;
    }
    mixed_checkpoint(w);
    w.prompts.clear();
    w.wire_sizes.clear();
    w.mock_writes.clear();
    w.observations.clear();
    if (replay) {
        // Crash once more after requeue, before acknowledging the original cut.
        if (!w.restart(true)) return false;
        w.offer_startup_replay();
        w.parked = mixed_snapshot(w);
        const auto& q = w.mgr->session(w.sid)->queue;
        if (!w.prompts.empty() || q.size() != 3 || !q[0].give || !q[1].give || q[0].give == q[1].give ||
            !q[0].replay_order || q[0].replay_order != q[1].replay_order ||
            q[0].text.find(bodies[0]) == std::string::npos || q[1].text.find(bodies[1]) == std::string::npos ||
            q[2].text != person) return false;
        w.settle();
    } else {
        const auto first = w.bus->dispatch_session(w.to);
        if (!first.status.ok || first.attempted_messages != 3 || first.delivered_messages != 1) return false;
    }

    // Finish the first ordinary turn before the next dispatch, so both chunks are openers.
    const std::size_t writes = replay ? 3 : 2;
    for (std::size_t i = 0; i < writes; ++i) {
        const auto* s = w.mgr->session(w.sid);
        if (!s || !s->open_turn || w.prompts.size() != i + 1) return false;
        const auto& line = w.prompts[i];
        if (i < bodies.size()) {
            if (!s->open_turn_is_peer || line.find(bodies[i]) == std::string::npos ||
                line.find("(id " + ids[i] + ")") == std::string::npos) return false;
        } else if (s->open_turn_is_peer || s->open_turn_is_wake || line.find(person) == std::string::npos) {
            return false;
        }
        proto::Done done;
        done.turn = s->open_turn;
        done.outcome = proto::Outcome::Ok;
        w.host.enqueue_stdout_all(proto::encode_driver_message(done));
        w.settle();
    }
    const auto* end = w.mgr->session(w.sid);
    return end && !end->open_turn && end->queue.empty() && w.prompts.size() == writes;
}
