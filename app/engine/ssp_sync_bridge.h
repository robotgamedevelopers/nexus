#pragma once

#include "app/sync/sync.h"
#include "core/link/link.h"

#include <cstdint>
#include <map>
#include <string>

namespace nexus::app::engine {

// Bridges Core Layer 4 SSP named channels to Engine Layer A10 sync::ChannelTransport.
class SspSyncBridge final : public sync::ChannelTransport {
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

    void bind_existing_channels() {
        for (core::link::ChannelId cid : session_.channels()) {
            core::link::ChannelStatus st;
            if (session_.channel_status(cid, st) && st.open && !st.name.empty()) {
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
    core::link::Session& session_;
    std::uint64_t conn_id_ = 1;
    std::uint64_t peer_restarts_ = 0;
    std::map<std::string, core::link::ChannelId> ids_;
};

}  // namespace nexus::app::engine
