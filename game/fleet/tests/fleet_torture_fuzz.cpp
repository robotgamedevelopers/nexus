#include "host_bridge.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::fleet;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FLEET S5+S6 TORTURE FAILED at line %d: %s\n", line, expr);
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

uint64_t run_fleet_dst_and_fuzz(FleetHostBridge& bridge) {
    std::string res;
    std::string err;
    res.reserve(4096u);
    err.reserve(1024u);

    // Explicit FFI boundary checks: NUL byte, invalid UTF-8, deep JSON, >1MiB frame
    {
        const std::string nul_frame("[\"HEAD\"]\0bad", 12u);
        CHECK(!bridge.call_into("guards.star", "valid_git_rev", nul_frame, res, err));
        CHECK(err.find("NUL") != std::string::npos);

        const std::string bad_utf8 = "[\"\xFF\xFE\"]";
        CHECK(!bridge.call_into("guards.star", "valid_git_rev", bad_utf8, res, err));

        const std::string deep = std::string(70u, '[') + "1" + std::string(70u, ']');
        CHECK(!bridge.call_into("guards.star", "valid_git_rev", deep, res, err));

        const std::string huge(1024u * 1024u + 64u, ' ');
        CHECK(!bridge.call_into("guards.star", "valid_git_rev", huge, res, err));
    }

    uint64_t total = 0;

    for (uint64_t seed = 1; seed <= 8; ++seed) {
        SplitMix64 rng(seed * 0x5556F1EEULL);
        bridge.reset_host_state();
        CHECK(bridge.call_into("records.star", "walk_init_grants", "[]", res, err));

        for (uint64_t i = 0; i < 12000u; ++i) {
            const uint64_t kind = rng.below(8u);
            if (kind == 0u) {
                // Overdue rental edge cases: exact boundary, past due, missing return_by, corrupted return_by, leap years
                const uint64_t mode = rng.below(4u);
                std::string return_by;
                if (mode == 0u) return_by = "2026-12-06T01:00:00Z"; // overdue relative to 02:00:00Z
                else if (mode == 1u) return_by = "";                // missing
                else if (mode == 2u) return_by = "2026-02-31T00:00:00Z"; // impossible calendar date -> missing alert!
                else return_by = "2026-12-06T05:00:00Z";            // still active

                const std::string args =
                    "[[{\"name\":\"r-1\",\"provider\":\"aws\",\"provider_id\":\"i-1\",\"price\":\"2.50\","
                    "\"rented_by\":\"emma\",\"rented_at\":\"2026-12-06T00:00:00Z\",\"return_by\":\"" +
                    return_by + "\"}],1796522400000,[{\"volume_id\":\"v-orph\",\"provider\":\"aws\",\"size_gb\":50,\"attached_to\":\"\"}]]";
                CHECK(bridge.call_into("rented.star", "report_rented", args, res, err));
                if (mode == 0u) {
                    CHECK(res.find("\"past\":1") != std::string::npos);
                } else if (mode == 1u || mode == 2u) {
                    CHECK(res.find("\"missing_return_by\":[\"r-1\"]") != std::string::npos);
                } else {
                    CHECK(res.find("\"past\":0") != std::string::npos);
                }
                CHECK(res.find("\"v-orph\"") != std::string::npos);
            } else if (kind == 1u) {
                // Commit-guard edge cases: <email> brackets, mixed case, CRLF/tab markers, flag injection
                const uint64_t sub = rng.below(4u);
                if (sub == 0u) {
                    CHECK(bridge.call_into("guards.star", "valid_git_rev", "[\"--upload-pack=evil\"]", res, err));
                    CHECK(res == "false");
                } else if (sub == 1u) {
                    CHECK(bridge.call_into("guards.star", "valid_git_rev", "[\"abcdef1...1234567\"]", res, err));
                    CHECK(res == "false");
                } else if (sub == 2u) {
                    CHECK(bridge.call_into(
                        "guards.star",
                        "judge_commit",
                        "[{\"people\":{\"glenn@mas-bandwidth.com\":true},\"markers\":[\"co-authored-by:\",\"generated with\"]},"
                        "{\"author_mail\":\" <Glenn@MAS-Bandwidth.com> \",\"committer_mail\":\"x@y.com\",\"body\":\"fix\\r\\nCo-Authored-By:\\tClaude\"}]",
                        res,
                        err));
                    CHECK(res != "\"\"");
                } else {
                    CHECK(bridge.call_into("guards.star", "check_commits", "[\"--git-dir=/tmp\",\"HEAD\"]", res, err));
                    CHECK(res.find("\"ok\":false") != std::string::npos);
                }
            } else if (kind == 2u) {
                // Unauthorized plain AI write vs authorized admin/granted write
                const bool plain_ai = (rng.below(2u) == 1u);
                const uint64_t rev_before = bridge.host_rev();
                const std::string args =
                    "[{\"actor\":\"" + std::string(plain_ai ? "ai_plain" : "admin") +
                    "\",\"kind\":\"machine\",\"op\":\"set\",\"name\":\"m1\",\"reason\":\"dst\","
                    "\"fields\":{\"user\":\"glenn\",\"address\":\"10.0.0.5\"}}]";
                CHECK(bridge.call_into("records.star", "api_write", args, res, err));
                if (plain_ai) {
                    CHECK(res.find("\"ok\":false") != std::string::npos);
                    CHECK(bridge.host_rev() == rev_before);
                }
            } else if (kind == 3u) {
                // Approved target digest mismatch refusal
                const bool stale = (rng.below(2u) == 1u);
                const std::string args = stale
                    ? "[{\"b1\":\"old_digest\"},{\"b1\":\"new_digest\"}]"
                    : "[{\"b1\":\"same_digest\"},{\"b1\":\"same_digest\",\"m5\":\"other\"}]";
                CHECK(bridge.call_into("guards.star", "verify_approved_targets", args, res, err));
                CHECK(res.find(stale ? "\"ok\":false" : "\"ok\":true") != std::string::npos);
            } else if (kind == 4u) {
                // Non-admin play execution refusal in orchestrator
                CHECK(bridge.call_into(
                    "orchestrator.star",
                    "api_apply",
                    "[{\"actor\":\"ai_plain\",\"profile\":\"up\",\"run_id\":\"run-99\",\"approved_targets\":{},\"project\":\"nexus\",\"rev\":\"HEAD\",\"dry_run\":false}]",
                    res,
                    err));
                CHECK(res.find("\"ok\":false") != std::string::npos);
            } else if (kind == 5u) {
                // Malformed JSON / hostile frame fuzzing
                const size_t len = 1u + static_cast<size_t>(rng.below(48u));
                std::string junk;
                junk.reserve(len);
                const char alpha[] = "{}[]\":,0123456789\\uDEAD\n\t+-";
                for (size_t k = 0; k < len; ++k) {
                    junk.push_back(alpha[rng.below(sizeof(alpha) - 1u)]);
                }
                const bool ok = bridge.call_into("guards.star", "valid_git_rev", junk, res, err);
                if (!ok) CHECK(!err.empty());
            } else if (kind == 6u) {
                // Crash/abort mid-transaction in host_store_commit: op[0] valid, op[1] invalid -> rev & store untouched!
                const uint64_t rev_before = bridge.host_rev();
                CHECK(!FleetHostBridge::eval_adhoc(
                    "host_store_commit([{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"m_atomic\",\"after\":{\"x\":1}}, {\"op\":\"invalid_op\",\"kind\":\"machine\",\"name\":\"m2\"}], \"admin\", \"atomic_test\", False)\n",
                    res,
                    err));
                CHECK(bridge.host_rev() == rev_before);
            } else {
                // Valid RFC3339 civil timestamp round-trip checks
                CHECK(bridge.call_into("rented.star", "parse_rfc3339_ms", "[\"2026-12-06T20:00:00Z\"]", res, err));
                CHECK(res != "null");
            }
            ++total;
        }
    }

    // Hostile Starlark bombs (fuel, recursion, arena heap cap) + multi-threaded concurrent calls under TSan/ASan
    for (uint32_t i = 0; i < 2000u; ++i) {
        switch (i & 3u) {
        case 0u:
            CHECK(!FleetHostBridge::eval_adhoc(
                "def spin():\n  s = 0\n  for i in range(1000000):\n    s += i\n  return s\nspin()\n",
                res, err, FleetLimits{500, 512u * 1024u, 16}));
            break;
        case 1u:
            CHECK(!FleetHostBridge::eval_adhoc(
                "def r(n):\n  return r(n + 1)\nr(0)\n",
                res, err, FleetLimits{5000, 512u * 1024u, 12}));
            break;
        case 2u:
            CHECK(!FleetHostBridge::eval_adhoc(
                "big = [\"z\" * 4096 for _ in range(512)]\n",
                res, err, FleetLimits{50000, 128u * 1024u, 16}));
            break;
        default:
            CHECK(!FleetHostBridge::eval_adhoc("def bad_syntax(\n", res, err));
            break;
        }
        ++total;
    }

    std::atomic<bool> race_bad{false};
    std::atomic<uint64_t> race_ops{0};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4u; ++t) {
        threads.emplace_back([&, t]() {
            std::string l_res;
            std::string l_err;
            for (uint32_t k = 0; k < 2000u; ++k) {
                if (!bridge.call_into("guards.star", "valid_git_rev", "[\"abcdef1..HEAD\"]", l_res, l_err) ||
                    l_res != "true") {
                    race_bad.store(true);
                    return;
                }
                race_ops.fetch_add(1u, std::memory_order_relaxed);
            }
            (void)t;
        });
    }
    for (auto& th : threads) th.join();
    CHECK(!race_bad.load());
    total += race_ops.load();

    return total;
}

} // namespace

int main() {
    FleetHostBridge bridge;
    std::string err;
    CHECK(bridge.load(NEXUS_FLEET_DIR, err));
    const uint64_t total = run_fleet_dst_and_fuzz(bridge);
    CHECK(total >= 100000u);
    std::printf("[PASS] game_fleet_cpp_torture_dst: total=%llu\n", static_cast<unsigned long long>(total));
    return 0;
}
