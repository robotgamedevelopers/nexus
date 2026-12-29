// What the house owes the AIs (app/broker/house.h), sent on the bus. v1.0.80: src/server/server.cpp:2271-2296
// (Server::housePass). The bus takes one upstream id once per AI, so a server that ends after a message was taken and
// before the house recorded it tells nobody twice: the next pass finds it taken, and records it. Its life is
// app/engine/models/EngineHouse.tla; app/tests/engine_house_walk.cpp walks this code against it.
#pragma once

#include "app/broker/house.h"
#include "app/bus/bus.h"

#include <cstddef>
#include <cstdio>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::engine {

// `record` is called for each message the bus has taken, now or before. One it refuses waits for the next pass, and is
// named on stderr once (`waiting`). The answer is how many were sent now.
inline std::size_t send_house_messages(const std::vector<house::Message>& owed, bus::BusEngine& bus,
                                       const std::function<void(const house::Message&)>& record,
                                       std::set<std::string>& waiting) {
    std::size_t sent = 0;
    for (const house::Message& m : owed) {
        bus::SendRequest ask;
        ask.from_ai = house::kSender;
        ask.to = m.to;
        ask.subject = m.kind == house::Message::Kind::Tell ? "Your rough edge is fixed" : "Three questions from nexus";
        ask.body = "From nexus itself (not a person or another AI):\n\n" + m.body;
        ask.upstream_id = m.id + "/" + m.to;
        const bus::Status took = bus.send(ask).status;
        if (!took.ok && took.code != "duplicate_upstream") {
            if (waiting.insert(ask.upstream_id).second) {
                std::fprintf(stderr, "nexus engine: house: %s for %s waits: %s\n", m.id.c_str(), m.to.c_str(),
                             took.message.c_str());
            }
            continue;
        }
        if (took.ok) ++sent;
        record(m);
    }
    return sent;
}

}  // namespace nexus::app::engine
