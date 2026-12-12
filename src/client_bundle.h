// The window's side of the client UI bundle from the server (sync/ui_bundle.h, docs/ui-configuration.md "The UI comes
// from the server"): each bundle the server sends is decided on (sync::UiBundleWindow), and one to take is checked by
// the window's own validator and written as its applied bundle, ~/.nexus/client/policy.bundle.json, by the path a
// bundle applied on this machine takes: checked before anything is written (a fresh client host compiles it with the
// person's layer beside it, then windowPolicyProblem reads its answers), written whole or not at all (a rename), and
// adopted live by the window's policy reader at its next frame boundary, which writes the verdict for it
// (policy.verdict.json). A bundle the window refuses is never written: its file and its rules stay as they were, the
// verdict names the refused stamp and why, and the client log says so; nothing is drawn in the window. The person's
// layer (ui-layer.json) is never touched: it stays the window's own, on top. models/UiBundle.tla Deliver.

#pragma once

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "sync/ui_bundle.h"

namespace nexus {

// The stamp of the applied bundle in the client home `home` now (sync::uiBundleStamp of policy.bundle.json); empty
// when there is none.
std::string localBundleStamp(const std::string& home);

// What became of one bundle: the decision's step, and with Check, whether it was taken (written) or refused and why.
struct ServerBundleOutcome {
    sync::UiBundleWindow::Step step = sync::UiBundleWindow::Step::InSync;
    bool taken = false;
    std::string why;
};

// One bundle from the server, decided on with `decision` against the file in `home`, and on Check, checked and written
// (above). Synchronous: no thread, no clock; its files are `home`'s. A file the person changed while it was being
// checked is kept (step Kept), and the checked bundle is not written over it.
ServerBundleOutcome takeServerBundle(const std::string& home, const sync::UiBundle& bundle,
                                     sync::UiBundleWindow& decision);

// The window's taker: a thread of its own that takes the newest bundle the server sent (takeServerBundle) and says in
// the client log what became of it. The frame hands it bundles (offer) and the link's thread asks it for the Hello's
// stamp before each bootstrap (connecting); neither waits on a check but connecting, which waits for one under way
// to finish, so that a link's agreement starts after it.
class ServerBundles {
public:
    explicit ServerBundles(std::string home);
    ~ServerBundles();
    ServerBundles(const ServerBundles&) = delete;
    ServerBundles& operator=(const ServerBundles&) = delete;

    // The link's thread, before a bootstrap: the stamp of the window's bundle now, which its Hello says and the
    // window agrees on from now (UiBundleWindow::connected). A bundle of the link before that was not taken yet is
    // dropped, as the link that carried it is.
    std::string connecting();
    // The frame: the newest bundle the server sent. Only the newest waiting is taken.
    void offer(sync::UiBundleRef bundle);
    void offerTemplate(std::shared_ptr<const std::string> bytes);

    // Run on a worker, serialized with bundle changes so validation and publication
    // see the same bundle throughout the edit.
    std::string clientCall(const std::string& request);

private:
    void run();

    std::string home_;
    std::mutex mutex_;              // pending_ and stop_
    std::condition_variable wake_;
    sync::UiBundleRef pending_;
    std::shared_ptr<const std::string> template_;
    bool stop_ = false;
    std::mutex work_;               // the decision, and a take under way
    sync::UiBundleWindow decision_;
    std::thread thread_;
};

} // namespace nexus
