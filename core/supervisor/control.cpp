// nexus core: a request to the running daemon's control channel (supervisor.h, control_request).
#include "supervisor/control_timeout.h"
#include "supervisor/supervisor.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

#include "crypto/pq_sign.h"
#include "platform/local_timeout.h"

namespace nexus::core::supervisor {

namespace {

constexpr int kMaxConnectTimeoutMs = 5000;
constexpr std::size_t kMaxControlLineBytes = 4096;

}  // namespace

std::string control_endpoint(const std::string& root) {
#if defined(_WIN32)
    const auto digest = crypto::sha256(reinterpret_cast<const std::uint8_t*>(root.data()), root.size());
    return "nexus-core-" + crypto::bytes_to_hex(digest.data(), 8);
#else
    return root + "/control";
#endif
}

Status control_request_timeout(const std::string& root, const std::string& request, std::string& reply, int timeout_ms) {
    reply.clear();
    const int total_ms = timeout_ms < 0 ? kControlDefaultTimeoutMs : timeout_ms;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(total_ms);
    auto remaining_ms = [&]() -> int {
        if (total_ms == 0) return 0;
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (rem <= 0) return -1;
        return static_cast<int>(std::min<std::int64_t>(rem, std::numeric_limits<int>::max()));
    };

    platform::Handle conn;
    const int conn_ms = std::min(total_ms, kMaxConnectTimeoutMs);
    if (Status s = platform::connect_local_timeout(control_endpoint(root), conn_ms, conn); !s.ok()) {
        return s;
    }
    const std::string line = request + "\n";
    const int write_ms = remaining_ms();
    if (write_ms < 0) {
        return Status{Code::busy, 0, "control " + root + ": timed out waiting to send request"};
    }
    if (Status s = platform::write_all_timeout(conn, line.data(), line.size(), write_ms); !s.ok()) {
        return s;
    }
    std::string answer;
    std::size_t line_bytes = 0;
    char buf[1024];
    for (;;) {
        const int read_ms = remaining_ms();
        if (read_ms < 0) {
            return Status{Code::busy, 0, "control " + root + ": timed out waiting for daemon answer"};
        }
        std::size_t got = 0;
        if (Status s = platform::read_some_timeout(conn, buf, sizeof buf, read_ms, got); !s.ok()) {
            return s;
        }
        if (got == 0) {
            break;
        }
        for (std::size_t i = 0; i < got; ++i) {
            if (buf[i] == '\n') {
                line_bytes = 0;
            } else if (++line_bytes > kMaxControlLineBytes) {
                return Status{Code::closed, 0, "control " + root + ": daemon answer line exceeded 4096-byte limit"};
            }
        }
        answer.append(buf, got);
    }
    if (answer.empty() || answer.back() != '\n') {
        return Status{Code::closed, 0, "control " + root + ": the daemon closed before completing its answer"};
    }
    while (!answer.empty() && (answer.back() == '\n' || answer.back() == '\r')) {
        answer.pop_back();
    }
    if (answer.empty()) {
        return Status{Code::closed, 0, "control " + root + ": the daemon closed without an answer"};
    }
    reply = std::move(answer);
    return Status{};
}

Status control_request(const std::string& root, const std::string& request, std::string& reply) {
    return control_request_timeout(root, request, reply, kControlDefaultTimeoutMs);
}

}  // namespace nexus::core::supervisor
