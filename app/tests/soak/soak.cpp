// Swap 3.11. Only the bus and its real keyed store run. A synthetic sink takes every turn.
#include "app/engine/engine.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>

namespace {
using namespace nexus::app;
using namespace std::chrono_literals;
constexpr int fleet = 10;
constexpr std::uint64_t hour = 3600000;
constexpr std::uint64_t epoch = 1796000000000ULL;
constexpr char guid[] = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
}

void require(const store::Status& result) { check(result.is_ok(), result.message()); }
void require(const bus::Status& result) { check(result.ok, result.code + " " + result.message); }
std::string name(int i) { return "seat" + std::to_string(i); }

struct Sink final : bus::WakeSink {
    std::set<std::string> recipients;

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        check(req.message_ids.size() == 1 && recipients.insert(req.recipient_ai).second,
              "duplicate or batched delivery");
        return {bus::WakeDeliveryOutcome::Kind::AcceptedInTurn,
                "turn-" + std::to_string(req.expected_attempt), {}};
    }
    bus::ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return bus::ReconcileProbe::ConfirmedAccepted;
    }
    void verify() {
        for (int i = 0; i < fleet; ++i) check(recipients.erase(name(i)) == 1, "missing " + name(i));
        check(recipients.empty(), "unexpected recipient");
    }
};

std::uintmax_t size_bytes() {
    std::uintmax_t total = 0;
    for (const auto& file : std::filesystem::recursive_directory_iterator("store"))
        if (file.is_regular_file()) total += file.file_size();
    return total;
}

// Process bytes passed to write syscalls, including overwrites that wouldn't change file size.
// Keep all reporting outside the interval.
std::uint64_t written() {
    std::ifstream io("/proc/self/io");
    std::string key;
    std::uint64_t value;
    while (io >> key >> value) if (key == "wchar:") return value;
    throw std::runtime_error("cannot measure wchar");
}

bus::BusState snapshot(bus::BusEngine& engine) {
    bus::BusState state;
    require(engine.snapshot_checked(state));
    check(state.server_guid == guid && state.ais.size() == fleet && state.quarantined.empty(),
          "invalid fleet or records set aside");
    return state;
}

void checkpoint(bus::BusEngine& engine, bool save) {
    const auto bytes = bus::encode_state(snapshot(engine));
    if (save) {
        std::ofstream out("checkpoint", std::ios::binary);
        out << bytes;
        out.close();
        check(out.good(), "checkpoint write failed");
    } else {
        std::ifstream in("checkpoint", std::ios::binary);
        const std::string expected(std::istreambuf_iterator<char>{in}, {});
        check(!expected.empty() && expected == bytes, "bus state changed across reopen");
    }
}

void exercise(bus::BusEngine& engine, bus::ManualClock& clock, Sink& sink, store::Store& db,
              bool paced, bool resume) {
    const int half = paced ? 18 : 2;
    if (!resume) {
        require(engine.init_home(guid));
        for (int i = 0; i < fleet; ++i) require(engine.add_ai(name(i)));
    } else {
        checkpoint(engine, false);
        std::cout << "restart=matched" << std::endl;
    }
    for (int round = resume ? half : 0; round < half * 2; ++round) {
        const auto start = epoch + round * 2 * hour;
        clock.set(start);
        std::array<std::uint64_t, fleet> ids{};
        if (resume && round == half) {
            for (const auto& session : snapshot(engine).sessions)
                if (!session.archived)
                    for (int i = 0; i < fleet; ++i)
                        if (session.ai_name == name(i)) ids[i] = session.id;
            for (auto id : ids) check(id != 0, "missing open session");
        } else {
            for (int i = 0; i < fleet; ++i)
                require(engine.open_session(name(i), ids[i], {}, "local", true));
            for (int i = 0; i < fleet; ++i) {
                bus::ScheduleRequest wake;
                wake.from_session = ids[i];
                wake.author_ai = wake.to = name(i);
                wake.subject = "alarm";
                wake.body = "cycle " + std::to_string(round);
                wake.in = "2h";
                require(engine.schedule(wake).status);
                bus::SendRequest mail;
                mail.from_session = ids[i];
                mail.to = name((i + 1) % fleet);
                mail.subject = "handoff";
                mail.body = wake.body;
                require(engine.send(mail).status);
            }
            if (round == half) {
                checkpoint(engine, true);  // Stop with mail waiting and timers armed.
                return;
            }
        }
        for (auto id : ids) {
            bus::DriverSessionState driver;
            driver.driver_running = true;
            engine.on_driver_poll(id, driver);
        }
        (void)engine.dispatch_all();
        sink.verify();
        check(engine.tick() == 0, "premature wake");
        const auto before = size_bytes();
        const auto seq = db.seq();
        const auto bytes = written();
        const auto origin = std::chrono::steady_clock::now();
        for (int minute = 1; minute <= 120; ++minute) {
            if (paced) std::this_thread::sleep_until(origin + minute * 1min);
            clock.set(start + minute * 60000);
            check(engine.tick() == (minute == 120 ? fleet : 0), "wrong timer count");
            (void)engine.dispatch_all();
            if (minute == 60) {
                const auto writes = written() - bytes;
                const auto after = size_bytes();
                std::cout << "hour=" << 2 * round + 1 << " mail=10 idle_start_bytes=" << before
                          << " idle_end_bytes=" << after << " idle_write_bytes=" << writes << std::endl;
                check(writes == 0 && before == after && db.seq() == seq, "idle store changed");
            }
        }
        sink.verify();
        for (auto id : ids) require(engine.archive_session(id));
        check(engine.tick() == 0, "repeated timer");
        const auto raw = size_bytes();
        require(db.compact());
        std::cout << "hour=" << 2 * round + 2 << " timers=10 store_bytes=" << raw
                  << " compact_bytes=" << size_bytes() << std::endl;
    }
    checkpoint(engine, true);
}
}  // namespace

int main(int argc, char** argv) try {
    check(argc == 3, "use run.sh");
    const std::string mode = argv[1], phase = argv[2];
    check(mode == "paced" || mode == "smoke", "unknown mode");
    check(phase == "first" || phase == "resume" || phase == "verify", "unknown phase");
    std::cout << "clock=" << (mode == "paced" ? "wall-paced" : "simulated")
              << " phase=" << phase << std::endl;
    auto fs = store::make_os_fs();
    store::OpenOptions opts;
    opts.create_if_missing = phase == "first";
    opts.read_only = phase == "verify";
    if (opts.create_if_missing) check(!std::filesystem::exists("store"), "needs a fresh directory");
    std::unique_ptr<store::Store> db;
    require(store::Store::open(*fs, "store", opts, db));
    engine::A2StoreBusBackend backend(*db);
    bus::ManualClock clock;
    bus::BuiltinSecretScanner scanner;
    Sink sink;
    bus::BusEngine engine(backend, clock, scanner, sink);
    if (phase == "verify") checkpoint(engine, false);
    else exercise(engine, clock, sink, *db, mode == "paced", phase == "resume");
    require(db->close());
    return 0;
} catch (const std::exception& e) {
    std::cerr << "soak failed: " << e.what() << '\n';
    return 1;
}
