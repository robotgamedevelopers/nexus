// Deterministic trace walk binding app/engine/models/EngineHelperCall.tla to the real WalledProcessRunner, its
// HelperPins and AsyncJobCoordinator: seeded steps replace the helper's file, submit calls, run the worker and drain
// the answers by hand, and after each one the walk records what the file holds, what each call started (read from the
// file by the stand-in backend at the moment it would start it) and how often each was answered. No process, no clock.
//
// --faulty-planted-run records one refused call as having started the planted file: Matches must be violated.
#include "app/engine/walled_runner.h"
#include "walk.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;

#if defined(_WIN32)
int main() { return 0; }
#else
namespace {

constexpr int kCalls = 12;

class PassWall final : public engine::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                              std::vector<int>&) const override {
        return cp::Status{};
    }
};

// Starts nothing: reads what the helper's file holds at the moment the runner hands it over.
class ReadingBackend final : public engine::WalledProcessBackend {
public:
    int started = -1;
    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
                       const std::atomic<bool>&, const engine::WalledBackendCallbacks& callbacks,
                       engine::WalledBackendOutcome& out) override {
        std::ifstream in(prepared.pinned_helper_path, std::ios::binary);
        const std::string held((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        started = held.size() >= 2 ? held[held.size() - 2] - '0' : 9;
        if (callbacks.on_spawned) callbacks.on_spawned();
        out.launched = true;
        out.exit_code = 0;
        return cp::Status{};
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    const fs::path base = fs::current_path() / ("helper_call_walk_" + std::to_string(cp::current_process_id()));
    struct Cleanup {
        fs::path p;
        ~Cleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};
    const fs::path work = base / "state" / "work" / "ada";
    const fs::path bin = base / "bin";
    const fs::path helper = bin / "nova-cairn";
    fs::create_directories(work);
    fs::create_directories(bin);
    for (const fs::path& p : {base, base / "state", work}) (void)::chmod(p.c_str(), 0700);
    (void)::chmod(bin.c_str(), 0755);
    const auto put = [&](int content) {
        std::ofstream(helper, std::ios::binary | std::ios::trunc) << "#!/bin/sh\n# " << content << "\n";
        (void)::chmod(helper.c_str(), 0755);
    };
    put(0);

    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    PassWall wall;
    auto backend = std::make_shared<ReadingBackend>();
    engine::WalledRunnerConfig cfg;
    cfg.state_dir = (base / "state").string();
    cfg.pinned_helper_dir = bin.string();
    cfg.wall_builder = &wall;
    cfg.backend = backend;
    cfg.clock_ms = []() { return std::uint64_t{1000}; };
    cfg.seat_lookup = [&](std::string_view caller, engine::AsyncConnectionTag) {
        engine::WalledSeatConfig sc;
        sc.seat_name = std::string(caller);
        sc.session_id = "1";
        sc.rw_roots = {work.string()};
        return std::optional<engine::WalledSeatConfig>(sc);
    };
    engine::WalledProcessRunner runner(coord, cfg);
    const auto conn = coord.open_connection(1);

    int file = 0;
    int next = 0;
    std::array<int, kCalls + 1> ran{};
    std::array<int, kCalls + 1> answers{};
    ran.fill(-1);
    std::vector<int> queue;
    std::size_t ready = 0;
    std::vector<std::string> records;
    bool faulted = false;

    // The pins are taken on a thread of the runner's own: the first call, made before anything is replaced, waits for
    // them on the "worker", so every later step finds them taken.
    const auto record = [&](const char* op, int arg) {
        std::string r = std::string("[op |-> \"") + op + "\", arg |-> " + std::to_string(arg) + ", file |-> " +
                        std::to_string(file) + ", next |-> " + std::to_string(next);
        for (const auto& [name, values] : {std::pair{"ran", &ran}, std::pair{"answers", &answers}}) {
            r += std::string(", ") + name + " |-> <<";
            for (int c = 1; c <= kCalls; ++c) r += (c > 1 ? ", " : "") + std::to_string((*values)[c]);
            r += ">>";
        }
        records.push_back(r + "]");
    };
    const auto submit = [&]() {
        engine::WalledRunRequest req;
        req.caller_ai = "ada";
        req.conn = conn;
        req.mode = engine::WalledRunMode::PinnedHelper;
        req.helper_name = "nova-cairn";
        const int c = ++next;
        if (!runner.submit(std::move(req), [&answers, c](engine::WalledRunResult) { ++answers[c]; }).ok()) {
            std::fprintf(stderr, "helper_call_walk: submit refused\n");
            std::exit(1);
        }
        queue.push_back(c);
        record("submit", 0);
    };
    const auto do_work = [&]() {
        backend->started = -1;
        if (!coord.run_next_manual_work()) {
            std::fprintf(stderr, "helper_call_walk: no work to run\n");
            std::exit(1);
        }
        const int c = queue.front();
        queue.erase(queue.begin());
        ran[c] = backend->started;
        if (args.faulty == "planted-run" && !faulted && file != 0) {
            ran[c] = file;
            faulted = true;
        }
        ++ready;
        record("work", 0);
    };
    const auto drain = [&]() {
        // drain_completions answers everything that is ready: one model step for each, so only ever drained at one.
        (void)coord.drain_completions();
        ready = 0;
        record("drain", 0);
    };
    const auto replace = [&](int v) {
        file = v;
        put(v);
        record("replace", v);
    };

    record("init", 0);
    submit();
    do_work();
    drain();
    // Replaced while a call waits for its worker, then put back.
    submit();
    replace(1);
    do_work();
    drain();
    replace(0);
    submit();
    do_work();
    drain();

    walk::Random rnd(args.seed);
    while (static_cast<int>(records.size()) - 1 < args.steps) {
        if (ready > 0) {
            drain();
        } else if (!queue.empty() && rnd.below(2) == 0) {
            do_work();
        } else if (next < kCalls && rnd.below(3) == 0) {
            submit();
        } else {
            replace(static_cast<int>(rnd.below(3)));
        }
    }
    if (!args.faulty.empty() && !faulted) {
        std::fprintf(stderr, "helper_call_walk: the fault was never reached\n");
        return 1;
    }
    return walk::write(args.out, "EngineHelperCallTraceData", records, "") ? 0 : 1;
}
#endif
