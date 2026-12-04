// Trace walk: an AI's nexus_ssh call run inside nexus-server (src/server/ssh_run.h runSshCall) over a seeded random
// walk, written as SshCallTraceData.tla for TLC to check against models/SshCall.tla (models/SshCallTrace.tla). No
// files, no clock, no sockets, no processes: the walk's world records what the code asks of it and answers as the walk
// picks (a step that fails, a start that fails after its process ran, a transfer that exits non-zero or never starts).
//
//   ssh_call_walk <seed> <steps> <out.tla> [--faulty-skip-stop | --faulty-no-remove]
//
// Each call is aiSshCallPlan for a random action, then runSshCall; one row per thing the code did.
//
// The faults, for the tests that show the check can fail:
//   --faulty-skip-stop  the world drops stopAgent, as code that forgot to stop the agent would (its folder is then
//                       removed under a running agent)
//   --faulty-no-remove  the world drops removeFolder, as code that left the call's folder behind would

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "server/ssh_run.h"

namespace {

using namespace nexus::server;

std::uint64_t rngState = 0;
std::uint64_t rnd() {
    rngState ^= rngState >> 12;
    rngState ^= rngState << 25;
    rngState ^= rngState >> 27;
    return rngState * 2685821657736338717ULL;
}
bool chance(int percent) { return static_cast<int>(rnd() % 100) < percent; }

std::string q(const std::string& s) { return "\"" + s + "\""; }
const char* tf(bool b) { return b ? "TRUE" : "FALSE"; }

struct WalkWorld final : SshWorld {
    bool skipStop = false, noRemove = false;
    // What the walk picks for this call.
    std::string failAt;          // folder, known, agent, key, pub, stage, deliver, unstarted, or empty
    bool agentStarted = false;   // a start that fails, after its process ran
    bool exitZero = true;
    // The world's state, as the model has it.
    std::string action = "run", folder = "none", agent = "none", key = "none";
    bool transferred = false, delivered = false;
    std::vector<std::string> trace;

    void row(const std::string& op) {
        std::ostringstream r;
        r << "[op |-> " << q(op) << ", action |-> " << q(action) << ", folder |-> " << q(folder) << ", agent |-> "
          << q(agent) << ", key |-> " << q(key) << ", transferred |-> " << tf(transferred) << ", delivered |-> "
          << tf(delivered) << "]";
        trace.push_back(r.str());
    }
    void begin(const std::string& a) {
        action = a;
        folder = agent = key = "none";
        transferred = delivered = false;
        row("begin");
    }
    bool makeFolder(const std::string&, std::string& why) override {
        const bool ok = failAt != "folder";
        if (ok) folder = "made";
        else why = "walk";
        row(ok ? "folder_ok" : "folder_fail");
        return ok;
    }
    bool placeKnownHosts(const std::string&, std::string& why) override {
        const bool ok = failAt != "known";
        if (!ok) why = "walk";
        row(ok ? "known_ok" : "known_fail");
        return ok;
    }
    bool startAgent(const SshStep&, const std::string&, bool& started, std::string& why) override {
        const bool ok = failAt != "agent";
        started = ok || agentStarted;
        if (started) agent = "running";
        if (!ok) why = "walk";
        row(ok ? "agent_ok" : started ? "agent_fail_started" : "agent_fail");
        return ok;
    }
    SshRun run(const SshStep& step, const std::string&, int, std::size_t) override {
        SshRun r;
        r.started = true;
        r.exit = 0;
        if (step.kind == SshStep::Kind::LoadKey) {
            if (failAt == "key") r.exit = 125;
            else key = "loaded";
            row(r.exit == 0 ? "key_ok" : "key_fail");
        } else if (step.kind == SshStep::Kind::ReadPublicKey) {
            if (failAt == "pub") r.exit = 1;
            row(r.exit == 0 ? "pub_ok" : "pub_fail");
        } else if (failAt == "unstarted") {
            r.started = false;
            r.exit = -1;
            row("transfer_unstarted");
        } else {
            transferred = true;
            r.exit = exitZero ? 0 : 255;
            row(exitZero ? "transfer_ok" : "transfer_exit");
        }
        return r;
    }
    void stopAgent() override {
        if (skipStop) return;
        if (agent == "running") agent = "stopped";
        key = "none";
        row("stop");
    }
    bool stage(const std::string&, const std::string&, const std::string&, std::string& why) override {
        const bool ok = failAt != "stage";
        if (!ok) why = "walk";
        row(ok ? "stage_ok" : "stage_fail");
        return ok;
    }
    bool deliver(const std::string&, const std::string&, const std::string&, const std::string&,
        std::string& why) override {
        delivered = failAt != "deliver";
        if (!delivered) why = "walk";
        row(delivered ? "deliver_ok" : "deliver_fail");
        return delivered;
    }
    void removeFolder(const std::string&) override {
        if (noRemove) return;
        folder = "removed";
        row("remove");
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: ssh_call_walk <seed> <steps> <out.tla> [--faulty-skip-stop | --faulty-no-remove]\n");
        return 2;
    }
    rngState = std::strtoull(argv[1], nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const long steps = std::strtol(argv[2], nullptr, 10);
    WalkWorld w;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-skip-stop") == 0) w.skipStop = true;
        else if (std::strcmp(argv[i], "--faulty-no-remove") == 0) w.noRemove = true;
        else {
            std::fprintf(stderr, "ssh_call_walk: unknown %s\n", argv[i]);
            return 2;
        }
    }
    const SshKey key{"/opt/nova/bin/nova-secrets", "", {"HOME=/Users/person"}, "", "/Users/person/k", "nexus-server"};
    const SshTarget target{"amd-1", "100.64.0.1", "nova", "amd-1"};
    const SshCallFolder folder{"/Users/person/.nexus/server/ssh/0123456789abcdef",
        "/Users/person/.nexus/server/ssh/0123456789abcdef/known_hosts"};
    const char* actions[] = {"run", "copy_to", "copy_from"};
    const char* fails[] = {"folder", "known", "agent", "key", "pub", "stage", "deliver", "unstarted"};
    while (static_cast<long>(w.trace.size()) < steps) {
        SshRequest request;
        request.action = actions[rnd() % 3];
        request.host = "amd-1";
        request.command = "uptime";
        request.path = "out.txt";
        request.remote = "/tmp/out.txt";
        w.failAt = chance(60) ? fails[rnd() % 8] : "";
        w.agentStarted = chance(50);
        w.exitZero = chance(70);
        std::string why;
        const SshCallPlan plan = aiSshCallPlan(request, aiSshCaller("stella", ""), "person", target, key, folder, why);
        if (plan.steps.empty()) {
            std::fprintf(stderr, "ssh_call_walk: no plan: %s\n", why.c_str());
            return 1;
        }
        w.begin(request.action);
        runSshCall(plan, request, folder, "/Users/stella/work", w);
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE SshCallTraceData ----\nTrace == <<\n";
    for (std::size_t i = 0; i < w.trace.size(); ++i) out << w.trace[i] << (i + 1 < w.trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    return out ? 0 : 1;
}
