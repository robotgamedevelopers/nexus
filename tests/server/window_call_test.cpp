#include <cstdio>
#include <string>

#include "server/ui_call.h"
#include "server/window_call.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    using namespace nexus::server;
    nexus::driver::House h;
    h.verb = "check";
    h.value = R"({"version":1,"settings":{}})";
    std::string request;
    CHECK(uiRequest("ada", h, "now", &request).empty());
    CHECK(request == R"({"verb":"check","config":{"version":1,"settings":{}}})");
    h.verb = "apply";
    CHECK(!uiRequest("ada", h, "now", &request).empty());
    h.who = "asked here";
    CHECK(uiRequest("ada", h, "now", &request).empty());
    CHECK(request.find(R"("ai":"ada","time":"now")") != std::string::npos);
    h.value = "{";
    CHECK(!uiRequest("ada", h, "now", &request).empty());
    WindowCall a, b;
    CHECK(a.begin(5, 100, request, {7, 8, 9, "first"}));
    CHECK(!a.begin(6, 101, request, {7, 8, 9, "second"}));
    CHECK(b.begin(7, 102, request, {7, 8, 9, "other"}));
    CHECK(!a.matches(0) && !b.matches(5) && !a.matches(7));
    CHECK(!a.expired(15099) && a.expired(15100));
    CHECK(a.matches(5) && a.target.nonce == "first" && a.body == request);
    CHECK(!uiAnswer("first", "mac", R"({"ok":true})").receipt.empty());
    CHECK(!uiAnswer("first", "mac", R"({"ok":false,"why":"bad"})").error.empty());
    CHECK(!uiAnswer("first", "mac", "").error.empty());
    a = {};
    CHECK(!a.matches(5) && a.body.empty() && a.target.nonce.empty());
    CHECK(b.matches(7));
    return 0;
}
