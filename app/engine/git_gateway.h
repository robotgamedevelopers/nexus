// Where a walled AI's git reaches the server (v1.0.80: the two Unix sockets of a driver's git grant,
// drivers/rpc/nexus_rpc/git_grant.py). One TCP listener on 127.0.0.1 for the whole server, on a port of the system's
// choosing: v2's Linux wall has no Unix socket, and a descriptor given to a driver is lost at the first program that
// closes what it does not know.
//
// The AI's side sends one line, "<token> <service> <repository>\n", then waits: git's hosts speak first. The token is
// how the server knows who asks. It is one for each AI, reach and run of the server, 256 random bits, and it is in a file
// only a wall of that AI's with that reach reads (git_grant.h), never in an environment or an argument, which other
// processes may read. Nothing else about the asker is taken from what it sends.
//
// This class has a thread of its own and never decides anything: it hands over connections that named an AI, with what
// they asked for. A connection that names none in time, sends more than its line, or a line that is not one, is ended,
// and so many of one AI's may wait: no AI takes the descriptors the others and the server need.
// Models: app/engine/models/EngineGitGateway.tla; tests/engine_git_gateway_walk.cpp walks this class and GitRuns.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/platform/platform.h"

namespace nexus::app::engine {

// One asker: an AI, what its git asked for (not checked), and the connection to answer it on, blocking.
struct GitAsk {
    std::string ai, service, repository;
    bool home_only = false;  // its token's reach (git_routes.h route_git_request)
    std::shared_ptr<core::platform::Handle> connection;
};

class GitGateway {
public:
    struct Limits {
        int name_within_ms = 10000;
        std::size_t unnamed = 256;       // past these, the one that has waited longest is ended
        int descriptors_to_leave = 256;  // of the server's own: a connection that would take one of its last is ended
        std::size_t waiting = 1024;      // named and not started, of one AI; one more is refused
        std::size_t all_waiting = 2048;  // of all of them
    };

    explicit GitGateway(Limits limits);
    GitGateway() : GitGateway(Limits{}) {}
    ~GitGateway();
    GitGateway(const GitGateway&) = delete;
    GitGateway& operator=(const GitGateway&) = delete;

    // `wake` is called on the gateway's thread when there is something to take.
    [[nodiscard]] core::platform::Status open(std::function<void()> wake);
    void close();
    [[nodiscard]] std::uint16_t port() const { return port_; }

    // The token of an AI and a reach, made the first time it is asked for. Empty when the system gives no random bytes.
    std::string token_of(const std::string& ai, bool home_only);

    std::vector<GitAsk> take();
    // One of `ai`'s that take() gave waits no more.
    void left(const std::string& ai);

    // Reads a whole line without its end; false when it is not one of the AI's side's.
    static bool read_line(const std::string& line, std::string& token, std::string& service, std::string& repository);
    static constexpr std::size_t kMostLine = 1024;

private:
    struct Unnamed;
    void run();
    // Takes in what an unnamed connection sent; false when it is over with it, named or ended.
    bool hear(Unnamed& c);
    void name(GitAsk& ask, const std::string& token);  // its AI, left empty for a token of nobody's

    const Limits limits_;
    std::function<void()> wake_;
    core::platform::Handle listener_, stop_read_, stop_write_;
    std::uint16_t port_ = 0;
    std::thread thread_;
    std::mutex mu_;
    std::map<std::pair<std::string, bool>, std::string> tokens_;  // by AI and reach
    std::vector<GitAsk> asks_;
    std::map<std::string, std::size_t> waiting_;  // by AI
    std::size_t all_waiting_ = 0;
};

// Sends git the server's words on a connection nothing else was sent on, and gives it up.
void refuse_git(GitAsk& ask, const std::string& why);
// The same when a program that had the connection has ended, and only if that program sent nothing on it: without a word
// git may wait for its host's first line for ever (v1 git_grant.py git_error).
void end_unanswered_git(core::platform::Handle& connection, const std::string& why);

}  // namespace nexus::app::engine
