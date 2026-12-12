#pragma once

#include "sync/hub.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::server {

inline constexpr std::size_t kBusInlineBytes = 4096;
inline constexpr std::size_t kMaxSprintBodyBytes = 64 * 1024;

struct BusBody {
    std::string displayBody; // synced to windows as the body of the sender's bubble
    std::string promptBody;  // delivered to the AI (the relative incoming path for a file)
};

struct BusMessage;

// One name for each Redis, whichever way it is dialled, so a message's receipt (sync::BusLane) and its retained
// envelope never depend on the dial string: the same server is reached as 127.0.0.1:6379 and as its tailnet address
// (100.76.29.55:6379 on the Studio), and a hook moved from one to the other must not be given its mail again. The name
// is the form the roster gives an inbox (BusGrants: 127.0.0.1:<port>): a loopback host (127.0.0.0/8, localhost,
// [::1]) or one of this machine's own addresses (`self`, BusInbox's) becomes 127.0.0.1; a redis:// scheme and a
// user@ are dropped, the host is lowercased, the port loses leading zeros and is 6379 when not given. Any other host is
// another machine's Redis and keeps its name. Every address the roster gives is already in this form, so a receipt or
// envelope from before 2026-12-12 (keyed by that address) is still found.
std::string canonicalBusAddress(std::string_view address, const std::vector<std::string>& self = {});

// The stream an inbox's hook reads: nova-bus's "bus:" and the name the inbox is hooked as (sync/bus_peer.h
// outsideBusName: nexus/<name> with the prefixed names, else the bare name).
std::string busInboxStream(const std::string& recipient, bool prefixed);

// The lane of a message to `recipient` read from `stream` on the Redis at `address` (canonical, canonicalBusAddress):
// its token is the first 32 hex digits of SHA-256(address NUL stream), and it is legacy when the stream is the
// recipient's own inbox stream, bare or prefixed (sync::BusLane).
sync::BusLane busLane(const std::string& address, const std::string& recipient, const std::string& stream);

// Run on a worker. The borrowed fd anchors the server state even during a directory move.
// A filtered envelope is safe to acknowledge once this returns true: the envelope and its directories are on disk.
// The retained envelope is the delivery's receipt, never a store record: a filtered message writes nothing to the
// store. Writing it again for the same (address, recipient, stream, id) keeps the same bytes and syncs again.
// address is canonical (canonicalBusAddress).
bool retainFilteredBus(int serverDirFd, const std::string& address, const std::string& recipient,
                       const std::string& stream, const BusMessage& message, std::string& why);

// Whether a filtered envelope for (address, recipient, stream, id) was retained: the message was decided filtered
// once, and a replay of it (an acknowledgement lost, a restart) stays filtered even if its sender has since become an
// AI (models/BusPeerFilter.tla, receipts). A replay is retained again before it is acknowledged, which syncs it again.
// On the recipient's own inbox stream (busLane's legacy) an envelope retained before 2026-12-12, keyed by (address,
// recipient, id), is found too.
bool filteredBusRetained(int serverDirFd, const std::string& address, const std::string& recipient,
                         const std::string& stream, const std::string& id);

// workspace is the receiving session's registered directory on this server, never a path from the bus.
// Successful staging of the same (address, recipient, stream, messageId) reuses the same durable attachment after a
// crash; the same id on another stream is another message, with a folder of its own (sync::BusLane). On the
// recipient's own inbox stream a body staged before 2026-12-12 under (recipient, messageId) is reused. address is
// canonical (canonicalBusAddress).
// No body is refused for its size: one past kBusInlineBytes is copied into place from memory or from its staged file
// (BusMessage::bodyFile), a buffer at a time.
bool prepareBusBody(const std::string& workspace, const std::string& address, const std::string& recipient,
                    const std::string& stream, const BusMessage& message, BusBody& result, std::string& why);
bool prepareBusBody(const std::string& workspace, const std::string& address, const std::string& recipient,
                    const std::string& stream, const std::string& messageId, const std::string& body, BusBody& result,
                    std::string& why);

// The whole body in memory: the message's own, or its staged file read back up to `maxBytes`. Only for the sprint's
// mail, which the server sorts line by line (server/bus_sprint.h) and which is the sprint's own few lines.
bool loadBusBody(const BusMessage& message, std::string& body, std::string& why,
                 std::size_t maxBytes = static_cast<std::size_t>(-1));

} // namespace nexus::server
