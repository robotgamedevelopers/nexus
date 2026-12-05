// Unit tests of what the window keeps in its client home (src/client_home_keep.h), as the desktop, iOS and Android
// windows keep it: every kept item, written through what ClientHome wired into the frame host and the view, comes back
// at the next launch, on the desktop's kind of window (the server known at launch, its own terminals) and on the
// phone's and tablet's (the server named later, ClientHome::keepServer). And the entry points (src/main.cpp,
// src/main_ios.cpp, src/main_android.cpp) open, read and wire no kept file themselves: each goes through ClientHome,
// so that no platform can leave one out again (Android once never read or wrote the held messages and drafts).
//
// No clock, no socket, no network: the home is a directory in the test's working directory, made afresh by each case.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "client_home_keep.h"
#include "frame_host.h"
#include "style.h"
#include "test_link_port.h"
#include "view.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr const char* kServer = "me@mac";

// The two kinds of window: the desktop's, which knows its server at launch and keeps its own terminal tabs, and the
// phone's and tablet's (iOS, Android), whose server is named as the link starts.
enum class Kind { Desktop, Mobile };

const char* nameOf(Kind kind) {
    return kind == Kind::Desktop ? "desktop" : "mobile";
}

std::size_t tabNamed(const Model& model, const char* name) {
    for (std::size_t i = 0; i < model.tab_count(); ++i)
        if (model.tab(i).name == name) return i;
    return model.tab_count();
}

// One launch of a window over the home at `dir`, as its entry point makes it: the stores opened, the files read, the
// home kept (and on a phone the server's part once the link starts).
struct Launch {
    StoreWriter writer;
    ClientHome home;
    Model model{{}};
    View view;
    Look look;
    test::FakeLink link;
    FrameHost host;
    std::vector<std::string> warnings;

    Launch(Kind kind, const std::string& dir) {
        view.model = &model;
        view.look = &look;
        host.model = &model;
        host.view = &view;
        home.openStores(writer, dir);
        ClientHomeRead what;
        if (kind == Kind::Desktop) {
            what.terminals = true;
            what.server = kServer;
        } else {
            what.serverLater = true;
        }
        warnings = home.read(what);
        home.keep(host, kind == Kind::Mobile);
        if (kind == Kind::Mobile) {
            for (std::string& line : home.keepServer(host, kServer)) warnings.push_back(std::move(line));
        }
        host.connect(&link, kServer);
    }

    // The server's AIs arrive over the link, as the frame takes them (FrameHost::pollLink).
    void ais(const std::vector<std::string>& names) {
        link.ais(names);
        host.pollLink();
    }
};

std::string freshHome(const char* name) {
    const std::string dir = std::string("homes/") + name;
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    return dir;
}

// Every kept item, written through what the window wired, comes back at the next launch: the AIs' order, the selected
// tab, the terminal tabs (the desktop's only), the text scale, hide mode, an AI's draft kept while it had no tab, and
// an AI tab's held message and draft.
void everyKeptItemComesBack(Kind kind) {
    const std::string dir = freshHome(nameOf(kind));
    int steps = 0;
    bool hide = false;
    {
        Launch a(kind, dir);
        CHECK(a.warnings.empty());
        // Every store is the window's to write, and every save is wired.
        CHECK(a.host.keep && a.host.selectionStore && a.host.layoutStore && a.host.keptStore && a.host.composerStore);
        CHECK((a.host.terminalStore != nullptr) == (kind == Kind::Desktop));
        CHECK(a.view.moved && a.view.selected && a.view.scaled && a.view.hideModeChanged && a.view.restoreTabLayout);

        a.ais({"ada", "bo", "cy"});
        CHECK(a.model.tab_count() >= 3);
        // The order: cy moved before ada.
        const std::size_t ada = tabNamed(a.model, "ada");
        CHECK(a.model.move_tab(tabNamed(a.model, "cy"), ada));
        a.view.moved();
        // The selected tab: bo, the person's choice.
        CHECK(a.model.select_tab(tabNamed(a.model, "bo")));
        a.view.selected();
        // The terminal tabs (only the desktop has the store).
        if (a.host.terminalStore) {
            std::string error;
            CHECK(saveTerminals(*a.host.terminalStore, {"/work/one"}, &error));
        }
        // The text scale and hide mode, each changed from what the window started with.
        const auto& ui = a.view.windowApp.surface.ui;
        CHECK(ui.stepsUp() >= 1);
        steps = a.view.askedTextSteps == 1 ? 0 : 1;
        a.look.textSteps = steps;
        a.view.scaled();
        hide = !a.view.hideMode;
        a.view.hideMode = hide;
        a.view.hideModeChanged();
        // A draft for cy, kept as cy's tab goes; a held message and a draft in ada's tab.
        CHECK(a.model.set_draft(tabNamed(a.model, "cy"), "for cy"));
        a.ais({"ada", "bo"});
        CHECK(tabNamed(a.model, "cy") == a.model.tab_count());
        const std::size_t adaNow = tabNamed(a.model, "ada");
        CHECK(a.model.set_draft(adaNow, "held line"));
        CHECK(a.model.hold_draft(adaNow));
        CHECK(a.model.set_draft(adaNow, "still typing"));
        // The app leaves the foreground: everything is saved and written.
        a.home.keepNow(a.host);
    }
    Launch b(kind, dir);
    CHECK(b.warnings.empty());
    CHECK(b.view.askedTextSteps == steps);
    CHECK(b.view.hideMode == hide);
    if (kind == Kind::Desktop) {
        CHECK(b.home.kept().terminals == std::vector<std::string>{"/work/one"});
    } else {
        CHECK(b.home.kept().terminals.empty());     // a phone opens no shell of its own
    }
    CHECK(b.host.strip.pending());                  // bo's tab waits for bo
    b.ais({"ada", "bo", "cy"});
    const std::size_t cy = tabNamed(b.model, "cy"), ada = tabNamed(b.model, "ada"), bo = tabNamed(b.model, "bo");
    CHECK(cy < ada && ada < bo && bo < b.model.tab_count());
    CHECK(b.model.active() == bo);
    CHECK(b.model.tab(cy).draft == "for cy");
    CHECK(b.model.tab(ada).held == "held line");
    CHECK(b.model.tab(ada).draft == "still typing");
}

// The tab layout, written through the store the window was given, comes back as the host's layout, and its selection
// is the saved selection (the selected tab's file is then not read).
void theLayoutComesBack(Kind kind) {
    const std::string dir = freshHome(kind == Kind::Desktop ? "layout-desktop" : "layout-mobile");
    SavedLayout saved;
    saved.selected = "ai:bo";
    saved.tabs = {{"ai:bo", "ais", ""}, {"ai:ada", "ais", ""}};
    {
        Launch a(kind, dir);
        CHECK(a.host.layoutStore != nullptr);
        std::string error;
        CHECK(a.host.layoutStore->write(formatLayout(saved), &error));
        CHECK(a.host.selectionStore->write("nexus selected tab 2\nai ada\n", &error));
        a.home.keepNow(a.host);
    }
    Launch b(kind, dir);
    CHECK(b.warnings.empty());
    CHECK(b.home.kept().haveLayout && b.host.layout.saved() == saved && b.host.layoutStore != nullptr);
    CHECK(b.home.kept().savedSelection && b.home.kept().savedTab.name.empty());
}

// A file that does not read is left as it is: its store is not the window's to write, and the next launch says so.
void anUnreadableFileIsNotWritten(Kind kind) {
    const std::string dir = freshHome(kind == Kind::Desktop ? "bad-desktop" : "bad-mobile");
    std::filesystem::create_directories(dir);
    for (const char* name : {"composers.txt", "kept-drafts.txt", "tab-layout.json"}) {
        std::ofstream(dir + "/" + name) << "something else\n";
    }
    Launch a(kind, dir);
    CHECK(a.host.composerStore == nullptr && a.host.keptStore == nullptr && a.host.layoutStore == nullptr);
    CHECK(a.warnings.size() == 3);
}

// A server whose address cannot key an entry (a space in it) keeps nothing: neither file is the window's to write, and
// the window says so.
void aServerThatCannotKeyAnEntryKeepsNothing() {
    Launch a(Kind::Mobile, freshHome("spaced"));
    std::vector<std::string> warnings = a.home.keepServer(a.host, "me@mac x");
    CHECK(warnings.size() == 1 && a.host.keptStore == nullptr && a.host.composerStore == nullptr);
}

std::string fileText(const std::string& path) {
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

// The text with each // comment gone, so that a comment naming a function is no call of it.
std::string withoutComments(const std::string& text) {
    std::string out;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        const auto at = line.find("//");
        out += (at == std::string::npos ? line : line.substr(0, at)) + "\n";
    }
    return out;
}

// What an entry point must leave to ClientHome: opening a kept file's store, reading one, saving one, and handing
// one to the frame host or the strip.
const char* const kOnlyClientHome[] = {
    "fileTabOrderStore()", "fileLayoutStore(", "fileSelectedTabStore(", "fileTextScaleStore(", "fileHideModeStore(",
    "fileTerminalsStore(", "fileKeptDraftsStore(", "fileComposerStore(", "loadTabOrderNames(", "loadSavedTab(",
    "loadSelectedTab(", "loadTextScale(", "loadHideMode(", "loadTerminals(", "loadKeptDrafts(", "loadComposers(",
    "loadServerKept(", "parseLayout(", "saveTabOrder(", "saveSelectedTab(", "saveTextScale(", "saveHideMode(",
    "saveTerminals(", "saveComposerChange(", "formatLayout(", "ComposerKeeper(", "sync::AIStrip(", ".keptStore =",
    ".composerStore =", ".selectionStore =", ".layoutStore =", ".terminalStore =", ".composers =",
};

// Every entry point keeps its home through ClientHome, and only through it: the desktop with its server known at
// launch, iOS and Android with the server's part read as the link starts and everything written as the app leaves the
// foreground.
void entryPointsKeepOnlyThroughClientHome() {
    const std::string root = NEXUS_SRC_ROOT;
    for (const char* file : {"src/main.cpp", "src/main_ios.cpp", "src/main_android.cpp"}) {
        const std::string text = withoutComments(fileText(root + "/" + file));
        if (text.size() < 1000) {
            std::fprintf(stderr, "%s: could not be read from %s\n", file, root.c_str());
            ++failures;
            continue;
        }
        for (const char* call : kOnlyClientHome) {
            if (text.find(call) != std::string::npos) {
                std::fprintf(stderr, "%s: %s outside ClientHome (src/client_home_keep.h)\n", file, call);
                ++failures;
            }
        }
        const bool mobile = text.find("serverLater = true") != std::string::npos;
        std::vector<const char*> needed = {".openStores(writer, home)", "ClientHomeRead what", ".read(what)",
            ".keep(a.host, "};
        if (mobile) {
            needed.push_back(".keepServer(a.host, ");
            needed.push_back(".keepNow(a.host)");
        }
        for (const char* call : needed) {
            if (text.find(call) == std::string::npos) {
                std::fprintf(stderr, "%s: no %s: a kept item is read or saved nowhere\n", file, call);
                ++failures;
            }
        }
        // iOS and Android name their server only as the link starts; the desktop names it at launch.
        CHECK(mobile == (std::string(file) != "src/main.cpp"));
    }
}

} // namespace

int main() {
    for (Kind kind : {Kind::Desktop, Kind::Mobile}) {
        everyKeptItemComesBack(kind);
        theLayoutComesBack(kind);
        anUnreadableFileIsNotWritten(kind);
    }
    aServerThatCannotKeyAnEntryKeepsNothing();
    entryPointsKeepOnlyThroughClientHome();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("client_home_keep: all checks passed\n");
    return 0;
}
