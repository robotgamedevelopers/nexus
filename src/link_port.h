// The link to nexus-server as the window's frame sees it (frame_host.h): the latest state, read without waiting, and
// actions handed over without waiting. link/client_port.h is the one over the link's thread (link/client.h); on Windows
// relay/relay_port.h is the one over the link's thread run inside WSL2 (nexus-link-relay, relay/relay_wire.h). No Prax
// and no OS here, so that the relay, which builds without the window, serves the same interface.

#pragma once

#include <cstdint>
#include <exception>
#include <string>
#include <utility>
#include <vector>

#include "reply_images.h"
#include "sync/actions.h"
#include "sync/client.h"
#include "sync/sessions.h"

namespace nexus {

// The link to nexus-server as the window's frame sees it: the latest state, read without waiting, and actions handed
// over without waiting. link/client_port.h is the one over the link's thread (link/client.h).
struct LinkState {
    sync::LinkPhase phase = sync::LinkPhase::Connecting;
    std::string problem;                // with Failed: why
    std::uint64_t heardMsAgo = 0;       // with Connected: since the server was last heard
    sync::Sessions sessions;            // the server's latest state
    bool loopback = false;              // link connected to a numeric loopback address
    // With Failed: the latest attempt was refused for its wire format (sync/formats.h), and problem is the one line that
    // says which side to update, which the window shows centred over the tabs of the server's state.
    bool refused = false;
    // What the server says it does (sync/formats.h Hello::capabilities), when this link knows (capabilitiesKnown: a
    // link that read the server's Hello; a link that does not carry it, the native window's relay, knows nothing, and
    // the window then sends and lets the server answer). What the window checks before a command a server may lack.
    bool capabilitiesKnown = false;
    std::string serverCapabilities;
    // The numbers (send's) of actions the link lost before the server acknowledged them, oldest first, each in exactly
    // one poll: they may not have reached it, and were not sent again. Only the native window on Windows has a link
    // that can lose them (its link in WSL2 ended: relay/relay_life.h); a link that redials sends them again itself.
    std::vector<std::uint64_t> cut;
};

// How one ask for a reply's image ended (reply_images.h): its bytes, the server's refusal, or no server reached.
struct ImageFetch {
    ImageRef ref;
    ImageAnswer how = ImageAnswer::Refused;
    std::string payload;        // the bytes, or the reason
};

// A page of an AI's archived sessions (Command-L; `nexus-server archived-page`, sync/hub.h Hub::archivedPage), as the
// window asked for it: the AI, the bound it asked below (0: from the newest), and the sessions, newest first, each with
// its info (archivedMs) and, for one from before names, its first prompt. `failed` with why when the server was not
// reached or sent no page.
struct ArchivedPage {
    std::string ai;
    sync::SessionId before = 0;
    std::vector<sync::SessionRef> sessions;
    bool failed = false;
    std::string why;
};

// The page in a server's answer to `nexus-server archived-page` (a state's whole diff), or failed with why.
inline ArchivedPage archivedPageOf(std::string ai, sync::SessionId before, const std::string& bytes) {
    ArchivedPage page{std::move(ai), before, {}, false, {}};
    sync::Sessions decoded;
    try {
        decoded.apply_string(bytes);
    } catch (const std::exception&) {
        page.failed = true;
        page.why = "the server's list of archived sessions could not be read";
        return page;
    }
    for (auto it = decoded.sessions().rbegin(); it != decoded.sessions().rend(); ++it)
        if ((*it)->info.aiName == page.ai && (page.before == 0 || (*it)->id < page.before)) page.sessions.push_back(*it);
    return page;
}

struct LinkPort {
    virtual ~LinkPort() = default;
    // The latest state; true if it changed since the last call that returned true. Never waits.
    virtual bool poll(LinkState* out) = 0;
    // Private per-window vault channel. The caller supplies only the current
    // binding. Values are never actions or part of the shared session state.
    virtual bool startVault(sync::SessionId, const std::string&, const std::string&, const std::string&,
                            const std::string&, sync::SecretValue) { return false; }
    virtual void cancelVault() {}
    virtual bool finishVault(sync::SecretValue&, bool&) { return false; }
    virtual void requestHistory(sync::SessionId, std::uint64_t, std::uint64_t) {}
    // Asks the server for a page of AI `ai`'s archived sessions below id `before` (0: the newest); its answer comes from
    // takeArchived, later. Never waits. A link that cannot ask answers at once that it cannot.
    virtual void requestArchived(const std::string& ai, sync::SessionId before) {
        archived_.push_back({ai, before, {}, true, "this window's link cannot ask the server for archived sessions"});
    }
    // The pages that came since the last call, in the order asked.
    virtual std::vector<ArchivedPage> takeArchived() { return std::exchange(archived_, {}); }
    // An action for the server, in order. Never waits.
    virtual std::uint64_t send(sync::Action action) = 0;
    // Asks the server for an image a reply of `session` names (`nexus-server reply-image`); its end comes from
    // takeImages, later. Never waits. A link that cannot ask refuses it, with the reason.
    virtual void requestImage(sync::SessionId session, const std::string& path) {
        unasked_.push_back({{session, path}, ImageAnswer::Refused, "this window's link cannot ask the server for images"});
    }
    // The asks that ended since the last call.
    virtual std::vector<ImageFetch> takeImages() { return std::exchange(unasked_, {}); }

private:
    std::vector<ImageFetch> unasked_;
    std::vector<ArchivedPage> archived_;
};

} // namespace nexus
