#include "starlark.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::starlark;

std::string make_bundle_policy(int bundle_id, bool failing_test, bool syntax_err) {
    if (syntax_err) {
        return "def broken_syntax(\n";
    }
    std::ostringstream os;
    os << "load(\"testing.star\", \"assert_eq\")\n"
       << "def bundle_id():\n"
       << "    return " << bundle_id << "\n"
       << "def bounded_eval(n):\n"
       << "    acc = 0\n"
       << "    for i in range(n):\n"
       << "        acc += i\n"
       << "    return acc\n"
       << "def infinite_eval():\n"
       << "    acc = 0\n"
       << "    for i in range(100000):\n"
       << "        acc += i\n"
       << "    return acc\n"
       << "def acquire_secret_ref(secret_id):\n"
       << "    r = vault.secret_ref(secret_id)\n"
       << "    return r.scope\n"
       << "def test_policy_smoke():\n"
       << "    assert_eq(bundle_id(), " << (failing_test ? (bundle_id + 100) : bundle_id) << ")\n";
    return os.str();
}

std::vector<ModuleSource> load_prelude() {
    std::filesystem::path pdir(NEXUS_S1_PRELUDE_DIR);
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(pdir)) {
        if (e.is_regular_file() && e.path().extension() == ".star") {
            files.push_back(e.path());
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<ModuleSource> out;
    for (const auto& p : files) {
        std::ifstream ifs(p, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        out.push_back(ModuleSource{p.filename().string(), std::move(content)});
    }
    return out;
}

struct TraceRow {
    std::string op;
    int b = 0;
    bool pass = true;
    std::string reader = "r1";
    bool looping = false;
    std::string secret = "k1";

    int live_val = 0;
    uint64_t generation = 0;
    bool has_live = false;
    std::string eval_state = "idle";
    int eval_steps = 0;
    std::string exposed_secret = "none";
    bool has_error = false;
    bool server_alive = true;

    std::string to_tla() const {
        std::ostringstream os;
        os << "[op |-> \"" << op << "\""
           << ", b |-> " << b
           << ", pass |-> " << (pass ? "TRUE" : "FALSE")
           << ", reader |-> \"" << reader << "\""
           << ", looping |-> " << (looping ? "TRUE" : "FALSE")
           << ", secret |-> \"" << secret << "\""
           << ", live |-> [prelude |-> " << live_val << ", policy |-> " << live_val << "]"
           << ", generation |-> " << generation
           << ", hasLive |-> " << (has_live ? "TRUE" : "FALSE")
           << ", evalState |-> \"" << eval_state << "\""
           << ", evalSteps |-> " << eval_steps
           << ", exposedSecret |-> \"" << exposed_secret << "\""
           << ", hasError |-> " << (has_error ? "TRUE" : "FALSE")
           << ", serverAlive |-> " << (server_alive ? "TRUE" : "FALSE") << "]";
        return os.str();
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: starlark_walk SEED STEPS OUT.tla [--faulty-KIND]\n";
        return 2;
    }

    uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    size_t min_steps = static_cast<size_t>(std::strtoull(argv[2], nullptr, 10));
    std::string out_path = argv[3];
    std::string faulty_kind;
    for (int i = 4; i < argc; ++i) {
        if (std::strncmp(argv[i], "--faulty-", 9) == 0) {
            faulty_kind = argv[i] + 9;
        }
    }

    CapabilityHost cap_host;
    cap_host.register_secret("k1", "wire", "SUPER_RAW_WALK_SECRET");
    StarlarkHost host(cap_host);
    auto prelude = load_prelude();

    std::vector<TraceRow> trace;
    TraceRow cur{};
    cur.op = "start";
    trace.push_back(cur);

    auto push_row = [&](const std::string& op, int b = 1, bool pass = true,
                        const std::string& reader = "r1", bool looping = false) {
        TraceRow r = cur;
        r.op = op;
        r.b = b;
        r.pass = pass;
        r.reader = reader;
        r.looping = looping;
        r.secret = "k1";
        trace.push_back(r);
        cur = r;
    };

    auto make_mods = [&](int bundle_id, bool fail_test, bool syntax_err) {
        auto m = prelude;
        m.push_back(ModuleSource{"policy.star", make_bundle_policy(bundle_id, fail_test, syntax_err)});
        return m;
    };

    // Startup-broken check (L3c): starlark_walk exercises StarlarkHost directly (server_alive reflects
    // host usability across broken loads; full UnifiedServerEngine::open()/handle_rpc() non-bricking
    // is tested in app/engine/engine_starlark_reload_test.cpp).
    auto broken_boot = host.load_modules(make_mods(1, false, true));
    if (broken_boot.ok || host.live_generation() != 0 || host.last_error().empty()) {
        std::cerr << "broken startup did not stay alive with surfaced error\n";
        return 1;
    }
    cur.has_error = !host.last_error().empty();
    cur.server_alive = true;
    push_row("fail_syntax", 1);

    // Recover from broken startup to valid bundle 1 -> clears error and activates live bundle.
    auto boot_res = host.load_modules(make_mods(1, false, false));
    if (!boot_res.ok || !host.last_error().empty()) {
        std::cerr << "boot recovery failed: " << boot_res.error << "\n";
        return 1;
    }
    push_row("begin_reload", 1);
    push_row("run_tests", 1, true);
    cur.live_val = 1;
    cur.generation = host.live_generation();
    cur.has_live = true;
    cur.has_error = !host.last_error().empty();
    push_row("activate", 1, true);

    if (faulty_kind == "activateuntested") {
        // Witness: emit BeginReload(2) then Activate without RunSelfTests -> spec rejects with deadlock.
        push_row("begin_reload", 2);
        cur.live_val = 2;
        cur.generation += 1;
        cur.has_live = true;
        push_row("activate", 2, true);
    } else if (faulty_kind == "droplastgood") {
        // Witness: emit FailSyntax(2) pretending live dropped to 0 -> violates Matches.
        auto r = host.load_modules(make_mods(2, false, true));
        (void)r;
        cur.live_val = 0;
        cur.has_error = true;
        push_row("fail_syntax", 2);
    } else if (faulty_kind == "swallowerror") {
        // Witness: emit FailSyntax(2) pretending error was swallowed (has_error=false) -> violates Matches.
        auto r = host.load_modules(make_mods(2, false, true));
        (void)r;
        cur.has_error = false;
        push_row("fail_syntax", 2);
    }

    std::mt19937_64 rng(seed);
    while (trace.size() < min_steps + 1 && cur.generation < 450) {
        uint64_t choice = rng() % 6;
        int cand = (cur.live_val == 1) ? 2 : 1;

        if (choice == 0) {
            // Valid reload to cand bundle.
            auto r = host.load_modules(make_mods(cand, false, false));
            if (!r.ok) {
                std::cerr << "valid reload failed: " << r.error << "\n";
                return 1;
            }
            push_row("begin_reload", cand);
            push_row("run_tests", cand, true);
            cur.live_val = cand;
            cur.generation = host.live_generation();
            cur.has_live = true;
            cur.has_error = !host.last_error().empty();
            push_row("activate", cand, true);
        } else if (choice == 1) {
            // Failed self-test reload preserves last_good.
            auto r = host.load_modules(make_mods(cand, true, false));
            if (r.ok) {
                std::cerr << "expected failing test reload to abort\n";
                return 1;
            }
            push_row("begin_reload", cand);
            push_row("run_tests", cand, false);
            // live_val and generation remain unchanged; error is surfaced.
            cur.has_error = !host.last_error().empty();
            push_row("abort_reload", cand, false);
        } else if (choice == 2) {
            // Syntax failure preserves last_good.
            auto r = host.load_modules(make_mods(cand, false, true));
            if (r.ok) {
                std::cerr << "expected syntax error reload to fail\n";
                return 1;
            }
            cur.has_error = !host.last_error().empty();
            push_row("fail_syntax", cand);
        } else if (choice == 3) {
            // Concurrent reader sampling atomic bundle.
            auto snap = host.live_bundle();
            if (!snap || snap->generation() != cur.generation) {
                std::cerr << "reader saw wrong generation\n";
                return 1;
            }
            push_row("reader_sample", cand, true, (rng() % 2 == 0) ? "r1" : "r2");
        } else if (choice == 4) {
            // Evaluate either bounded or looping function honoring MaxSteps=10.
            bool do_loop = (rng() % 2 == 0);
            EvalLimits lim{};
            lim.max_steps = 10;
            lim.max_duration_ms = 500;
            if (!do_loop) {
                auto cr = host.call("policy.star", "bounded_eval", "[2]", lim);
                if (!cr.ok) {
                    std::cerr << "bounded_eval failed: " << cr.error << "\n";
                    return 1;
                }
                cur.eval_state = "running";
                cur.eval_steps = 0;
                push_row("start_eval", cand, true, "r1", false);
                cur.eval_steps = 1;
                cur.eval_state = "running";
                push_row("step_eval", cand, true, "r1", false);
                cur.eval_steps = 2;
                cur.eval_state = "done";
                push_row("step_eval", cand, true, "r1", false);
            } else {
                auto cr = host.call("policy.star", "infinite_eval", "[]", lim);
                if (cr.ok) {
                    std::cerr << "infinite_eval should have aborted\n";
                    return 1;
                }
                cur.eval_state = "running";
                cur.eval_steps = 0;
                push_row("start_eval", cand, true, "r1", true);
                for (int st = 1; st <= 10; ++st) {
                    cur.eval_steps = st;
                    cur.eval_state = "running";
                    push_row("step_eval", cand, true, "r1", true);
                }
                cur.eval_steps = 10;
                cur.eval_state = "aborted";
                push_row("step_eval", cand, true, "r1", true);
            }
        } else {
            // Request vault secret ref; verify raw secret never crosses boundary.
            auto cr = host.call("policy.star", "acquire_secret_ref", "[\"k1\"]");
            if (!cr.ok || cr.result_json.find("SUPER_RAW_WALK_SECRET") != std::string::npos) {
                std::cerr << "secret call failed or leaked\n";
                return 1;
            }
            cur.exposed_secret = "ref";
            push_row("request_secret", cand);
        }
    }

    std::ofstream ofs(out_path, std::ios::binary);
    if (!ofs.is_open()) {
        std::cerr << "cannot write " << out_path << "\n";
        return 1;
    }
    ofs << "---------------------- MODULE AppStarlarkTraceData ----------------------\n";
    ofs << "Trace == <<\n";
    for (size_t i = 0; i < trace.size(); ++i) {
        ofs << "  " << trace[i].to_tla();
        if (i + 1 < trace.size()) {
            ofs << ",";
        }
        ofs << "\n";
    }
    ofs << ">>\n";
    ofs << "=============================================================================\n";
    ofs.close();

    std::cout << "records " << (trace.size() - 1) << "\n";
    return 0;
}
