#pragma once

#include "link.h"

namespace nexus::core::link {

// A client-side route for an existing SSP session. Both paths carry exactly the
// same sealed datagrams. Only a fresh authenticated receive confirms a path.
class FallbackTransport final : public DatagramTransport, public Observer {
public:
    FallbackTransport(DatagramTransport& direct, DatagramTransport& local, Clock& clock,
                      Endpoint server, Endpoint gateway)
        : direct_(direct), local_(local), clock_(clock), server_(std::move(server)),
          gateway_(std::move(gateway)), since_(clock.now_ms()), relayed_(!server_.valid()) {}

    void seen(const Event& event) override {
        if (event.step != Step::rx || (confirmed_ && event.seq <= highest_)) return;
        confirmed_ = true;
        highest_ = event.seq;
        since_ = clock_.now_ms();
        relayed_ = from_local_;
    }

    bool relayed() const { return relayed_; }
    Status send(const Endpoint&, const std::uint8_t* data, std::size_t size) override {
        const auto now = clock_.now_ms();
        if (!relayed_ && now - since_ < (confirmed_ ? 8000 : 1500)) {
            auto st = direct_.send(server_, data, size);
            if (st.ok()) return st;
        }
        if (!relayed_) {
            relayed_ = true;
            next_probe_ = now + 30000;
        }
        // Keep a working path alive while probing the preferred path.
        if (server_.valid() && now >= next_probe_) {
            next_probe_ = now + 30000;
            (void)direct_.send(server_, data, size);
        }
        return local_.send(gateway_, data, size);
    }

    Status receive(Endpoint& from, std::vector<std::uint8_t>& data, bool& got) override {
        for (int i = 0; i < 2; ++i) {
            from_local_ = !from_local_;
            got = false;
            if (from_local_) {
                auto st = local_.receive(from, data, got);
                if (!st.ok()) return st;
                if (got && from != gateway_) got = false;
            } else if (server_.valid()) {
                if (!direct_.receive(from, data, got).ok()) got = false;
            }
            if (got) break;
        }
        return {};
    }

private:
    DatagramTransport &direct_, &local_;
    Clock& clock_;
    Endpoint server_, gateway_;
    std::int64_t since_, next_probe_ = 0;
    std::uint64_t highest_ = 0;
    bool relayed_, confirmed_ = false, from_local_ = false;
};

} // namespace nexus::core::link
