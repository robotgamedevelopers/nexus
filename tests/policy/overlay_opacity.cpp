// The overlay is fully opaque (Glenn, 2026-12-04: "100% opacity the end. go."): the shipped client policy
// (policy/rules/client/window.star with policy/rules/config.json, run with no applied bundle) answers app.window with
// overlay_opacity 1; the rule's fallback for a profile that omits the field is 1; and the window's own fallback when no
// policy answers (src/style.h kOverlayOpacity) is 1. Each check is red with a lower value planted. Pure logic and the
// repository's own sources: no clock, no network.
#include "policy/host.h"

#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

namespace {
int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string source(const char* path) {
    std::ifstream in(std::string(NEXUS_SOURCE_DIR) + "/" + path);
    std::ostringstream text;
    text << in.rdbuf();
    if (!in) std::fprintf(stderr, "cannot read %s/%s\n", NEXUS_SOURCE_DIR, path);
    return text.str();
}

// The number that `pattern`'s first group captures in `text`, or -1 when it is not there.
double number(const std::string& text, const std::string& pattern) {
    std::smatch match;
    if (!std::regex_search(text, match, std::regex(pattern))) return -1;
    return std::stod(match[1].str());
}
} // namespace

int main() {
    nexus::policy::Host client("client");
    std::string why;
    // The same minimal state src/window_app.cpp's windowPolicyProblem passes for the AI tab.
    const auto window = client.decide({}, "app.window",
        R"({"tab":"ai","type":"","prompt_open":true,"has_status":false,"active_tab":0,)"
        R"("account_picker_open":false,"needs_sign_in":false,"tab_count":1,"group":"","ui":{},)"
        R"("sign_in_account":null})",
        why);
    if (!why.empty()) std::fprintf(stderr, "app.window: %s\n", why.c_str());
    CHECK(why.empty());
    const double shipped = number(window, R"("overlay_opacity"\s*:\s*([0-9.eE+-]+))");
    std::printf("shipped overlay_opacity: %g\n", shipped);
    CHECK(shipped == 1);  // behaviour: overlay-fully-opaque
    const double fallback = number(source("policy/rules/client/window.star"),
        R"(config\.get\("overlay_opacity",\s*([0-9.]+)\))");
    std::printf("window.star fallback: %g\n", fallback);
    CHECK(fallback == 1);
    const double native = number(source("src/style.h"), R"(kOverlayOpacity\s*=\s*([0-9.]+)f?;)");
    std::printf("style::kOverlayOpacity: %g\n", native);
    CHECK(native == 1);
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
