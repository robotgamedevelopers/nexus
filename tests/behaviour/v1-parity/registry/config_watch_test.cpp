// nexus_config can return a bounded update. nexus_registry cannot stream a CLI watch.
#include "app/broker/registry_tool.h"
#include "core/tests/check.h"

#include <string>

using namespace nexus::app::broker;

int main() {
    JsonValue request = JsonValue::make_object();
    request.set("action", JsonValue::make_string("friend watch"));
    std::string action, grant;
    auto validate = [&] {
        action = "friend set";
        grant = "config.friend.set";
        return validate_config_request(request, action, grant);
    };

    CHECK(validate().empty());
    CHECK(action == "friend watch");
    CHECK(grant.empty());
    request.set("after", JsonValue::make_int(0));
    request.set("waitSeconds", JsonValue::make_int(0));
    CHECK(validate().empty());
    request.set("after", JsonValue::make_int(4294967296LL));
    request.set("waitSeconds", JsonValue::make_int(8));
    CHECK(validate().empty());
    CHECK(action == "friend watch");
    CHECK(grant.empty());

    for (const auto& bad : {JsonValue::make_int(-1), JsonValue::make_int(9), JsonValue::make_double(1.5),
                            JsonValue::make_string("8")}) {
        request.set("waitSeconds", bad);
        CHECK(validate() == "invalid watch cursor");
        CHECK(action.empty() && grant.empty());
    }
    request.set("waitSeconds", JsonValue::make_int(1));
    for (const auto& bad : {JsonValue::make_int(-1), JsonValue::make_bool(false), JsonValue::make_string("0")}) {
        request.set("after", bad);
        CHECK(validate() == "invalid watch cursor");
    }

    request = JsonValue::make_object();
    request.set("action", JsonValue::make_string("friend list"));
    request.set("waitSeconds", JsonValue::make_int(1));
    CHECK(validate() == "invalid watch cursor");
    request.set("waitSeconds", JsonValue::make_int(0));
    CHECK(validate().empty());
    request.set("after", JsonValue::make_int(0));
    CHECK(validate() == "invalid watch cursor");

    const GrantCheck allow_all = [](const std::string&, const std::string&) { return true; };
    for (bool admin : {false, true}) {
        grant = "registry.friend.set";
        const auto refusal = registry_permit({"friend", "watch"}, admin, "reader", allow_all, "", &grant);
        CHECK(refusal.find("friend watch streams until it is stopped") != std::string::npos);
        CHECK(refusal.find(R"(nexus_registry ["friend", "list"])") != std::string::npos);
        CHECK(grant.empty());
        CHECK(registry_permit({"friend", "list"}, admin, "reader", {}, "").empty());
    }
    return check::finish("config_watch_test");
}
