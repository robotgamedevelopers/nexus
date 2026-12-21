// nexus core: a request to the running daemon's control channel (supervisor.h, control_request).
#include "supervisor/supervisor.h"

#include <utility>

#include "crypto/pq_sign.h"

namespace nexus::core::supervisor {

namespace {

// The longest a request may wait for its answer: a swap starts the candidate's two processes first.
constexpr int kAnswerMs = 60000;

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
    std::string answer;
    char buf[1024];
    for (;;) {
        std::size_t got = 0;
        if (Status s = platform::read_some_timeout(conn, buf, sizeof buf, kAnswerMs, got); !s.ok()) {
            return s;
        }
        if (got == 0) {
            break;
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

}  // namespace nexus::core::supervisor
