// Included in nexus::app::broker. Match houseFields in drivers/claude/src/house.ts
// before consulting the server's House, which validates and persists the report.
BrokerInfraResult call_rough_edge(house::House* home, const CallerContext& caller,
                                  const JsonValue& args, std::uint64_t now) {
    BrokerInfraResult result;
    result.domain = caller.access_domain();
    result.capability = "nexus_rough_edge";
    result.target = caller.ai_name;
    auto refuse = [&](const std::string& why) {
        result.refused = true;
        result.text = why;
        return result;
    };
    if (!args.is_object()) return refuse("Unknown field \"arguments\".");
    for (const auto& entry : args.object_val) {
        const auto& key = entry.first;
        if (key != "action" && key != "did" && key != "happened" && key != "expected" && key != "how_often")
            return refuse("Unknown field \"" + key + "\".");
    }

    const auto* action = args.find("action");
    result.action = !action || action->is_null() ? "report"
                    : action->is_string() ? action->string_val : dump_json(*action);
    if (result.action != "report" && result.action != "mine")
        return refuse("Unknown action \"" + result.action + "\": use report or mine.");

    std::string often;
    if (result.action == "report") {
        if (!args.find("did") || !args.find("happened") || !args.find("expected"))
            return refuse("A report needs did, happened and expected.");
        for (const char* key : {"did", "happened", "expected"}) {
            const auto* field = args.find(key);
            if (!field->is_string()) return refuse(std::string(key) + " is text.");
            const auto size = field->string_val.size();
            if (size > house::kEdgeTextMax)
                return refuse(std::string(key) + " is " + std::to_string(size) + " bytes; at most " +
                              std::to_string(house::kEdgeTextMax) + ".");
        }
        if (args.find("how_often") && (!args.get_string("how_often", often) ||
            (often != "once" && often != "sometimes" && often != "often" && often != "always")))
            return refuse("how_often is once, sometimes, often or always.");
    }

    if (!home || caller.ai_name.empty()) return refuse("This server keeps no house (its log says why).");
    const auto reply = result.action == "mine"
        ? home->mine(caller.ai_name)
        : home->report(caller.ai_name, caller.health.harness, args.find("did")->string_val,
                       args.find("happened")->string_val, args.find("expected")->string_val, often, now);
    if (!reply.error.empty()) return refuse(reply.error);
    result.ok = true;
    result.text = reply.receipt;
    return result;
}
