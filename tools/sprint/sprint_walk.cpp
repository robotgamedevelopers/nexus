// Model trace walk binding call_sprint and rehook_sprint to models/SprintHook.tla.
// Exact C++17 port of tools/sprint/walk_test.go (TestTraceWalk).
#include "json.hpp"
#include "sprint.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::sprint_tool;

const std::string kWalkAI = "rowan";
constexpr int kMaxRestarts = 8;

struct SprintRow {
    int bus = 0;
    int session = 0;
    std::string role = "none";
    bool claiming = false;

    bool hooked() const { return role != "none" && session == bus; }

    bool run(const RunSpec& spec, Result& res, std::string& /*err*/) {
        std::size_t idx = 0;
        while (idx < spec.argv.size()) {
            const std::string& a = spec.argv[idx];
            const std::size_t sl = a.rfind('/');
            const std::string base = (sl == std::string::npos) ? a : a.substr(sl + 1);
            if (base == "nova-sprint") break;
            ++idx;
        }
        std::vector<std::string> words;
        for (std::size_t i = idx + 1; i < spec.argv.size(); ++i) {
            if (spec.argv[i] == "--as") break;
            words.push_back(spec.argv[i]);
        }
        if (words.empty()) {
            res = {"SPRINT REFUSED : unknown verb\n", 1};
            return true;
        }
        const std::string& verb = words[0];
        auto refuse = [&](const std::string& why) {
            res = {"SPRINT REFUSED " + verb + ": " + why + "\n", 1};
            return true;
        };
        auto hook_in_refusal = [&](const std::string& need) {
            const std::string named = (role == "none") ? need : role;
            return refuse("hook in first: nova-sprint hook --as " + kWalkAI + " --role " + named);
        };

        if (verb == "help") {
            if (words.size() > 1 && words[1] == "take") {
                res = {"who: worker or coordinator\n", 0};
                return true;
            }
            if (words.size() > 1 && (words[1] == "hold" || words[1] == "judge")) {
                res = {"who: coordinator\n", 0};
                return true;
            }
            res = {"who: cold (no sprint hook needed)\n", 0};
            return true;
        }
        if (verb == "show") {
            if (words.size() > 1) {
                const std::string r = (role == "none") ? std::string{} : role;
                const std::string sess = (role == "none") ? std::string{} : ("bus-" + std::to_string(session));
                res = {"{\n  \"name\": " + json_quote(words[1]) + ",\n  \"session\": " + json_quote(sess) +
                           ",\n  \"role\": " + json_quote(r) + "\n}\nnext: nova-sprint next --as " + kWalkAI + "\n",
                       0};
                return true;
            }
            res = {verb + ": nothing\n", 0};
            return true;
        }
        if (verb == "queue" || verb == "check" || verb == "next") {
            res = {verb + ": nothing\n", 0};
            return true;
        }
        if (verb == "take") {
            if (!hooked()) return hook_in_refusal("worker");
            res = {"TAKEN c1@1\n", 0};
            return true;
        }
        if (verb == "hold" || verb == "judge") {
            if (!hooked()) return hook_in_refusal("coordinator");
            if (role != "coordinator") return refuse("you are not the coordinator");
            std::string upper = verb;
            for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            res = {upper + " done\n", 0};
            return true;
        }
        if (verb == "hook") {
            std::string r;
            for (std::size_t i = 0; i + 1 < words.size(); ++i) {
                if (words[i] == "--role") {
                    r = words[i + 1];
                    break;
                }
            }
            if (role != "none" && role != r) {
                return refuse("hooked in in another role: unhook first");
            }
            if (role == r && hooked()) {
                return refuse("already hooked in on the bus hook you have now");
            }
            role = r;
            session = bus;
            res = {"HOOKED " + kWalkAI + " role=" + r + "\n", 0};
            return true;
        }
        if (verb == "unhook") {
            if (role == "none") return refuse("not hooked: nothing to unhook");
            role = "none";
            session = 0;
            res = {"UNHOOKED " + kWalkAI + "\n", 0};
            return true;
        }
        return refuse("unknown verb");
    }
};

struct WalkVerb {
    const char* verb;
    const char* op;
    const char* need;
};

const WalkVerb kWalkVerbs[] = {
    {"show", "read", ""},
    {"queue", "read", ""},
    {"check", "read", ""},
    {"next", "read", ""},
    {"take", "act-worker", "worker"},
    {"hold", "act-coordinator", "coordinator"},
    {"judge", "act-coordinator", "coordinator"},
};

struct WalkStep {
    int bus = 0;
    int session = 0;
    std::string role = "none";
    std::string op;
    std::string asked = "none";
    std::string out = "ok";
    bool claiming = false;
};

Launcher walk_launcher() {
    Launcher l;
    l.sprint = "/bin/nova-sprint";
    l.dir = "/";
    return l;
}

Result old_helper(SprintRow& s, const Launcher& l, const std::string& verb,
                  const std::string& need, const Result& first) {
    const std::string role = hook_in(first.output, kWalkAI);
    if (role.empty() || (role == "worker" && need == "coordinator")) return first;
    Result hooked;
    std::string err;
    RunSpec hspec;
    hspec.argv = l.argv(kWalkAI, "hook", {"--role", role});
    s.run(hspec, hooked, err);
    if (hooked.code != 0) return hooked;
    Result again;
    RunSpec aspec;
    aspec.argv = l.argv(kWalkAI, verb, {});
    s.run(aspec, again, err);
    return again;
}

std::vector<WalkStep> run_walk(std::uint64_t seed, int steps, const std::string& faulty) {
    std::mt19937_64 rng(seed);
    auto rand_int = [&](int n) -> int {
        return static_cast<int>(rng() % static_cast<std::uint64_t>(n));
    };
    const Launcher l = walk_launcher();
    SprintRow s;
    Runner runner = [&](const RunSpec& spec, Result& res, std::string& err) {
        return s.run(spec, res, err);
    };

    std::vector<WalkStep> trace;
    WalkStep init;
    init.op = "read";
    init.asked = "none";
    init.out = "ok";
    init.role = "none";
    trace.push_back(init);

    auto out_of = [&](const std::string& body) -> std::string {
        Result r;
        std::string err;
        Caller c;
        c.name = kWalkAI;
        if (!call_sprint(c, body, l, runner, r, err)) {
            std::cerr << body << ": " << err << "\n";
            std::exit(1);
        }
        return r.code != 0 ? "refused" : "ok";
    };

    for (int i = 0; i < steps; ++i) {
        WalkStep step;
        step.asked = "none";
        step.out = "ok";
        const int k = rand_int(20);
        if (k == 0) {
            if (s.bus == kMaxRestarts) continue;
            s.bus++;
            s.claiming = true;
            step.op = "restart";
        } else if (k < 3) {
            if (!s.claiming) continue;
            step.op = "rehook";
            if (faulty != "norehook") {
                Result rr;
                std::string err;
                if (!rehook_sprint(kWalkAI, l, runner, rr, err)) {
                    std::cerr << "rehook: " << err << "\n";
                    std::exit(1);
                }
            }
            s.claiming = false;
        } else if (k < 6) {
            step.op = "hook";
            step.asked = (rand_int(2) == 0) ? "worker" : "coordinator";
            step.out = out_of("{\"action\":\"hook\",\"args\":[\"--role\",\"" + step.asked + "\"]}");
        } else if (k < 8) {
            step.op = "unhook";
            step.out = out_of("{\"action\":\"unhook\"}");
        } else {
            const WalkVerb& v = kWalkVerbs[rand_int(7)];
            step.op = v.op;
            const std::string body = std::string("{\"action\":\"") + v.verb + "\"}";
            Result r;
            std::string err;
            Caller c;
            c.name = kWalkAI;
            if (!call_sprint(c, body, l, runner, r, err)) {
                std::cerr << body << ": " << err << "\n";
                std::exit(1);
            }
            if (faulty == "autohook" && r.code == 1) {
                r = old_helper(s, l, v.verb, v.need, r);
            }
            if (r.code != 0) step.out = "refused";
            if (faulty != "autohook" && r.code != 0 && !hook_in(r.output, kWalkAI).empty() &&
                r.output.find("nexus_sprint {\"action\":\"hook\"") == std::string::npos) {
                std::cerr << body << ": a hook refusal without the AI's own fix:\n" << r.output << "\n";
                std::exit(1);
            }
        }
        step.bus = s.bus;
        step.role = s.role;
        step.session = s.session;
        step.claiming = s.claiming;
        trace.push_back(step);
    }
    return trace;
}

int changed_unasked(const std::vector<WalkStep>& trace) {
    for (std::size_t i = 1; i < trace.size(); ++i) {
        const WalkStep& a = trace[i - 1];
        const WalkStep& b = trace[i];
        const bool rebound = (b.op == "rehook" && a.role == b.role && a.role != "none");
        if ((a.role != b.role || a.session != b.session) && b.op != "hook" && b.op != "unhook" && !rebound) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int lost_hook(const std::vector<WalkStep>& trace) {
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const WalkStep& s = trace[i];
        if (!s.claiming && s.role != "none" && s.session != s.bus) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::string format_trace_data(const std::vector<WalkStep>& trace) {
    int most = 0;
    for (const auto& s : trace) most = std::max(most, s.bus);
    std::ostringstream b;
    b << "---- MODULE SprintHookTraceData ----\n"
      << "\\* Written by tools/sprint/sprint_walk.cpp.\n"
      << "TraceMaxBus == " << most << "\n"
      << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const WalkStep& s = trace[i];
        const char* sep = (i + 1 == trace.size()) ? "" : ",";
        b << "  [bus |-> " << s.bus
          << ", role |-> " << json_quote(s.role)
          << ", session |-> " << s.session
          << ", op |-> " << json_quote(s.op)
          << ", asked |-> " << json_quote(s.asked)
          << ", out |-> " << json_quote(s.out)
          << ", claiming |-> " << (s.claiming ? "TRUE" : "FALSE")
          << "]" << sep << "\n";
    }
    b << ">>\n====\n";
    return b.str();
}

}  // namespace

int main() {
    const char* out_env = std::getenv("NEXUS_SPRINT_HOOK_TRACE");
    if (out_env != nullptr && out_env[0] != '\0') {
        const char* seed_s = std::getenv("NEXUS_TRACE_SEED");
        const char* steps_s = std::getenv("NEXUS_TRACE_STEPS");
        const char* faulty_s = std::getenv("NEXUS_TRACE_FAULTY");
        const std::string faulty = faulty_s ? std::string(faulty_s) : std::string{};
        if (!seed_s || !steps_s || (faulty != "" && faulty != "autohook" && faulty != "norehook")) {
            std::cerr << "NEXUS_TRACE_SEED and NEXUS_TRACE_STEPS are numbers, NEXUS_TRACE_FAULTY empty, autohook or norehook\n";
            return 1;
        }
        const std::uint64_t seed = std::strtoull(seed_s, nullptr, 10);
        const int steps = std::atoi(steps_s);
        const auto trace = run_walk(seed, steps, faulty);
        std::ofstream f(out_env, std::ios::binary | std::ios::trunc);
        if (!f) {
            std::cerr << "cannot write " << out_env << "\n";
            return 1;
        }
        f << format_trace_data(trace);
        if (!f.good()) {
            std::cerr << "write failed: " << out_env << "\n";
            return 1;
        }
        return 0;
    }

    for (std::uint64_t seed = 1; seed <= 5; ++seed) {
        const auto trace = run_walk(seed, 400, "");
        if (const int i = changed_unasked(trace); i >= 0) {
            std::cerr << "seed " << seed << ": row changed unasked at step " << i << "\n";
            return 1;
        }
        if (const int i = lost_hook(trace); i >= 0) {
            std::cerr << "seed " << seed << ": hook lost at step " << i << "\n";
            return 1;
        }
        bool saw_rehook = false;
        for (const auto& s : trace) {
            if (s.op == "rehook") saw_rehook = true;
        }
        if (!saw_rehook) {
            std::cerr << "seed " << seed << ": never saw rehook\n";
            return 1;
        }
        if (changed_unasked(run_walk(seed, 400, "autohook")) < 0) {
            std::cerr << "seed " << seed << ": autohook witness never hooked unasked\n";
            return 1;
        }
        if (lost_hook(run_walk(seed, 400, "norehook")) < 0) {
            std::cerr << "seed " << seed << ": norehook witness never lost hook\n";
            return 1;
        }
    }
    std::cout << "sprint_walk: 5 seeds x 400 steps + autohook/norehook witnesses passed\n";
    return 0;
}
