#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include "app/sync/frame_pieces.h"
#include "app/sync/sync.h"
#include "core/link/link.h"

namespace nexus::app::engine {

// Bridges Core Layer 4 SSP named channels to Engine Layer A10 sync::ChannelTransport.
class SspSyncBridge final : public sync::ChannelTransport {
    // Defined before its uses: its type is deduced.
    auto writer(core::link::ChannelId id) {
        return [this, id](const std::uint8_t* bytes, std::size_t n) { return session_.write_channel(id, bytes, n).ok(); };
    }

public:
    explicit SspSyncBridge(core::link::Session& session, std::uint64_t conn_id = 1)
        : session_(session), conn_id_(conn_id) {}

    std::uint64_t connection_id() const override { return conn_id_; }
    void set_connection_id(std::uint64_t conn_id) { conn_id_ = conn_id; }

    void reset() {
        ids_.clear();
        pieces_.clear();
        ++conn_id_;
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
        return pieces_.send(channel, data, size, writer(it->second));
    }

    sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) override {
        out_got = 0;
        bind_existing_channels();
        auto it = ids_.find(channel);
        if (it == ids_.end()) return sync::Status::ok();
        // Each end reads every channel on every tick: what is left of a large frame goes on here.
        (void)pieces_.flush(channel, writer(it->second));
        const auto rs = session_.read_channel(it->second, data, capacity, out_got);
        if (!rs.ok()) return sync::Status::make(sync::Code::Failed, rs.what);
        return sync::Status::ok();
    }

private:
    core::link::Session& session_;
    sync::FramePieces pieces_;
    std::uint64_t conn_id_ = 1;
    std::map<std::string, core::link::ChannelId> ids_;
};

}  // namespace nexus::app::engine
