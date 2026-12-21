// v1 parity, bus-lease: a message between AIs is delivered at most once, however long the recipient's turn runs.
//
// Drives tests/fixtures/v1-parity/bus-lease/timeline.tsv (its README says each action and the v1 source lines each
// expectation comes from) against v2 with a fake clock: case 01 through the engine's RPC surface (bus.send,
// bus.status) with a live mock driver, cases 02 and 03 through the bus's driver contract (a driver that takes a
// message and confirms its turn later). Case 02 crosses the old ten-minute lease boundary and confirms
// the original attempt an hour after dispatch. Elapsed time alone must never cause redelivery.
//
// No real time, sockets or network: ManualClock, MemoryStoreBackend, MockProcessHost. Synthetic names only.
// Usage: bus_lease_parity_test [fixture-dir]   (default: NEXUS_V1_PARITY_BUS_LEASE_DIR from the build)

#include "app/bus/bus.h"
#include "app/engine/engine.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_BUS_LEASE_DIR
#define NEXUS_V1_PARITY_BUS_LEASE_DIR "tests/fixtures/v1-parity/bus-lease"
#endif

namespace {

using namespace nexus::app;

constexpr std::uint64_t kT0 = 1'796'000'000'000ull;   // 2026-11-30T00:53:20Z, the fixture's T0
constexpr const char* kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

int g_steps = 0;
int g_failed = 0;

struct Step {
    std::string kase;
    std::uint64_t t_ms = 0;
    std::string action, arg, expect;
    int line = 0;
};

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    std::istringstream in(s);
    while (std::getline(in, cur, sep)) out.push_back(cur);
    if (!s.empty() && s.back() == sep) out.emplace_back();
    return out;
}

bool load(const std::string& dir, std::vector<Step>& steps) {
    std::ifstream f(dir + "/timeline.tsv");
    if (!f) return false;
    std::string line;
    int n = 0;
    while (std::getline(f, line)) {
        ++n;
        if (line.empty() || line[0] == '#') continue;
        const auto cols = split(line, '\t');
        if (cols.size() != 5) {
            std::fprintf(stderr, "timeline.tsv:%d: %zu columns, want 5\n", n, cols.size());
            return false;
        }
        steps.push_back(Step{cols[0], std::stoull(cols[1]), cols[2], cols[3], cols[4], n});
    }
    return !steps.empty();
}

void verdict(const Step& s, const std::string& got) {
    ++g_steps;
    const bool pass = got == s.expect;
    if (!pass) ++g_failed;
    std::printf("%s\t%s\tt+%llu\t%s %s\n", pass ? "PASS" : "FAIL", s.kase.c_str(),
                static_cast<unsigned long long>(s.t_ms), s.action.c_str(), s.arg.c_str());
    if (!pass) std::printf("\texpected: %s\n\tgot:      %s\n", s.expect.c_str(), got.c_str());
}

// The value of a JSON string field in a flat response ("key":"..."), unescaped for \" \\ \n \t and \uXXXX below 0x80.
std::string json_field(const std::string& json, const std::string& key) {
    const std::string head = "\"" + key + "\":\"";
    auto at = json.find(head);
    if (at == std::string::npos) return {};
    std::string out;
    for (at += head.size(); at < json.size() && json[at] != '"'; ++at) {
        if (json[at] != '\\' || at + 1 >= json.size()) {
            out += json[at];
            continue;
        }
        const char e = json[++at];
        if (e == 'n') out += '\n';
        else if (e == 't') out += '\t';
        else if (e == 'u' && at + 4 < json.size()) {
            out += static_cast<char>(std::stoi(json.substr(at + 1, 4), nullptr, 16) & 0x7f);
            at += 4;
        } else out += e;
    }
    return out;
}

// key;subject;body
struct SendArg {
    std::string key, subject, body;
};
SendArg send_arg(const std::string& arg) {
    const auto p = split(arg, ';');
    return SendArg{p.size() > 0 ? p[0] : "", p.size() > 1 ? p[1] : "", p.size() > 2 ? p[2] : ""};
}

// ---- case 01: the engine's RPC surface, a live mock driver whose turn stays open -------------------------------

void run_engine_case(const std::vector<Step>& steps) {
    const auto dir = std::filesystem::temp_directory_path() / ("nexus_v1_parity_bus_lease_" + steps.front().kase);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    bus::ManualClock clock(kT0);
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();
    cfg.server_guid = kGuid;
    cfg.repo_root.clear();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    {
        engine::UnifiedServerEngine eng(cfg);
        if (!eng.open().ok()) {
            for (const auto& s : steps) verdict(s, "engine did not open");
            return;
        }
        // The shipped drivers library starts a Mock driver only for an admin AI seat (as engine_bus_delivery_test).
        vault::PqIdentity id;
        (void)eng.vault().create_seat_identity("beta", "beta", vault::Owner::glenn, id, /*is_admin=*/true,
                                               /*is_server=*/false);
        std::uint64_t alpha_sid = 0, beta_sid = 0;
        (void)eng.bus().add_ai("alpha");
        (void)eng.bus().add_ai("beta");
        (void)eng.bus().open_session("alpha", alpha_sid, "main", "local", true);
        (void)eng.bus().open_session("beta", beta_sid, "main", "local", true);
        drivers::SessionConfig bcfg;
        bcfg.session_id = std::to_string(beta_sid);
        bcfg.ai_name = "beta";
        bcfg.harness = drivers::Harness::Mock;
        bcfg.binary = "/bin/mock";
        bcfg.project_dir = dir.string();
        (void)eng.drivers().create_or_update_session(bcfg);
        (void)eng.drivers().start_driver(bcfg.session_id);

        std::map<std::string, std::string> ids, bodies;   // fixture key -> message id, body
        for (const auto& s : steps) {
            clock.set(kT0 + s.t_ms);
            if (s.action == "send") {
                const auto a = send_arg(s.arg);
                const std::string resp = eng.handle_rpc(
                    "alpha", "{\"op\":\"bus.send\",\"to\":\"beta\",\"subject\":\"" + a.subject + "\",\"body\":\"" +
                                 a.body + "\"}");
                ids[a.key] = json_field(resp, "message_id");
                bodies[a.key] = a.body;
                verdict(s, resp.find("\"ok\":true") != std::string::npos && !ids[a.key].empty() ? "ok" : resp);
            } else if (s.action == "pump") {
                eng.pump_sync();
                int written = 0;
                if (const auto* snap = eng.drivers().session(bcfg.session_id)) {
                    for (const auto& item : snap->transcript)
                        for (const auto& [key, body] : bodies)
                            if (item.text.find(body) != std::string::npos) ++written;
                }
                verdict(s, "written=" + std::to_string(written));
            } else if (s.action == "status") {
                const std::string resp =
                    eng.handle_rpc("alpha", "{\"op\":\"bus.status\",\"message_id\":\"" + ids[s.arg] + "\"}");
                verdict(s, json_field(resp, "delivery"));
            } else {
                verdict(s, "action not driven through the engine: " + s.action);
            }
        }
        eng.close();
    }
    std::filesystem::remove_all(dir, ec);
}

// ---- cases 02, 03: the bus's driver contract -----------------------------------------------------------------

class ScriptedSink final : public bus::WakeSink {
public:
    bus::WakeDeliveryOutcome::Kind next = bus::WakeDeliveryOutcome::Kind::AcceptedInTurn;
    // Each delivery the driver took (accepted or pending): its attempt and the ids it carried.
    std::vector<std::pair<std::uint64_t, std::vector<std::string>>> taken;

    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        using K = bus::WakeDeliveryOutcome::Kind;
        if (next == K::FailedStart) return bus::WakeDeliveryOutcome{K::FailedStart, {}, "mock driver start failed"};
        taken.emplace_back(req.expected_attempt, req.message_ids);
        if (next == K::DispatchedPendingConfirm) return bus::WakeDeliveryOutcome{K::DispatchedPendingConfirm, {}, {}};
        return bus::WakeDeliveryOutcome{K::AcceptedInTurn, "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }
    int count(const std::string& id) const {
        int n = 0;
        for (const auto& t : taken)
            for (const auto& m : t.second) n += m == id;
        return n;
    }
    std::uint64_t first_attempt(const std::string& id) const {
        for (const auto& t : taken)
            for (const auto& m : t.second)
                if (m == id) return t.first;
        return 0;
    }
};

void run_contract_case(const std::vector<Step>& steps) {
    bus::MemoryStoreBackend store;
    bus::ManualClock clock(kT0);
    bus::BuiltinSecretScanner scanner;
    ScriptedSink sink;
    bus::BusEngine b(store, clock, scanner, sink);
    std::uint64_t alpha_sid = 0, beta_sid = 0;
    if (!b.init_home(kGuid).ok || !b.add_ai("alpha").ok || !b.add_ai("beta").ok ||
        !b.open_session("alpha", alpha_sid, "main").ok || !b.open_session("beta", beta_sid, "main", "local", true).ok) {
        for (const auto& s : steps) verdict(s, "bus setup failed");
        return;
    }
    std::map<std::string, std::string> ids;
    for (const auto& s : steps) {
        clock.set(kT0 + s.t_ms);
        if (s.action == "sink") {
            using K = bus::WakeDeliveryOutcome::Kind;
            if (s.arg == "pending") sink.next = K::DispatchedPendingConfirm;
            else if (s.arg == "fail") sink.next = K::FailedStart;
            else sink.next = K::AcceptedInTurn;
            verdict(s, "ok");
        } else if (s.action == "send") {
            const auto a = send_arg(s.arg);
            const bus::SendReceipt rc = b.send(bus::SendRequest{alpha_sid, {}, "beta", a.subject, a.body, {}, {}});
            ids[a.key] = rc.message_id;
            verdict(s, rc.status.ok ? "ok" : rc.status.code + ": " + rc.status.message);
        } else if (s.action == "dispatch") {
            const std::size_t before = sink.taken.size();
            const bus::DispatchReport rep = b.dispatch_session(beta_sid);
            // A failed dispatch must not satisfy a zero-delivery assertion by accident.
            const bool expect_failure = sink.next == bus::WakeDeliveryOutcome::Kind::FailedStart;
            if (expect_failure ? (rep.status.ok || rep.status.code != "wake_failed") : !rep.status.ok) {
                verdict(s, rep.status.ok ? "expected wake_failed" : rep.status.code + ": " + rep.status.message);
                continue;
            }
            verdict(s, "given=" + std::to_string(sink.taken.size() - before));
        } else if (s.action == "confirm") {
            const bus::Status st = b.confirm_vendor_turn(beta_sid, sink.first_attempt(ids[s.arg]), "vt-confirmed");
            verdict(s, st.ok ? "ok" : st.code + ": " + st.message);
        } else if (s.action == "status") {
            verdict(s, b.delivery_status("alpha", ids[s.arg]));
        } else if (s.action == "total") {
            verdict(s, std::to_string(sink.count(ids[s.arg])));
        } else {
            verdict(s, "action not driven through the bus contract: " + s.action);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : NEXUS_V1_PARITY_BUS_LEASE_DIR;
    std::vector<Step> steps;
    if (!load(dir, steps)) {
        std::fprintf(stderr, "bus_lease_parity_test: no timeline in %s\n", dir.c_str());
        return 2;
    }
    std::vector<std::vector<Step>> cases;
    for (const auto& s : steps) {
        if (cases.empty() || cases.back().front().kase != s.kase) cases.emplace_back();
        cases.back().push_back(s);
    }
    for (const auto& c : cases) {
        if (c.front().kase.find("engine") != std::string::npos) run_engine_case(c);
        else run_contract_case(c);
    }
    std::printf("bus_lease_parity_test: %zu cases, %d steps, %d failed\n", cases.size(), g_steps, g_failed);
    return g_failed == 0 ? 0 : 1;
}
