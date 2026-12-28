#pragma once

#include "app/signin/private_link.h"
#include "app/sync/sync.h"
#include "app/terminals/terminal_link.h"
#include "core/link/link.h"

#include <cstdint>
#include <map>
#include <string>

namespace nexus::app::engine {

// Bridges Core Layer 4 SSP named channels to Engine Layer A10 sync::ChannelTransport.
//
// The sync's link over a session can end and be made again while the session stays (as app/engine/pair_link.h between
// core's two children): the end that cannot go on lets go, which closes the sync's channels, and the other end sees that
// (relink) and lets go of them too. What is said after that goes on channels of its own, so no byte of the old link is
// ever read on the new one. Each is a new connection, under a new id: the window says hello on it.
class SspSyncBridge : public sync::ChannelTransport {
public:
    explicit SspSyncBridge(core::link::Session& session, std::uint64_t conn_id = 1)
        : session_(session), conn_id_(conn_id), peer_restarts_(session.peer_restarts()) {}

    std::uint64_t connection_id() const override { return conn_id_; }
    void set_connection_id(std::uint64_t conn_id) { conn_id_ = conn_id; }

    void reset() { ids_.clear(); ++conn_id_; }

    // The window's end ticks its link here. A server that restarted ended every channel (Session::peer_restarted), so
    // the link that comes back is a new connection, under a new id: UnifiedWindowEngine::tick_window_sync sees it and
    // starts the window's sync again. An outage without a restart keeps the channels and all that was sent on them, and
    // is no new connection.
    core::link::Status tick_link() {
        const auto status = session_.tick();
        if (peer_restarts_ != session_.peer_restarts()) {
            peer_restarts_ = session_.peer_restarts();
            reset();
        }
        return status;
    }

    // This end cannot go on with the link.
    void let_go() {
        each([&](const core::link::ChannelStatus& st) {
            if (!st.local_closed) (void)session_.close_channel(st.id);
        });
        reset();
    }

    // The server gives up on the window's link (sync.h): the loop that owns this takes dropped() and starts another sync.
    void drop_link(const std::string&) override {
        if (dropped_) return;
        dropped_ = true;
        let_go();
    }
    bool take_dropped() { const bool was = dropped_; dropped_ = false; return was; }

    // Once a turn of the loop, outside the sync's own tick. True: the other end has let go, and now this one has too.
    // Whichever of the channels ends first, all of them are over: their ends need not come together, and a channel of the old
    // link must not be taken for one of the new. Should both ends let go at once, that is one round more.
    bool relink() {
        bool ended = false;
        each([&](const core::link::ChannelStatus& st) {
            if (st.local_closed) {
                // Of a link that is over: read away, or the session would keep it.
                char gone[4096];
                std::size_t got = 0;
                do {
                    if (!session_.read_channel(st.id, gone, sizeof gone, got).ok()) got = 0;
                } while (got != 0);
            } else if (st.remote_eof) {
                ended = true;
            }
        });
        if (ended) let_go();
        return ended;
    }

    void bind_existing_channels() {
        for (core::link::ChannelId cid : session_.channels()) {
            core::link::ChannelStatus st;
            if (session_.channel_status(cid, st) && st.open && !st.local_closed && !st.name.empty()) {
                ids_[st.name] = cid;
            }
        }
    }

    sync::Status send(const std::string& channel, const void* data, std::size_t size) override {
        bind_existing_channels();
        auto it = ids_.find(channel);
        if (it == ids_.end()) {
            core::link::ChannelId cid = 0;
            const auto os = session_.open_channel(channel, cid);
            if (!os.ok()) return sync::Status::make(sync::Code::Failed, os.what);
            it = ids_.emplace(channel, cid).first;
        }
        const auto ws = session_.write_channel(it->second, data, size);
        if (!ws.ok()) return sync::Status::make(sync::Code::Failed, ws.what);
        return sync::Status::ok();
    }

    sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) override {
        out_got = 0;
        bind_existing_channels();
        auto it = ids_.find(channel);
        if (it == ids_.end()) return sync::Status::ok();
        const auto rs = session_.read_channel(it->second, data, capacity, out_got);
        if (!rs.ok()) return sync::Status::make(sync::Code::Failed, rs.what);
        return sync::Status::ok();
    }

private:
    template <class Do>
    void each(Do&& act) {
        for (const core::link::ChannelId id : session_.channels()) {
            core::link::ChannelStatus st;
            if (!session_.channel_status(id, st)) continue;
            if (st.name == sync::kChannelState || st.name == sync::kChannelCmd || st.name == sync::kChannelBlob ||
                st.name == signin::kPrivateChannel || st.name == terminals::kChannelTerminals) {
                act(st);
            }
        }
    }

    core::link::Session& session_;
    std::uint64_t conn_id_ = 1;
    std::map<std::string, core::link::ChannelId> ids_;
    std::uint64_t peer_restarts_ = 0;
    bool dropped_ = false;
};

}  // namespace nexus::app::engine
