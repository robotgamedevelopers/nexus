#include "json_lite.h"
#include "starlark.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace nexus::starlark;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "TORTURE CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

void check_loaded(const ReloadResult& r, int line) {
    if (!r.ok) std::fprintf(stderr, "modules refused: %s\n", r.error.c_str());
    check_impl(r.ok, "the modules load", line);
}

struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t seed) : state(seed) {}

    [[nodiscard]] uint64_t next() {
        state += 0x9E3779B97F4A7C15ULL;
        uint64_t z = state;
        z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27u)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31u);
    }

    [[nodiscard]] uint64_t below(uint64_t bound) {
        return bound == 0u ? 0u : (next() % bound);
    }
};

[[nodiscard]] std::vector<ModuleSource> load_s1_prelude() {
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
        CHECK(ifs.is_open());
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        out.push_back(ModuleSource{p.filename().string(), std::move(content)});
    }
    CHECK(out.size() >= 5u);
    return out;
}

[[nodiscard]] bool is_valid_utf8(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if (b0 <= 0x7Fu) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1u >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1u]);
            if ((b1 & 0xC0u) != 0x80u) return false;
            i += 2u;
            continue;
        }
        if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (i + 2u >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1u]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2u]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            if (b0 == 0xE0u && b1 < 0xA0u) return false;
            if (b0 == 0xEDu && b1 >= 0xA0u) return false; // UTF-16 surrogates forbidden in UTF-8
            i += 3u;
            continue;
        }
        if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (i + 3u >= s.size()) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1u]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2u]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3u]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            if (b0 == 0xF0u && b1 < 0x90u) return false;
            if (b0 == 0xF4u && b1 > 0x8Fu) return false;
            i += 4u;
            continue;
        }
        return false;
    }
    return true;
}

[[nodiscard]] std::string make_hostile_json(SplitMix64& rng) {
    switch (rng.below(14u)) {
    case 0: {
        // Deep nesting bomb (> 64 levels)
        const size_t depth = 65u + static_cast<size_t>(rng.below(48u));
        return std::string(depth, '[') + "1" + std::string(depth, ']');
    }
    case 1:
        // Lone high or low UTF-16 surrogate
        return (rng.below(2u) == 0u) ? "{\"k\":\"\\uD800\"}" : "{\"k\":\"\\uDEAD\"}";
    case 2:
        // Valid UTF-16 surrogate pair -> must decode into valid 4-byte UTF-8
        return "{\"emoji\":\"\\uD83D\\uDE80\",\"n\":42}";
    case 3: {
        // Embedded NUL / control char inside JSON string
        std::string s = "{\"key\":\"abc";
        s.push_back(static_cast<char>(rng.below(0x20u)));
        s += "def\"}";
        return s;
    }
    case 4:
        // Leading zero / huge non-finite exponent
        return (rng.below(2u) == 0u) ? "[01, -00]" : "{\"big\": 1e5000}";
    case 5:
        // Forged SecretRef handle injection
        return "{\"ops\":[{\"op\":\"set\",\"key\":\"app/x\",\"value\":{\"$secret_ref\":\"sec_999_deadbeef\"}}]}";
    case 6:
        // Path traversal / denied prefix store key
        return (rng.below(2u) == 0u)
                   ? "{\"key\":\"app/../secret\"}"
                   : "{\"key\":\"__internal/root\"}";
    case 7:
        // Trailing garbage after valid JSON
        return "[1, 2, 3] trailing_junk";
    case 8:
        // Truncated escape
        return "{\"a\":\"\\u12";
    case 9: {
        // Mutated random ASCII/binary payload
        const size_t len = 1u + static_cast<size_t>(rng.below(96u));
        std::string s;
        s.reserve(len);
        const char alphabet[] = "{}[]\":,0123456789-+.eE\\uabcdntf\0\n\xff\xfe";
        for (size_t i = 0; i < len; ++i) {
            s.push_back(alphabet[rng.below(sizeof(alphabet) - 1u)]);
        }
        return s;
    }
    case 10:
        return "{\"ops\":[{\"op\":\"cas\",\"key\":\"k1\"}]}";
    case 11:
        return "{\"kind\":\"unauthorized_job\",\"payload\":{\"x\":1}}";
    case 12: {
        // Valid complex nested object
        const uint64_t v = rng.below(100000u);
        return "{\"key\":\"item_" + std::to_string(v) + "\",\"arr\":[true,false,null," +
               std::to_string(v) + "]}";
    }
    default:
        return "";
    }
}

uint64_t run_json_and_ffi_fuzz() {
    CapabilitySet pol;
    pol.allowed_job_kinds = {"build", "test"};
    CapabilityHost cap_host(CapabilityHost::InMemory{}, pol);
    const std::string kRawSecret = "TOP_SECRET_A13_NEVER_LEAK_9918273645";
    cap_host.register_secret("vault_k1", "mas-bandwidth", kRawSecret);

    StarlarkHost host(cap_host);
    auto mods = load_s1_prelude();
    mods.push_back(ModuleSource{
        "echo.star",
        "def echo(x):\n"
        "    return x\n"
        "def test_echo():\n"
        "    if echo(7) != 7:\n"
        "        fail(\"bad echo\")\n"});
    check_loaded(host.load_modules(mods), __LINE__);

    // Deterministic explicit boundary checks: embedded NUL, invalid UTF-8, >4MiB frame.
    std::string res_buf;
    std::string err_buf;
    {
        std::string nul_args("[1]\0[2]", 7u);
        CHECK(!host.call_into("echo.star", "echo", nul_args, res_buf, err_buf));
        CHECK(err_buf.find("NUL") != std::string::npos);

        std::string nul_mod("echo.star\0bad", 13u);
        CHECK(!host.call_into(nul_mod, "echo", "[1]", res_buf, err_buf));
        CHECK(err_buf.find("NUL") != std::string::npos);

        std::string invalid_utf8 = "[\"\xFF\xFE\"]";
        CHECK(!host.call_into("echo.star", "echo", invalid_utf8, res_buf, err_buf));
        CHECK(err_buf.find("UTF-8") != std::string::npos);

        std::string huge(4u * 1024u * 1024u + 64u, ' ');
        CHECK(!host.call_into("echo.star", "echo", huge, res_buf, err_buf));
        CHECK(err_buf.find("limit") != std::string::npos);

        // Surrogate pair round-trip produces valid 4-byte UTF-8 and rejects lone surrogates.
        detail::JsonValue parsed;
        std::string perr;
        CHECK(detail::parse_json("{\"s\":\"\\uD83D\\uDE80\"}", parsed, perr));
        const auto* obj = parsed.as_object();
        CHECK(obj != nullptr);
        const auto* s = obj->at("s").as_string();
        CHECK(s != nullptr && is_valid_utf8(*s) && s->size() == 4u);
        CHECK(!detail::parse_json("{\"s\":\"\\uD800\"}", parsed, perr));
        CHECK(!detail::parse_json("{\"s\":\"\\uDC00\"}", parsed, perr));
        CHECK(!detail::parse_json("01", parsed, perr));
        CHECK(!detail::parse_json("1e5000", parsed, perr));
    }

    static constexpr const char* kCaps[] = {
        "store_get", "store_txn", "vault_secret_ref", "job_request", "trace_emit", "config_pin", "unknown_cap"};
    uint64_t total_inputs = 0;
    for (uint64_t seed = 1; seed <= 8; ++seed) {
        SplitMix64 rng(seed * 0xA13F00DULL);
        for (uint64_t i = 0; i < 10000u; ++i) {
            const std::string payload = make_hostile_json(rng);
            detail::JsonValue jv;
            std::string jerr;
            const bool parsed_ok = detail::parse_json(payload, jv, jerr);
            if (parsed_ok) {
                const std::string dumped = detail::json_dump(jv);
                detail::JsonValue roundtrip;
                std::string rerr;
                CHECK(detail::parse_json(dumped, roundtrip, rerr));
                if (const auto* str_p = jv.as_string()) {
                    CHECK(is_valid_utf8(*str_p));
                }
            }

            std::string cap_out;
            const char* cap = kCaps[rng.below(7u)];
            const bool disp_ok = cap_host.dispatch(cap, payload, cap_out);
            (void)disp_ok;
            CHECK(cap_out.find(kRawSecret) == std::string::npos);

            if ((i & 3u) == 0u) {
                const bool call_ok = host.call_into("echo.star", "echo", payload, res_buf, err_buf);
                if (call_ok) {
                    CHECK(res_buf.find(kRawSecret) == std::string::npos);
                } else {
                    CHECK(!err_buf.empty());
                }
            }
            ++total_inputs;
        }
    }
    return total_inputs;
}

uint64_t run_multi_seed_dst() {
    const std::string kRawSecret = "DST_RAW_VAULT_SECRET_NEVER_CROSS_FFI";
    auto prelude = load_s1_prelude();

    const std::string dst_star = R"(
def txn_batch(ops):
    return store.txn(ops)

def read_key(k):
    return store.get(k)

def check_secret_handle(sid):
    ref = vault.secret_ref(sid)
    job.request("deploy", {"auth": ref})
    return {"scope": ref.scope, "repr": repr(ref)}

def fuel_bomb(n):
    acc = 0
    for i in range(n):
        acc += i
    return acc

def recursion_bomb(n):
    if n <= 0:
        return 0
    return 1 + recursion_bomb(n - 1)

def arena_bomb(megs):
    chunks = []
    unit = "x" * 65536
    for _ in range(megs * 16):
        chunks.append(unit + str(len(chunks)))
    return len(chunks)

def test_dst_module():
    if read_key("missing") != None:
        fail("expected None in sandbox")
)";

    uint64_t total_steps = 0;
    std::string out_json;
    std::string err_json;

    for (uint64_t seed = 1; seed <= 10; ++seed) {
        SplitMix64 rng(0xD57000ULL + seed * 977ULL);
        CapabilitySet pol;
        pol.allowed_job_kinds = {"deploy", "check"};
        CapabilityHost cap_host(CapabilityHost::InMemory{}, pol);
        cap_host.register_secret("prod_key", "mas-bandwidth", kRawSecret);

        StarlarkHost host(cap_host);
        auto mods = prelude;
        mods.push_back(ModuleSource{"dst.star", dst_star});
        check_loaded(host.load_modules(mods), __LINE__);

        std::map<std::string, int64_t> shadow;

        for (uint64_t step = 0; step < 2500u; ++step) {
            const uint64_t op = rng.below(8u);
            if (op <= 2u) {
                // Multi-op transaction: sometimes inject mid-transaction CAS failure or denied prefix
                // to verify atomic rollback (crash/abort mid-transaction).
                const std::string k1 = "acct/k" + std::to_string(rng.below(8u));
                const std::string k2 = "acct/k" + std::to_string(rng.below(8u));
                const int64_t v1 = static_cast<int64_t>(rng.below(1000u));
                const int64_t v2 = static_cast<int64_t>(rng.below(1000u));
                const bool inject_abort = (rng.below(3u) == 0u);

                std::string args = "[[{\"op\":\"set\",\"key\":\"" + k1 + "\",\"value\":" +
                                   std::to_string(v1) + "}";
                if (inject_abort) {
                    if (rng.below(2u) == 0u) {
                        // Mid-txn CAS mismatch on k2 -> k1 write MUST roll back!
                        args += ",{\"op\":\"cas\",\"key\":\"" + k2 +
                                "\",\"expected\":-999999,\"value\":" + std::to_string(v2) + "}]]";
                    } else {
                        // Mid-txn denied key prefix -> k1 write MUST roll back!
                        args += ",{\"op\":\"set\",\"key\":\"system/forbidden\",\"value\":1}]]";
                    }
                } else {
                    args += ",{\"op\":\"set\",\"key\":\"" + k2 + "\",\"value\":" +
                            std::to_string(v2) + "}]]";
                }

                const bool ok = host.call_into("dst.star", "txn_batch", args, out_json, err_json);
                if (inject_abort) {
                    CHECK(!ok);
                } else {
                    CHECK(ok);
                    shadow[k1] = v1;
                    shadow[k2] = v2;
                }

                // Verify shadow store matches host store byte-for-byte after commit or rollback!
                for (uint64_t idx = 0; idx < 8u; ++idx) {
                    const std::string k = "acct/k" + std::to_string(idx);
                    const auto actual = cap_host.get_store_value(k);
                    const auto sit = shadow.find(k);
                    if (sit == shadow.end()) {
                        CHECK(!actual.has_value());
                    } else {
                        CHECK(actual.has_value() && *actual == std::to_string(sit->second));
                    }
                }
            } else if (op == 3u) {
                // Fuel exhaustion bomb
                EvalLimits tight{};
                tight.max_steps = 40;
                tight.max_duration_ms = 200;
                CHECK(!host.call_into("dst.star", "fuel_bomb", "[50000]", out_json, err_json, nullptr, tight));
                CHECK(err_json.find("budget exceeded") != std::string::npos);
            } else if (op == 4u) {
                // Recursion bomb
                EvalLimits tight{};
                tight.max_callstack_depth = 16;
                CHECK(!host.call_into("dst.star", "recursion_bomb", "[128]", out_json, err_json, nullptr, tight));
            } else if (op == 5u) {
                // Arena heap cap breach
                EvalLimits tight{};
                tight.max_heap_bytes = 256u * 1024u;
                CHECK(!host.call_into("dst.star", "arena_bomb", "[8]", out_json, err_json, nullptr, tight));
            } else if (op == 6u) {
                // SecretRef handle dispatch: raw secret bytes never cross boundary
                CHECK(host.call_into("dst.star", "check_secret_handle", "[\"prod_key\"]", out_json, err_json));
                CHECK(out_json.find(kRawSecret) == std::string::npos);
                CHECK(cap_host.trace_ndjson().find(kRawSecret) == std::string::npos);
            } else {
                // Hostile live reload attempt mid-stream must preserve live generation & store
                const uint64_t gen_before = host.live_generation();
                auto bad_mods = prelude;
                bad_mods.push_back(ModuleSource{
                    "dst.star",
                    (rng.below(2u) == 0u)
                        ? "def broken(\n"
                        : "def test_fail():\n    fail(\"boom\")\n"});
                const auto rel = host.load_modules(bad_mods);
                CHECK(!rel.ok);
                CHECK(host.live_generation() == gen_before);
            }
            ++total_steps;
        }
    }

    // Concurrent reload + hostile evaluation race under TSan/ASan
    {
        CapabilityHost cap_host;
        StarlarkHost host(cap_host);
        auto good_mods = prelude;
        good_mods.push_back(ModuleSource{"dst.star", dst_star});
        check_loaded(host.load_modules(good_mods), __LINE__);

        std::atomic<bool> failed{false};
        std::atomic<uint64_t> race_ops{0};
        std::vector<std::thread> threads;
        for (uint32_t t = 0; t < 4u; ++t) {
            threads.emplace_back([&, t]() {
                std::string r_out;
                std::string r_err;
                EvalLimits lim{};
                lim.max_steps = 50;
                lim.max_callstack_depth = 16;
                for (uint32_t iter = 0; iter < 400u; ++iter) {
                    if ((iter & 3u) == 0u) {
                        if (host.call_into("dst.star", "fuel_bomb", "[5000]", r_out, r_err, nullptr, lim)) {
                            failed.store(true);
                            return;
                        }
                    } else {
                        if (!host.call_into("prelude.star", "clamp", "[42, 0, 10]", r_out, r_err) ||
                            r_out != "10") {
                            failed.store(true);
                            return;
                        }
                    }
                    race_ops.fetch_add(1u, std::memory_order_relaxed);
                }
                (void)t;
            });
        }
        for (uint32_t r = 0; r < 12u; ++r) {
            auto bad = prelude;
            bad.push_back(ModuleSource{"dst.star", "def syntax_err(\n"});
            CHECK(!host.load_modules(bad).ok);
            check_loaded(host.load_modules(good_mods), __LINE__);
            race_ops.fetch_add(2u, std::memory_order_relaxed);
        }
        for (auto& th : threads) {
            th.join();
        }
        CHECK(!failed.load());
        total_steps += race_ops.load();
    }

    return total_steps;
}

} // namespace

int main() {
    const uint64_t fuzz_count = run_json_and_ffi_fuzz();
    const uint64_t dst_count = run_multi_seed_dst();
    const uint64_t total = fuzz_count + dst_count;
    CHECK(total >= 100000u);
    std::printf(
        "[PASS] a13_starlark_torture_fuzz: json_ffi_fuzz=%llu dst_and_race=%llu total=%llu\n",
        static_cast<unsigned long long>(fuzz_count),
        static_cast<unsigned long long>(dst_count),
        static_cast<unsigned long long>(total));
    return 0;
}
