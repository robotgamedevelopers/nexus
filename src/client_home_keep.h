// What the window keeps in its client home across launches (client_home.h lists the files), read and kept by one piece
// of code that every window calls: the desktop's (main.cpp), iOS's (main_ios.cpp) and Android's (main_android.cpp).
// Each kept file is opened, read and wired to its save here and nowhere else, so that no platform can leave one out:
// the AIs' order, the tab layout, the selected tab, the terminal tabs, the text scale, hide mode, the drafts kept for
// AIs with no tab and every AI tab's held message and draft (AGENTS.md: "A held message and a draft survive a quit, a
// crash, a kill, a reinstall and /restart"). tests/window/test_client_home_keep.cpp round-trips every one of them, and
// fails when an entry point opens, reads or wires one of those files itself.
//
// The order a window calls it in:
//   openStores    once, before anything is read: every file's store, its writes handed to the writer's thread
//   read          once, before the window shows (a screenshot of a state file calls neither)
//   keep          once the view's policy is in (the text scale's range is the policy's): the strip, the layout, the
//                 text scale and hide mode into the view, and every save wired to its store
//   keepServer    on iOS and Android, as the link starts: what the home keeps for the server named only then
//   keepNow       on iOS and Android, as the app leaves the foreground: the system may end it with no other frame

#pragma once

#include <string>
#include <vector>

#include "sync/ai_strip.h"
#include "tab_order.h"

namespace nexus {

struct FrameHost;

// Every file kept across launches, in the client home.
struct ClientHomeStores {
    TabOrderStore order;            // tab-order.txt: the AIs' order
    TabOrderStore layout;           // tab-layout.json: every tab's place and group, and the selected one
    TabOrderStore selection;        // selected-tab.txt: the selected tab where there is no layout
    TabOrderStore terminals;        // terminals.txt: the desktop's own terminal tabs where there is no layout
    TabOrderStore scale;            // text-scale.txt
    TabOrderStore hideMode;         // hide-mode.txt
    KeptDraftsStore keptDrafts;     // kept-drafts.txt: the drafts of AIs with no tab, by server
    ComposerStore composers;        // composers.txt: every AI tab's held message and draft, by server
};

// The stores of the files in `home`, each write handed to `writer`'s thread. With no home (empty), every store fails
// saying why, as tab_order.h's file stores do. The writer must outlive the stores.
ClientHomeStores clientHomeStores(StoreWriter& writer, const std::string& home);

// What a window reads at launch.
struct ClientHomeRead {
    bool layout = true;             // the layout and the selected tab (a screenshot reads neither)
    bool tabGiven = false;          // --tab chose the tab: the saved selection is not read, the choice is the person's
    bool terminals = false;         // terminals.txt: the desktop's own shells (iOS's and Android's are the server's)
    std::string server;             // the server known at launch, whose kept drafts and held messages are read; empty
                                    // for none
    bool serverLater = false;       // the server is named only later (keepServer): a saved AI's tab waits for it
};

// What the files held at launch.
struct ClientHomeKept {
    std::vector<std::string> order;
    SavedLayout layout;
    bool haveLayout = false;
    bool layoutReadable = true;     // false: the file did not read, and this run leaves it as it is
    SavedTab savedTab;              // from selected-tab.txt, where there is no layout
    bool savedSelection = false;    // a selection was saved (the layout's, or the file's)
    std::vector<std::string> terminals;
    ServerKept server;              // the server's kept drafts and held messages, each with whether its file read
};

// The client home of one window: its stores, what they held, and whether the selection is the person's. One per
// process, living as long as the window (its stores are the host's).
class ClientHome {
public:
    // Opens every store (clientHomeStores).
    void openStores(StoreWriter& writer, const std::string& home);

    // Reads every file the window's kind keeps. Returns one line for each file that did not read or held something
    // wrong.
    std::vector<std::string> read(const ClientHomeRead& what);

    // The layout as read, which the desktop reopens its terminals from before keep hands it to the host.
    TabLayout& layout() { return layout_; }

    // The AI strip as the window starts: the saved order, the saved AI's tab waiting for its AI unless the person's
    // choice came first, and the kept drafts read so far.
    sync::AIStrip strip() const;

    // The live window keeps its home: the strip, the layout and its store, the selection's, the terminals' (the
    // desktop's), the kept drafts' and the composers' (where each file read), the text scale and hide mode into the
    // view (`touch`: the touch screen's default scale), and the view's saves (moved, selected, scaled,
    // hideModeChanged). The host's model and view are set.
    void keep(FrameHost& host, bool touch);

    // The server the link is about to reach, named only now (iOS, Android): what the home keeps for it, each change
    // then saved for it. Before the link starts no state has come, so the strip has taken nothing and is made again
    // with the drafts kept for that server. Returns a line for each file that did not read.
    std::vector<std::string> keepServer(FrameHost& host, const std::string& server);

    // Every AI tab's held message and draft as they are now, saved, and every waiting write made: the app is leaving
    // the foreground and the system may end it without another frame (iOS, Android).
    void keepNow(FrameHost& host);

    const ClientHomeStores& stores() const { return stores_; }
    const ClientHomeKept& kept() const { return kept_; }
    // The kept drafts, which the desktop's /restart adds the restarted window's to before keep.
    std::map<std::string, std::string>& keptDrafts() { return kept_.server.drafts; }

private:
    StoreWriter* writer_ = nullptr;
    ClientHomeStores stores_;
    ClientHomeKept kept_;
    TabLayout layout_;
    bool terminals_ = false;
    std::string waitingAI_;         // the saved tab's AI, which waits for its tab; empty: none waits
    bool chose_ = false;            // the strip's selection is the person's (AIStrip::personSelected)
};

} // namespace nexus
