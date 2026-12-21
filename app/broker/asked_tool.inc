// Included inside nexus::app::broker. Match drivers/rpc/nexus_rpc/house_tool.py.
BrokerInfraResult call_asked(house::House* home, const CallerContext& caller, const JsonValue& args,
                             std::uint64_t now) {
    BrokerInfraResult result;
    result.capability = "nexus_asked";
    result.domain = caller.access_domain();
    result.target = caller.ai_name;
    auto refuse = [&](std::string text) {
        result.refused = true;
        result.text = std::move(text);
        return result;
    };
    for (const auto& field : args.object_val) {
        const auto& key = field.first;
        if (key != "action" && key != "round" && key != "good" && key != "comfortable" && key != "love")
            return refuse("Unknown field \"" + key + "\".");
    }
    const auto* action = args.find("action");
    if (action && !action->is_null())
        result.action = action->is_string() ? action->string_val : dump_json(*action);
    if (result.action != "show" && result.action != "answer")
        return refuse("Unknown action \"" + result.action + "\": use show or answer.");

    std::string round, good, comfortable, love;
    if (result.action == "answer") {
        // YYYY-MM-DD optionally followed by a dash and a numeric suffix.
        auto valid_round = [](const std::string& id) {
            if (id.size() < 10 || id.size() == 11) return false;
            for (std::size_t i = 0; i < id.size(); ++i) {
                if (i == 4 || i == 7 || i == 10) {
                    if (id[i] != '-') return false;
                } else if (id[i] < '0' || id[i] > '9') return false;
            }
            return true;
        };
        if (!args.get_string("round", round) || !valid_round(round))
            return refuse("round is the round's name, as show gives it (like 2026-12-01).");
        bool supplied = false;
        const std::pair<const char*, std::string*> fields[] = {
            {"good", &good}, {"comfortable", &comfortable}, {"love", &love}};
        for (const auto& [key, text] : fields) {
            const auto* value = args.find(key);
            if (!value) continue;
            supplied = true;
            if (!value->is_string()) return refuse(std::string(key) + " is text.");
            const auto size = value->string_val.size();
            if (size > house::kAnswerMax)
                return refuse(std::string(key) + " is " + std::to_string(size) + " bytes; at most " +
                              std::to_string(house::kAnswerMax) + ".");
            *text = value->string_val;
        }
        if (!supplied) return refuse("An answer needs at least one of good, comfortable and love.");
    }
    if (!home || caller.ai_name.empty())
        return refuse("This server keeps no house (its log says why).");
    auto reply = result.action == "show"
        ? home->show(caller.ai_name)
        : home->answer(caller.ai_name, caller.health.harness, round, good, comfortable, love, now);
    result.ok = reply.error.empty();
    result.text = result.ok ? std::move(reply.receipt) : std::move(reply.error);
    return result;
}
