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

int parse_bundle_id_json(const std::string& json) {
    if (json.empty()) {
        return 0;
    }
    char* end = nullptr;
    const long v = std::strtol(json.c_str(), &end, 10);
    if (end == json.c_str()) {
        return 0;
    }
    return static_cast<int>(v);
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
    int reader1_val = 0;
    int reader2_val = 0;
    std::string eval_state = "idle";
    uint64_t eval_steps = 0;
    std::string exposed_secret = "none";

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
           << ", readerView |-> [r1 |-> [prelude |-> " << reader1_val << ", policy |-> " << reader1_val << "]"
           << ", r2 |-> [prelude |-> " << reader2_val << ", policy |-> " << reader2_val << "]]"
           << ", evalState |-> \"" << eval_state << "\""
           << ", evalSteps |-> " << eval_steps
           << ", exposedSecret |-> \"" << exposed_secret << "\"]";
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

    const EvalLimits compile_lim{2000000, 0, 5000, 32u * 1024u * 1024u, 96};
    auto make_mods = [&](int bundle_id, bool fail_test, bool syntax_err) {
        auto m = prelude;
        m.push_back(ModuleSource{"policy.star", make_bundle_policy(bundle_id, fail_test, syntax_err)});
        return m;
    };

    // Observe real live bundle state directly from StarlarkHost rather than walker shadows.
    auto observe_live_into = [&](TraceRow& row) {
        row.has_live = host.has_live();
        row.generation = host.live_generation();
        row.live_val = 0;
        if (row.has_live) {
            auto snap = host.live_bundle();
            if (snap && snap->module_count() == prelude.size() + 1u && snap->generation() == row.generation) {
                auto id_res = host.call("policy.star", "bundle_id", "[]");
                if (id_res.ok) {
                    row.live_val = parse_bundle_id_json(id_res.result_json);
                }
            }
        }
    };

    // Initial cold boot to bundle 1.
    auto boot_res = host.load_modules(make_mods(1, false, false), compile_lim);
    if (!boot_res.ok) {
        std::cerr << "boot failed: " << boot_res.error << "\n";
        return 1;
    }
    push_row("begin_reload", 1);
    push_row("run_tests", 1, true);
    observe_live_into(cur);
    push_row("activate", 1, true);

    if (faulty_kind == "activateuntested") {
        push_row("begin_reload", 2);
        cur.live_val = 2;
        cur.generation += 1;
        cur.has_live = true;
        push_row("activate", 2, true);
    } else if (faulty_kind == "droplastgood") {
        auto r = host.load_modules(make_mods(2, false, true), compile_lim);
        (void)r;
        cur.live_val = 0;
        push_row("fail_syntax", 2);
    } else if (faulty_kind == "unboundedloop") {
        cur.eval_state = "running";
        cur.eval_steps = 0;
        push_row("start_eval", 1, true, "r1", true);
        for (uint64_t st = 1; st <= 11; ++st) {
            cur.eval_steps = st;
            cur.eval_state = "running";
            push_row("step_eval", 1, true, "r1", true);
        }
    } else if (faulty_kind == "rawsecret") {
        cur.exposed_secret = "raw";
        push_row("request_secret", 1);
    }

    std::mt19937_64 rng(seed);
    while (trace.size() < min_steps + 1 && cur.generation < 450) {
        uint64_t choice = rng() % 6;
        int cand = (cur.live_val == 1) ? 2 : 1;

        if (choice == 0) {
            // Valid reload to cand bundle.
            auto r = host.load_modules(make_mods(cand, false, false), compile_lim);
            push_row("begin_reload", cand);
            push_row("run_tests", cand, r.ok);
            observe_live_into(cur);
            if (r.ok) {
                push_row("activate", cand, true);
            } else {
                push_row("abort_reload", cand, false);
            }
        } else if (choice == 1) {
            // Failed self-test reload preserves last_good (observed directly from StarlarkHost).
            auto r = host.load_modules(make_mods(cand, true, false), compile_lim);
            push_row("begin_reload", cand);
            push_row("run_tests", cand, r.ok);
            observe_live_into(cur);
            if (r.ok) {
                push_row("activate", cand, true);
            } else {
                push_row("abort_reload", cand, false);
            }
        } else if (choice == 2) {
            // Syntax failure preserves last_good (observed directly from StarlarkHost).
            auto r = host.load_modules(make_mods(cand, false, true), compile_lim);
            (void)r;
            observe_live_into(cur);
            push_row("fail_syntax", cand);
        } else if (choice == 3) {
            // Concurrent reader sampling atomic bundle; record real observed bundle_id for readerView.
            const std::string reader = (rng() % 2 == 0) ? "r1" : "r2";
            int observed_reader_val = 0;
            auto snap = host.live_bundle();
            if (snap && snap->module_count() == prelude.size() + 1u && snap->generation() == cur.generation) {
                auto id_res = host.call("policy.star", "bundle_id", "[]");
                if (id_res.ok) {
                    observed_reader_val = parse_bundle_id_json(id_res.result_json);
                }
            }
            if (reader == "r1") {
                cur.reader1_val = observed_reader_val;
            } else {
                cur.reader2_val = observed_reader_val;
            }
            push_row("reader_sample", cand, true, reader);
        } else if (choice == 4) {
            // Evaluate either bounded or looping function and observe real cr.stats.steps and cr.ok.
            bool do_loop = (rng() % 2 == 0);
            EvalLimits lim{};
            lim.max_steps = 10;
            lim.max_duration_ms = 500;
            if (!do_loop) {
                auto cr = host.call("policy.star", "bounded_eval", "[2]", lim);
                const uint64_t real_steps = cr.stats.steps;
                cur.eval_state = "running";
                cur.eval_steps = 0;
                push_row("start_eval", cand, true, "r1", false);
                if (real_steps == 0) {
                    cur.eval_steps = 0;
                    cur.eval_state = cr.ok ? "done" : "aborted";
                    push_row("step_eval", cand, true, "r1", false);
                } else {
                    for (uint64_t st = 1; st <= real_steps; ++st) {
                        cur.eval_steps = st;
                        cur.eval_state = (st == real_steps) ? (cr.ok ? "done" : "aborted") : "running";
                        push_row("step_eval", cand, true, "r1", false);
                    }
                }
            } else {
                auto cr = host.call("policy.star", "infinite_eval", "[]", lim);
                // Step budget aborts on step max_steps+1 before executing it, so executed steps = steps - 1.
                const uint64_t executed = cr.ok ? cr.stats.steps : (cr.stats.steps > 0 ? cr.stats.steps - 1u : 0u);
                cur.eval_state = "running";
                cur.eval_steps = 0;
                push_row("start_eval", cand, true, "r1", true);
                for (uint64_t st = 1; st <= executed; ++st) {
                    cur.eval_steps = st;
                    cur.eval_state = "running";
                    push_row("step_eval", cand, true, "r1", true);
                }
                cur.eval_steps = executed;
                cur.eval_state = cr.ok ? "done" : "aborted";
                push_row("step_eval", cand, true, "r1", true);
            }
        } else {
            // Request vault secret ref; observe actual result_json for raw secret leakage.
            auto cr = host.call("policy.star", "acquire_secret_ref", "[\"k1\"]");
            if (cr.result_json.find("SUPER_RAW_WALK_SECRET") != std::string::npos) {
                cur.exposed_secret = "raw";
            } else if (cr.ok && cr.result_json == "\"wire\"") {
                cur.exposed_secret = "ref";
            } else {
                cur.exposed_secret = "none";
            }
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

    std::cout << "records " << (trace.size() - 1u) << "\n";
    return 0;
}
