// v1 parity, PORTS row 65 (main #1859): setup and the window agree on the Linux hotkey's owner.
// Fixture: tests/fixtures/v1-parity/row-65 (README cites the v1 source lines). Pure: no OS, time, D-Bus or files
// beyond the fixture.
//
// Two builds of this one file (CMakeLists.txt here):
//   NEXUS_ROW65_V1: against v1's src/linux_hotkey.h, carried in v2's legacy tree. The positive control: the fixture
//                   is v1's behaviour. setup's step text is file-local in v1 (setup.cpp anonymous namespace), so
//                   steps.tsv is checked only in the v2 build.
//   default (v2): the Linux window registration gate and the setup decision, including steps.tsv.
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef NEXUS_ROW65_V1
#include "linux_hotkey.h"
namespace adapter {
inline std::string session(const char* c, const char* h, const char* s) { return nexus::hotkeySession(c, h, s); }
inline std::string cls(const std::string& d) {
    using D = nexus::HotkeyDesktop;
    switch (nexus::hotkeyDesktop(d)) {
    case D::Unset: return "unset"; case D::Other: return "other"; case D::Gnome: return "gnome"; case D::Kde: return "kde";
    case D::Sway: return "sway"; case D::Hyprland: return "hyprland"; case D::River: return "river"; case D::Labwc: return "labwc";
    }
    return "?";
}
// src/hotkey_portal.cpp:287-290
inline bool portal(const std::string& d) { const auto c = cls(d); return c != "gnome" && c != "kde"; }
// src/server/setup.cpp:1373-1392 (which branch runs; gsettings "answers" = found and `get` exits 0)
inline std::string setup(const std::string& d, bool gsettings) {
    const auto c = cls(d);
    if (c == "kde") return "bind-kde";
    const bool gnome = (c == "unset" || c == "gnome") && gsettings;
    return gnome ? "bind-gnome" : "step-" + c;
}
inline std::optional<std::string> note(const std::string&, const std::string&) { return std::nullopt; }
} // namespace adapter
#else
#include "window/hotkey_owner.h"
namespace adapter {
namespace w = nexus::core::window;
inline std::string session(const char* c, const char* h, const char* s) { return w::hotkey_session(c, h, s); }
inline std::string cls(const std::string& d) {
    using D = w::HotkeyDesktop;
    switch (w::hotkey_desktop(d)) {
    case D::unset: return "unset"; case D::other: return "other"; case D::gnome: return "gnome"; case D::kde: return "kde";
    case D::sway: return "sway"; case D::hyprland: return "hyprland"; case D::river: return "river"; case D::labwc: return "labwc";
    }
    return "?";
}
inline bool portal(const std::string& d) { return w::register_overlay_portal(true, true, true, d.c_str(), nullptr, nullptr); }
inline std::string setup(const std::string& d, bool gsettings) {
    switch (w::setup_hotkey(w::hotkey_desktop(d), gsettings)) {
    case w::SetupHotkey::bind_gnome: return "bind-gnome";
    case w::SetupHotkey::bind_kde: return "bind-kde";
    case w::SetupHotkey::print_step: return "step-" + cls(d);
    }
    return "?";
}
// The whole line setup prints, "hotkey: " included.
inline std::optional<std::string> note(const std::string& c, const std::string& toggle) {
    using D = w::HotkeyDesktop;
    const std::pair<const char*, D> classes[] = {{"unset", D::unset}, {"other", D::other}, {"gnome", D::gnome},
        {"kde", D::kde}, {"sway", D::sway}, {"hyprland", D::hyprland}, {"river", D::river}, {"labwc", D::labwc}};
    for (const auto& [name, d] : classes)
        if (c == name) return w::setup_hotkey_note(d, toggle);
    return std::string("unknown class in steps.tsv: ") + c;
}
} // namespace adapter
#endif

namespace {
int failures = 0, cases = 0;

std::vector<std::vector<std::string>> rows(const std::string& path) {
    std::ifstream in(path);
    if (!in) { std::fprintf(stderr, "cannot read %s\n", path.c_str()); ++failures; return {}; }
    std::vector<std::vector<std::string>> out;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        for (std::string x; std::getline(ss, x, '\t');) f.push_back(x);
        if (!line.empty() && line.back() == '\t') f.emplace_back();
        out.push_back(f);
    }
    return out;
}

void expect(const std::string& what, const std::string& got, const std::string& want) {
    if (got == want) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s\n  want: %s\n  got:  %s\n", what.c_str(), want.c_str(), got.c_str());
}

// <unset> is a null pointer, <empty> the empty string.
const char* env(const std::string& v) { return v == "<unset>" ? nullptr : v == "<empty>" ? "" : v.c_str(); }
std::string text(const std::string& v) { return v == "<empty>" ? "" : v; }
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: %s <tests/fixtures/v1-parity/row-65>\n", argv[0]); return 2; }
    const std::string dir = argv[1];
    const std::string toggle = "/home/ada/.nexus/server/current/bin/nexus --toggle";

#ifndef NEXUS_ROW65_V1
    for (unsigned presses = 0; presses < 4; ++presses)
        expect("presses between polls " + std::to_string(presses),
               adapter::w::portal_toggles_visibility(presses) ? "toggle" : "stay",
               presses == 1 || presses == 3 ? "toggle" : "stay");
    for (int flags = 0; flags < 8; ++flags) {
        const bool ask = adapter::w::register_overlay_portal(flags & 1, flags & 2, flags & 4, "sway", nullptr, nullptr);
        expect("registration flags " + std::to_string(flags), ask ? "yes" : "no", flags == 7 ? "yes" : "no");
    }
#endif
    for (const auto& r : rows(dir + "/session.tsv")) {
#ifndef NEXUS_ROW65_V1
        const bool ask = adapter::w::register_overlay_portal(true, true, true, env(r[0]), env(r[1]), env(r[2]));
        expect("registration for session " + r[0], ask ? "yes" : "no", adapter::portal(text(r[3])) ? "yes" : "no");
#endif
        ++cases;
        expect("session " + r[0] + " " + r[1] + " " + r[2], adapter::session(env(r[0]), env(r[1]), env(r[2])), text(r[3]));
    }
    for (const auto& r : rows(dir + "/desktops.tsv")) {
        ++cases;
        const std::string d = text(r[0]), at = "desktop '" + d + "' ";
        const std::string c = adapter::cls(d), p = adapter::portal(d) ? "yes" : "no";
        const std::string s1 = adapter::setup(d, true), s2 = adapter::setup(d, false);
        expect(at + "class", c, r[1]);
        expect(at + "window asks the portal", p, r[2]);
        expect(at + "setup, gsettings answers", s1, r[3]);
        expect(at + "setup, no gsettings", s2, r[4]);
        // The row's done check: setup taking the key means the window does not register it, and the reverse.
        const bool both = p == "yes" && (s1.rfind("bind", 0) == 0 || s2.rfind("bind", 0) == 0);
        expect(at + "one owner", both ? "v1-overlap" : "yes", r[5]);
    }
    int notes = 0;
    for (const auto& r : rows(dir + "/steps.tsv")) {
        const auto got = adapter::note(r[0], toggle);
        if (!got) continue;
        ++cases, ++notes;
        expect("step " + r[0], *got, r[1]);
    }
    std::printf("row-65: %d cases (%d step lines)%s, %d failed\n", cases, notes,
                notes ? "" : " [steps.tsv not checked in the v1 build]", failures);
    return failures == 0 ? 0 : 1;
}
