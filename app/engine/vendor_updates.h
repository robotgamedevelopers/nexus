// The engine's wiring of the vendor CLI updater (app/drivers/vendor_update_service.h): its book in the store, its
// steps as jobs of the async job coordinator, every program a step runs through the walled runner (as an AI on the
// harness, in that AI's wall), its log lines in Starlark's words (scripts/policy/vendor_updates.star), and the start
// gate set on the driver manager.
//
// On the loop: tick() and open() return at once. A step's work runs on a worker; when it runs a program it hands the
// request to the loop (the walled runner's submit reads the driver manager, which only the loop may) and waits on its
// worker for the answer, bounded by the program's own time and ended at close().

#pragma once

#include "app/drivers/vendor_update_posix.h"
#include "app/drivers/vendor_update_service.h"
#include "app/engine/async_jobs.h"
#include "app/engine/walled_runner.h"
#include "app/store/store.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace nexus::app::drivers {
class DriverSessionManager;
}
namespace nexus::starlark {
class StarlarkHost;
}

namespace nexus::app::engine {

class VendorUpdates {
public:
    struct Config {
        std::string state_dir;   // copies are kept in state_dir/harness-keep/<harness>, as v1.0.80
        std::shared_ptr<AsyncJobCoordinator> jobs;
        AsyncConnectionTag conn;  // the engine's own connection (never a caller's)
        WalledProcessRunner* runner = nullptr;
        store::Store* store = nullptr;
        drivers::DriverSessionManager* drivers = nullptr;
        const starlark::StarlarkHost* starlark = nullptr;
        std::function<std::uint64_t()> now_ms;
        // The file ports (vendor_update_posix.h in the server; a fake in tests).
        std::function<drivers::vendor_update::Ports()> file_ports;
    };

    explicit VendorUpdates(Config cfg);
    ~VendorUpdates();
    VendorUpdates(const VendorUpdates&) = delete;
    VendorUpdates& operator=(const VendorUpdates&) = delete;

    // Reads the book and sets the start gate (on the loop, once).
    void open();
    // One look of the loop: the programs workers asked to run are handed to the walled runner, then the service's tick.
    void tick();
    // Ends every wait of a worker (each answered not started) and lifts the start gate; before the coordinator shuts.
    void close();

    // The person asked for every harness to be checked now (v1 Server::requestHarnessUpdate, src/server/server.cpp:2479): each
    // is, from the next start of a driver on it (sessionChecks_, :797), and once. Kept, so a server that ends has it still.
    store::Status ask_all();

    const drivers::vendor_update::Service& service() const { return *service_; }

private:
    struct Waiting {
        WalledRunRequest req;
        std::shared_ptr<std::promise<WalledRunResult>> answer;
    };

    drivers::vendor_update::Run run_as(const std::string& ai, const std::vector<std::string>& argv, int seconds);
    void log(const std::string& harness, const drivers::vendor_update::Note& n) const;
    drivers::vendor_update::Policy policy() const;

    store::Status keep(const std::string& key, const std::string& value);

    Config cfg_;
    std::string generation_;                       // the last ask, empty for none
    std::map<std::string, std::string> started_;   // by harness: the ask that stood when a driver on it last started
    std::map<std::string, std::string> done_;      // by harness: the last ask a check has answered
    std::unique_ptr<drivers::vendor_update::Service> service_;
    std::mutex mu_;
    bool closed_ = false;
    std::deque<Waiting> waiting_;
    std::map<std::uint64_t, std::shared_ptr<std::promise<WalledRunResult>>> out_;   // handed to the runner
    std::uint64_t next_ = 0;
};

} // namespace nexus::app::engine
