// The person's customization layer (src/ui_layer.h, docs/ui-configuration.md "Changing the UI by talking to an AI"): a
// set reaches the window's view model at its next update with no relaunch; a bad set is refused with the reason and
// the last good value stays; a locked rule is readable and never set; undo restores the previous value; every change
// is logged with who asked and which AI. The window's reader is stood in for by policy::Host::adopt, which reads the
// bundle and the layer beside it as the watcher does: no thread, no clock, no network; the files are in the test's
// own working directory.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "policy/host.h"
#include "ui_layer.h"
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

const std::string kDir = ".";
const std::string kBundle = kDir + "/policy.bundle.json";   // absent: the packaged rules, as on a new install

std::string read(const std::string& path) {
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string call(const std::string& request) {
    const auto answer = nexus::uiLayerCall(kDir, request);
    std::printf("%s\n  -> %s\n", request.c_str(), answer.c_str());
    return answer;
}

std::string change(const std::string& verb, const std::string& rest) {
    return R"({"verb":")" + verb + R"(","who":"the person","ai":"rowan","time":"2026-11-30T12:00:00Z")" + rest + "}";
}

// The window's next update after the reader adopted what is on disk.
void nextFrame(nexus::policy::Host& host, nexus::WindowApplication& window) {
    std::string why;
    CHECK(host.adopt(kBundle, why) != 0 && why.empty());
    window.update(host, "ai", "", true, false, 0, 1, "", {}, false, {}, "{}");
}

} // namespace

int main() {
    std::filesystem::remove("ui-layer.json");
    std::filesystem::remove("ui-layer-history.jsonl");
    std::filesystem::remove(kBundle);

    nexus::policy::Host host("client");
    nexus::WindowApplication window;
    window.update(host, "ai", "", true, false, 0, 1, "", {}, false, {}, "{}");
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);

    // A set reaches the view model at the next update.
    CHECK(has(call(change("set", R"(,"key":"transcript_style.scanner_motion","value":"linear")")), R"("ok":true)"));
    nextFrame(host, window);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    const auto good = read("ui-layer.json");
    CHECK(has(good, "\"linear\""));

    // A bad set is refused by the window's own validator, with the reason; nothing is written, the last good stays.
    const auto bad = call(change("set", R"(,"key":"transcript_style.scanner_motion","value":"wobbly")"));
    CHECK(has(bad, R"("ok":false)") && has(bad, "scanner_motion must be") && has(bad, "last good"));
    CHECK(read("ui-layer.json") == good);
    nextFrame(host, window);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    // So is a colour that is not one, and a setting that is not the window's.
    CHECK(has(call(change("set", R"(,"key":"transcript_style.fill","value":"blue")")), R"("ok":false)"));
    CHECK(has(call(change("set", R"(,"key":"take_queue.join","value":" ")")), "not a setting of the window"));

    // A locked rule (AGENTS.md) is readable, and never set.
    const auto locked = call(change("set", R"(,"key":"overlay_hotkey","value":{"code":"KeyJ","modifiers":"Command"})"));
    CHECK(has(locked, R"("ok":false)") && has(locked, "locked") && has(locked, "Command-backtick"));
    const auto shown = call(R"({"verb":"show","key":"overlay_hotkey"})");
    CHECK(has(shown, R"("ok":true)") && has(shown, "Backquote") && has(shown, "Command-backtick"));  // behaviour: hotkey-is-chosen-by-key-position
    CHECK(read("ui-layer.json") == good);

    // Show gives the effective value, the person's and the shipped one.
    const auto opacity = call(change("set", R"(,"key":"overlay_opacity","value":0.8)"));
    CHECK(has(opacity, R"("ok":true)"));
    const auto shownOpacity = call(R"({"verb":"show","key":"overlay_opacity"})");
    CHECK(has(shownOpacity, R"("effective":0.8)") && has(shownOpacity, R"("yours":0.8)") && has(shownOpacity, R"("shipped")"));
    nextFrame(host, window);
    CHECK(window.overlayOpacity == 0.8f);

    // Undo restores the previous value: first the opacity, then the motion.
    CHECK(has(call(change("undo", "")), R"("ok":true)"));
    nextFrame(host, window);
    CHECK(window.overlayOpacity != 0.8f);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
    CHECK(has(call(change("undo", "")), R"("ok":true)"));
    nextFrame(host, window);
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);
    CHECK(has(call(change("undo", "")), "nothing to undo"));

    // Every change applied is logged: who asked, which AI, when, what from what; the refused ones are not.
    const auto history = call(R"({"verb":"history"})");
    CHECK(has(history, R"("who":"the person")") && has(history, R"("ai":"rowan")") && has(history, R"("undoes":1)"));
    std::size_t lines = 0;
    std::ifstream log("ui-layer-history.jsonl");
    for (std::string line; std::getline(log, line);) lines += !line.empty();
    CHECK(lines == 4);

    // A retired flag left in an older layer is ignored without error: the overlay always hides when the person switches
    // to another app (Glenn, 2026-12-02: "i would settle for just hide"). The rest of the layer still applies.
    {
        std::ofstream old("ui-layer.json", std::ios::trunc);
        old << R"({"version":1,"settings":{"ui_flags":{"hide_on_blur":false,"mac_mode":false}}})";
    }
    CHECK(window.surface.flags.mac_mode);
    nextFrame(host, window);
    CHECK(!window.surface.flags.mac_mode);
    std::filesystem::remove("ui-layer.json");

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("ui layer: a set is live at the next update; a bad one is refused and the last good stays; undo restores\n");
    return 0;
}
