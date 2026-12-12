#pragma once

#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "app/sync/sync.h"
#include "core/link/link.h"

namespace nexus::app::cutover {

// Bridges A10 Sync's named ChannelTransport ("sync.state", "sync.cmd", "sync.blob", plus "schema.wire")
// directly onto a live Core Layer 4 SSP/AES-256-OCB UDP Session without dropping or re-opening channels
// across Engine ServerSync swaps.
class L4ChannelTransport final : public nexus::app::sync::ChannelTransport {
public:
    explicit L4ChannelTransport(core::link::Session& session) : session_(session) {}

    [[nodiscard]] core::link::Status ensure_channel(const std::string& name, core::link::ChannelId& out_id) {
        std::lock_guard<std::mutex> lock(mu_);
        return ensure_channel_locked(name, out_id);
    }

    [[nodiscard]] core::link::Status pump() {
        std::lock_guard<std::mutex> lock(mu_);
        core::link::Status ts = session_.tick();
        if (!ts.ok()) return ts;
        discover_channels_locked();
        return core::link::Status{};
    }

    nexus::app::sync::Status send(const std::string& channel, const void* data, std::size_t size) override {
        if (channel.empty()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, "empty channel name");
        }
        if (data == nullptr && size > 0) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, "null data with non-zero size");
        }
        std::lock_guard<std::mutex> lock(mu_);
        core::link::ChannelId id = 0;
        core::link::Status os = ensure_channel_locked(channel, id);
        if (!os.ok()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, os.what);
        }
        core::link::Status ws = session_.write_channel(id, data, size);
        if (!ws.ok()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, ws.what);
        }
        core::link::Status ts = session_.tick();
        if (!ts.ok()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, ts.what);
        }
        return nexus::app::sync::Status::ok();
    }

    nexus::app::sync::Status receive(const std::string& channel, void* data, std::size_t capacity,
                                     std::size_t& out_got) override {
        out_got = 0;
        if (channel.empty()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, "empty channel name");
        }
        if (data == nullptr && capacity > 0) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, "null buffer with non-zero capacity");
        }
        std::lock_guard<std::mutex> lock(mu_);
        core::link::Status ts = session_.tick();
        if (!ts.ok()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, ts.what);
        }
        discover_channels_locked();
        auto it = by_name_.find(channel);
        if (it == by_name_.end()) {
            return nexus::app::sync::Status::ok();
        }
        core::link::Status rs = session_.read_channel(it->second, data, capacity, out_got);
        if (!rs.ok()) {
            return nexus::app::sync::Status::make(nexus::app::sync::Code::Failed, rs.what);
        }
        return nexus::app::sync::Status::ok();
    }

private:
    void discover_channels_locked() {
        std::map<std::string, core::link::ChannelId> fresh;
        for (core::link::ChannelId id : session_.channels()) {
            core::link::ChannelStatus st{};
            if (session_.channel_status(id, st) && !st.name.empty()) {
                fresh[st.name] = id;
            }
        }
        by_name_.swap(fresh);
    }

    core::link::Status ensure_channel_locked(const std::string& name, core::link::ChannelId& out_id) {
        if (name.empty()) {
            return core::link::Status{core::link::Code::invalid, 0, "empty channel name"};
        }
        discover_channels_locked();
        auto it = by_name_.find(name);
        if (it != by_name_.end()) {
            out_id = it->second;
            return core::link::Status{};
        }
        core::link::ChannelId id = 0;
        core::link::Status s = session_.open_channel(name, id);
        if (!s.ok()) return s;
        by_name_[name] = id;
        out_id = id;
        return core::link::Status{};
    }

    std::mutex mu_;
    core::link::Session& session_;
    std::map<std::string, core::link::ChannelId> by_name_;
};

}  // namespace nexus::app::cutover
