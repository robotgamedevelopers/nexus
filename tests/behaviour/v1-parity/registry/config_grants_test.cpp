#include "app/broker/registry_tool.h"
#include "core/tests/check.h"

using nexus::app::broker::JsonValue;
using nexus::app::broker::validate_config_request;

namespace {

void check_request(const std::string& requested, bool named, const std::string& expected_grant) {
    auto args = JsonValue::make_object();
    args.set("action", JsonValue::make_string(requested));
    if (named) args.set("name", JsonValue::make_string("example"));

    // A preview needs the same grant as the write. Explicit zero values are inert in the Go helper.
    args.set("fields", JsonValue::make_object());
    args.set("reason", JsonValue::make_string(""));
    args.set("runId", JsonValue::make_string(""));
    for (const std::string mode : {"absent", "false", "true"}) {
        if (mode != "absent") args.set("dryRun", JsonValue::make_bool(mode == "true"));
        std::string action = "stale", grant = "stale";
        const auto refusal = validate_config_request(args, action, grant);
        const bool valid = mode != "true" || !expected_grant.empty();
        const auto detail = requested + " dryRun=" + mode + " action=" + action + " grant=" + grant + " " + refusal;
        check::report(refusal.empty() == valid, "expected validation result", __FILE__, __LINE__, detail);
        check::report(action == (valid ? requested : ""), "expected action", __FILE__, __LINE__, detail);
        check::report(grant == expected_grant, "exact config grant", __FILE__, __LINE__, detail);
    }
}

}  // namespace

int main() {
    for (const std::string kind : {"machine", "service", "friend", "harness", "provider", "model", "rented"}) {
        check_request(kind + " list", false, "");
        check_request(kind + " show", true, "");
        for (const std::string op : {"add", "set", "remove"}) {
            check_request(kind + " " + op, true, "config." + kind + "." + op);
        }
    }
    for (const auto* read : {"history", "inventory", "friend watch", "fleet targets", "fleet rented"}) {
        check_request(read, false, "");
    }
    auto request = JsonValue::make_object();
    request.set("name", JsonValue::make_string("HEAD"));
    request.set("action", JsonValue::make_string("fleet commit-guard"));
    std::string action, grant;
    CHECK(validate_config_request(request, action, grant) == "missing project binding");
    CHECK(action.empty() && grant.empty());
    request.set("runId", JsonValue::make_string("run-1"));
    for (const auto* job : {"fleet apply", "fleet status", "fleet cancel"}) {
        request.set("action", JsonValue::make_string(job));
        CHECK(validate_config_request(request, action, grant) == "missing fleet session binding");
        CHECK(action.empty() && grant.empty());
    }
    request.set("action", JsonValue::make_string("machine show"));
    CHECK(validate_config_request(request, action, grant) == "runId only applies to fleet jobs");
    request.set("runId", JsonValue::make_int(1));
    CHECK(!validate_config_request(request, action, grant).empty());
    return check::finish("config_grants");
}
