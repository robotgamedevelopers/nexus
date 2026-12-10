#pragma once

#include <cstddef>
#include <string>

namespace nexus::server {

inline constexpr std::size_t kBusInlineBytes = 4096;
inline constexpr std::size_t kMaxSprintBodyBytes = 64 * 1024;

struct BusBody {
    std::string displayBody; // synced to windows as the body of the sender's bubble
    std::string promptBody;  // delivered to the AI (the relative incoming path for a file)
};

struct BusMessage;

// Run on a worker. The borrowed fd anchors the server state even during a directory move.
// A filtered envelope is safe to acknowledge once this returns true: the envelope and its directories are on disk.
// The retained envelope is the delivery's receipt, never a store record: a filtered message writes nothing to the
// store. Writing it again for the same (address, recipient, id) keeps the same bytes and syncs again.
bool retainFilteredBus(int serverDirFd, const std::string& address, const std::string& recipient,
                       const BusMessage& message, std::string& why);

// Whether a filtered envelope for (address, recipient, id) was retained: the message was decided filtered once, and a
// replay of it (an acknowledgement lost, a restart) stays filtered even if its sender has since become an AI
// (models/BusPeerFilter.tla, receipts). A replay is retained again before it is acknowledged, which syncs it again.
bool filteredBusRetained(int serverDirFd, const std::string& address, const std::string& recipient,
                         const std::string& id);

// workspace is the receiving session's registered directory on this server, never a path from the bus.
// Successful staging of the same (recipient, messageId) reuses the same durable attachment after a crash.
// No body is refused for its size: one past kBusInlineBytes is copied into place from memory or from its staged file
// (BusMessage::bodyFile), a buffer at a time.
bool prepareBusBody(const std::string& workspace, const std::string& recipient, const BusMessage& message,
                    BusBody& result, std::string& why);
bool prepareBusBody(const std::string& workspace, const std::string& recipient, const std::string& messageId,
                    const std::string& body, BusBody& result, std::string& why);

// The whole body in memory: the message's own, or its staged file read back up to `maxBytes`. Only for the sprint's
// mail, which the server sorts line by line (server/bus_sprint.h) and which is the sprint's own few lines.
bool loadBusBody(const BusMessage& message, std::string& body, std::string& why,
                 std::size_t maxBytes = static_cast<std::size_t>(-1));

} // namespace nexus::server
