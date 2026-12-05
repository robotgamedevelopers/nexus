#include "client_home_keep.h"

#include <cstdio>
#include <utility>

#include "client_home.h"
#include "frame_host.h"
#include "view.h"

namespace nexus {

namespace {

std::string inHome(const std::string& home, const char* name) {
#if defined(_WIN32)
    return home + "\\" + name;
#else
    return home + "/" + name;
#endif
}

// A file of the home, made with the home (mode 0700) at its first write, as tab_order.h's file stores are.
TabOrderStore homeFile(const std::string& home, const char* name) {
    TabOrderStore store = fileTabOrderStore(inHome(home, name));
    store.write = [home, write = store.write](const std::string& text, std::string* error) {
        return makeClientHome(home, error) && write(text, error);
    };
    return store;
}

KeptDraftsStore homeKeptDrafts(const std::string& home) {
    KeptDraftsStore store = fileKeptDraftsStore(inHome(home, "kept-drafts.txt"));
    store.update = [home, update = store.update](const KeptChange& change, std::string* error) {
        return makeClientHome(home, error) && update(change, error);
    };
    return store;
}

ComposerStore homeComposers(const std::string& home) {
    ComposerStore store = fileComposerStore(inHome(home, "composers.txt"));
    store.update = [home, update = store.update](const ComposerChange& change, std::string* error) {
        return makeClientHome(home, error) && update(change, error);
    };
    return store;
}

void say(const std::string& line) {
    if (!line.empty()) std::fprintf(stderr, "nexus: %s\n", line.c_str());
}

} // namespace

ClientHomeStores clientHomeStores(StoreWriter& writer, const std::string& home) {
    ClientHomeStores s;
    if (home.empty()) {
        // No home: each store fails saying what to set (tab_order.h).
        s.order = writer.wrap(fileTabOrderStore());
        s.layout = writer.wrap(fileLayoutStore());
        s.selection = writer.wrap(fileSelectedTabStore());
        s.terminals = writer.wrap(fileTerminalsStore());
        s.scale = writer.wrap(fileTextScaleStore());
        s.hideMode = writer.wrap(fileHideModeStore());
        s.keptDrafts = writer.wrap(fileKeptDraftsStore());
        s.composers = writer.wrap(fileComposerStore());
        return s;
    }
    s.order = writer.wrap(homeFile(home, "tab-order.txt"));
    s.layout = writer.wrap(homeFile(home, "tab-layout.json"));
    s.selection = writer.wrap(homeFile(home, "selected-tab.txt"));
    s.terminals = writer.wrap(homeFile(home, "terminals.txt"));
    s.scale = writer.wrap(homeFile(home, "text-scale.txt"));
    s.hideMode = writer.wrap(homeFile(home, "hide-mode.txt"));
    s.keptDrafts = writer.wrap(homeKeptDrafts(home));
    s.composers = writer.wrap(homeComposers(home));
    return s;
}

void ClientHome::openStores(StoreWriter& writer, const std::string& home) {
    writer_ = &writer;
    stores_ = clientHomeStores(writer, home);
}

std::vector<std::string> ClientHome::read(const ClientHomeRead& what) {
    std::vector<std::string> warnings;
    std::string warning;
    kept_ = ClientHomeKept{};
    terminals_ = what.terminals;
    kept_.order = loadTabOrderNames(stores_.order, &warning);
    if (!warning.empty()) warnings.push_back(warning);
    // The drafts and held messages kept for this window's server only: each goes back to an AI of that name there.
    if (!what.server.empty())
        kept_.server = loadServerKept(stores_.keptDrafts, stores_.composers, what.server, &warnings);

    if (what.layout) {
        std::string text, error;
        if (stores_.layout.read(&text, &error)) {
            kept_.haveLayout = parseLayout(text, &kept_.layout);
            if (!kept_.haveLayout) error = "unrecognized or malformed layout";
        }
        if (!error.empty()) {
            kept_.layoutReadable = false;
            warnings.push_back(stores_.layout.where + " could not be restored (" + error +
                "); leaving the file in place");
        }
    }
    layout_ = TabLayout(kept_.layout);
    if (what.tabGiven) layout_.personSelected();
    kept_.savedSelection = kept_.haveLayout && !kept_.layout.selected.empty();
    if (what.layout && !what.tabGiven && !kept_.haveLayout) {
        warning.clear();
        kept_.savedTab = loadSavedTab(stores_.selection, &warning, &kept_.savedSelection);
        if (!warning.empty()) warnings.push_back(warning);
    }
    if (what.terminals && !kept_.haveLayout) {
        warning.clear();
        kept_.terminals = loadTerminals(stores_.terminals, &warning);
        if (!warning.empty()) warnings.push_back(warning);
    }
    // A saved AI's tab waits for the server's AIs, where there is a server to send them.
    const bool waits = (!what.server.empty() || what.serverLater) && kept_.savedTab.kind == TabKind::AI;
    waitingAI_ = waits ? kept_.savedTab.name : std::string();
    chose_ = what.tabGiven || (kept_.savedSelection && !waits);
    return warnings;
}

sync::AIStrip ClientHome::strip() const {
    sync::AIStrip strip(kept_.order, chose_ ? std::string() : waitingAI_, kept_.server.drafts);
    if (chose_) strip.personSelected();
    return strip;
}

void ClientHome::keep(FrameHost& host, bool touch) {
    View& view = *host.view;
    host.strip = strip();
    host.layout = std::move(layout_);
    host.layoutStore = kept_.layoutReadable ? &stores_.layout : nullptr;
    view.restoreTabLayout = [&host] {
        if (!host.view->windowApp.layoutGeneration) return;
        host.groupPolicyReady = true;
        host.restoreLayout();
    };
    host.keep = true;
    host.selectionStore = &stores_.selection;
    host.terminalStore = terminals_ ? &stores_.terminals : nullptr;
    host.keptStore = kept_.server.draftsReadable ? &stores_.keptDrafts : nullptr;
    host.composers = ComposerKeeper(kept_.server.composers);
    host.composerStore = kept_.server.composersReadable ? &stores_.composers : nullptr;
    // The AIs' order is saved as the person moves a tab, once the server's AIs are in the strip: a move before them
    // (a terminal's) leaves the saved order as it was.
    view.moved = [this, &host] {
        host.keepTerminals();
        if (!host.strip.taken()) return;
        std::string why;
        if (!saveTabOrder(stores_.order, *host.model, &why)) say(why);
    };
    view.selected = [this, &host] {
        chose_ = true;
        host.personSelected();
    };
    // The text scale the person last chose, applied at the first frame, and each change saved as it is applied.
    const auto& ui = view.windowApp.surface.ui;
    std::string warning;
    view.askedTextSteps = loadTextScale(stores_.scale, -ui.stepsDown(), ui.stepsUp(), &warning, ui.defaultSteps(touch));
    say(warning);
    view.scaled = [this, &view] {
        std::string why;
        if (!saveTextScale(stores_.scale, view.look->textSteps, &why)) say(why);
    };
    // Hide mode (docs/policy.md "Hide mode"): on unless the person last turned it off, and each change saved.
    warning.clear();
    view.hideMode = loadHideMode(stores_.hideMode, &warning);
    say(warning);
    view.hideModeChanged = [this, &view] {
        std::string why;
        if (!saveHideMode(stores_.hideMode, view.hideMode, &why)) say(why);
    };
}

std::vector<std::string> ClientHome::keepServer(FrameHost& host, const std::string& server) {
    std::vector<std::string> warnings;
    if (!host.keep || host.strip.taken()) return warnings;
    kept_.server = loadServerKept(stores_.keptDrafts, stores_.composers, server, &warnings);
    host.strip = strip();
    host.keptStore = kept_.server.draftsReadable ? &stores_.keptDrafts : nullptr;
    host.composers = ComposerKeeper(kept_.server.composers);
    host.composerStore = kept_.server.composersReadable ? &stores_.composers : nullptr;
    return warnings;
}

void ClientHome::keepNow(FrameHost& host) {
    host.keepComposers();
    if (writer_) writer_->flush();
}

} // namespace nexus
