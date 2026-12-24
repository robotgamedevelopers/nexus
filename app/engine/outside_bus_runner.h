// OutsideBus's programs (outside_bus.h): nova-bus's hooks and sends and the registry's roster query, run by the walled
// runner off the engine loop as the server's own (WalledRunMode::ServerHelper), as v1.0.80's server ran them.
//
// A hook gets the outside bus's mail by its --exec helper, a line of sh that nova-bus runs for each message with the
// message on its standard input. v1's helper was the server binary on a private socket; here it hands the message over
// in the run's private scratch directory (0700, NEXUS_RUN_DIR), so no socket is opened and no program of nexus's own is
// needed: it writes the message to a file in a directory of its own, makes a named pipe beside it for the answer, puts
// the directory in place whole by a rename, and reads one word: K is the acknowledgement (it exits 0), anything else,
// or the pipe closed, is not. A helper cut on the way (nova-bus's 8 s) leaves nothing in place, so nothing half given is
// ever read. The run's worker looks for a message in place each time it looks at its program (every 20 ms at most),
// reads and decodes it there, and writes the answer the loop gave: the loop itself reads and writes no file.
//
// The answer's pipe is opened for reading and writing by the worker, so that opening never waits and writing to a
// helper that has gone is no SIGPIPE; when the server dies the pipe closes and the helper answers no.
//
// A filtered message's envelope is kept, before it is acknowledged, as v1 kept it (src/server/bus_attachment.cpp
// retainFilteredBus): <state>/bus-filtered/<sha-256 of address, inbox and id>/envelope.bin, NBUS version 1.
#pragma once

#include "app/engine/async_jobs.h"
#include "app/engine/outside_bus.h"
#include "app/engine/walled_runner.h"
#include "nexus/vault/types.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct OutsideRunnerConfig {
    std::string state_dir;
    std::string login_home;  // where the server's mark is: <home>/.config/nova-bus/nexus-server
    std::string helper_dir;  // where nova-bus is, for its signature (WalledProcessRunner::pinned_helper_dir)
    AsyncConnectionTag conn;  // the engine's own connection, which no transport closes
    // Ends one of the runs at once (AsyncJobCoordinator::cancel_job).
    std::function<bool(std::uint64_t job_id)> kill;
    // One of the server's secrets by name; read on the loop, given to the program alone.
    std::function<bool(const std::string& name, vault::SecretBytes& out)> secret;
    // The registry's address and the name of its password among the server's secrets (nova-registry.json).
    std::function<bool(std::string& dsn, std::string& password_name, std::string& why)> registry;
};

// The helper's script and the words before it (bus::hook_command's deliver_words).
[[nodiscard]] std::vector<std::string> outside_deliver_words();

// The file a filtered message is kept in, under the server's state directory.
[[nodiscard]] std::string kept_envelope_path(const std::string& state_dir, const std::string& address,
                                             const std::string& inbox, const std::string& id);
// Its bytes (v1's NBUS version 1); false for a field past the format's 4 GiB.
[[nodiscard]] bool kept_envelope(const std::string& address, const std::string& inbox, const bus::HookDelivery& d,
                                 std::string& out);

// v1 busNamesMarkProblem (src/server/bus_listener.cpp): "" when the mark under home is in place.
[[nodiscard]] std::string outside_mark_problem(const std::string& home);

class WalledOutsideRunner final : public OutsideRunner {
public:
    WalledOutsideRunner(WalledProcessRunner& runner, OutsideRunnerConfig config);
    ~WalledOutsideRunner() override;

    std::vector<std::string> deliver_words() const override { return outside_deliver_words(); }
    Started start_hook(const std::string& inbox, std::uint64_t generation, const bus::HookCommand& command) override;
    void release_hook(std::uint64_t generation) override;
    void kill_hook(std::uint64_t generation) override;
    void answer(std::uint64_t generation, std::uint64_t number, OutsideReply reply) override;
    Started start_send(const std::string& key, const bus::NovaBusSend& send, const std::string& redis_address) override;
    Started start_query(std::uint64_t ticket) override;
    std::vector<OutsideEvent> take_events() override;
    bool running() const override { return !ports_.empty() || sends_ != 0; }
    std::string mark_problem() const override;
    std::string helper_signature() const override;
    std::string mark_signature() const override;

private:
    // One hook's hand-over between its worker and the loop.
    struct Port;
    // The run's end is told to a runner that still lives.
    struct Sink {
        std::mutex mu;
        std::vector<OutsideEvent> events;
    };
    bool with_secret(WalledRunRequest& req, const std::string& env_name, const std::string& secret_name) const;

    WalledProcessRunner& runner_;
    OutsideRunnerConfig cfg_;
    std::shared_ptr<Sink> sink_ = std::make_shared<Sink>();
    std::map<std::uint64_t, std::shared_ptr<Port>> ports_;  // by generation, while the hook runs
    std::size_t sends_ = 0;                                 // running
};

}  // namespace nexus::app::engine
