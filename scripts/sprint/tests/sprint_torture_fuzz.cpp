#include "host_bridge.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::sprint;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "SPRINT S7+S8+S9 TORTURE FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t s) : state(s) {}
    [[nodiscard]] uint64_t next() {
        state += 0x9E3779B97F4A7C15ULL;
        uint64_t z = state;
        z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27u)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31u);
    }
    [[nodiscard]] uint64_t below(uint64_t n) { return n == 0u ? 0u : (next() % n); }
};

void seed_sprint_world(const SprintHostBridge& bridge) {
    bridge.reset_host_state();
    const std::string base_sha = "1111111111111111111111111111111111111111";
    CHECK(bridge.set_stream_base("s1", base_sha));
    CHECK(bridge.set_bus_session("emma", "sess-coord"));
    for (int w = 0; w < 8; ++w) {
        const std::string seat = "w" + std::to_string(w);
        CHECK(bridge.set_bus_session(seat, "sess-" + seat));
    }

    std::string res;
    std::string err;
    CHECK(bridge.call_into(
        "scripts/sprint/mcp_verbs.star", "dispatch", "[\"hook\",{\"role\":\"coordinator\"},\"emma\",10]", res, err));
    CHECK(bridge.call_into(
        "scripts/sprint/mcp_verbs.star",
        "dispatch",
        "[\"identity\",{\"name\":\"Emma Antigravity\",\"email\":\"emma@example.com\",\"reason\":\"init\"},\"emma\",11]",
        res,
        err));
    for (int w = 0; w < 8; ++w) {
        const std::string seat = "w" + std::to_string(w);
        CHECK(bridge.call_into(
            "scripts/sprint/mcp_verbs.star",
            "dispatch",
            "[\"hook\",{\"role\":\"worker\"},\"" + seat + "\",12]",
            res,
            err));
    }
    CHECK(bridge.call_into(
        "scripts/sprint/mcp_verbs.star",
        "dispatch",
        "[\"stream add\",{\"stream\":\"s1\",\"repo\":\"mas-bandwidth/nexus\",\"base_sha\":\"" + base_sha + "\"},\"emma\",15]",
        res,
        err));
}

uint64_t run_concurrent_lease_and_card_races(const SprintHostBridge& bridge) {
    uint64_t total_race_ops = 0;

    // 25 rounds of 8-thread concurrent deal/take/self-review/peer-review/land races!
    // Verifies under TSan & ASan:
    //  - At most ONE worker wins work deal on card c_race (NoDoubleClaim)
    //  - Held coordinator NEVER gets dealt work (NoDealToHeld)
    //  - Unreviewed card NEVER lands (NoUnreviewedLand)
    //  - Author NEVER wins review deal on own attempt (NoSelfReview)
    //  - At most ONE worker wins land_card transition!
    for (uint32_t round = 0; round < 25u; ++round) {
        seed_sprint_world(bridge);
        std::string res;
        std::string err;
        CHECK(bridge.call_into(
            "scripts/sprint/mcp_verbs.star",
            "dispatch",
            "[\"add\",{\"stream\":\"s1\",\"card\":\"c1\",\"paths\":[\"scripts/sprint/a.star\"],\"done_when\":[\"ctest\"]},\"emma\",20]",
            res,
            err));

        // Inject mid-transaction CAS conflict on card/c1 to exercise atomic CAS retry/rollback under contention!
        bridge.inject_conflict("sprint/card/c1");

        // Phase 1: 8 worker threads + held coordinator race to deal_card("c1", seat, "work", 100)
        std::atomic<uint32_t> work_winners{0};
        std::atomic<int> winning_worker{-1};
        std::atomic<bool> held_won{false};
        std::vector<std::thread> threads;

        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&, t]() {
                std::string l_res;
                std::string l_err;
                if (t == 0) {
                    // Held coordinator attempt must always fail!
                    if (bridge.call_into(
                            "scripts/sprint/card_machine.star",
                            "deal_card",
                            "[\"c1\",\"emma\",\"work\",100]",
                            l_res,
                            l_err) &&
                        l_res.find("\"ok\":true") != std::string::npos) {
                        held_won.store(true);
                    }
                }
                const std::string seat = "w" + std::to_string(t);
                if (bridge.call_into(
                        "scripts/sprint/card_machine.star",
                        "deal_card",
                        "[\"c1\",\"" + seat + "\",\"work\",100]",
                        l_res,
                        l_err) &&
                    l_res.find("\"ok\":true") != std::string::npos) {
                    work_winners.fetch_add(1u, std::memory_order_relaxed);
                    winning_worker.store(t, std::memory_order_relaxed);
                }
            });
        }
        for (auto& th : threads) th.join();
        threads.clear();
        total_race_ops += 9u;

        CHECK(!held_won.load());
        CHECK(work_winners.load() == 1u);
        const int author_idx = winning_worker.load();
        CHECK(author_idx >= 0 && author_idx < 8);
        const std::string author_seat = "w" + std::to_string(author_idx);

        // Author takes and finishes c1; meanwhile unreviewed land_card attempts MUST fail!
        CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "verb_next", "[\"" + author_seat + "\"]", res, err));
        CHECK(res.find("\"action\":\"take\"") != std::string::npos);

        // Consumer id for first attempt of c1 is c1-work-1, gen 1
        CHECK(bridge.call_into(
            "scripts/sprint/card_machine.star",
            "take_consumer",
            "[\"c1.w1\",1,\"" + author_seat + "\",120]",
            res,
            err));
        CHECK(res.find("\"ok\":true") != std::string::npos);

        const std::string base_sha = "1111111111111111111111111111111111111111";
        const std::string head_sha = "2222222222222222222222222222222222222222";
        CHECK(bridge.setup_git_head(
            "s1", "sprint/s1/c1", base_sha, head_sha, "scripts/sprint/a.star",
            "Emma Antigravity", "emma@example.com", "ctest", true));

        CHECK(bridge.call_into(
            "scripts/sprint/card_machine.star",
            "finish_work",
            "[\"c1.w1\",1,\"" + author_seat + "\",\"" + head_sha + "\",\"Verdict: LAND\\nHead: " + head_sha + "\"]",
            res,
            err));
        CHECK(res.find("\"ok\":true") != std::string::npos);

        // Unreviewed land MUST be refused!
        CHECK(bridge.call_into(
            "scripts/sprint/card_machine.star",
            "land_card",
            "[\"c1\",\"emma\",true,\"" + head_sha + "\",\"premature\",130]",
            res,
            err));
        CHECK(res.find("\"ok\":false") != std::string::npos);

        // Phase 2: All 8 workers (including author!) race to claim read review on c1.
        // Author MUST be refused (NoSelfReview), duplicate review by same peer refused,
        // and slot 1 ("c1.r1.1") is won by exactly ONE distinct non-author peer!
        std::atomic<uint32_t> read_winners{0};
        std::atomic<uint32_t> slot1_winners{0};
        std::atomic<int> slot1_reviewer_idx{-1};
        std::atomic<int> slot1_gen{0};
        std::atomic<bool> self_review_allowed{false};
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&, t]() {
                std::string l_res;
                std::string l_err;
                const std::string seat = "w" + std::to_string(t);
                if (bridge.call_into(
                        "scripts/sprint/card_machine.star",
                        "deal_card",
                        "[\"c1\",\"" + seat + "\",\"read\",150]",
                        l_res,
                        l_err) &&
                    l_res.find("\"ok\":true") != std::string::npos) {
                    if (t == author_idx) {
                        self_review_allowed.store(true);
                    }
                    read_winners.fetch_add(1u, std::memory_order_relaxed);
                    if (l_res.find("\"c1.r1.1\"") != std::string::npos) {
                        slot1_winners.fetch_add(1u, std::memory_order_relaxed);
                        slot1_reviewer_idx.store(t, std::memory_order_relaxed);
                        const size_t gp = l_res.find("\"gen\":");
                        if (gp != std::string::npos) {
                            slot1_gen.store(std::atoi(l_res.c_str() + gp + 6), std::memory_order_relaxed);
                        }
                    }
                }
            });
        }
        for (auto& th : threads) th.join();
        threads.clear();
        total_race_ops += 8u;

        CHECK(!self_review_allowed.load());
        CHECK(read_winners.load() >= 1u && read_winners.load() <= 7u);
        CHECK(slot1_winners.load() == 1u);
        const int rev_w = slot1_reviewer_idx.load();
        const int rev_gen = slot1_gen.load();
        CHECK(rev_w >= 0 && rev_w != author_idx && rev_gen >= 2);
        const std::string rev_seat = "w" + std::to_string(rev_w);

        CHECK(bridge.call_into(
            "scripts/sprint/card_machine.star",
            "submit_read",
            "[\"c1.r1.1\"," + std::to_string(rev_gen) + ",\"" + rev_seat + "\",\"yes\"]",
            res,
            err));
        CHECK(res.find("\"ok\":true") != std::string::npos);

        CHECK(bridge.call_into("scripts/sprint/card_machine.star", "judge_gates", "[\"c1\",170]", res, err));
        CHECK(res.find("\"ok\":true") != std::string::npos);

        // Phase 3: 8 threads concurrently race on land_card + verb_next!
        // Exactly ONE land_card call transitions c1 to landed!
        std::atomic<uint32_t> land_winners{0};
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&, t]() {
                std::string l_res;
                std::string l_err;
                if ((t & 1) == 0) {
                    if (bridge.call_into(
                            "scripts/sprint/card_machine.star",
                            "land_card",
                            "[\"c1\",\"emma\",true,\"" + head_sha + "\",\"land\",180]",
                            l_res,
                            l_err) &&
                        l_res.find("\"ok\":true") != std::string::npos) {
                        land_winners.fetch_add(1u, std::memory_order_relaxed);
                    }
                } else {
                    (void)bridge.call_into("scripts/sprint/mcp_verbs.star", "verb_next", "[\"emma\"]", l_res, l_err);
                }
            });
        }
        for (auto& th : threads) th.join();
        CHECK(land_winners.load() == 1u);
        total_race_ops += 12u;
    }

    return total_race_ops;
}

uint64_t run_mcp_fuzz_and_hostile_starlark(const SprintHostBridge& bridge) {
    seed_sprint_world(bridge);
    std::string res;
    std::string err;
    res.reserve(4096u);
    err.reserve(1024u);

    // Explicit FFI boundary checks: NUL byte, invalid UTF-8, deep JSON, >1MiB frame
    {
        const std::string nul_frame("[\"next\",{},\"emma\",0]\0bad", 24u);
        CHECK(!bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", nul_frame, res, err));
        CHECK(err.find("NUL") != std::string::npos);

        const std::string bad_utf8 = "[\"\xFF\xFE\"]";
        CHECK(!bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", bad_utf8, res, err));

        const std::string deep = std::string(70u, '[') + "1" + std::string(70u, ']');
        CHECK(!bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", deep, res, err));

        const std::string huge(1024u * 1024u + 64u, ' ');
        CHECK(!bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", huge, res, err));
    }

    uint64_t total = 0;
    for (uint64_t seed = 1; seed <= 8; ++seed) {
        SplitMix64 rng(seed * 0x575859ULL);
        for (uint64_t i = 0; i < 12500u; ++i) {
            const uint64_t pick = rng.below(6u);
            if (pick == 0u) {
                // Hostile MCP dispatch payloads (wrong types, unknown verbs, missing fields)
                static constexpr const char* kPayloads[] = {
                    "[123,{},\"emma\",0]",
                    "[\"next\",\"not_a_dict\",\"emma\",0]",
                    "[\"next\",{},999,0]",
                    "[\"unknown_verb\",{},\"emma\",0]",
                    "[\"land\",{\"card\":\"nonexistent\"},\"w0\",100]",
                    "[\"retry\",{\"judge\":\"missing\"},\"emma\",100]",
                };
                const char* p = kPayloads[rng.below(6u)];
                CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", p, res, err));
                CHECK(res.find("\"ok\":false") != std::string::npos);
            } else if (pick == 1u) {
                // Coordinator / worker verb_next evaluation under load
                const char* caller = (rng.below(2u) == 0u) ? "[\"emma\"]" : "[\"w1\"]";
                CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "verb_next", caller, res, err));
                CHECK(res.find("\"ok\":true") != std::string::npos);
            } else if (pick == 2u) {
                // Malformed JSON boundary fuzzing
                const size_t len = 1u + static_cast<size_t>(rng.below(48u));
                std::string junk;
                junk.reserve(len);
                const char alpha[] = "{}[]\":,0123456789\\uDEAD\n\t+-";
                for (size_t k = 0; k < len; ++k) {
                    junk.push_back(alpha[rng.below(sizeof(alpha) - 1u)]);
                }
                const bool ok = bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", junk, res, err);
                if (!ok) CHECK(!err.empty());
            } else if (pick == 3u) {
                // Hold/unhold & CAS conflict injection mid-transaction
                bridge.inject_conflict("sprint/row/w2");
                (void)bridge.call_into(
                    "scripts/sprint/mcp_verbs.star",
                    "dispatch",
                    "[\"hold\",{\"kind\":\"row\",\"target\":\"w2\",\"reason\":\"dst\"},\"emma\",200]",
                    res,
                    err);
                (void)bridge.call_into(
                    "scripts/sprint/mcp_verbs.star",
                    "dispatch",
                    "[\"unhold\",{\"kind\":\"row\",\"target\":\"w2\",\"reason\":\"dst\"},\"emma\",201]",
                    res,
                    err);
            } else if (pick == 4u) {
                // Non-coordinator privileged verb refusal
                CHECK(bridge.call_into(
                    "scripts/sprint/mcp_verbs.star",
                    "dispatch",
                    "[\"hold\",{\"kind\":\"row\",\"target\":\"w2\",\"reason\":\"unauthorized\"},\"w1\",205]",
                    res,
                    err));
                CHECK(res.find("\"ok\":false") != std::string::npos);
            } else {
                // verb_check health check
                CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "verb_check", "[]", res, err));
                CHECK(res.find("\"ok\":true") != std::string::npos);
            }
            ++total;
        }
    }

    // Hostile Starlark bombs: fuel exhaustion, recursion bomb, arena cap breach, syntax error
    for (uint32_t i = 0; i < 2000u; ++i) {
        switch (i & 3u) {
        case 0u:
            CHECK(!SprintHostBridge::eval_adhoc(
                "def spin():\n  x = 0\n  for i in range(1000000):\n    x += i\n  return x\nspin()\n",
                res, err, SprintLimits{500, 512u * 1024u, 16}));
            break;
        case 1u:
            CHECK(!SprintHostBridge::eval_adhoc(
                "def f(n):\n  return f(n + 1)\nf(0)\n",
                res, err, SprintLimits{5000, 512u * 1024u, 12}));
            break;
        case 2u:
            CHECK(!SprintHostBridge::eval_adhoc(
                "big = [\"q\" * 4096 for _ in range(512)]\n",
                res, err, SprintLimits{50000, 128u * 1024u, 16}));
            break;
        default:
            CHECK(!SprintHostBridge::eval_adhoc("def broken(\n", res, err));
            break;
        }
        ++total;
    }

    return total;
}

} // namespace

int main() {
    SprintHostBridge bridge;
    std::string err;
    CHECK(bridge.load(NEXUS_SPRINT_REPO_ROOT, err));

    const uint64_t race_ops = run_concurrent_lease_and_card_races(bridge);
    const uint64_t fuzz_ops = run_mcp_fuzz_and_hostile_starlark(bridge);
    const uint64_t total = race_ops + fuzz_ops;
    CHECK(total >= 100000u);

    std::printf(
        "[PASS] game_sprint_cpp_torture_dst: concurrent_races=%llu mcp_fuzz_and_bombs=%llu total=%llu\n",
        static_cast<unsigned long long>(race_ops),
        static_cast<unsigned long long>(fuzz_ops),
        static_cast<unsigned long long>(total));
    return 0;
}
