// A client policy edit reaches the running window with no relaunch (docs/ui-configuration.md, "Changing the UI live"):
// the window's own reading of the policy (window_app.h WindowApplication::update) adopts an edited bundle at its next
// update, and refuses an edit whose answer is invalid whole, keeping the last good policy and saying why. The bundles
// are adopted through policy::Host::adopt, as the window's watcher adopts them: no watcher thread, no clock, no
// network; the bundles are files in the test's own working directory.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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

// The window's verdict beside the bundles (policy.verdict.json), as `nexus-policy apply client` reads it.
std::string verdict() {
    std::ifstream in("policy.verdict.json");
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// A bundle file's stamp as the policy runtime gives it (lib.rs stamp): FNV-1a over its bytes, 16 hex digits.
std::string stampOf(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const unsigned char c : bytes) {
        h ^= c;
        h *= 0x100000001b3ull;
    }
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    return hex;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void update(nexus::policy::Host& host, nexus::WindowApplication& window, std::size_t tab) {
    window.update(host, "ai", "", true, false, tab, 2, "", {}, false, {}, kUi);
}

uint64_t tick(nexus::policy::Host& host, nexus::WindowApplication& window) {
    return window.refreshPolicy(host, [&](uint64_t ready) {
        window.update(host, "ai", "", true, false, 0, 2, "", {}, false, {}, kUi, nullptr, nullptr, ready);
    });
}

// The overlay has never drawn. The second program passes every one-tab probe, but fails for this window's two tabs.
// Record what the program actually did for UiBundleLiveTrace.tla, including the absence of a second verdict on reveal.
void beforeReveal(const std::string& packaged, const std::string& linear, const char* tracePath, bool duplicate) {
    std::string source = packaged;
    const auto marker = source.find(R"(        count = state.get(\"tab_count\", 0))");
    CHECK(marker != std::string::npos);
    if (marker == std::string::npos) return;
    source.insert(marker, R"(        if state.get(\"tab_count\", 0) > 1:\n            return None\n)");
    const std::string path = "context.bundle.json";
    std::ofstream(path, std::ios::binary) << source;
    nexus::policy::Host host("client");
    nexus::WindowApplication window;
    std::string why;
    std::ofstream trace;
    if (tracePath) {
        trace.open(tracePath);
        trace << "---- MODULE UiBundleLiveTraceData ----\nTrace == <<\n";
    }
    const auto record = [&](const char* event, const char* kind, bool last) {
        const auto file = verdict();
        const auto result = file.empty() ? "none" : has(file, "\"applied\":true") ? "yes" : "no";
        const auto live = window.transcriptStyle.scannerMotion == nexus::Motion::Linear ? 1 : 0;
        CHECK(live == 1);
        if (tracePath)
            trace << "[event |-> \"" << event << "\", kind |-> \"" << kind << "\", verdict |-> \""
                  << (last && duplicate ? "no" : result) << "\", live |-> " << live << (last ? "]\n" : "],\n");
    };
    CHECK(host.adopt(linear, why) != 0);
    tick(host, window);
    CHECK(has(verdict(), stampOf(linear)) && has(verdict(), "\"applied\":true"));
    record("load", "good", false);
    CHECK(host.adopt(path, why) != 0);
    CHECK(nexus::windowPolicyProblem(host).empty());
    tick(host, window);
    CHECK(has(verdict(), stampOf(path)) && has(verdict(), "\"applied\":false") && window.refusals == 1);
    record("load", "context", false);
    CHECK(std::filesystem::remove("policy.verdict.json"));
    update(host, window, 0);
    CHECK(verdict().empty() && window.refusals == 1);
    record("frame", "context", true);
    if (tracePath) {
        trace << ">>\n====\n";
        trace.close();
        CHECK(trace.good());
    }
}

} // namespace

int main(int argc, char** argv) {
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
    // Taken: the verdict beside it says so, for that bundle.
    CHECK(has(verdict(), "\"bundle\":\"" + stampOf(linear) + "\"") && has(verdict(), "\"applied\":true"));
    CHECK(window.refusals == 0);

    // An edit whose answer is invalid is refused whole: the last good policy stays, and one line says why.
    const auto bad = bundleWith(packaged, R"("transcript_style":{"scanner_motion":"wobbly"})", "bad.bundle.json");
    CHECK(host.adopt(bad, why) != 0 && why.empty());
    update(host, window, 0);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    CHECK(window.surface.prompt.caretMotion == nexus::Motion::Linear);
    CHECK(window.refused.find("scanner_motion must be \"ease\" or \"linear\"") != std::string::npos);
    if (!window.refused.empty()) std::printf("refused: %s\n", window.refused.c_str());
    // Whoever applied it gets the reason back (the owner, 2026-12-04: "yes. if you can't update it, you fall back and try
    // again."): the verdict for that bundle, refused, with the reason. Nothing is drawn in the person's window (Glenn,
    // 2026-12-05: "please don't show me stuff like this"; session_menu_unit refusedPolicyDrawsNothing).
    CHECK(window.refusals == 1);
    std::printf("verdict: %s\n", verdict().c_str());
    CHECK(has(verdict(), "\"bundle\":\"" + stampOf(bad) + "\"") && has(verdict(), "\"applied\":false") &&
          has(verdict(), "scanner_motion must be"));
    // The good policy is the one in use, not a copy of its last answer: another tab's answer is still the good one's.
    update(host, window, 1);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);

    // The reason names the setting, never the long list of every part (Glenn, 2026-12-05, of "invalid UI settings, key
    // chord, tab_style, prompt_style, window flag, tab_titles or account_items; check the client window contract in
    // docs/policy.md": "please don't show me stuff like this"). Plant: readSurface without its why (the generic line).
    for (const auto& [settings, named] : {std::pair<std::string, std::string>{R"("tab_style":{"opacity":7})", "tab_style"},
            {R"("ui_flags":{"mac_mode":"yes"})", "ui_flags.mac_mode"}, {R"("ui_style":{"no_such_size":3})", "ui_style.no_such_size"}}) {
        const auto file = bundleWith(packaged, settings, "named.bundle.json");
        CHECK(host.adopt(file, why) != 0 && why.empty());
        update(host, window, 0);
        if (!has(window.refused, named)) std::printf("refused (wanted %s): %s\n", named.c_str(), window.refused.c_str());
        CHECK(has(window.refused, named) && !has(window.refused, "key chord, tab_style, prompt_style"));
        CHECK(has(verdict(), "\"applied\":false") && has(verdict(), named));
        CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    }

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
    // Fixed and applied again, it is live with no restart, and its verdict says it was taken; no refusal counted.
    CHECK(has(verdict(), "\"bundle\":\"" + stampOf(ease) + "\"") && has(verdict(), "\"applied\":true"));
    CHECK(window.refusals == 4);

    // The overlay's policy timer runs without a frame. Feed it ready generations directly, with no watcher or clock.
    // A refused edit must be rolled back before the timer reads even the hotkey, and before another edit can replace
    // the last good program. Neither a second tick nor the first frame should overwrite that refusal.
    {
        nexus::policy::Host hidden("client");
        nexus::WindowApplication overlay;
        update(hidden, overlay, 0);
        const auto goodGeneration = hidden.adopt(linear, why);
        CHECK(goodGeneration != 0 && tick(hidden, overlay) == goodGeneration);
        CHECK(has(verdict(), stampOf(linear)) && has(verdict(), "\"applied\":true"));
        const auto badGeneration = hidden.adopt(bad, why);
        CHECK(badGeneration > goodGeneration && tick(hidden, overlay) == badGeneration);
        const auto refused = verdict();
        CHECK(has(refused, stampOf(bad)) && has(refused, "\"applied\":false") && has(refused, "scanner_motion"));
        CHECK(nexus::windowPolicyProblem(hidden).empty());
        const auto decisions = hidden.decisions();
        CHECK(tick(hidden, overlay) == badGeneration && hidden.decisions() == decisions);
        update(hidden, overlay, 0);
        CHECK(overlay.refusals == 1 && overlay.transcriptStyle.scannerMotion == nexus::Motion::Linear);
        CHECK(verdict() == refused);
        const auto repaired = hidden.adopt(ease, why);
        CHECK(repaired > badGeneration && tick(hidden, overlay) == repaired);
        CHECK(has(verdict(), stampOf(ease)) && has(verdict(), "\"applied\":true"));
        CHECK(overlay.refused.empty());
    }

    beforeReveal(packaged, linear, argc == 4 || argc == 5 ? argv[3] : nullptr,
        argc == 5 && std::string(argv[4]) == "--faulty-duplicate");

    // A bad edit with nothing good before it in this host (the first answer read) is not a live refusal: the window uses
    // the packaged rules, as before.
    nexus::policy::Host fresh("client");
    nexus::WindowApplication first;
    CHECK(fresh.adopt(bad, why) != 0);
    update(fresh, first, 0);
    CHECK(first.refused.empty());
    CHECK(has(verdict(), stampOf(bad)) && has(verdict(), "\"applied\":false"));

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("live policy: an edit is adopted at the next update; a bad one is refused and the last good stays\n");
    return 0;
}
