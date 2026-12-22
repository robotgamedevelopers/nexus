#include "app/engine/own_port.h"

#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::broker {
namespace {

bool take_string(const JsonValue& args, const char* key, bool& has, std::string& out, bool& bad) {
    const JsonValue* value = args.find(key);
    if (value == nullptr) return true;
    has = true;
    if (!value->is_string()) {
        bad = true;
        return false;
    }
    out = value->string_val;
    return true;
}

}  // namespace

JobsOwnPort::JobsOwnPort(jobs::OwnedLedger& ledger, jobs::EndedNoticeBoard& notices,
                         std::function<jobs::OwnLedgerFacts(const CallerContext&)> facts)
    : ledger_(ledger), notices_(notices), facts_(std::move(facts)) {}

BrokerInfraResult JobsOwnPort::call(const CallerContext& caller, const JsonValue& args) {
    jobs::OwnCall call;
    if (!args.is_object()) {
        call.bad_type = true;
    } else {
        static const std::set<std::string_view> kAllowed = {"action", "id", "what", "until", "how_to_stop"};
        for (const auto& kv : args.object_val) {
            if (kAllowed.count(kv.first) == 0) call.unknown_key = true;
        }
        if (const JsonValue* action = args.find("action")) {
            if (!action->is_string()) call.bad_type = true;
            else call.action = action->string_val;
        }
        take_string(args, "what", call.has_what, call.what, call.bad_type);
        take_string(args, "id", call.has_id, call.id, call.bad_type);
        take_string(args, "until", call.has_until, call.until, call.bad_type);
        take_string(args, "how_to_stop", call.has_how, call.how_to_stop, call.bad_type);
    }
    const jobs::OwnLedgerFacts facts = facts_ ? facts_(caller) : jobs::OwnLedgerFacts{};
    const jobs::OwnAnswer answer = jobs::answer_own(ledger_, notices_, caller.ai_name, call, facts);
    BrokerInfraResult result;
    result.ok = answer.ok;
    result.refused = !answer.ok;
    result.text = answer.text;
    result.action = call.action;
    result.capability = call.action.empty() ? std::string("own") : "own." + call.action;
    result.target = call.id;
    result.domain = caller.access_domain();
    return result;
}

}  // namespace nexus::app::broker
