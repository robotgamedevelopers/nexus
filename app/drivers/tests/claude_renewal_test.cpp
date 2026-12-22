// Renewing a Claude sign-in, part one (app/drivers/claude_renewal.h), ported from v1's
// tests/server/claude_auth_settings_test.py as v1 #2140 (main 99cccbb54) left it, the due and classify cases of
// tests/server/claude_auth_renewal_test.py, and #2140's check around a harness update.
//
// Small made-up CLI files of both forms the Claude CLI has held: the source text of Claude Code up to 2.1.337, and the
// compiled form of 2.1.339 on, whose strings sit in a pool end to end with no delimiter. Never the real CLI. No network,
// no real time (times are arguments), no credential, no process; files only in a directory made in the test's working
// directory and removed at the end.

#include "claude_renewal.h"
#include "harness_update.h"
#include "pq_sign.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::claude_renewal;
using namespace std::string_literals;
namespace fs = std::filesystem;

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failed;                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                              \
    } while (0)

// The production pair, public constants of the CLI (2.1.337's file and 2.1.339's both hold these).
const std::string kUrl(kKnownTokenUrl);
const std::string kClient(kKnownClientId);

// As 2.1.337 holds it: a local object, then the production object that begins with the production API base.
std::string source_form(const std::string& url = kUrl, const std::string& client = kClient) {
    return "\0var l={BASE_API_URL:\"http://localhost:3000\",TOKEN_URL:\"http://localhost:3000/v1/oauth/token\","s
           "CLIENT_ID:\"22222222-2222-4222-8222-222222222222\"};var o={BASE_API_URL:\"https://api.anthropic.com\","s
           "CONSOLE_AUTHORIZE_URL:\"https://platform.claude.com/oauth/authorize\",TOKEN_URL:\""s +
           url + "\",CLIENT_ID:\""s + client + "\",DESIGN_CLIENT_ID:\"59637612-477b-4836-a601-b0589eda7704\"};\0"s;
}

// As 2.1.339 holds it: identifiers and values as separate strings, end to end in a pool with no delimiter, the
// neighbours 2.1.339 has around each value; no `{BASE_API_URL:"https://api.anthropic.com"` anywhere.
std::string pooled_form(const std::string& url = kUrl, const std::string& client = kClient,
                        const std::string& extra = "") {
    return "\x7f"s + "ELF\0\0\0prefetched_same_message_onlyBASE_API_URLbnSCOPES_CLEARED_BYaccountUuidTOKEN_URLnativeHost"s +
           "urn:ietf:params:oauth:grant-type:jwt-bearertengu_sorted_waterfall"s + url + "active_configThe account"s +
           "/oauth/code/success%3Fapp%3Dclaude-code00000000-0000-4000-8000-00000000c4a9"s + client +
           "https://platform.claude.com/oauth/authorize/v1/mcp/{server_id}\0\0"s + extra;
}

bool reads(const std::string& file, const std::string& url = kUrl, const std::string& client = kClient) {
    const auto s = read_claude_oauth_settings(file);
    return s && s->token_url == url && s->client_id == client;
}

bool refused(const std::string& file) { return !read_claude_oauth_settings(file).has_value(); }

long this_pid() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(getpid());
#endif
}

// A directory of the test's own inside its working directory (the build tree), never the system's temporary one.
struct WorkDir {
    fs::path path;
    explicit WorkDir(const std::string& tag) {
        path = fs::current_path() / (".claude-renewal-" + tag + "-" + std::to_string(this_pid()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }
    ~WorkDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string file(const std::string& name, const std::string& data) const {
        const fs::path p = path / name;
        std::ofstream(p, std::ios::binary | std::ios::trunc) << data;
        return p.string();
    }
};

void test_the_source_text_form_is_read_from_its_object() {
    CHECK(reads(source_form()));
    // The source text is the authority where it is there: its values are read, whatever they are, on Claude's hosts.
    const std::string other = "00000000-1111-4222-8333-444444444444";
    CHECK(reads(source_form(kUrl, other), kUrl, other));
    // Another Claude host's endpoint is read too, as the CLI has it (host names compare without case).
    CHECK(reads(source_form("https://console.anthropic.com/v1/oauth/token"),
                "https://console.anthropic.com/v1/oauth/token"));
    CHECK(reads(source_form("https://Platform.Claude.COM/v1/oauth/token"), "https://Platform.Claude.COM/v1/oauth/token"));
}

void test_the_pooled_form_gives_the_known_pair() {
    // Claude Code 2.1.339 (2026-12-07): the anchor is gone, and before this read nexus refused it, every renewal
    // failed, and the verified logins ran out.
    CHECK(reads(pooled_form()));
    // The values at the very ends of the file are whole too.
    CHECK(reads(kUrl + "\0"s + kClient));
}

void test_the_pooled_form_is_refused_when_a_value_is_absent() {
    CHECK(refused(pooled_form("tengu")));
    CHECK(refused(pooled_form(kUrl, "tengu")));
    CHECK(refused(""));
}

void test_the_pooled_form_is_refused_when_a_value_changed() {
    CHECK(refused(pooled_form("https://platform.claude.com/v2/oauth/token")));
    CHECK(refused(pooled_form("https://evil.example/v1/oauth/token")));
    CHECK(refused(pooled_form(kUrl, "9d1c250a-e61b-44d9-88ed-5944d1962f5f")));
}

void test_the_pooled_form_is_read_whatever_string_is_beside_a_value() {
    // Claude Code 2.1.353 (2026-12-21): the pool's string after the token URL became `/active_config`, which v1 took
    // for a longer URL and refused, so every renewal failed. A neighbour's bytes say nothing of the value.
    CHECK(reads(pooled_form(kUrl + "/active_config")));
    for (const std::string after : {"/", "/v1/x", "?x=1", "#a", "-a"}) {
        CHECK(reads(pooled_form(kUrl + after)));
        CHECK(reads(pooled_form(kUrl, kClient + after)));
    }
    CHECK(reads(pooled_form(kUrl, "--" + kClient)));
}

void test_the_pooled_form_is_refused_when_a_value_is_there_twice() {
    CHECK(refused(pooled_form(kUrl, kClient, kUrl)));
    CHECK(refused(pooled_form(kUrl, kClient, kClient)));
}

void test_source_text_whose_production_object_changed_is_refused_not_read_as_pooled() {
    // A CLI that still holds source text but changed its production object (another base, endpoint and id), with one
    // stray copy of the old URL and the old id elsewhere: no anchor, but it is not the pooled form. Taking the stale
    // pair would pass the update's check on a version renewal fails on (the cold reader's case on v1 PR 1158).
    const std::string changed =
        "var o={BASE_API_URL:\"https://api.anthropic.com/\",TOKEN_URL:\"https://platform.claude.com/v2/oauth/"
        "token\",CLIENT_ID:\"00000000-1111-4222-8333-444444444444\"};var stale=[\"" + kUrl + "\",\"" + kClient + "\"];";
    CHECK(refused(changed));
}

void test_a_pooled_file_holding_a_source_text_key_is_refused() {
    CHECK(refused(pooled_form(kUrl, kClient, "x={CLIENT_ID:\"y\"}")));
    CHECK(refused(pooled_form(kUrl, kClient, "x={TOKEN_URL:\"y\"}")));
}

void test_the_source_text_form_still_refuses_what_it_refused() {
    // Two production objects, a token endpoint off Claude's hosts, an object with no client id: refused as before,
    // never handed to the pool read, though the known pair is in the file.
    CHECK(refused(source_form() + source_form()));
    CHECK(refused(source_form("https://evil.example/v1/oauth/token") + pooled_form()));
    CHECK(refused("{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"" + kUrl + "\"}" + pooled_form()));
    // An object with two endpoints, or two ids, is refused; so is an id in capitals (the CLI's are lower case).
    CHECK(refused("{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"" + kUrl + "\",TOKEN_URL:\"" + kUrl +
                  "\",CLIENT_ID:\"" + kClient + "\"}"));
    CHECK(refused("{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"" + kUrl + "\",CLIENT_ID:\"" + kClient +
                  "\",CLIENT_ID:\"" + kClient + "\"}"));
    CHECK(refused(source_form(kUrl, "9D1C250A-E61B-44D9-88ED-5944D1962F5E")));
}

void test_the_source_window_ends_at_the_next_object() {
    // The production object's values are read up to the next object's BASE_API_URL: an endpoint after it is another
    // object's, never this one's.
    const std::string next = "{BASE_API_URL:\"https://api.anthropic.com\",CLIENT_ID:\"" + kClient +
                             "\"};var s={BASE_API_URL:\"https://staging.example\",TOKEN_URL:\"" + kUrl + "\"}";
    CHECK(refused(next));
    // And at 8192 bytes from its start.
    const std::string far = "{BASE_API_URL:\"https://api.anthropic.com\",CLIENT_ID:\"" + kClient + "\"," +
                            std::string(8192, ' ') + ",TOKEN_URL:\"" + kUrl + "\"}";
    CHECK(refused(far));
}

void test_on_claude_hosts() {
    CHECK(on_claude_hosts("https://platform.claude.com/v1/oauth/token"));
    CHECK(on_claude_hosts("https://claude.ai/v1/oauth/token"));
    CHECK(on_claude_hosts("https://console.anthropic.com/v1/oauth/token"));
    CHECK(!on_claude_hosts("https://claude.com.evil.example/v1/oauth/token"));
    CHECK(!on_claude_hosts("https://evilclaude.com/v1/oauth/token"));
    CHECK(!on_claude_hosts("https://platform.claude.com:8443/v1/oauth/token"));
    CHECK(!on_claude_hosts("https://user@platform.claude.com/v1/oauth/token"));
    CHECK(!on_claude_hosts("http://platform.claude.com/v1/oauth/token"));
    CHECK(!on_claude_hosts(""));
    // A trailing dot is another name to this check (v1's urlsplit keeps it too): refused, never read as claude.com.
    CHECK(!on_claude_hosts("https://platform.claude.com./v1/oauth/token"));
    // A look-alike in another script (Cyrillic U+0435 for the "e" of claude): refused; so is its punycode form.
    CHECK(!on_claude_hosts("https://platform.claud\xd0\xb5.com/v1/oauth/token"));
    CHECK(!on_claude_hosts("https://platform.xn--claud-8ve.com/v1/oauth/token"));
}

void test_a_missing_or_unreadable_cli_is_refused() {
    WorkDir w("files");
    CHECK(!read_claude_oauth_settings_at((w.path / "missing").string()));
    CHECK(!read_claude_oauth_settings_at(w.path.string()));                  // a directory
    CHECK(!read_claude_oauth_settings_at(w.file("empty", "")));
    CHECK(!read_claude_oauth_settings_at(w.file("changed", pooled_form(kUrl, "tengu"))));
    const auto source = read_claude_oauth_settings_at(w.file("source", source_form()));
    CHECK(source && source->token_url == kUrl && source->client_id == kClient);
    CHECK(read_claude_oauth_settings_at(w.file("pooled", pooled_form(kUrl + "/active_config"))).has_value());
#if !defined(_WIN32)
    // The CLI as it is run: through its links (the harness updater relinks the program to the staged binary).
    std::error_code ec;
    fs::create_symlink(w.path / "pooled", w.path / "claude", ec);
    CHECK(!ec);
    CHECK(read_claude_oauth_settings_at((w.path / "claude").string()).has_value());
    fs::create_symlink(w.path / "gone", w.path / "dangling", ec);
    CHECK(!ec);
    CHECK(!read_claude_oauth_settings_at((w.path / "dangling").string()));
    // A FIFO with no writer, and a link to one: refused at once, never waiting for a writer (the cold read of #2214:
    // a path checked and then opened again could be swapped for one and block for ever; ctest's 60 s bound catches
    // a wait).
    const fs::path fifo = w.path / "fifo";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    CHECK(!read_claude_oauth_settings_at(fifo.string()));
    fs::create_symlink(fifo, w.path / "claude-fifo", ec);
    CHECK(!ec);
    CHECK(!read_claude_oauth_settings_at((w.path / "claude-fifo").string()));
#endif
    // Over the bound: refused, never read. At it: read.
    const std::string bounded = pooled_form();
    const std::string at_bound = w.file("bounded", bounded);
    CHECK(read_claude_oauth_settings_at(at_bound, bounded.size()).has_value());
    CHECK(!read_claude_oauth_settings_at(at_bound, bounded.size() - 1));
    CHECK(kMaxCliBytes == (1ULL << 30));
}

// tests/server/claude_auth_renewal_test.py's clock: T0 and an eight-hour access token.
constexpr double kT0 = 1800000000000.0;
constexpr double kLife = 8.0 * 60.0 * 60.0 * 1000.0;

DueInput at(double now, bool busy = false, bool forced = false) {
    DueInput in;
    in.expires_at_ms = kT0 + kLife;
    in.obtained_at_ms = kT0;
    in.busy = busy;
    in.forced = forced;
    in.now_ms = now;
    return in;
}

void test_renewal_is_due_at_half_life() {
    CHECK(!renewal_due(at(kT0)));
    CHECK(!renewal_due(at(kT0 + kLife / 2 - 1)));
    CHECK(renewal_due(at(kT0 + kLife / 2)));
}

void test_busy_waits_for_the_end() {
    // A renewal ends the access token a running Claude holds (v1 #409): with a turn open, only at its end.
    CHECK(!renewal_due(at(kT0 + kLife / 2, true)));
    CHECK(!renewal_due(at(kT0 + kLife - 60 * 1000 - 1, true)));
    CHECK(renewal_due(at(kT0 + kLife - 60 * 1000, true)));
    CHECK(renewal_due(at(kT0 + kLife * 2, true)));
}

void test_now_renews_a_fresh_login_but_not_under_a_turn() {
    // After a driver's token was refused while the store holds a login: renewed though not due, so that a dead login
    // (invalid_grant) is told from a dead access token; never under an open turn.
    CHECK(renewal_due(at(kT0, false, true)));
    CHECK(!renewal_due(at(kT0, true, true)));
}

void test_a_grant_with_no_usable_start_is_taken_to_have_lasted_eight_hours() {
    // No start time, one not finite, or one at or after the end: the life is taken to be eight hours before the end, so
    // a grant ending in two hours is past its half already, and one ending in five is not.
    for (const std::optional<double> obtained :
         {std::optional<double>(), std::optional<double>(std::numeric_limits<double>::quiet_NaN()),
          std::optional<double>(std::numeric_limits<double>::infinity()), std::optional<double>(kT0 + 2 * 3600000.0)}) {
        DueInput in;
        in.expires_at_ms = kT0 + 2 * 3600000.0;
        in.obtained_at_ms = obtained;
        in.now_ms = kT0;
        CHECK(renewal_due(in));
        in.expires_at_ms = kT0 + 5 * 3600000.0;
        if (obtained && std::isfinite(*obtained)) in.obtained_at_ms = in.expires_at_ms;
        CHECK(!renewal_due(in));
    }
}

void test_the_answer_is_classified_as_the_cli_classifies_it() {
    CHECK(classify_token_answer(200, "") == Answer::Granted);
    CHECK(classify_token_answer(200, "not json") == Answer::Granted);
    // invalid_grant: a dead refresh token, the login ended.
    CHECK(classify_token_answer(400, R"({"error":"invalid_grant"})") == Answer::Revoked);
    CHECK(classify_token_answer(401, R"({"error":"invalid_grant"})") == Answer::Revoked);
    CHECK(classify_token_answer(400, R"({"error":{"type":"invalid_grant"}})") == Answer::Revoked);
    CHECK(classify_token_answer(400, R"({"error":"invalid_grant","error_uri":""})") == Answer::Revoked);
    // With an error_uri the account is held by the provider and its refresh token kept: refused, never revoked.
    CHECK(classify_token_answer(400, R"({"error":"invalid_grant","error_uri":"https://example.test/held"})") ==
          Answer::Refused);
    // invalid_grant on another status is no ended login.
    CHECK(classify_token_answer(403, R"({"error":"invalid_grant"})") == Answer::Refused);
    CHECK(classify_token_answer(500, R"({"error":"invalid_grant"})") == Answer::Unknown);
    // Answered and spent nothing: another 4xx, and 503.
    CHECK(classify_token_answer(429, R"({"error":"rate_limited"})") == Answer::Refused);
    CHECK(classify_token_answer(404, "not json") == Answer::Refused);
    CHECK(classify_token_answer(400, R"({"error":"invalid_request"})") == Answer::Refused);
    CHECK(classify_token_answer(503, "") == Answer::Refused);
    // A 5xx but 503, a redirect, or no status: the outcome is unknown (the one resend is owed).
    CHECK(classify_token_answer(500, "{}") == Answer::Unknown);
    CHECK(classify_token_answer(502, "") == Answer::Unknown);
    CHECK(classify_token_answer(301, "") == Answer::Unknown);
    CHECK(classify_token_answer(0, "") == Answer::Unknown);
    CHECK(answer_name(Answer::Revoked) == "revoked");
}

// The check around a harness update (v1 #2140: the check must read the CLI that is installed, wherever the program
// runs from). The canary's port, wrapped, on files in the test's directory.
void test_the_update_check_reads_the_candidate() {
    WorkDir w("canary");
    std::vector<std::string> inner_saw;
    Status inner_says = Status::ok();
    UpdatePorts ports;
    ports.run_canary = [&](const std::string&, const std::string& program, std::vector<CanaryAiResult>& ais) {
        inner_saw.push_back(program);
        ais.push_back(CanaryAiResult{"emma", true, ""});
        return inner_says;
    };
    const UpdatePorts checked = with_claude_renewal_check(ports);
    std::vector<CanaryAiResult> rows;

    // Claude Code 2.1.353's layout: read, so the update is kept.
    const std::string ok353 = w.file("claude-2.1.353", pooled_form(kUrl + "/active_config"));
    CHECK(checked.run_canary("claude", ok353, rows).is_ok());
    CHECK(rows.size() == 1 && rows[0].ready);
    CHECK(inner_saw.size() == 1 && inner_saw[0] == ok353);

    // A CLI the renewal could not run on: refused though every AI said ready, and though no AI answered at all.
    const std::string broken = w.file("claude-broken", pooled_form(kUrl, "tengu"));
    rows.clear();
    const Status refusal = checked.run_canary("claude", broken, rows);
    CHECK(!refusal.is_ok());
    CHECK(refusal.message().find("claude-renewal-settings") != std::string::npos);
    UpdatePorts silent;
    silent.run_canary = [](const std::string&, const std::string&, std::vector<CanaryAiResult>&) {
        return Status::ok();
    };
    rows.clear();
    CHECK(!with_claude_renewal_check(silent).run_canary("claude", broken, rows).is_ok());
    // A candidate the check cannot find is refused, never passed (v1's helper looked for in the wrong folder).
    rows.clear();
    CHECK(!checked.run_canary("claude", (w.path / "no-such-program").string(), rows).is_ok());

    // The canary's own refusal stands for a CLI whose settings read.
    inner_says = Status::refused("broken --check");
    rows.clear();
    const Status inner_refusal = checked.run_canary("claude", ok353, rows);
    CHECK(!inner_refusal.is_ok() && inner_refusal.message() == "broken --check");

    // Other harnesses are left as they were: no Claude settings asked of them.
    inner_says = Status::ok();
    rows.clear();
    CHECK(checked.run_canary("codex", broken, rows).is_ok());
    // No canary port stays no canary port (the updater refuses to run without one).
    CHECK(!with_claude_renewal_check(UpdatePorts{}).run_canary);
}

// Through the updater itself: a Claude release the renewal cannot run on is rolled back and recorded as broken; the
// 2.1.353 layout is kept. The staged binary is written at the program's path, as the relink port does.
void test_the_updater_rolls_back_a_claude_the_renewal_cannot_run_on() {
    WorkDir w("updater");
    const std::string program = (w.path / "claude").string();
    const std::string installed = pooled_form();
    std::ofstream(program, std::ios::binary) << installed;

    std::array<std::uint8_t, kEd25519SeedBytes> ed_seed{};
    ed_seed[0] = 0x31;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    std::array<std::uint8_t, kMlDsa65SeedBytes> pq_seed{};
    pq_seed[0] = 0x32;
    Bytes pq_pk, pq_sk;
    CHECK(mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk).is_ok());
    const HybridTrustedKeys keys{Bytes(ed_pk.begin(), ed_pk.end()), pq_pk};

    auto bytes_of = [](const std::string& s) { return Bytes(s.begin(), s.end()); };
    const Bytes broken = bytes_of(pooled_form(kUrl, kClient, kUrl));   // the endpoint twice
    const Bytes ok353 = bytes_of(pooled_form(kUrl + "/active_config"));
    SignedReleaseManifest m_broken, m_ok;
    CHECK(sign_release_manifest("claude", "2.1.352", "linux-x64", ByteSpan(broken), ed_sk, ByteSpan(pq_sk), m_broken)
              .is_ok());
    CHECK(sign_release_manifest("claude", "2.1.353", "linux-x64", ByteSpan(ok353), ed_sk, ByteSpan(pq_sk), m_ok)
              .is_ok());

    UpdatePorts ports;
    ports.fetch_release = [&](const std::string&, const std::string& ver, Bytes& bin, SignedReleaseManifest& mf) {
        bin = ver == "2.1.352" ? broken : ok353;
        mf = ver == "2.1.352" ? m_broken : m_ok;
        return Status::ok();
    };
    std::string kept_bytes;
    ports.stage_backup_and_relink = [&](const std::string&, const std::string& path, const std::string&,
                                        const std::string&, ByteSpan bin, std::string& kept) {
        std::ifstream in(path, std::ios::binary);
        kept_bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        std::ofstream(path, std::ios::binary | std::ios::trunc)
            .write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
        kept = path + ".keep";
        return Status::ok();
    };
    ports.restore_backup = [&](const std::string& path, const std::string&) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << kept_bytes;
        return Status::ok();
    };
    ports.run_canary = [](const std::string&, const std::string&, std::vector<CanaryAiResult>& ais) {
        ais.push_back(CanaryAiResult{"emma", true, ""});   // every AI's own check passes
        return Status::ok();
    };

    HarnessUpdaterEngine eng;
    eng.use("claude", program, "2.1.350");
    const UpdatePorts checked = with_claude_renewal_check(ports);
    const UpdateResult r1 = eng.apply_verified_update("claude", 1000, "2.1.352", keys, UpdatePolicy{}, true, checked);
    CHECK(r1.end == UpdateResult::End::RolledBack);
    CHECK(r1.why.find("claude-renewal-settings") != std::string::npos);
    CHECK(eng.book("claude")->refused_versions.count("2.1.352") == 1);
    CHECK(eng.book("claude")->installed_version == "2.1.350");
    CHECK(read_claude_oauth_settings_at(program).has_value());   // the installed CLI is back

    const UpdateResult r2 = eng.apply_verified_update("claude", 2000, "2.1.353", keys, UpdatePolicy{}, true, checked);
    CHECK(r2.end == UpdateResult::End::Updated);
    CHECK(eng.book("claude")->installed_version == "2.1.353");

    // Without the check the broken release would have been kept, so the updater never updates Claude through ports
    // that lack it: refused before anything is fetched, the installed CLI untouched (the cold read of #2214).
    HarnessUpdaterEngine bare;
    bare.use("claude", program, "2.1.350");
    int fetched = 0;
    UpdatePorts unchecked = ports;
    unchecked.fetch_release = [&](const std::string& h, const std::string& v, Bytes& bin, SignedReleaseManifest& mf) {
        ++fetched;
        return ports.fetch_release(h, v, bin, mf);
    };
    const UpdateResult r3 = bare.apply_verified_update("claude", 3000, "2.1.352", keys, UpdatePolicy{}, true, unchecked);
    CHECK(r3.end == UpdateResult::End::Failed);
    CHECK(r3.why.find("claude-renewal-settings check missing") != std::string::npos);
    CHECK(fetched == 0);
    CHECK(bare.book("claude")->installed_version == "2.1.350");
    CHECK(bare.book("claude")->refused_versions.empty());
    CHECK(read_claude_oauth_settings_at(program).has_value());
    // The seal is the wrapper's alone, and it travels with the ports it made.
    CHECK(!ports.claude_renewal_checked && checked.claude_renewal_checked);
    const UpdatePorts copied = checked;
    CHECK(copied.claude_renewal_checked.has_value());
    // Other harnesses need no seal: codex goes past it to the manifest check (these manifests are Claude's).
    HarnessUpdaterEngine other;
    other.use("codex", program, "2.1.350");
    CHECK(other.apply_verified_update("codex", 4000, "2.1.352", keys, UpdatePolicy{}, true, ports).end ==
          UpdateResult::End::RefusedSignature);
}

} // namespace

int main() {
    test_the_source_text_form_is_read_from_its_object();
    test_the_pooled_form_gives_the_known_pair();
    test_the_pooled_form_is_refused_when_a_value_is_absent();
    test_the_pooled_form_is_refused_when_a_value_changed();
    test_the_pooled_form_is_read_whatever_string_is_beside_a_value();
    test_the_pooled_form_is_refused_when_a_value_is_there_twice();
    test_source_text_whose_production_object_changed_is_refused_not_read_as_pooled();
    test_a_pooled_file_holding_a_source_text_key_is_refused();
    test_the_source_text_form_still_refuses_what_it_refused();
    test_the_source_window_ends_at_the_next_object();
    test_on_claude_hosts();
    test_a_missing_or_unreadable_cli_is_refused();
    test_renewal_is_due_at_half_life();
    test_busy_waits_for_the_end();
    test_now_renews_a_fresh_login_but_not_under_a_turn();
    test_a_grant_with_no_usable_start_is_taken_to_have_lasted_eight_hours();
    test_the_answer_is_classified_as_the_cli_classifies_it();
    test_the_update_check_reads_the_candidate();
    test_the_updater_rolls_back_a_claude_the_renewal_cannot_run_on();
    std::printf("claude_renewal_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
