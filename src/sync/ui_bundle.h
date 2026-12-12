// The window's UI rules come from the server it links to (Glenn, 2026-12-11: "we need to update the UI too when we
// deploy. the clients connecting to a server should all have the same UI"; docs/ui-configuration.md, "The UI comes
// from the server"). The server holds one client policy bundle: the one applied on its machine
// (~/.nexus/client/policy.bundle.json beside its own home, which a deploy and `nexus-policy apply client` there write),
// or none (server/ui_bundle_source.h says why never its packaged rules). Every window that takes it is sent it, and checks and adopts it as it does
// a bundle applied on its own machine: validated by its own validator first, written atomically, adopted live with no
// restart; a bundle it refuses leaves its own in place. The person's layer (ui-layer.json) stays the window's own, on
// top. What rides here is UI policy alone, never a grant or an identity: those are bound at the transport.
//
// The revision handshake: a window says the stamp of its bundle in its Hello (Hello::uiBundle, with kCapUiBundle among
// its capabilities), and the server's state for that link carries the server's bundle (Sessions::uiBundle) once it
// differs from that stamp, and from then on for the life of the link, so that a later deploy, even one back to the
// Hello's stamp, reaches the window (UiBundleLink). The window takes in what arrives (UiBundleWindow): nothing when its
// file already is that bundle; nothing when its file changed since it last agreed with the server (the person's own
// apply on that machine stands until the next connect, and a window that shares the server's client home is never
// written behind a newer apply); nothing for a bundle it refused before (the same bytes get the same verdict);
// otherwise it checks it and, if taken, writes it.
//
// Version skew: a server from before this sends no bundle, and a window keeps working on its own file; a window from
// before this states no kCapUiBundle, and its link carries none (and one that got the field would skip it, as schema's
// tables skip a field a reader does not know).
//
// The window takes in each bundle on its link's thread (link::ClientLink::Options::uiBundleArrived), never from a
// frame: a hidden overlay draws none (models/UiBundle.tla, the fairness on Deliver).
//
// models/UiBundle.tla is the model (InSync, NeverAdoptInvalid, OlderLeavesLocal, WritesOnlyOverBase), and
// tests/sync/ui_bundle_walk.cpp binds this code to it through models/UiBundleTrace.tla. No OS, no time.

#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace nexus::sync {

// A bundle's stamp: FNV-1a over its bytes, 16 lowercase hex digits, the same as policy/native's `stamp` (the stamp
// policy.verdict.json names). Empty for no bytes: no bundle.
std::string uiBundleStamp(std::string_view bytes);

// The server's client bundle as a link's state carries it: its stamp and its bytes (a policy bundle's JSON). Shared,
// never copied: every link's state holds the one the server read.
struct UiBundle {
    std::string stamp;
    std::string bytes;
};
using UiBundleRef = std::shared_ptr<const UiBundle>;
UiBundleRef makeUiBundle(std::string bytes);

// The server's side, one per link (models/UiBundle.tla Connect, Deploy; Carries).
struct UiBundleLink {
    bool takes = false;    // the window's Hello names kCapUiBundle
    std::string hello;     // the stamp its Hello said (empty: it has no bundle file)
    bool sent = false;     // the link's state has carried the server's bundle
    // Whether the link's state carries the server's bundle stamped `server` now (empty: the server has none): once
    // the stamps differ, and from then on.
    bool carries(const std::string& server);
};

// The window's side (models/UiBundle.tla Connect, Deliver).
class UiBundleWindow {
public:
    enum class Step {
        InSync,     // its file already is the server's bundle
        Refused,    // refused before: the same bytes, the same verdict
        Kept,       // its file changed since it last agreed with the server: the person's own apply stands
        Check,      // check it with the window's own validator, then write it (checked says how it went)
    };
    // The link is made: its Hello said `stamp`, the stamp of the window's file then, which it now agrees on.
    void connected(const std::string& stamp);
    // The server's bundle stamped `server` arrived, and the window's file is stamped `local` now.
    Step got(const std::string& server, const std::string& local);
    // After Check: the validator took it and the file was written (`taken`), or it refused it.
    void checked(const std::string& server, bool taken);

    const std::string& base() const { return base_; }
    const std::string& refused() const { return refused_; }

private:
    std::string base_;      // the stamp the window last agreed with the server on
    std::string refused_;   // the stamp it last refused
};

const char* stepName(UiBundleWindow::Step step);

} // namespace nexus::sync
