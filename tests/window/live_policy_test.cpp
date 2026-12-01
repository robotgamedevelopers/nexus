// A client policy edit reaches the running window with no relaunch (docs/ui-configuration.md, "Changing the UI live"):
// the window's own reading of the policy (window_app.h WindowApplication::update) adopts an edited bundle at its next
// update, and refuses an edit whose answer is invalid whole, keeping the last good policy and saying why. The bundles
// are adopted through policy::Host::adopt, as the window's watcher adopts them: no watcher thread, no clock, no
// network; the bundles are files in the test's own working directory.

#include <cstdio>
#include <fstream>
#include <string>

#include "policy/host.h"
#include "policy/stale.h"
#include "window_app.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The packaged client bundle with `settings` (JSON members) set at the top of its config, written to `name`. The bundle's
// config is its last member, and a later member of the same name wins, so they are appended at its end.
std::string bundleWith(const std::string& packaged, const std::string& settings, const std::string& name) {
    std::string text = packaged;
    if (text.size() < 2 || text.compare(text.size() - 2, 2, "}}") != 0) {
        std::fprintf(stderr, "the packaged bundle does not end with its config\n");
        ++failures;
        return name;
    }
    text.insert(text.size() - 2, "," + settings);
    std::ofstream(name) << text;
    return name;
}

const std::string kUi = R"({"tabs":[)"
    R"({"kind":"ai","label":"rowan","group":"","type":""},)"
    R"({"kind":"ai","label":"stella","group":"","type":""}],)"
    R"("dismissed":false,"help_visible":false,"draft":"","logout":false})";

void update(nexus::policy::Host& host, nexus::WindowApplication& window, std::size_t tab) {
    window.update(host, "ai", "", true, false, tab, 2, "", {}, false, {}, kUi);
}

} // namespace

int main() {
    std::string why;
    const auto packaged = nexus::policy::packagedBundle("client", why);
    CHECK(why.empty() && !packaged.empty());

    nexus::policy::Host host("client");
    nexus::WindowApplication window;
    update(host, window, 0);
    // The shipped motion of both curves is the eased one (window.star scanner_motion, caret_motion).
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);
    CHECK(window.surface.prompt.caretMotion == nexus::Motion::Ease);
    CHECK(window.refused.empty());

    // An edit of scanner_motion, adopted: the next update draws with it. No relaunch, no new window.
    const auto linear = bundleWith(packaged, R"("transcript_style":{"scanner_motion":"linear"},"prompt_style":{"caret_motion":"linear"})",
        "linear.bundle.json");
    CHECK(host.adopt(linear, why) != 0 && why.empty());
    update(host, window, 0);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    CHECK(window.surface.prompt.caretMotion == nexus::Motion::Linear);
    CHECK(window.refused.empty());

    // An edit whose answer is invalid is refused whole: the last good policy stays, and one line says why.
    const auto bad = bundleWith(packaged, R"("transcript_style":{"scanner_motion":"wobbly"})", "bad.bundle.json");
    CHECK(host.adopt(bad, why) != 0 && why.empty());
    update(host, window, 0);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    CHECK(window.surface.prompt.caretMotion == nexus::Motion::Linear);
    CHECK(window.refused.find("scanner_motion must be \"ease\" or \"linear\"") != std::string::npos);
    if (!window.refused.empty()) std::printf("refused: %s\n", window.refused.c_str());
    // The good policy is the one in use, not a copy of its last answer: another tab's answer is still the good one's.
    update(host, window, 1);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);

    // A bundle that does not compile is never adopted: the program in use stays.
    std::ofstream("broken.bundle.json") << "{ not json";
    CHECK(host.adopt("broken.bundle.json", why) == 0 && !why.empty());
    update(host, window, 0);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);

    // The next good edit is adopted at once, and the refusal goes.
    window.refused = "stale";
    const auto ease = bundleWith(packaged, R"("transcript_style":{"scanner_motion":"ease"})", "ease.bundle.json");
    CHECK(host.adopt(ease, why) != 0 && why.empty());
    update(host, window, 0);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);
    CHECK(window.refused.empty());

    // A bad edit with nothing good before it in this host (the first answer read) is not a live refusal: the window uses
    // the packaged rules, as before.
    nexus::policy::Host fresh("client");
    nexus::WindowApplication first;
    CHECK(fresh.adopt(bad, why) != 0);
    update(fresh, first, 0);
    CHECK(first.refused.empty());

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("live policy: an edit is adopted at the next update; a bad one is refused and the last good stays\n");
    return 0;
}
