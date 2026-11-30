// The link to nexus-server as the window's frame sees it (frame_host.h): the latest state, read without waiting, and
// actions handed over without waiting. link/client_port.h is the one over the link's thread (link/client.h); on Windows
// relay/relay_port.h is the one over the link's thread run inside WSL2 (nexus-link-relay, relay/relay_wire.h). No Prax
// and no OS here, so that the relay, which builds without the window, serves the same interface.

#pragma once

#include <cstdint>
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
};

} // namespace nexus
