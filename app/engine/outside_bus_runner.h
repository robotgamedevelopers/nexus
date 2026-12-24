// OutsideBus's programs (outside_bus.h): nova-bus's hooks and sends and the registry's roster query, run by the walled
// runner off the engine loop as the server's own (WalledRunMode::ServerHelper), as v1.0.80's server ran them.
//
// A hook's mail comes by its --exec helper, a line of sh, through the run's private scratch directory: HookPort
// (outside_bus_port.h). What is slow or touches a file (reading, keeping, placing) is the hook's worker's; the loop only
// asks and is told by events. All of it runs in a room of its own (AsyncJobSpec::server_room), so that no AI's tool runs
// hold up the mail; the hooks and the roster query are no work in flight (standing), and at the server's end a hook is
// asked to end and left to it (WalledRunRequest::leave_at_cancel).
#pragma once

#include "app/engine/async_jobs.h"
#include "app/engine/outside_bus.h"
#include "app/engine/outside_bus_port.h"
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
    // One of the server's secrets by name; read on the loop, given to the program alone.
    std::function<bool(const std::string& name, vault::SecretBytes& out)> secret;
    // The registry's address and the name of its password among the server's secrets (nova-registry.json).
    std::function<bool(std::string& dsn, std::string& password_name, std::string& why)> registry;
};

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
    void answer(std::uint64_t generation, std::uint64_t number, bool take) override;
    void keep(std::uint64_t generation, std::uint64_t number, bool refused) override;
    void place(std::uint64_t generation, std::uint64_t number, const std::string& working_dir) override;
    Started start_send(const std::string& key, const bus::NovaBusSend& send, const std::string& redis_address) override;
    Started start_query(std::uint64_t ticket) override;
    std::vector<OutsideEvent> take_events() override;
    std::string mark_problem() const override;
    std::string helper_signature() const override;
    std::string mark_signature() const override;

private:
    struct Hook;
    // The run's end is told to a runner that still lives.
    struct Sink {
        std::mutex mu;
        std::vector<OutsideEvent> events;
    };
    bool with_secret(WalledRunRequest& req, const std::string& env_name, const std::string& secret_name) const;

    WalledProcessRunner& runner_;
    OutsideRunnerConfig cfg_;
    std::shared_ptr<Sink> sink_ = std::make_shared<Sink>();
    HookPort* port(std::uint64_t generation);
    std::map<std::uint64_t, std::shared_ptr<Hook>> hooks_;  // by generation, while the hook runs
};

}  // namespace nexus::app::engine
