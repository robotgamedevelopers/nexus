// Trace walk: the code of an AI run as its own Unix user (src/server/ai_user.h) over a seeded random walk, written as
// AIUserTraceData.tla for TLC to check against models/AIUser.tla (models/AIUserTrace.tla). No files, no clock, no
// sockets, no processes, no users: the walk plays the server, the AI's turns and the harness.
//
//   ai_user_walk <seed> <steps> <out.tla> [--faulty-chown-first | --faulty-always-take]
//
// The switch-over is planSwitch and planBack, refused or not as the code decides against the walk's AI (busy, a
// sign-in waiting), and each accepted plan's stages run one by one in the code's order: Hold holds the AI and ends its
// idle driver (refused, nothing changed, when a turn began meanwhile, as Drivers::holdAI is), each Run command is read
// for its walk (ai-tree give: the person's ACL, then the owner; take: the owner, then the ACLs off), Apply sets
// ais.json, Release lets the AI go; no driver starts while it is held. The hold may run out at any step (expire); a
// walk or ais.json's write after that stops the command, as its renew is refused. The login is seedDecision at a launch and takeAway at the last
// launch's leave, over tokens the walk's provider hands out.
//
// The faults, for the tests that show the check can fail:
//   --faulty-chown-first  each switch's commands run owner first (the order reversed)
//   --faulty-always-take  a launch writes the server's copy whatever seedDecision says

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "server/ai_user.h"

namespace {

using namespace nexus;
using namespace nexus::server;

enum class Fault { None, ChownFirst, AlwaysTake };
constexpr int kMaxToken = 64;   // AIUserTrace.tla's MaxToken

std::uint64_t rngState = 0;
std::uint64_t rnd() {
    rngState ^= rngState >> 12;
    rngState ^= rngState << 25;
    rngState ^= rngState >> 27;
    return rngState * 2685821657736338717ULL;
}

std::string q(const std::string& s) { return "\"" + s + "\""; }
const char* tf(bool b) { return b ? "TRUE" : "FALSE"; }

const aiuser::SwitchLook kLook{
    [](const std::string&) { return true; }, [](const std::string&, const std::string&) { return true; },
    [](const std::string&) { return true; }, [](const std::string&) { return false; },
    [](const std::string&, const std::string&) { return true; }};

struct Walk {
    Fault fault = Fault::None;
    accounts::Registry registry;
    // The switch-over.
    std::string owner = "person", driverAs = "none", step = "idle";
    bool acl = false, busy = false, signin = false, held = false;
    std::vector<aiuser::SwitchPlan::Stage> stages;
    std::size_t next = 0;
    bool backing = false;
    // The login: tokens are 1.. as strings ("t1"), the file's content is the token's name.
    int live = 1, store = 1, file = 0, seeded = 0, holders = 0;
    bool spent = false;
    int keeps = 0;   // launches that kept a renewal left behind (the case --faulty-always-take breaks)
    std::vector<std::string> trace;

    Walk() {
        accounts::Account a;
        a.name = "acct";
        a.provider = "codex";
        registry.accounts.push_back(a);
        accounts::AI ai;
        ai.name = "f";
        ai.accounts = {"acct"};
        ai.preferred = "acct";
        ai.instances.push_back(accounts::Instance{"here", "m", "/work/f"});
        ai.memoryOn = false;
        registry.ais.push_back(ai);
    }

    std::string runsAs() const { return registry.ais[0].unixUser.empty() ? "person" : "user"; }
    static std::string tok(int t) { return t == 0 ? std::string() : "t" + std::to_string(t); }

    void record(const std::string& op) {
        std::ostringstream r;
        r << "[op |-> " << q(op) << ", runsAs |-> " << q(runsAs()) << ", owner |-> " << q(owner) << ", acl |-> "
          << tf(acl) << ", driverAs |-> " << q(driverAs) << ", busy |-> " << tf(busy) << ", signin |-> " << tf(signin)
          << ", step |-> " << q(step) << ", held |-> " << tf(held) << ", live |-> " << live << ", store |-> " << store << ", file |-> " << file
          << ", seeded |-> " << seeded << ", holders |-> " << holders << ", spent |-> " << tf(spent) << "]";
        trace.push_back(r.str());
    }

    aiuser::Busy busyNow() const {
        aiuser::Busy b;
        b.signInWaiting = signin;
        if (busy) b.working.push_back("session 1");
        return b;
    }

    // The step the model is at before stages[next] runs (step "idle" once none is left).
    std::string stepBefore() const {
        using K = aiuser::SwitchPlan::Stage::Kind;
        for (std::size_t k = next; k < stages.size(); ++k) {
            const aiuser::SwitchPlan::Stage& s = stages[k];
            if (s.kind == K::Hold) return backing ? "back_hold" : "hold";
            if (s.kind == K::Apply) return backing ? "back_apply" : "apply";
            if (s.kind == K::Release) return "release";
            if (s.kind == K::Run && walkOf(s) == "give") return fault == Fault::ChownFirst ? "chown" : "acl";
            if (s.kind == K::Run && walkOf(s) == "take") return "back_chown";
        }
        return "idle";
    }
    // A Run stage's walk: "give", "take", "read", "unread", or "" for another command (the memory's copy).
    static std::string walkOf(const aiuser::SwitchPlan::Stage& s) {
        return s.argv.size() > 5 && s.argv[4] == aiuser::kTreeVerb ? s.argv[5] : std::string();
    }

    bool switchAttempt() {
        if (step != "idle") return false;
        const bool toUser = registry.ais[0].unixUser.empty();
        const aiuser::SwitchPlan plan = toUser
            ? aiuser::planSwitch(registry, "f", "u", "person", "/Users/person", "m", "", busyNow(), kLook, true)
            : aiuser::planBack(registry, "f", "person", "staff", "/Users/person", "m", busyNow(), kLook, true);
        if (!plan.refusals.empty()) {
            record("refused");
            return true;
        }
        stages = plan.stages;
        backing = !toUser;
        next = 0;
        pendingAfter = plan.after;
        step = stepBefore();
        record(backing ? "back" : "switch");
        return true;
    }

    accounts::Registry pendingAfter;

    void advance() {
        ++next;
        step = stepBefore();
        if (step == "idle") stages.clear();
    }

    bool stageStep() {
        if (step == "idle" || next >= stages.size()) return false;
        using K = aiuser::SwitchPlan::Stage::Kind;
        const aiuser::SwitchPlan::Stage& s = stages[next];
        if (s.kind == K::Hold) {
            if (busy) {   // a turn began after the plan: the hold is refused, nothing changed
                stages.clear();
                step = "idle";
            } else {
                held = true;
                driverAs = "none";
                advance();
            }
            record("hold");
            return true;
        }
        if (s.kind == K::EndUser || (s.kind == K::Run && walkOf(s) != "give" && walkOf(s) != "take")) {
            advance();   // the user's processes ended, the reads, the memory's copy: no step of the model's
            return stageStep();
        }
        // A walk or ais.json's write renews the hold first (the command's renew, Drivers::renewAI): gone (it ran
        // out), the command stops there, nothing more done.
        if (!held && (s.kind == K::Apply || (s.kind == K::Run && (walkOf(s) == "give" || walkOf(s) == "take")))) {
            const std::string name = s.kind == K::Apply ? (backing ? "back_apply" : "apply")
                                   : walkOf(s) == "give" ? (fault == Fault::ChownFirst ? "chown" : "acl")
                                                         : "back_chown";
            stages.clear();
            step = "idle";
            record(name);
            return true;
        }
        if (s.kind == K::Run) {
            // One walk, object by object, is the model's two steps over the folder, in the walk's order.
            const bool give = walkOf(s) == "give";
            const std::vector<std::string> steps = give
                ? (fault == Fault::ChownFirst ? std::vector<std::string>{"chown", "acl"}
                                              : std::vector<std::string>{"acl", "chown"})
                : std::vector<std::string>{"back_chown", "back_acl"};
            for (std::size_t k = 0; k < steps.size(); ++k) {
                if (steps[k] == "acl") acl = true;
                else if (steps[k] == "back_acl") acl = false;
                else owner = give ? "user" : "person";
                if (k + 1 < steps.size()) {
                    step = steps[k + 1];
                } else {
                    ++next;
                    step = stepBefore();
                }
                record(steps[k]);
            }
            return true;
        }
        if (s.kind == K::Apply) {
            registry = pendingAfter;
            advance();
            record(backing ? "back_apply" : "apply");
            return true;
        }
        held = false;   // Release
        advance();
        record("release");
        return true;
    }

    // ---- the login ----
    bool launch() {
        if (holders != 0) return false;
        const std::string left = tok(file), seededStamp = aiuser::stamp(tok(seeded));
        const std::string storeStamp = aiuser::stamp(tok(store));
        const aiuser::Seed d = aiuser::seedDecision(storeStamp, file != 0 ? &left : nullptr,
                                                    seeded != 0 ? &seededStamp : nullptr);
        if (d == aiuser::Seed::Keep) ++keeps;
        if (d == aiuser::Seed::Keep && fault != Fault::AlwaysTake) {
            store = file;
            seeded = file;
        } else {
            file = store;
            seeded = store;
        }
        holders = 1;
        record("launch");
        return true;
    }
    bool leave() {
        if (holders == 0) return false;
        if (holders == 1 && file != 0 && aiuser::takeAway(aiuser::stamp(tok(file)), aiuser::stamp(tok(store)))) {
            file = 0;
            seeded = 0;
        }
        --holders;
        record("leave");
        return true;
    }

    void stepOnce() {
        for (int tries = 0; tries < 64; ++tries) {
            switch (rnd() % 16) {
                case 0:
                    if (!busy && !(held && driverAs == "none")) {
                        busy = true;
                        if (driverAs == "none") driverAs = runsAs();
                        record("start_turn");
                        return;
                    }
                    break;
                case 1:
                    if (busy) {
                        busy = false;
                        record("end_turn");
                        return;
                    }
                    break;
                case 2:
                    if (!busy && driverAs != "none") {
                        driverAs = "none";
                        record("driver_exit");
                        return;
                    }
                    break;
                case 3:
                    if (held && rnd() % 4 == 0) {   // the hold's lease runs out (Drivers::serve lets the AI go)
                        held = false;
                        record("expire");
                        return;
                    }
                    signin = !signin;
                    record(signin ? "signin_begin" : "signin_end");
                    return;
                case 4:
                case 5:
                    if (switchAttempt()) return;
                    break;
                case 6:
                case 7:
                    if (stageStep()) return;
                    break;
                case 8:
                    if (launch()) return;
                    break;
                case 9:
                    if (holders == 1) {
                        holders = 2;
                        record("join");
                        return;
                    }
                    break;
                case 10:
                    if (holders > 0 && file != 0) {
                        spent = spent || file != live;
                        record("use");
                        return;
                    }
                    break;
                case 11:
                    if (holders > 0 && file == live && live < kMaxToken) {
                        ++live;
                        file = live;
                        record("renew");
                        return;
                    }
                    break;
                case 12:
                    if (holders > 0 && file != 0 && file != store) {
                        store = file;
                        seeded = file;
                        record("send_back");
                        return;
                    }
                    break;
                case 13:
                    if (leave()) return;
                    break;
                case 14:
                    if (holders > 0) {
                        holders = 0;
                        record("crash");
                        return;
                    }
                    break;
                case 15:
                    if (holders == 0 && live < kMaxToken) {
                        ++live;
                        store = live;
                        record("signin");
                        return;
                    }
                    break;
            }
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: ai_user_walk <seed> <steps> <out.tla> [--faulty-chown-first | --faulty-always-take]\n");
        return 2;
    }
    Walk w;
    rngState = std::strtoull(argv[1], nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const long steps = std::strtol(argv[2], nullptr, 10);
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-chown-first") == 0) w.fault = Fault::ChownFirst;
        else if (std::strcmp(argv[i], "--faulty-always-take") == 0) w.fault = Fault::AlwaysTake;
        else {
            std::fprintf(stderr, "ai_user_walk: unknown %s\n", argv[i]);
            return 2;
        }
    }
    for (long i = 0; i < steps; ++i) w.stepOnce();
    std::fprintf(stderr, "ai_user_walk: %zu steps, %d kept renewals\n", w.trace.size(), w.keeps);
    std::ofstream out(argv[3]);
    out << "---- MODULE AIUserTraceData ----\nTrace == <<\n";
    for (std::size_t i = 0; i < w.trace.size(); ++i) out << w.trace[i] << (i + 1 < w.trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    return out ? 0 : 1;
}
