// Trace walk: a seeded random walk over the real SignInRunner and SignInHub, with made-up programs in the job
// coordinator's manual mode, written as SignInRunTraceData.tla for TLC to check against app/engine/models/SignInRun.tla.
//
//   sign_in_run_walk <seed> <steps> <out.tla> [--faulty-deaf]
//
// The walk plays the driver that is refused, the person's window (claim, cancel), the deadline and the programs' ends;
// each record is the code's own state after the step. No process, no file, no real time.
//
//   --faulty-deaf  the hub is not told what one program ended with: the trace must be refused.
#include "app/engine/sign_in_runner.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using signin::LoginEnd;

std::uint64_t rng = 0;
std::size_t pick(std::size_t n) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return static_cast<std::size_t>((rng * 2685821657736338717ULL) >> 33) % n;
}

[[noreturn]] void fail(const std::string& what) {
    std::fprintf(stderr, "sign_in_run_walk: %s\n", what.c_str());
    std::exit(1);
}

struct Keeper final : signin::SecretKeeper {
    signin::Kept keep(const std::string&, const std::string&, const signin::SecretValue&, std::string*) override {
        return signin::Kept::Durable;
    }
};

constexpr int kMaxFlow = 400;
const std::vector<std::string> kAccounts{"a", "b"};

struct Walk {
    Keeper keeper;
    std::uint64_t now = 1000;
    std::map<std::string, std::uint64_t> ids;
    std::map<std::string, bool> ended;                  // a program's end not heard yet, by account
    std::map<std::string, std::string> finished_with;
    std::string finished;                               // the account whose program the coordinator just ran
    LoginEnd::Kind outcome = LoginEnd::Kind::Ended;
    std::shared_ptr<engine::AsyncJobCoordinator> jobs = std::make_shared<engine::AsyncJobCoordinator>(true);
    engine::PlatformWallEnforcer wall{"/nowhere/state", "/nowhere/wall", "/nowhere"};
    std::unique_ptr<signin::SignInHub> hub;
    std::unique_ptr<engine::SignInRunner> runner;
    std::vector<std::string> records;
    std::map<std::string, int> count;

    Walk() {
        signin::SignInHub::Env h;
        h.mint = [this](const std::string& sequence, std::string*) { return ++ids[sequence]; };
        h.accounts = [] { return std::vector<signin::HubAccount>{{"a", "grok", ""}, {"b", "grok", ""}}; };
        h.probe = [this](const std::string& a) { return runner && runner->confirms(a); };
        h.now_ms = [this] { return now; };
        h.takers = [] { return true; };
        hub = std::make_unique<signin::SignInHub>(std::move(h), &keeper);
        hub->start_signed_in({"a", "b"});
        engine::SignInRunner::Env e;
        e.jobs = jobs;
        e.conn = jobs->open_connection(0);
        e.wall = &wall;
        e.harness_root = "/nowhere/state/harness";
        e.providers = {"grok"};
        e.accounts = [] { return std::vector<signin::HubAccount>{{"a", "grok", ""}, {"b", "grok", ""}}; };
        e.target = [](const signin::HubAccount& a) {
            return engine::SignInRunner::Target{a.name, "/nowhere/state/harness/grok/" + a.name, "/nowhere/grok"};
        };
        e.run = [this](const signin::LoginJob& job) {
            finished = job.home.substr(job.home.size() - 1);
            LoginEnd end;
            end.kind = outcome;
            end.why = "it exited 1";
            return end;
        };
        runner = std::make_unique<engine::SignInRunner>(std::move(e), *hub);
        hub->set_runner(runner->hooks(), "here");
    }
    ~Walk() { hub->drop(); }

    std::string state_of(const std::string& a) const {
        const auto f = hub->sign_ins().flowOf(a);
        if (!f) return "none";
        return f->second == signin::SignInState::Needed ? "needed" : f->second == signin::SignInState::Cancelling ? "cancelling" : "running";
    }
    std::uint64_t flow_of(const std::string& a) const {
        const auto f = hub->sign_ins().flowOf(a);
        return f ? f->first : 0;
    }
    void record(const std::string& op, const std::string& a) {
        ++count[op];
        const auto each = [&](const auto& value) {
            std::string out = "(";
            for (const std::string& x : kAccounts) out += (x == "a" ? "" : " @@ ") + ("\"" + x + "\" :> ") + value(x);
            return out + ")";
        };
        records.push_back("[op |-> \"" + op + "\", a |-> \"" + a + "\", flow |-> " + each([&](const std::string& x) { return std::to_string(flow_of(x)); }) +
                          ", st |-> " + each([&](const std::string& x) { return "\"" + state_of(x) + "\""; }) +
                          ", run |-> " + each([&](const std::string& x) { return std::to_string(runner->state_of(x).first); }) +
                          ", wait |-> " + each([&](const std::string& x) { return std::to_string(runner->state_of(x).second); }) +
                          ", signed |-> " + each([&](const std::string& x) { return std::string(hub->signed_in().count(x) != 0 ? "TRUE" : "FALSE"); }) + "]");
    }
    void act(signin::PrivateActionKind kind, const std::string& a) {
        signin::PrivateAction action;
        action.num = 1;
        action.kind = kind;
        action.request = flow_of(a);
        (void)hub->act("window", action);
    }
    // What the loop does each time round, for the one account that has something to hear.
    void hear(const std::string& a) {
        runner->tick();
        ended[a] = false;
        unstarted[a] = false;
        record("hear", a);
    }
    std::map<std::string, bool> unstarted;              // a start stopped while it waited, not heard yet
    std::map<std::string, std::uint64_t> claimed_at;

    void step(bool deaf) {
        // One account at a time has something for the loop: a tick is one step of the model.
        for (const std::string& a : kAccounts) {
            if ((ended[a] || unstarted[a]) && pick(2) == 0) return hear(a);
        }
        for (const std::string& a : kAccounts) {
            if (ended[a] || unstarted[a]) {
                // Meanwhile only this account moves: another's end would be heard in the same tick.
                return move(a, deaf, true);
            }
        }
        move(kAccounts[pick(2)], deaf, false);
    }
    void move(const std::string& a, bool deaf, bool heard_pending) {
        const std::string st = state_of(a);
        const std::uint64_t waiting = runner->state_of(a).second;
        switch (waiting != 0 && pick(3) == 0 ? 2 : pick(6)) {
            case 0:
                if (ended[a] && finished_with[a] == "in") return;
                hub->report_signed_in(a, false);
                return record("refuse", a);
            case 1:
                if (st != "needed") return;
                claimed_at[a] = ++now;
                act(signin::PrivateActionKind::SignInClaim, a);
                return record("claim", a);
            case 2:
                if (st != "running") return;
                if (waiting != 0) ++count["cancel-waiting"];
                act(signin::PrivateActionKind::SignInCancel, a);
                unstarted[a] = unstarted[a] || waiting != 0;
                return record("cancel", a);
            case 3: {
                if (st != "running") return;
                // Every other running flow is claimed a millisecond apart: only this one's time is up, or none is moved.
                const std::string& other = a == "a" ? kAccounts[1] : kAccounts[0];
                const std::uint64_t mine = flow_of(a);
                if (state_of(other) == "running" && claimed_at[other] < claimed_at[a]) return;
                now = claimed_at[a] + signin::kSignInDeadlineMs;
                unstarted[a] = unstarted[a] || waiting != 0;
                hub->expire_sign_ins();
                if (flow_of(a) == mine) fail("a deadline that did not end its flow");
                return record("expire", a);
            }
            default: {
                if (heard_pending) return;      // the coordinator runs its oldest job, which may be the other account's
                outcome = pick(3) == 0 ? LoginEnd::Kind::SignedIn : LoginEnd::Kind::Ended;
                finished.clear();
                if (!jobs->run_next_manual_work() || finished.empty()) return;
                (void)jobs->drain_completions();
                if (deaf && ++count["deaf"] == 3) return;
                ended[finished] = true;
                finished_with[finished] = outcome == LoginEnd::Kind::SignedIn ? "in" : "no";
                if (runner->state_of(finished).first != flow_of(finished) && outcome == LoginEnd::Kind::SignedIn) ++count["late-login"];
                return record(finished_with[finished], finished);
            }
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    bool deaf = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-deaf") == 0) deaf = true;
        else args.emplace_back(argv[i]);
    }
    if (args.size() != 3) return std::fprintf(stderr, "usage: sign_in_run_walk <seed> <steps> <out.tla> [--faulty-deaf]\n"), 2;
    rng = std::strtoull(args[0].c_str(), nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const std::size_t steps = std::strtoull(args[1].c_str(), nullptr, 10);
    Walk w;
    for (int tries = 0; tries < 100000 && w.records.size() < steps && w.ids[signin::kSignInIdsClient] + 4 < kMaxFlow; ++tries) w.step(deaf);
    std::ofstream out(args[2]);
    out << "---- MODULE SignInRunTraceData ----\n\\* app/tests/sign_in_run_walk: seed " << args[0] << (deaf ? ", faulty" : "")
        << ".\nEXTENDS Naturals, TLC\nTraceMaxFlow == " << kMaxFlow << "\nTrace == <<\n";
    for (std::size_t i = 0; i < w.records.size(); ++i) out << "  " << w.records[i] << (i + 1 < w.records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::string said;
    for (const auto& [name, n] : w.count) said += " " + name + "=" + std::to_string(n);
    std::printf("sign_in_run_walk: records %zu; taken:%s\n", w.records.size(), said.c_str());
    for (const char* must : {"refuse", "claim", "cancel", "cancel-waiting", "expire", "in", "no", "hear", "late-login"}) {
        if (!deaf && w.count[must] == 0) fail(std::string("the walk never took: ") + must);
    }
    return 0;
}
