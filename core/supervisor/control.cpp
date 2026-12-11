// nexus core: a request to the running daemon's control channel (supervisor.h, control_request).
#include "supervisor/supervisor.h"

#include <chrono>

#include "crypto/pq_sign.h"

namespace nexus::core::supervisor {

namespace {

// The longest a request may wait for its answer: a swap starts the candidate's two processes first.
constexpr int kAnswerMs = 60000;
constexpr std::size_t kMaxControlReplyBytes = 64 * 1024;

}  // namespace

std::string control_endpoint(const std::string& root) {
#if defined(_WIN32)
    const auto digest = crypto::sha256(reinterpret_cast<const std::uint8_t*>(root.data()), root.size());
    return "nexus-core-" + crypto::bytes_to_hex(digest.data(), 8);
#else
    return root + "/control";
#endif
}

Status control_request(const std::string& root, const std::string& request, std::string& reply) {
    reply.clear();
    platform::Handle conn;
    if (Status s = platform::connect_local(control_endpoint(root), conn); !s.ok()) {
        return s;
    }
    const std::string line = request + "\n";
    if (Status s = platform::write_all(conn, line.data(), line.size()); !s.ok()) {
        return s;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kAnswerMs);
    char buf[1024];
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return Status{Code::busy, 0, "control " + root + ": timed out waiting for answer"};
        }
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int wait_ms = rem > 0 ? static_cast<int>(rem) : 1;
        std::size_t got = 0;
        if (Status s = platform::read_some_timeout(conn, buf, sizeof buf, wait_ms, got); !s.ok()) {
            return s;
        }
        if (got == 0) {
            break;
        }
        if (got > kMaxControlReplyBytes - reply.size()) {
            return Status{Code::too_long, 0, "control " + root + ": reply exceeded maximum size"};
        }
        reply.append(buf, got);
    }
    while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) {
        reply.pop_back();
    }
    if (reply.empty()) {
        return Status{Code::closed, 0, "control " + root + ": the daemon closed without an answer"};
    }
    return Status{};
}

}  // namespace nexus::core::supervisor
