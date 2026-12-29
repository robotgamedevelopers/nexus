// A written opener contains both a self-wake and mail. Only the mail returns,
// so the replay alone cannot continue the entire interrupted turn.
bool mixed_partial(World& w) {
    const auto fail = [](const char* why) {
        std::fprintf(stderr, "cut_mail_walk: mixed partial replay: %s\n", why);
        return false;
    };
    if (!w.first_open()) return fail("cannot open fixture");
    w.settle();
    bus::ScheduleRequest wake;
    wake.from_session = w.to;
    wake.to = "wren";
    wake.subject = "self wake";
    wake.body = "MIX1END";
    wake.in = "5m";
    const auto scheduled = w.bus->schedule(wake);
    if (!scheduled.status.ok || scheduled.id.empty()) return fail("cannot schedule self-wake");
    const auto occurrence = scheduled.id + "@" + std::to_string(scheduled.due_at_ms);

    // Keep both receipts on the bus until the same idle poll.
    bus::DriverSessionState waiting;
    waiting.not_ready = true;
    w.bus->on_driver_poll(w.to, waiting);
    w.clock.advance(6 * 60 * 1000);
    if (w.bus->tick() != 1) return fail("self-wake did not fire");
    bus::SendRequest mail;
    mail.from_session = w.from;
    mail.to = "wren";
    mail.subject = "peer";
    mail.body = "MIX2END";
    const auto sent = w.bus->send(mail);
    if (!sent.status.ok || sent.message_id.empty() || !w.prompts.empty()) return fail("cannot queue both bodies");
    w.settle();
    const auto* s = w.mgr->session(w.sid);
    if (!s || !s->open_turn || !s->open_turn_is_peer || !s->opening_give ||
        s->turn_gives.size() != 1 || s->turn_gives.front() != s->opening_give || w.prompts.size() != 1 ||
        w.prompts.front().find(wake.body) >= w.prompts.front().find(mail.body) ||
        w.prompts.front().find(mail.body) == std::string::npos)
        return fail("expected one written opener containing the self-wake and peer mail");
    const auto attempt = s->opening_give;
    const auto receipts = [&](bool replayed) {
        const auto snapshot = w.bus->snapshot();
        const auto delivered = [&](const std::string& id, bool self) {
            return std::count_if(snapshot.messages.begin(), snapshot.messages.end(), [&](const auto& m) {
                const bool again = replayed && !self;
                return m.id == id && m.from_timer == self && m.stage == bus::MessageStage::Delivered &&
                       m.attempt != 0 && (m.attempt != attempt) == again && m.given_again == again;
            }) == 1;
        };
        return delivered(occurrence, true) && delivered(sent.message_id, false);
    };
    if (!receipts(false)) return fail("opener did not share one delivery attempt");
    mixed_checkpoint(w);
    w.prompts.clear();
    w.wire_sizes.clear();
    w.mock_writes.clear();
    w.observations.clear();
    if (!w.restart(false)) return fail("cold reopen failed");
    w.offer_startup_replay();
    const auto& queue = w.mgr->session(w.sid)->queue;
    if (!w.prompts.empty() || queue.size() != 2 || !queue.front().is_wake || !queue.back().replay_order ||
        queue.back().text.find(mail.body) == std::string::npos)
        return fail("expected a continuation ahead of the partial replay");
    w.settle();
    for (std::size_t i = 0; i < 2; ++i) {
        const auto* active = w.mgr->session(w.sid);
        if (!active || !active->open_turn || w.prompts.size() != i + 1 ||
            active->open_turn_is_wake != (i == 0) || active->open_turn_is_peer != (i == 1))
            return fail("expected the system wake and the peer replay in separate turns");
        proto::Done done;
        done.turn = active->open_turn;
        done.outcome = proto::Outcome::Ok;
        w.host.enqueue_stdout_all(proto::encode_driver_message(done));
        w.settle();
    }
    const auto* end = w.mgr->session(w.sid);
    if (!end || end->open_turn || !end->queue.empty() || w.prompts.size() != 2 || !receipts(true))
        return fail("unexpected writes or delivery receipts");
    const auto& first = w.prompts.front();
    const auto& second = w.prompts.back();
    constexpr auto resume = "The session was interrupted. Please continue";
    constexpr auto warning = "(From nexus: this message is given to you again";
    if (first.find(resume) == std::string::npos || first.find(resume) != first.rfind(resume) ||
        first.find(warning) != std::string::npos || first.find(mail.body) != std::string::npos ||
        first.find(wake.body) != std::string::npos || second.find(wake.body) != std::string::npos ||
        second.find(resume) != std::string::npos || second.find("(id " + sent.message_id + ")") >= second.find(mail.body) ||
        second.find(mail.body) != second.rfind(mail.body) || second.find(mail.body) >= second.find(warning) ||
        second.find(warning) == std::string::npos)
        return fail("expected one continuation, then the original peer ID with its resend warning");
    return true;
}
