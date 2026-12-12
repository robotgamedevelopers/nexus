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
#include "client_config.h"
#include "window_app.h"
#ifdef NEXUS_UI_CALL
#include "server/ui_call.h"
#endif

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
    CHECK(has(shown, R"("ok":true)") && has(shown, "Backquote") && has(shown, "Command-backtick"));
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
    log.close();

    // Check and export use the same validator as apply. A stale template cannot
    // replace an intervening edit. One undo restores the entire prior layer.
    {
        const std::string config = R"({"version":1,"settings":{"overlay_opacity":0.8,"transcript_style":{"scanner_motion":"linear"}}})";
        const auto before = read("ui-layer.json");
        const auto logBefore = read("ui-layer-history.jsonl");
        CHECK(has(nexus::clientConfigCall(kDir, R"({"verb":"check","config":)" + config + "}"), R"("ok":true)"));
        CHECK(has(call(R"({"verb":"check","config":{"version":1,"settings":{"transcript_style":{"scanner_motion":"wobbly"}}}})"), "scanner_motion must be"));
        CHECK(has(call(change("apply", R"(,"config":{"version":1,"settings":{"ui_style":{"zoom_step":1}}})")), "locked"));
        CHECK(has(call(change("apply", R"(,"config":{"version":2,"settings":{}})")), R"("ok":false)"));
        CHECK(read("ui-layer.json") == before && read("ui-layer-history.jsonl") == logBefore);
        const auto apply = change("apply", R"(,"expected":{"version":1,"settings":{}},"config":)" + config);
        const auto answer = call(apply);
        CHECK(has(answer, R"("ok":true)") && has(answer, "versioned") && !has(answer, "overlay_opacity"));
        nextFrame(host, window);
        CHECK(window.overlayOpacity == 0.8f && window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
        CHECK(has(call(R"({"verb":"export"})"), R"("scanner_motion":"linear")"));
        CHECK(has(call(apply), "changed before apply"));
        CHECK(has(call(change("undo", "")), R"("ok":true)"));
        CHECK(read("ui-layer.json") == before);
    }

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
    std::filesystem::remove("ui-layer-history.jsonl");

    // An older client unset a field the window now rejects. Undo must consume that edit
    // without restoring its invalid value or hiding the earlier motion change.
    {
        CHECK(has(call(change("set", R"(,"key":"transcript_style.scanner_motion","value":"linear")")), R"("ok":true)"));
        const auto before = read("ui-layer.json");
        CHECK(has(call(change("set", R"(,"key":"transcript_style.old_glow","value":true)")),
                  "unknown transcript_style field: old_glow"));
        std::ofstream("ui-layer-history.jsonl", std::ios::app)
            << R"({"n":1,"verb":"unset","key":"transcript_style.old_glow","before":true})" << '\n';
        const auto undo = call(change("undo", ""));
        CHECK(has(undo, R"("ok":true)") && has(undo, "retired") && has(undo, "transcript_style.old_glow"));
        CHECK(has(call(R"({"verb":"history"})"), R"("undoes":1)"));
        CHECK(read("ui-layer.json") == before);
        nextFrame(host, window);
        CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
        CHECK(has(call(change("undo", "")), R"("ok":true)"));
        nextFrame(host, window);
        CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);
        CHECK(has(call(change("undo", "")), "nothing to undo"));
        std::filesystem::remove("ui-layer.json");
        std::filesystem::remove("ui-layer-history.jsonl");
    }

#ifdef NEXUS_UI_CALL
    // nexus_ui (server/ui_call.h): an AI's call, as the server answers a driver's `house` line with action "ui", on the
    // same layer through the same library, with no window running: set, show and undo round-trip, the next frame shows
    // each, the server names the AI (the call cannot), and a refusal says why with the last good kept.
    {
        using nexus::driver::House;
        const nexus::server::UiLayer layer = nexus::uiLayerCall;
        const nexus::server::UiPlace place{kDir, "studio"};
        const auto ui = [&](const std::string& verb, const std::string& key, const std::string& value, const std::string& who) {
            House h;
            h.nonce = std::string(32, 'a');
            h.action = "ui";
            h.verb = verb;
            h.key = key;
            h.value = value;
            h.who = who;
            const auto r = nexus::server::uiCall(layer, place, "rowan", h, "2026-12-05T12:00:00Z");
            std::printf("nexus_ui %s %s %s\n  -> %s%s\n", verb.c_str(), key.c_str(), value.c_str(), r.receipt.c_str(), r.error.c_str());
            CHECK(r.nonce == h.nonce && (r.receipt.empty() != r.error.empty()));
            return r;
        };
        const auto set = ui("set", "transcript_style.scanner_motion", "linear", "glenn");
        CHECK(has(set.receipt, "The window on studio") && has(set.receipt, R"("ok":true)"));
        nextFrame(host, window);
        CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);
        const auto shownMotion = ui("show", "transcript_style.scanner_motion", "", "");
        CHECK(has(shownMotion.receipt, R"("effective":"linear")") && has(shownMotion.receipt, R"("yours":"linear")"));
        // JSON as given: a colour string in quotes.
        CHECK(has(ui("set", "ui_colors.clock_ink", R"("#ffcc00")", "glenn").receipt, R"("ok":true)"));
        // Refused with why, nothing written: a bad value, a locked rule named, no person, an unknown verb.
        const auto before = read("ui-layer.json");
        const auto bad = ui("set", "transcript_style.scanner_motion", "wobbly", "glenn");
        CHECK(has(bad.error, "nexus_ui refused on studio; the window keeps the last good settings") &&
              has(bad.error, "scanner_motion must be"));
        // The reason names the setting, never the long list of every part (Glenn, 2026-12-05: "please don't show me stuff
        // like this"), and it is this call's answer alone: the AI that asked gets it ("this goes to the AI who did the
        // request only."); nothing is written, so no window shows anything of it.
        const auto range = ui("set", "tab_style.opacity", "7", "glenn");
        CHECK(has(range.error, "nexus_ui refused on studio") && has(range.error, "tab_style") &&
              !has(range.error, "key chord, tab_style, prompt_style"));
        const auto lockedRule = ui("set", "overlay_hotkey", R"({"code":"KeyJ","modifiers":"Command"})", "glenn");
        CHECK(has(lockedRule.error, "locked") && has(lockedRule.error, "Command-backtick"));
        const auto script = ui("set", "dashboards.X.script", R"("globalThis.label = 'test'")", "glenn");
        CHECK(has(script.error, "locked") && has(script.error, "client profile"));
        CHECK(has(ui("set", "ui_style.body_size", "18", "").error, "say who asked"));
        CHECK(has(ui("edit", "", "", "glenn").error, "show, set, unset, undo, history, check or apply"));
        CHECK(read("ui-layer.json") == before);
        // Undo twice: the clock ink, then the motion; the next frame shows the shipped motion again.
        CHECK(has(ui("undo", "", "", "glenn").receipt, R"("ok":true)"));
        CHECK(has(ui("undo", "", "", "glenn").receipt, R"("ok":true)"));
        nextFrame(host, window);
        CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);
        // Every change names who asked and the AI the server named.
        const auto changes = ui("history", "", "", "");
        CHECK(has(changes.receipt, R"("who":"glenn")") && has(changes.receipt, R"("ai":"rowan")"));
        const auto unknown = nexus::server::uiAnswer("n", "studio", R"({"ok":false,"unknown":true,"why":"Too large."})");
        CHECK(has(unknown.error, "outcome unknown") && has(unknown.error, "Too large.") &&
              !has(unknown.error, "keeps the last good settings"));
        CHECK(has(nexus::server::uiAnswer("n", "studio", "").error, "outcome unknown"));
        CHECK(has(nexus::server::uiAnswer("n", "studio", "{}").error, "outcome unknown"));
        // A program with no window: refused, saying so.
        House none;
        none.nonce = std::string(32, 'b');
        none.verb = "show";
        CHECK(has(nexus::server::uiCall({}, place, "rowan", none, "2026-12-05T12:00:00Z").error, "has no window"));
        std::filesystem::remove("ui-layer.json");
        std::filesystem::remove("ui-layer-history.jsonl");
    }
#endif

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("ui layer: a set is live at the next update; a bad one is refused and the last good stays; undo restores\n");
    return 0;
}
