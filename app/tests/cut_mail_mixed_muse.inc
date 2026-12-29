// A ready Muse host can take both one-shots in one write. Changing model
// defers the first write until setModel answers, after the bus took the batch.
bool mixed_muse(World& w, bool deferred) {
    struct Muse {
        std::string pending;
        unsigned changes = 0;
        unsigned turns = 0;
    };
    auto muse = std::make_shared<Muse>();
    w.extra = [&w, muse](std::string_view line) -> std::vector<std::string> {
        drivers::JsonValue call;
        if (!drivers::parse_json(line, call).is_ok() || !call.get("id")) return {};
        const auto method = call.get_str("method");
        if (method == "session/setModel") {
            ++muse->changes;
            muse->pending = call.get("id")->dump();
            return {};
        }
        if (method == "turn/start") {
            const auto* params = call.get("params");
            if (!params) return {};
            const auto prompt = params->get_str("displayText");
            if (!prompt) return {};
            // The first input can have a separate instructions prelude. Preserve every
            // fixture token in text-part order, independently of the displayed copy.
            MixedIds ids;
            const auto* input = params->get("input");
            if (input && input->as_array()) {
                for (const auto& part : *input->as_array()) {
                    if (part.get_str("type") != "text") continue;
                    const auto tokens = mixed_tokens(part.get_str("text").value_or(""));
                    ids.insert(ids.end(), tokens.begin(), tokens.end());
                }
            }
            w.muse_inputs.push_back(std::move(ids));
            w.wire_sizes.push_back(line.size());
            w.prompts.push_back(*prompt);
            const auto turn = std::to_string(++muse->turns);
            return {drivers::muse_answers::result(call.get("id")->dump(), R"({"turnId":"mixed-)" + turn + R"("})")};
        }
        return drivers::muse_answers::at_start(line, "cut-mail-muse", "model-a");
    };

    const auto failed = [&](int line) {
        std::fprintf(stderr, "mixed Muse at line %d: deferred=%d changes=%u turns=%u pending=%d frames=%zu offers=%zu\n",
                     line, deferred, muse->changes, muse->turns, !muse->pending.empty(), w.prompts.size(), w.observations.size());
        return false;
    };
    if (!w.first_open()) return failed(__LINE__);
    auto cfg = w.mgr->session(w.sid)->config;
    cfg.harness = drivers::Harness::Muse;
    cfg.model = "model-a";
    cfg.project_dir = cfg.account_home;
    if (!w.mgr->create_or_update_session(cfg).is_ok() || !w.mgr->start_driver(w.sid).is_ok()) return failed(__LINE__);
    for (int i = 0; i < drivers::muse_answers::kStartPolls; ++i) w.settle();
    const auto* idle = w.mgr->session(w.sid);
    if (!idle || !idle->driver_alive || idle->open_turn || w.mgr->driver_not_ready(w.sid) ||
        muse->turns || muse->changes) return failed(__LINE__);
    if (deferred && !w.mgr->set_model_or_effort(w.sid, true, "muse-wonder-1.0").is_ok()) return failed(__LINE__);
    w.prompts.clear();
    w.wire_sizes.clear();
    w.muse_inputs.clear();
    w.observations.clear();

    const auto peer = w.bus->schedule(bus::ScheduleRequest{
        w.from, {}, "wren", "External one-shot", "MIX1END", "", "5m", "", ""});
    const auto self = w.bus->schedule(bus::ScheduleRequest{
        w.to, {}, "wren", "Self one-shot", "MIX2END", "", "6m", "", ""});
    if (!peer.status.ok || !self.status.ok || peer.id.empty() || self.id.empty() || peer.id == self.id ||
        peer.due_at_ms >= self.due_at_ms || peer.every_ms || self.every_ms) return failed(__LINE__);
    w.clock.advance(8 * 60 * 1000);
    // Poll the driver at the new time before tick dispatches. Otherwise a
    // setModel begun here appears eight minutes old at its first poll.
    w.settle();
    const auto staged = w.bus->snapshot();
    const auto occurrence = [&](const auto& receipt) {
        const auto id = receipt.id + "@" + std::to_string(receipt.due_at_ms);
        return std::find_if(staged.messages.begin(), staged.messages.end(),
                            [&](const auto& message) { return message.id == id; });
    };
    const auto external = occurrence(peer);
    const auto own = occurrence(self);
    if (external == staged.messages.end() || own == staged.messages.end() ||
        !external->from_timer || !own->from_timer || external->from_session != w.from || own->from_session != w.to ||
        !external->attempt || external->stage != bus::MessageStage::Delivered) return failed(__LINE__);
    if (deferred) {
        if (muse->changes != 1 || muse->pending.empty() || !w.prompts.empty() ||
            own->attempt || own->stage == bus::MessageStage::Delivered) return failed(__LINE__);
        const auto* waiting = w.mgr->session(w.sid);
        if (!waiting || !waiting->open_turn || waiting->opening_give != external->attempt ||
            waiting->unwritten_turn_gives != std::vector<std::uint64_t>{waiting->opening_give}) return failed(__LINE__);
        mixed_checkpoint(w);
        w.host.enqueue_stdout_all(drivers::muse_answers::result(muse->pending, "{}"));
        muse->pending.clear();
        w.settle();
    } else if (own->stage != bus::MessageStage::Delivered || own->attempt != external->attempt) {
        return failed(__LINE__);
    }
    const unsigned expected = deferred ? 2u : 1u;
    for (unsigned turn = 1; turn <= expected; ++turn) {
        if (muse->turns != turn || !w.mgr->session(w.sid)->open_turn) return failed(__LINE__);
        w.host.enqueue_stdout_all(
            R"({"method":"turn/completed","params":{"sessionId":"cut-mail-muse","turnId":"mixed-)" +
            std::to_string(turn) + R"(","terminal":"completed"}})");
        w.settle();
    }
    const auto* done = w.mgr->session(w.sid);
    return (done && !done->open_turn && done->queue.empty() && muse->turns == expected &&
           muse->changes == (deferred ? 1u : 0u)) || failed(__LINE__);
}
