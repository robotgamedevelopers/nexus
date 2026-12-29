// End-to-End Rehearsal, Unit, Fail-Closed Security, and Multi-Seed Crash-Injected DST Suite
// for Nexus v1.0.38/v1.0.39 -> v2 Live State Migration & Instant Rollback
// (macOS Client ~/.nexus/client + macOS/Linux Server ~/.nexus/server).

#include "../handover.h"
#include "../v1_json.h"
#include "../v1_parsers.h"
#include "../../vault/include/nexus/vault/vault.h"
#include "../../vault/include/nexus/vault/wrap.h"
#include "../../../core/record/record.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(_WIN32)
#include <process.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::migration;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            std::abort();                                                                       \
        }                                                                                       \
    } while (0)

namespace {

#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
// Used only by the functional rehearsal, which only the test-seam build carries.
// t-sp-later-vault: the handover stages the vault with every seat key wrapped under the server's wrapping key, kept
// in wrap_dir (never inside v2_root), and a vault opened without that key reads none of them. Used only by the
// test-seam rehearsals: a build without NEXUS_MIGRATION_TEST_SEAM (the --refused case) compiles it unused.
[[maybe_unused]] void check_vault_keys_wrapped(const std::string& v2_root, const std::string& wrap_dir) {
    namespace fs = std::filesystem;
    std::size_t keys = 0;
    for (const auto& entry : fs::directory_iterator(v2_root + "/vault/keys")) {
        if (entry.path().extension() != ".nxkey") continue;
        std::ifstream in(entry.path(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(bytes.rfind("NXKWRAP1", 0) == 0);
        CHECK(bytes.find("pq_recipient") == std::string::npos);
        ++keys;
    }
    CHECK(keys > 0);
    CHECK(fs::exists(v2_root + "/vault/wrap.nvmeta"));
    std::size_t wrap_keys = 0;
    for (const auto& entry : fs::directory_iterator(wrap_dir)) wrap_keys += entry.path().extension() == ".key" ? 1 : 0;
    CHECK(wrap_keys >= 1);
    nexus::app::vault::VaultStore bare(v2_root + "/vault");
    CHECK(bare.load().ok());
    nexus::app::vault::PqIdentity id;
    CHECK(!bare.load_local_identity("server", id).ok());
    // Every migrated seat records the owner the cutover was given (HandoverOptions::owner).
    const auto* server_seat = bare.find_seat("server");
    CHECK(server_seat != nullptr && server_seat->owner == "quill");
}
#endif  // NEXUS_MIGRATION_TEST_SEAM


struct ScopedTempDir {
    fs::path path;
    explicit ScopedTempDir(const std::string& prefix) {
        static std::atomic<std::uint64_t> seq{0};
#if defined(_WIN32)
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
        const auto tick = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const auto base = fs::current_path();
        for (int attempt = 0; attempt < 128; ++attempt) {
            const auto n = seq.fetch_add(1, std::memory_order_relaxed);
            fs::path cand = base / (prefix + "_" + std::to_string(pid) + "_" +
                                    std::to_string(tick) + "_" + std::to_string(n));
            std::error_code ec;
            if (fs::create_directory(cand, ec)) {
                path = std::move(cand);
                return;
            }
        }
        std::fprintf(stderr, "ScopedTempDir: failed to create unique dir for %s\n", prefix.c_str());
        std::abort();
    }
    ~ScopedTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    std::string str() const { return path.string(); }
};


void write_file_mode(const std::string& path, std::string_view content, unsigned mode = 0600) {
    const fs::path p(path);
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path());
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    CHECK(static_cast<bool>(out));
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.close();
#if !defined(_WIN32)
    CHECK(::chmod(path.c_str(), static_cast<mode_t>(mode)) == 0);
#else
    (void)mode;
#endif
}

void write_bytes_mode(const std::string& path, const std::vector<std::uint8_t>& bytes, unsigned mode = 0600) {
    write_file_mode(path,
                    std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                    mode);
}

void set_dir_0700(const std::string& path) {
    fs::create_directories(path);
#if !defined(_WIN32)
    CHECK(::chmod(path.c_str(), 0700) == 0);
#endif
}

// The migration's one clock in these tests: fixed, so no test takes real time (roadmap row 5.5).
nexus::app::bus::ManualClock& rehearsal_clock() {
    static nexus::app::bus::ManualClock clock(1'796'600'000'000ull);
    return clock;
}

struct SyntheticFixture {
    HandoverOptions opts;
    std::string orig_server_unit;
    std::string orig_client_plist;
};

SyntheticFixture build_realistic_v1039_tree(const std::string& root, HostKind host) {
    std::error_code ec;
    fs::remove_all(root, ec);

    SyntheticFixture fx;
    const std::string home = root + "/home";
    const std::string srv = home + "/.nexus/server";
    const std::string cli = home + "/.nexus/client";
    const std::string ai_root = home + "/nexus";

    set_dir_0700(home + "/.nexus");
    set_dir_0700(srv);
    set_dir_0700(srv + "/nexus-config");
    set_dir_0700(srv + "/store");
    set_dir_0700(srv + "/supervise");
    set_dir_0700(srv + "/notes/files/nb-a1b2c3d4e5f60718-3");
    set_dir_0700(srv + "/sprint");
    set_dir_0700(cli);

    // 1. accounts.json (v3) & ais.json (v2) & credentials.json (0600)
    write_file_mode(srv + "/nexus-config/accounts.json", R"({
  "version": 3,
  "accounts": [
    { "name": "person-claude", "provider": "claude", "billing": "subscription", "label": "Person Max", "email": "person@example.com" },
    { "name": "emma-agy", "provider": "antigravity", "billing": "subscription", "sign_in_on_use": true },
    { "name": "johnny-codex", "provider": "codex", "billing": "subscription" },
    { "name": "stella-api", "provider": "claude", "billing": "api" }
  ]
}
)", 0600);

    const std::string ais_json =
        "{\n"
        "  \"version\": 2,\n"
        "  \"home_root\": \"" + ai_root + "\",\n"
        "  \"memory\": true,\n"
        "  \"max_subagents\": 32,\n"
        "  \"limit_keeps_out\": [\"/Volumes/archive\"],\n"
        "  \"ais\": [\n"
        "    {\n"
        "      \"name\": \"rowan\",\n"
        "      \"admin\": true,\n"
        "      \"limit\": false,\n"
        "      \"accounts\": [\"person-claude\"],\n"
        "      \"default\": \"person-claude\",\n"
        "      \"cairns\": \"" + ai_root + "/rowan/cairns\",\n"
        "      \"instances\": [{ \"name\": \"studio\", \"machine\": \"studio\", \"dir\": \"" + ai_root + "/rowan\" }]\n"
        "    },\n"
        "    {\n"
        "      \"name\": \"emma\",\n"
        "      \"limit\": true,\n"
        "      \"accounts\": [\"emma-agy\", \"person-claude\"],\n"
        "      \"default\": \"emma-agy\",\n"
        "      \"max_subagents\": 3,\n"
        "      \"old_homes\": [\"" + home + "/emma-old-1\", \"" + home + "/emma-old-2\"],\n"
        "      \"cairns\": \"" + ai_root + "/emma/cairns\",\n"
        "      \"instances\": [{ \"name\": \"studio\", \"machine\": \"studio\", \"dir\": \"" + ai_root + "/emma\" }]\n"
        "    },\n"
        "    {\n"
        "      \"name\": \"johnny\",\n"
        "      \"limit\": true,\n"
        "      \"accounts\": [\"johnny-codex\"],\n"
        "      \"default\": \"johnny-codex\"\n"
        "    },\n"
        "    {\n"
        "      \"name\": \"stella\",\n"
        "      \"limit\": true,\n"
        "      \"accounts\": [\"stella-api\"],\n"
        "      \"default\": \"stella-api\"\n"
        "    }\n"
        "  ]\n"
        "}\n";
    write_file_mode(srv + "/nexus-config/ais.json", ais_json, 0600);

    write_file_mode(srv + "/nexus-config/credentials.json", R"({
  "github": { "default": "GH_ADMIN_TOKEN", "emma": "GH_EMMA_TOKEN" },
  "ssh": { "vision": "ID_EMMA_MAS", "mini-m5": "ID_EMMA_MAS" }
}
)", 0600);

    // 2. Server config, drivers (with legacy 'friend' word coverage), credits book, house
    write_file_mode(srv + "/config",
                    "machine studio\n"
                    "claude /usr/local/bin/claude\n"
                    "bus-names bare\n"
                    "asked-every 7\n"
                    "dashboard https://sprint.example.com Sprint\n"
                    "dashboard https://fleet.example.com Fleet\n", 0600);

    write_file_mode(srv + "/drivers",
                    "driver claude /usr/local/bin/nexus-claude-driver --wall\n"
                    "driver antigravity /usr/local/bin/nexus-rpc-driver --harness antigravity\n"
                    "ai rowan claude " + ai_root + "/rowan\n"
                    "friend emma antigravity " + ai_root + "/emma\n", 0600);

    write_file_mode(srv + "/credits",
                    "johnny-codex\t1796700000\n"
                    "expired-acct\t1000\n", 0600);

    write_file_mode(srv + "/house",
                    "kind=rough-edge\tai=emma\tid=re-1\ttitle=antigravity steer lag\n"
                    "kind=asked\tai=rowan\tid=ask-1\tcycle=3\n"
                    "kind=torn_line_without_newline", 0600);

    // 3. Legacy 0600 account secrets (accounts/<acct>/<what>)
    set_dir_0700(srv + "/accounts");
    set_dir_0700(srv + "/accounts/person-claude");
    set_dir_0700(srv + "/accounts/emma-agy");
    set_dir_0700(srv + "/accounts/stella-api");
    write_file_mode(srv + "/accounts/person-claude/oauth_token", "sk-ant-oat01-rehearsal-claude-secret-998877\n", 0600);
    write_file_mode(srv + "/accounts/emma-agy/refresh_token", "ya29.rehearsal-antigravity-secret-112233\n", 0600);
    write_file_mode(srv + "/accounts/stella-api/api_key", "sk-ant-api03-rehearsal-stella-445566\n", 0600);

    // 4. AI Homes, Memory (MEMORY.md + notes), Cairns (sessions/nexus-<id>.md + log.jsonl), .old-homes-done
    for (const char* ai : {"rowan", "emma", "johnny", "stella"}) {
        set_dir_0700(ai_root + "/" + ai + "/cairns/sessions");
        set_dir_0700(ai_root + "/" + ai + "/cairns/entries");
        write_file_mode(ai_root + "/" + ai + "/cairns/sessions/nexus-1.md",
                        std::string("# Session cairn for ") + ai + "\nSettled facts preserved.\n", 0600);
        write_file_mode(ai_root + "/" + ai + "/cairns/log.jsonl",
                        std::string("{\"ai\":\"") + ai + "\",\"seq\":1}\n", 0600);

        set_dir_0700(srv + "/ais/" + ai + "/memory");
        write_file_mode(srv + "/ais/" + ai + "/memory/MEMORY.md",
                        std::string("# ") + ai + " Memory Index\n- handover-note.md: cutover rehearsal\n", 0600);
        write_file_mode(srv + "/ais/" + ai + "/memory/handover-note.md",
                        "Every memory note survives v1 -> v2 cutover and rollback.\n", 0600);
    }
    write_file_mode(ai_root + "/emma/.old-homes-done", home + "/emma-old-1\n", 0600);

    // 5. Session Store (NXSN v1 snapshot + incremental log records + torn trailing byte)
    V1StoreState st;
    st.next_session = 4;

    // Session 1: Emma active session with all tags 0xA1..0xAE & entry kinds 0..5
    V1Session s1;
    s1.id = 1;
    s1.info.ai_name = "emma";
    s1.info.harness = "antigravity";
    s1.info.account = "emma-agy";
    s1.info.model = "gemini-4-carbon";
    s1.info.effort = "high";
    s1.info.instance = "studio";
    s1.info.auto_account = true;
    s1.info.goal = "Certify v1 -> v2 live handover";
    s1.info.goal_next_ms = 1796603600000ull;
    s1.info.name = "v2-handover";
    s1.info.harness_name = "8cf23815-b2ba";
    s1.info.prompt_name = "Build v1 -> v2 migration";
    s1.transcript.push_back({0, "Please build v1 -> v2 live handover.", true, 0, 0, {}, false, false, false, false});
    s1.transcript.push_back({1, "On it — modeling in TLA+ first.", true, 0, 0, {}, false, true, false, false});
    s1.transcript.push_back({2, "Compacted context cleanly", true, 0, 10, {}, true, false, false, true});
    s1.transcript.push_back({3, "nexus_ssh vision: TLC 0 errors", true, 0, 0, {}, false, false, true, false});
    s1.transcript.push_back({5, "Nexus message from rowan: Go parallel!", true, 0, 0, "raw-bus-envelope", false, false, true, false});
    s1.queue = {"Verify mini-m5 AppleClang", "Open PR against v2"};
    s1.driver.next_turn = 6;
    s1.driver.open_turn = 5;
    s1.driver.session = "agy-conv-1";
    s1.driver.waiting = {"queued-steer-1"};
    s1.driver.summary = true;
    s1.driver.session_dir = ai_root + "/emma";
    s1.driver.session_account = "emma-agy";
    s1.driver.continuation_prompt = "Continue after quota switch";
    s1.driver.exhausted_accounts = {"old-acct"};
    s1.driver.model_limit_pending = true;
    s1.driver.working = true;
    s1.driver.waiting_goals = {0};
    s1.driver.goal_turn = true;
    s1.driver.queued_goals = {1};
    s1.driver.turn_mail = {"nx-mail-101"};
    s1.driver.driver_live = true;
    s1.driver.ended_work = {"vision: ninja build exited 0"};
    s1.driver.ended_work_id = 42;
    s1.driver.ended_work_turn = 4;
    s1.driver.ended_work_repeat = 1;
    s1.driver.ended_work_later = {"mini-m5: ctest passed"};
    st.sessions[1] = s1;

    // Session 2: Rowan parked/archived session (0xA5 closed + 0xAC archived_ms)
    V1Session s2;
    s2.id = 2;
    s2.info.ai_name = "rowan";
    s2.info.harness = "claude";
    s2.info.account = "person-claude";
    s2.info.model = "claude-opus";
    s2.info.effort = "high";
    s2.info.closed = true;
    s2.info.archived = true;
    s2.info.archived_ms = 1796590000000ull;
    s2.info.name = "parked-architecture-review";
    s2.transcript.push_back({0, "Park this review session for v2.", true, 0, 0, {}, false, false, false, false});
    s2.transcript.push_back({1, "Parked cleanly with full transcript intact.", true, 0, 0, {}, false, false, false, false});
    st.sessions[2] = s2;

    // Session 3: Clean session (0xAB)
    V1Session s3;
    s3.id = 3;
    s3.info.ai_name = "johnny";
    s3.info.harness = "codex";
    s3.info.account = "johnny-codex";
    s3.info.model = "gpt-5";
    s3.info.effort = "high";
    s3.info.clean = true;
    st.sessions[3] = s3;

    // Applied map: active & released own-* ledger, duty presence, bus receipts, window counters
    st.raw_applied[encode_v1_own_key("emma", {"emma", "own-1", "vision ASan+TSan sweep", "kill 9182", 1796599000000ull, 1796600800000ull, 1, true})] = 1;
    st.raw_applied[encode_v1_own_key("emma", {"emma", "own-2", "old finished build", "", 1796590000000ull, 1796591000000ull, 1, false})] = 2;
    st.raw_applied[encode_v1_duty_key("emma", 1, {"emma", 1, 0, 1796590000000ull, 0, "earlier"})] = 1;
    st.raw_applied[encode_v1_duty_key("emma", 2, {"emma", 2, 1, 1796595000000ull, 0, "available for coordinator"})] = 1;
    st.raw_applied[encode_v1_duty_key("johnny", 1, {"johnny", 1, 2, 1796596000000ull, 1796700000000ull, "offline for credits"})] = 1;
    st.raw_applied["nexus:bus:in:emma:1796599000-0"] = 1;
    st.raw_applied["nexus:delivered:1:nx-77"] = 1;
    st.raw_applied["nexus:mail-returned:nx-88:1:rowan"] = 1;
    st.raw_applied["macos-window-studio"] = 19;

    const auto snap_file = encode_v1_snapshot_file(10, encode_v1_snapshot_payload(st));
    write_bytes_mode(srv + "/store/snapshot", snap_file, 0600);

    // Log record 11 (makes new session 4 + increments window counter) + 5-byte torn crash tail!
    V1Change make_s4;
    make_s4.kind = V1Change::Kind::SetInfo;
    make_s4.info.ai_name = "stella";
    make_s4.info.harness = "claude";
    make_s4.info.account = "stella-api";
    make_s4.info.model = "claude-sonnet";
    make_s4.info.effort = "medium";
    V1Change app_s4;
    app_s4.kind = V1Change::Kind::Append;
    app_s4.entry = {0, "Cold audit review request", true, 0, 0, {}, false, false, false, false};

    auto log_bytes = encode_v1_log_record(11, encode_v1_record_payload(4, {make_s4, app_s4}, "macos-window-studio", 20));
    // Append torn crash tail (simulating power loss mid-write of seq 12)
    log_bytes.insert(log_bytes.end(), {0x20, 0x00, 0x00, 0x00, 0xDE});
    write_bytes_mode(srv + "/store/log", log_bytes, 0600);

    // 6. Notes v2 (one-shot wake, repeating timer, shared & directed board notes + attached file)
    const std::string attachment_body = "# Handover Spec Attachment\nVerified SHA-256 across v1 -> v2.\n";
    write_file_mode(srv + "/notes/files/nb-a1b2c3d4e5f60718-3/handover-spec.md", attachment_body, 0600);

    V1NotesState notes;
    notes.next_id = 5;
    notes.epoch = "a1b2c3d4e5f60718";
    notes.wakes.push_back({
        "nw-a1b2c3d4e5f60718-1", "emma", "emma",
        1796599000000ull, 1796605000000ull,
        "Check PR CI", "Verify Linux and macOS checks green", "ci-check", 1, 0, 0
    });
    notes.wakes.push_back({
        "nw-a1b2c3d4e5f60718-2", "rowan", "rowan",
        1796599000000ull, 1796602600000ull,
        "Sprint pulse", "Check active stream queue", "sprint-pulse", 0, 600000ull, 1796599600000ull
    });
    notes.board.push_back({
        "nb-a1b2c3d4e5f60718-3", "rowan", "emma",
        1796599500000ull, "Attached the v2 cutover checklist.",
        "", 0,
        {{"handover-spec.md", static_cast<std::uint64_t>(attachment_body.size()),
          sha256_hex_str(attachment_body), {}}}
    });
    notes.board.push_back({
        "nb-a1b2c3d4e5f60718-4", "emma", "",
        1796599600000ull, "Claimed and finished TLA+ model.",
        "emma", 1796599900000ull, {}
    });
    write_file_mode(srv + "/notes/notes", encode_v1_notes(notes), 0600);

    // 7. Sprint store (S7 streams, cards with 40-hex SHAs, consumers, rows, judges)
    write_file_mode(srv + "/sprint/state.json", R"({
  "meta": { "coordinator": "emma", "held": true },
  "streams": [
    { "id": "v2-cutover", "repo": "robotgamedevelopers/nexus", "base_branch": "v2", "status": "active" }
  ],
  "cards": [
    {
      "id": "card-handover-tla",
      "stream_id": "v2-cutover",
      "state": "landed",
      "assigned_ai": "emma",
      "base_sha": "4c76c609ddb335520242f03306f0fbd9bcf654c7",
      "head_sha": "b428baaed191d0701aba0e2a050f306c51b49acb"
    },
    {
      "id": "card-handover-rehearsal",
      "stream_id": "v2-cutover",
      "state": "working",
      "assigned_ai": "emma",
      "base_sha": "b428baaed191d0701aba0e2a050f306c51b49acb"
    }
  ],
  "consumers": [{ "id": "emma@1", "state": "taken" }],
  "rows": [{ "id": "v2-store-v1035-migration", "state": "doing" }],
  "judges": [{ "id": "judge-1", "verdict": "PASS" }]
}
)", 0600);

    // 8. macOS Client (~/.nexus/client: config, kept-drafts.txt + lock, composers.txt + lock, ui-layer.json, prefs)
    write_file_mode(cli + "/config",
                    "server studio.local\n"
                    "nova-config /Users/person/.local/bin/nova-config\n", 0600);
    write_file_mode(cli + "/kept-drafts.lock", "", 0600);
    write_file_mode(cli + "/kept-drafts.txt", encode_v1_kept_drafts({
        {"studio.local", "retired-ai", "Unsent draft kept for an AI without an active tab\nLine 2"}
    }), 0600);
    write_file_mode(cli + "/composers.lock", "", 0600);
    write_file_mode(cli + "/composers.txt", encode_v1_composers({
        {"studio.local", "emma", "Held message waiting while Emma finishes build", "In-progress composer draft for Emma"},
        {"studio.local", "@primary", "", "Primary room draft"}
    }), 0600);
    write_file_mode(cli + "/ui-layer.json", R"({
  "transcript_style": { "scanner_motion": "linear" },
  "ui_style": { "scanner_share_percent": 66.666667 }
}
)", 0600);
    write_file_mode(cli + "/ui-layer-history.jsonl",
                    "{\"who\":\"person\",\"ai\":\"emma\",\"key\":\"transcript_style.scanner_motion\",\"to\":\"linear\"}\n",
                    0600);
    write_file_mode(cli + "/tab-order.txt", "nexus tab order 1\nrowan\nemma\njohnny\nstella\n", 0600);
    write_file_mode(cli + "/tab-layout.json",
                    "{\"version\":1,\"selected\":\"ai:emma\",\"tabs\":[[\"ai:rowan\",\"ais\",\"\"],[\"ai:emma\",\"ais\",\"\"],"
                    "[\"terminal:1\",\"terminals\",\"/tmp/emma-v2-handover\"]]}\n",
                    0600);
    write_file_mode(cli + "/selected-tab.txt", "nexus selected tab 2\nai emma\n", 0600);
    write_file_mode(cli + "/text-scale.txt", "nexus text scale 1\n2\n", 0600);
    write_file_mode(cli + "/hide-mode.txt", "nexus hide mode 1\nhide\n", 0600);
    write_file_mode(cli + "/terminals.txt", "nexus terminals 1\nterminal\nterminal /tmp/emma-v2-handover\n", 0600);
    write_file_mode(cli + "/restart.txt", "nexus restart 1\noverlay visible\n", 0600);

    // 9. Service Units (macOS launchd server + overlay login item; Linux systemd user unit)
    const std::string svc_dir = root + "/services";
    set_dir_0700(svc_dir);
    if (host == HostKind::MacOs) {
        fx.orig_server_unit =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>\n"
            "  <key>Label</key><string>com.robotgamedevelopers.nexus-server</string>\n"
            "  <key>ProgramArguments</key><array>\n"
            "    <string>" + srv + "/current/bin/nexus-server</string>\n"
            "    <string>supervise</string><string>--dir</string><string>" + srv + "</string>\n"
            "  </array>\n"
            "</dict></plist>\n";
        fx.orig_client_plist =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict>\n"
            "  <key>Label</key><string>com.robotgamedevelopers.nexus-client</string>\n"
            "  <key>LimitLoadToSessionType</key><string>Aqua</string>\n"
            "  <key>ProcessType</key><string>Interactive</string>\n"
            "  <key>Nice</key><integer>-20</integer>\n"
            "  <key>RunAtLoad</key><true/>\n"
            "  <key>ProgramArguments</key><array>\n"
            "    <string>/bin/sh</string><string>-c</string>\n"
            "    <string>exec \"$HOME/Applications/Nexus.app/Contents/MacOS/Nexus\"</string>\n"
            "  </array>\n"
            "</dict></plist>\n";
        fx.opts.v1.server_service_unit_path = svc_dir + "/com.robotgamedevelopers.nexus-server.plist";
        fx.opts.v1.macos_client_plist_path = svc_dir + "/com.robotgamedevelopers.nexus-client.plist";
        write_file_mode(fx.opts.v1.server_service_unit_path, fx.orig_server_unit, 0600);
        write_file_mode(fx.opts.v1.macos_client_plist_path, fx.orig_client_plist, 0600);
    } else {
        fx.orig_server_unit =
            "[Unit]\nDescription=Nexus v1.0.39 Server Supervisor\n\n"
            "[Service]\nExecStart=" + srv + "/current/bin/nexus-server supervise --dir " + srv + "\n"
            "Restart=always\n";
        fx.opts.v1.server_service_unit_path = svc_dir + "/nexus-server.service";
        write_file_mode(fx.opts.v1.server_service_unit_path, fx.orig_server_unit, 0600);
    }

    fx.opts.v1.host = host;
    fx.opts.v1.home_dir = home;
    fx.opts.v1.v1_server_dir = srv;
    fx.opts.v1.v1_client_dir = cli;
    fx.opts.v1.clock = &rehearsal_clock();
    fx.opts.v2_root_dir = root + "/v2-root";
    fx.opts.owner = "quill";
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    fx.opts.test_faults.allow_dry_run_controller = true;
    fx.opts.test_faults.skip_v2_boot_target_check = true;  // The synthetic service controller has no installed boot tree.
#endif
    return fx;
}

// The whole tree under root, path -> bytes: the before/after of a refused cutover.
std::map<std::string, std::string> tree_bytes(const std::string& root) {
    std::map<std::string, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(root)) {
        const std::string rel = fs::relative(e.path(), root).generic_string();
        if (e.is_directory()) {
            out[rel + "/"] = "";
            continue;
        }
        std::ifstream in(e.path(), std::ios::binary);
        out[rel] = std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    return out;
}

bool refused_for_build(const Status& st) {
    return st.code == StatusCode::Refused &&
           st.message.find("NEXUS_ENABLE_CUTOVER") != std::string::npos;
}

// Roadmap row 5.5 (audit M14): the migration's time is its one injected clock, the wall clock when none is given,
// never a constant. Run against the shipped library (--refused) as well as the test one.
void check_migration_clock(const std::string& root) {
    const V1LoadPaths none;
    CHECK(none.clock == nullptr);
    CHECK(dynamic_cast<const nexus::app::bus::SystemClock*>(&migration_clock(none)) != nullptr);

    auto fx = build_realistic_v1039_tree(root, HostKind::MacOs);
    // The fixture's credits book holds johnny-codex until 1796700000 s: held before then, dropped after.
    nexus::app::bus::ManualClock before_reset(1'796'600'000'000ull);
    nexus::app::bus::ManualClock after_reset(1'796'800'000'000ull);
    fx.opts.v1.clock = &before_reset;
    CHECK(&migration_clock(fx.opts.v1) == &before_reset);
    V1World held;
    CHECK(load_v1_world(fx.opts.v1, held).ok());
    CHECK(held.now_ms == 1'796'600'000'000ull);
    CHECK(held.credits.size() == 1 && held.credits[0].account == "johnny-codex");

    fx.opts.v1.clock = &after_reset;
    V1World reset;
    CHECK(load_v1_world(fx.opts.v1, reset).ok());
    CHECK(reset.now_ms == 1'796'800'000'000ull);
    CHECK(reset.credits.empty());
    std::printf("[PASS] migration clock: injected, the wall clock by default, no constant time\n");
}

#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
// Everything below drives the cutover with the test fault seam (handover_test_seam.h), which only the test library
// carries: the --refused build against the shipped library compiles none of it.

// Even with cutover enabled, a host that never cut over has nothing to roll back.
void check_rollback_refused_without_cutover(const std::string& root, HostKind host) {
    auto fx = build_realistic_v1039_tree(root, host);
    DryRunServiceController ctrl;
    fx.opts.service_controller = &ctrl;
    const auto before = tree_bytes(root);
    HandoverEngine eng;
    const Status st = eng.rollback_to_v1(fx.opts, "rollback on a host that never cut over");
    CHECK(st.code == StatusCode::Refused);
    CHECK(st.message.find("nothing to roll back") != std::string::npos);
    CHECK(ctrl.activate_calls() == 0 && ctrl.restore_calls() == 0);
    CHECK(eng.phase() == HandoverPhase::V1Running);
    CHECK(tree_bytes(root) == before);
}


void check_cutover_c1_preserves_installed_core(const std::string& root, HostKind host) {
    auto read_all = [](const std::string& path) -> std::string {
        std::ifstream in(path, std::ios::binary);
        CHECK(static_cast<bool>(in));
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };

    // 1. Pre-installed v2 core under <v2_root>/core must survive cutover intact (Cutover C1).
    {
        const std::string case_root = root + "/c1_preserve_" + (host == HostKind::MacOs ? "mac" : "linux");
        SyntheticFixture fx = build_realistic_v1039_tree(case_root, host);
        const std::string l3_dir = fx.opts.v2_root_dir + "/core";
        const std::string build_id = "0123456789abcdef";
#if defined(_WIN32)
        const std::string boot_bin = l3_dir + "/boot.exe";
        const std::string core_bin = l3_dir + "/cores/" + build_id + "/core.exe";
#else
        const std::string boot_bin = l3_dir + "/boot";
        const std::string core_bin = l3_dir + "/cores/" + build_id + "/core";
#endif
        const std::string current_link = l3_dir + "/current";
        const std::string app_mod = l3_dir + "/apps/current/application.so";
        write_file_mode(boot_bin, "BOOT-BINARY-BYTES-V2", 0755);
        write_file_mode(core_bin, "CORE-BINARY-BYTES-V2", 0755);
        write_file_mode(current_link, build_id + "\n", 0644);
        write_file_mode(app_mod, "APP-MODULE-BYTES-V2", 0644);

        fx.opts.v2_boot_executable = boot_bin;
        fx.opts.test_faults.skip_v2_boot_target_check = false;

        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        fx.opts.test_faults.allow_dry_run_controller = true;

        HandoverEngine eng;
        const HandoverReport rep = eng.execute_cutover(
            fx.opts,
            [](const std::string&, std::string&) { return true; });
        CHECK(rep.status.ok());
        CHECK(rep.phase == HandoverPhase::V2Committed);
        CHECK(fs::is_regular_file(boot_bin));
        CHECK(fs::is_regular_file(core_bin));
        CHECK(fs::is_regular_file(current_link));
        CHECK(fs::is_regular_file(app_mod));
        CHECK(read_all(boot_bin) == "BOOT-BINARY-BYTES-V2");
        CHECK(read_all(core_bin) == "CORE-BINARY-BYTES-V2");
        CHECK(read_all(current_link) == build_id + "\n");
        CHECK(read_all(app_mod) == "APP-MODULE-BYTES-V2");
        const std::string live_unit = read_all(fx.opts.v1.server_service_unit_path);
        CHECK(live_unit.find(boot_bin) != std::string::npos);
        CHECK(live_unit.find(l3_dir) != std::string::npos);
    }

    // 2. With the boot-target check on (it is never off outside tests), missing installed core is refused before touching v1 units.
    {
        const std::string case_root = root + "/c1_missing_" + (host == HostKind::MacOs ? "mac" : "linux");
        SyntheticFixture fx = build_realistic_v1039_tree(case_root, host);
        const std::string l3_dir = fx.opts.v2_root_dir + "/core";
        const std::string boot_bin = l3_dir + "/boot";
        write_file_mode(boot_bin, "BOOT-BINARY-BYTES-V2", 0755);
        // Intentionally omit <l3_dir>/current and cores/<id>/core.
        fx.opts.v2_boot_executable = boot_bin;
        fx.opts.test_faults.skip_v2_boot_target_check = false;

        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        fx.opts.test_faults.allow_dry_run_controller = true;

        HandoverEngine eng;
        const HandoverReport rep = eng.execute_cutover(
            fx.opts,
            [](const std::string&, std::string&) { return true; });
        CHECK(!rep.status.ok());
        CHECK(rep.status.code == StatusCode::Refused);
        CHECK(ctrl.activate_calls() == 0);
        CHECK(read_all(fx.opts.v1.server_service_unit_path) == fx.orig_server_unit);
    }
}

class FailOnceRestoreController final : public ServiceController {
public:
    Status activate_v2(const HandoverOptions&, std::vector<std::string>&) override { return Status::Ok(); }
    Status restore_v1(const HandoverOptions&, std::vector<std::string>& actions) override {
        ++restore_calls_;
        actions.push_back("restore_v1_attempt_" + std::to_string(restore_calls_));
        if (restore_calls_ == 1) {
            return Status::IoError("transient service manager failure on restore_v1");
        }
        return Status::Ok();
    }
    int restore_calls() const noexcept { return restore_calls_; }

private:
    int restore_calls_ = 0;
};

void check_rollback_staged_and_retry_h4(const std::string& root) {
    auto read_all = [](const std::string& path, std::string& out) -> bool {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return true;
    };
    // 1. Staged marker is accepted by rollback_to_v1 and transitions to rolled_back.
    {
        auto fx = build_realistic_v1039_tree(root + "_staged", HostKind::MacOs);
        fs::create_directories(fx.opts.v2_root_dir);
        {
            std::ofstream mk(fx.opts.v2_root_dir + "/cutover.marker", std::ios::binary);
            mk << "staged\n";
        }
        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        fx.opts.test_faults.allow_dry_run_controller = true;
        HandoverEngine eng;
        CHECK(eng.rollback_to_v1(fx.opts, "rollback from staged").ok());
        CHECK(ctrl.restore_calls() == 1);
        CHECK(eng.phase() == HandoverPhase::RolledBackToV1);
        std::string marker;
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker", marker));
        CHECK(marker == "rolled_back\n");
        // Second rollback after rolled_back is refused.
        CHECK(eng.rollback_to_v1(fx.opts, "duplicate rollback").code == StatusCode::Refused);
    }

    // 2. Failed restore_v1 MUST NOT mark rolled_back so retry succeeds cleanly (t-v2-cutover-h4).
    {
        auto fx = build_realistic_v1039_tree(root + "_retry", HostKind::Linux);
        fs::create_directories(fx.opts.v2_root_dir);
        {
            std::ofstream mk(fx.opts.v2_root_dir + "/cutover.marker", std::ios::binary);
            mk << "committed\n";
        }
        FailOnceRestoreController ctrl;
        fx.opts.service_controller = &ctrl;
        HandoverEngine eng;
        Status s1 = eng.rollback_to_v1(fx.opts, "first attempt fails restore");
        CHECK(!s1.ok());
        CHECK(ctrl.restore_calls() == 1);
        CHECK(eng.phase() == HandoverPhase::L9Rescue);
        std::string marker_after_fail;
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker", marker_after_fail));
        CHECK(marker_after_fail == "committed\n");

        // Retry succeeds now that service manager recovers.
        Status s2 = eng.rollback_to_v1(fx.opts, "retry after transient failure");
        CHECK(s2.ok());
        CHECK(ctrl.restore_calls() == 2);
        CHECK(eng.phase() == HandoverPhase::RolledBackToV1);
        std::string marker_after_ok;
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker", marker_after_ok));
        CHECK(marker_after_ok == "rolled_back\n");
    }
}

#if !defined(_WIN32)
// Row 3.8 (JOBS-1): after the L3 commit the cutover removes v2.fenced and writes cutover.marker "committed\n", and is
// reported Ok only when both landed. A double activates v2 and plants a non-empty directory where the next of those
// writes goes (the marker's temporary path, or the fence itself), which core::platform::durable_replace and
// fs::remove refuse. The cutover then fails stop; the boot's recover_interrupted rolls back. With clear_on_restore the
// fault is one-shot: restore_v1, which that rollback calls before it writes rolled_back, takes the blocker away (and
// puts the fence file back).
class CommitBlockingController final : public ServiceController {
public:
    CommitBlockingController(bool fence, bool clear_on_restore) : fence_(fence), clear_(clear_on_restore) {}
    Status activate_v2(const HandoverOptions& opts, std::vector<std::string>&) override {
        std::error_code ec;
        if (fence_) fs::remove(opts.v2_root_dir + "/v2.fenced", ec);
        fs::create_directories(blocker(opts) + "/keep", ec);
        planted = !ec;
        return Status::Ok();
    }
    Status restore_v1(const HandoverOptions& opts, std::vector<std::string>&) override {
        ++restore_calls;
        if (clear_) {
            std::error_code ec;
            fs::remove_all(blocker(opts), ec);
            if (fence_) write_file_mode(opts.v2_root_dir + "/v2.fenced", "restored by the test double\n");
        }
        return Status::Ok();
    }
    bool planted = false;
    int restore_calls = 0;

private:
    std::string blocker(const HandoverOptions& opts) const {
        return opts.v2_root_dir + (fence_ ? "/v2.fenced" : "/cutover.marker.tmp");
    }
    bool fence_;
    bool clear_;
};

void check_commit_reported_only_with_committed_marker(const std::string& root) {
    auto read_all = [](const std::string& path) -> std::string {
        std::ifstream in(path, std::ios::binary);
        if (!in) return "(absent)";
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    const auto healthy = [](const std::string&, std::string&) { return true; };

    // 1. The "committed" marker write fails: the failure is reported by name and the cutover fails stop, never
    //    committed: the marker on disk still says "probation", nothing is rolled back in place, and neither v1 nor v2
    //    takes a live write. The boot after it (a fresh engine) rolls back to v1.
    {
        auto fx = build_realistic_v1039_tree(root + "_marker_once", HostKind::Linux);
        CommitBlockingController ctrl(/*fence=*/false, /*clear_on_restore=*/true);
        fx.opts.service_controller = &ctrl;
        HandoverEngine eng;
        const HandoverReport rep = eng.execute_cutover(fx.opts, healthy);
        CHECK(ctrl.planted);
        CHECK(!rep.status.ok());
        CHECK(rep.status.message.find("cutover.marker") != std::string::npos);
        CHECK(rep.phase == HandoverPhase::CutoverProbation && rep.marker == CutoverMarker::Probation);
        CHECK(ctrl.restore_calls == 0);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "probation\n");
        CHECK(!eng.accept_v2_live_write(fx.opts.v2_root_dir).ok());
        CHECK(!eng.accept_v1_live_write().ok());
        HandoverEngine booted;
        const HandoverReport rec = booted.recover_interrupted(fx.opts);
        CHECK(rec.phase == HandoverPhase::RolledBackToV1 && rec.v2_fenced);
        CHECK(ctrl.restore_calls == 1);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "rolled_back\n");
        CHECK(fs::exists(fx.opts.v2_root_dir + "/v2.fenced"));
        // L3 was committed to v2 before the stop: the rollback steps last_good back to v1 and shuns v2 (never a
        // shunned v2 left as last_good).
        nexus::core::record::CoreRecord l3;
        CHECK(nexus::core::record::load(fx.opts.v2_root_dir + "/core", l3).ok());
        CHECK(l3.last_good.id == fx.opts.v1_build_id);
        CHECK(nexus::core::record::is_shunned(l3, fx.opts.v2_build_id));
        CHECK(booted.l3_last_good() == "v1");
    }

    // 2. The marker stays unwritable through the first boot too: that boot cannot write rolled_back and ends in L9
    //    Rescue with "probation" still on disk; the boot after the blocker is gone rolls back to v1. Never committed.
    {
        auto fx = build_realistic_v1039_tree(root + "_marker_stuck", HostKind::Linux);
        CommitBlockingController ctrl(/*fence=*/false, /*clear_on_restore=*/false);
        fx.opts.service_controller = &ctrl;
        HandoverEngine eng;
        const HandoverReport rep = eng.execute_cutover(fx.opts, healthy);
        CHECK(ctrl.planted);
        CHECK(!rep.status.ok());
        CHECK(rep.status.message.find("cutover.marker") != std::string::npos);
        CHECK(rep.phase == HandoverPhase::CutoverProbation);
        HandoverEngine first_boot;
        const HandoverReport rec1 = first_boot.recover_interrupted(fx.opts);
        CHECK(rec1.phase != HandoverPhase::V2Committed && rec1.v2_fenced);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "probation\n");
        std::error_code ec;
        fs::remove_all(fx.opts.v2_root_dir + "/cutover.marker.tmp", ec);
        HandoverEngine second_boot;
        const HandoverReport rec2 = second_boot.recover_interrupted(fx.opts);
        CHECK(rec2.phase == HandoverPhase::RolledBackToV1 && rec2.v2_fenced);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "rolled_back\n");
    }

    // 3. v2.fenced cannot be removed: reported by name, failed stop before any marker says committed (a cutover told
    //    Ok with the fence still on disk would refuse every v2 write); the boot rolls back.
    {
        auto fx = build_realistic_v1039_tree(root + "_fence", HostKind::Linux);
        CommitBlockingController ctrl(/*fence=*/true, /*clear_on_restore=*/true);
        fx.opts.service_controller = &ctrl;
        HandoverEngine eng;
        const HandoverReport rep = eng.execute_cutover(fx.opts, healthy);
        CHECK(ctrl.planted);
        CHECK(!rep.status.ok());
        CHECK(rep.status.message.find("v2.fenced") != std::string::npos);
        CHECK(rep.phase == HandoverPhase::CutoverProbation && rep.v2_fenced);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "probation\n");
        HandoverEngine booted;
        const HandoverReport rec = booted.recover_interrupted(fx.opts);
        CHECK(rec.phase == HandoverPhase::RolledBackToV1 && rec.v2_fenced);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "rolled_back\n");
    }

    // 6. The marker's rename lands but its directory sync fails (the v2 root made writable but unreadable after the
    //    fence comes off, so the sync's open of the directory fails): "committed" is on disk, not known durable.
    //    Reported uncertain, never "not written" and never Ok; the engine stops in probation, and the boot reads
    //    "committed" and keeps v2.
    //    Root ignores the mode: this check needs an unprivileged user, as CI and the benches run it.
    {
        CHECK(::geteuid() != 0);
        auto fx = build_realistic_v1039_tree(root + "_uncertain", HostKind::Linux);
        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        // Planted at the "unfence" step, after the L3 commit (whose own saves sync the v2 root) and before the marker.
        class UnreadableAtUnfence final : public HandoverObserver {
        public:
            explicit UnreadableAtUnfence(std::string dir) : dir_(std::move(dir)) {}
            void on_step(std::string_view op, std::string_view) override {
                if (op != "unfence") return;
                std::error_code ec;
                fs::permissions(dir_, fs::perms::owner_write | fs::perms::owner_exec, fs::perm_options::replace, ec);
                planted = !ec;
            }
            bool planted = false;

        private:
            std::string dir_;
        } plant(fx.opts.v2_root_dir);
        HandoverEngine eng(&plant);
        const HandoverReport rep = eng.execute_cutover(fx.opts, healthy);
        CHECK(plant.planted);
        std::error_code ec;
        fs::permissions(fx.opts.v2_root_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
        CHECK(rep.status.code == StatusCode::Uncertain);
        CHECK(rep.status.message.find("cutover.marker") != std::string::npos);
        CHECK(rep.phase == HandoverPhase::CutoverProbation && rep.marker == CutoverMarker::Committed);
        CHECK(!eng.accept_v2_live_write(fx.opts.v2_root_dir).ok());
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "committed\n");
        HandoverEngine booted;
        const HandoverReport rec = booted.recover_interrupted(fx.opts);
        CHECK(rec.phase == HandoverPhase::V2Committed && !rec.v2_fenced);
        CHECK(booted.accept_v2_live_write(fx.opts.v2_root_dir).ok());
    }

    // 4. A committed cutover: the marker says so, the fence is gone, and a boot (a fresh engine) keeps v2 and takes
    //    its writes. 5. A fence put back on disk later (a rollback that could not finish) keeps v2 fenced on boot.
    {
        auto fx = build_realistic_v1039_tree(root + "_committed", HostKind::Linux);
        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        HandoverEngine eng;
        const HandoverReport rep = eng.execute_cutover(fx.opts, healthy);
        CHECK(rep.status.ok() && rep.phase == HandoverPhase::V2Committed && !rep.v2_fenced);
        CHECK(read_all(fx.opts.v2_root_dir + "/cutover.marker") == "committed\n");
        CHECK(!fs::exists(fx.opts.v2_root_dir + "/v2.fenced"));
        CHECK(eng.accept_v2_live_write(fx.opts.v2_root_dir).ok());
        HandoverEngine booted;
        const HandoverReport rec = booted.recover_interrupted(fx.opts);
        CHECK(rec.status.ok() && rec.phase == HandoverPhase::V2Committed && !rec.v2_fenced);
        CHECK(booted.l3_last_good() == "v2" && booted.l3_probation() == "none");
        CHECK(booted.accept_v2_live_write(fx.opts.v2_root_dir).ok());

        write_file_mode(fx.opts.v2_root_dir + "/v2.fenced", "a rollback that did not finish\n");
        HandoverEngine fenced;
        const HandoverReport rec2 = fenced.recover_interrupted(fx.opts);
        CHECK(rec2.phase == HandoverPhase::V2Committed && rec2.v2_fenced);
        CHECK(!fenced.accept_v2_live_write(fx.opts.v2_root_dir).ok());
    }
    std::printf("[PASS] cutover is reported Ok only with cutover.marker \"committed\" and v2.fenced gone (row 3.8)\n");
}
#endif  // The planted blockers rely on POSIX durable_replace refusing a non-empty directory at its temporary path.

// recover_interrupted refuses a DryRunServiceController unless the test seam allows one, as execute_cutover and
// rollback_to_v1 do: before any marker, record or unit is touched (#2254 cold read).
void check_recover_refuses_dry_run_controller(const std::string& root) {
    for (const std::string_view marker : {"staged\n", "probation\n"}) {
        auto fx = build_realistic_v1039_tree(root, HostKind::Linux);
        fs::create_directories(fx.opts.v2_root_dir);
        write_file_mode(fx.opts.v2_root_dir + "/cutover.marker", marker);
        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        fx.opts.test_faults.allow_dry_run_controller = false;
        const auto before = tree_bytes(root);
        HandoverEngine eng;
        const HandoverReport rep = eng.recover_interrupted(fx.opts);
        CHECK(rep.status.code == StatusCode::Refused);
        CHECK(rep.status.message.find("DryRunServiceController") != std::string::npos);
        CHECK(rep.service_actions.empty());
        CHECK(ctrl.activate_calls() == 0 && ctrl.restore_calls() == 0);
        CHECK(eng.phase() == HandoverPhase::V1Running);
        CHECK(eng.cutover_marker() == CutoverMarker::Absent);
        CHECK(tree_bytes(root) == before);

        // With the seam's permission the same recovery runs and restores v1 through the stand-in.
        fx.opts.test_faults.allow_dry_run_controller = true;
        const HandoverReport allowed = eng.recover_interrupted(fx.opts);
        CHECK(allowed.status.ok());
        CHECK(allowed.phase == HandoverPhase::RolledBackToV1);
    }
    std::printf("[PASS] recover_interrupted refuses a DryRunServiceController\n");
}

void run_unit_tests() {
#if !defined(_WIN32)
    ScopedTempDir commit_dir("unit_commit_marker");
    check_commit_reported_only_with_committed_marker(commit_dir.str());
#endif
    {
        ScopedTempDir recover_dir("unit_recover_dry_ctrl");
        check_recover_refuses_dry_run_controller(recover_dir.str());
    }
    {
        ScopedTempDir clock_dir("unit_clock");
        check_migration_clock(clock_dir.str());
    }
    ScopedTempDir rb_dir("unit_rollback_fixture");
    check_rollback_refused_without_cutover(rb_dir.str(), HostKind::MacOs);
    ScopedTempDir c1_dir("unit_cutover_c1");
    check_cutover_c1_preserves_installed_core(c1_dir.str(), HostKind::MacOs);
    check_cutover_c1_preserves_installed_core(c1_dir.str(), HostKind::Linux);
    ScopedTempDir h4_dir("unit_rollback_h4_fixture");
    check_rollback_staged_and_retry_h4(h4_dir.str());
    // 1. Round-trip v1 store tags 0xA1..0xAE + log replay + torn tail
    ScopedTempDir base_dir("unit_fixture");
    const std::string base = base_dir.str();
    auto fx = build_realistic_v1039_tree(base, HostKind::MacOs);

    V1World world;
    Status st = load_v1_world(fx.opts.v1, world);
    if (!st.ok()) {
        std::fprintf(stderr, "load_v1_world error: %s\n", st.message.c_str());
    }
    CHECK(st.ok());
    CHECK(world.registry.accounts.size() == 4);
    CHECK(world.registry.ais.size() == 4);
    CHECK(world.registry.credentials_present);
    CHECK(world.credits.size() == 1 && world.credits[0].account == "johnny-codex");
    CHECK(world.house_records.size() == 2); // torn 3rd line dropped cleanly
    CHECK(world.store.sessions.size() == 4);
    CHECK(world.store.cut_tail_bytes == 5);
    CHECK(world.store.replayed_records == 1);
    CHECK(world.store.sessions.at(1).driver.ended_work.size() == 1);
    CHECK(world.store.sessions.at(1).driver.session_account == std::optional<std::string>("emma-agy"));
    CHECK(world.store.sessions.at(2).info.archived && world.store.sessions.at(2).info.archived_ms == 1796590000000ull);
    CHECK(world.store.sessions.at(3).info.clean);
    CHECK(world.store.ownerships.size() == 2);
    CHECK(world.store.latest_presence.at("emma").duty == 1);
    CHECK(world.store.latest_presence.at("johnny").duty == 2);
    CHECK(world.store.client_counters.at("macos-window-studio") == 20);
    CHECK(world.notes.wakes.size() == 2 && world.notes.wakes[1].every_ms == 600000ull);
    CHECK(world.notes.board.size() == 2 && world.notes.board[0].files.size() == 1);
    CHECK(world.secrets.size() == 3);
    CHECK(world.ai_artifacts.size() == 4);
    CHECK(world.ai_artifacts[1].active_old_homes.size() == 1); // emma-old-1 filtered by .old-homes-done!
    CHECK(world.sprint.streams.size() == 1 && world.sprint.cards.size() == 2);
    CHECK(world.client.kept_drafts.size() == 1 && world.client.composers.size() == 2);
    CHECK(world.client.ui_layer_present && world.client.ui_layer_key_count == 2);

    // 2. Fail-closed gates on corrupt / malicious v1 inputs
    {
        // Truncated NXSN snapshot
        const std::vector<std::uint8_t> bad_snap = {'N', 'X', 'S', 'N', 1, 0, 0};
        V1StoreState tmp;
        CHECK(parse_v1_store_bytes(bad_snap, true, {}, false, tmp).code == StatusCode::Corrupt);
    }
    {
        // Bad CRC-32C in snapshot
        auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(world.store));
        snap.back() ^= 0xFFu;
        V1StoreState tmp;
        CHECK(parse_v1_store_bytes(snap, true, {}, false, tmp).code == StatusCode::Corrupt);
    }
    {
        // Mid-log corruption before uncovered whole record
        V1StoreState empty_st;
        empty_st.next_session = 1;
        auto r1 = encode_v1_log_record(1, encode_v1_record_payload(0, {}, "c1", 1));
        auto r2 = encode_v1_log_record(2, encode_v1_record_payload(0, {}, "c1", 2));
        r1[6] ^= 0x55u; // corrupt r1 CRC while r2 after it is whole!
        r1.insert(r1.end(), r2.begin(), r2.end());
        V1StoreState tmp;
        CHECK(parse_v1_store_bytes({}, false, r1, true, tmp).code == StatusCode::Corrupt);
    }
    {
        // Duplicate key in credentials.json -> refused
        std::string canon;
        CHECK(!parse_v1_credentials_json(R"({"github":"A","github":"B"})", canon).ok());
    }
    {
        // Locked key in ui-layer.json -> refused
        V1ClientHomeState cli;
        CHECK(parse_v1_ui_layer(R"({"wall.bypass":true})", "", cli).code == StatusCode::Refused);
        CHECK(parse_v1_ui_layer(R"({"client_lock":false})", "", cli).code == StatusCode::Refused);
    }
    {
        // API-billed account with admin=true -> refused
        V1Registry reg;
        CHECK(parse_v1_accounts_json(R"({"version":2,"accounts":[{"name":"api1","provider":"claude","billing":"api"}]})", reg).ok());
        CHECK(parse_v1_ais_json(R"({"version":2,"ais":[{"name":"bad","admin":true,"limit":false,"accounts":["api1"]}]})", reg).ok());
        CHECK(validate_v1_registry(reg, "/Users/test").code == StatusCode::Refused);
    }
    {
        // An AI name Windows would alter or alias -> refused at the ais.json gate, naming the rule; the same name as
        // an account or instance (not an AI name) still takes only v1's identifier rule.
        for (const char* bad : {"con", "NUL", "aux.txt", "com1", "lpt0", "COM9.x", "emma."}) {
            V1Registry reg;
            CHECK(parse_v1_accounts_json(R"({"version":2,"accounts":[{"name":"acct","provider":"claude"}]})", reg).ok());
            CHECK(parse_v1_ais_json(std::string(R"({"version":2,"ais":[{"name":")") + bad +
                                        R"(","accounts":["acct"]}]})",
                                    reg).ok());
            const Status st = validate_v1_registry(reg, "/Users/test");
            CHECK(st.code == StatusCode::Refused);
            CHECK(st.message.find("invalid AI name") != std::string::npos);
            CHECK(st.message.find("Windows") != std::string::npos);
            CHECK(!is_v1_ai_name(bad));
        }
        for (const char* good : {"emma", "rowan", "console", "com10", "e.mma"}) CHECK(is_v1_ai_name(good));
        CHECK(is_v1_name("con"));
    }
    {
        // Account collisions under case / '.' / '-' / '_' folding (matching canonical_vault_secret_name
        // and case-insensitive filesystems) are refused, naming both accounts.
        for (const auto& [first_acc, second_acc] :
             std::initializer_list<std::pair<const char*, const char*>>{{"Main", "main"},
                                                                        {"work.1", "work-1"},
                                                                        {"work-1", "work_1"},
                                                                        {"work_1", "WORK.1"}}) {
            V1Registry reg;
            const std::string acc_json = std::string(R"({"version":2,"accounts":[{"name":")") + first_acc +
                                         R"(","provider":"claude"},{"name":")" + second_acc +
                                         R"(","provider":"claude"}]})";
            const std::string ais_json =
                std::string(R"({"version":2,"ais":[{"name":"emma","accounts":[")") + first_acc + R"("]}]})";
            CHECK(parse_v1_accounts_json(acc_json, reg).ok());
            CHECK(parse_v1_ais_json(ais_json, reg).ok());
            const Status st = validate_v1_registry(reg, "/Users/test");
            CHECK(st.code == StatusCode::Refused);
            CHECK(st.message.find(first_acc) != std::string::npos);
            CHECK(st.message.find(second_acc) != std::string::npos);
            CHECK(st.message.find("collides with") != std::string::npos);
        }
        V1Registry distinct_reg;
        CHECK(parse_v1_accounts_json(
                  R"({"version":2,"accounts":[{"name":"work.1","provider":"claude"},{"name":"work-2","provider":"claude"}]})",
                  distinct_reg)
                  .ok());
        CHECK(parse_v1_ais_json(R"({"version":2,"ais":[{"name":"emma","accounts":["work.1","work-2"]}]})", distinct_reg)
                  .ok());
        CHECK(validate_v1_registry(distinct_reg, "/Users/test").ok());
        CHECK(canonical_vault_secret_name("work.1", "verified-claude.json") ==
              canonical_vault_secret_name("WORK-1", "verified_claude.json"));
        const std::string long_acc(90, 'a');
        const std::string long_what(60, 'b');
        const std::string trunc_key = canonical_vault_secret_name(long_acc, long_what);
        CHECK(trunc_key.size() == 120);
        CHECK(trunc_key == canonical_vault_secret_name(long_acc, long_what + "extra"));

        // Pairwise (account, what) vault key collisions:
        // - Cross-boundary split ("a", "b-token") vs ("a-b", "token") -> ACCT_A_B_TOKEN
        // - Same-account file fold ("acct", "oauth-token") vs ("acct", "oauth_token") -> ACCT_ACCT_OAUTH_TOKEN
        // - 120-char truncation clash -> refused naming both paths without leaking secret values!
        {
            const auto make_sec = [](std::string acc, std::string what, std::string path, std::string_view val) {
                V1SecretFile sf;
                sf.account = std::move(acc);
                sf.what = std::move(what);
                sf.full_path = std::move(path);
                sf.value.assign(val.begin(), val.end());
                return sf;
            };

            std::vector<V1SecretFile> cross_pair;
            cross_pair.push_back(make_sec("a", "b-token", "/v1/accounts/a/b-token", "SEC1"));
            cross_pair.push_back(make_sec("a-b", "token", "/v1/accounts/a-b/token", "SEC2"));
            const Status cs1 = check_vault_secret_names_distinct(cross_pair);
            CHECK(cs1.code == StatusCode::Refused);
            CHECK(cs1.message.find("accounts/a/b-token") != std::string::npos);
            CHECK(cs1.message.find("accounts/a-b/token") != std::string::npos);
            CHECK(cs1.message.find("SEC1") == std::string::npos && cs1.message.find("SEC2") == std::string::npos);

            std::vector<V1SecretFile> same_acct_pair;
            same_acct_pair.push_back(make_sec("acct", "oauth-token", "/v1/accounts/acct/oauth-token", "A"));
            same_acct_pair.push_back(make_sec("acct", "oauth_token", "/v1/accounts/acct/oauth_token", "B"));
            const Status cs2 = check_vault_secret_names_distinct(same_acct_pair);
            CHECK(cs2.code == StatusCode::Refused);
            CHECK(cs2.message.find("accounts/acct/oauth-token") != std::string::npos);
            CHECK(cs2.message.find("accounts/acct/oauth_token") != std::string::npos);

            std::vector<V1SecretFile> trunc_pair;
            trunc_pair.push_back(make_sec(long_acc, long_what + "1", "/v1/1", "X"));
            trunc_pair.push_back(make_sec(long_acc, long_what + "2", "/v1/2", "Y"));
            const Status cs3 = check_vault_secret_names_distinct(trunc_pair);
            CHECK(cs3.code == StatusCode::Refused);

            std::vector<V1SecretFile> ok_pair;
            ok_pair.push_back(make_sec("acct-1", "oauth-token", "/v1/accounts/acct-1/oauth-token", "A"));
            ok_pair.push_back(make_sec("acct-2", "oauth-token", "/v1/accounts/acct-2/oauth-token", "B"));
            CHECK(check_vault_secret_names_distinct(ok_pair).ok());
        }
    }
    {
        // Non-40-hex SHA in sprint card -> corrupt
        V1SprintState sp;
        CHECK(parse_v1_sprint_bundle_json(
                  R"({"cards":[{"id":"c1","stream_id":"s1","state":"landed","head_sha":"1234"}]})", sp).code ==
              StatusCode::Corrupt);
    }
#if !defined(_WIN32)
    {
        // Exclusive flock held on v1 store or kept-drafts.lock -> Busy!
        const int fd = ::open((fx.opts.v1.v1_client_dir + "/kept-drafts.lock").c_str(), O_RDWR);
        CHECK(fd >= 0);
        CHECK(::flock(fd, LOCK_EX | LOCK_NB) == 0);
        V1World busy_world;
        CHECK(load_v1_world(fx.opts.v1, busy_world).code == StatusCode::Busy);
        (void)::flock(fd, LOCK_UN);
        ::close(fd);
    }
    {
        // Symlink inside accounts/ -> Refused!
        const std::string sym = fx.opts.v1.v1_server_dir + "/accounts/person-claude/evil_link";
        CHECK(::symlink("/etc/passwd", sym.c_str()) == 0);
        V1World sym_world;
        CHECK(load_v1_world(fx.opts.v1, sym_world).code == StatusCode::Refused);
        fs::remove(sym);
    }
#endif
#if !defined(_WIN32)
    {
        // Real OS advisory flock contention on <server_home>/.cutover.lock and <client_home>/kept-drafts.lock
        // MUST cause execute_cutover to refuse with StatusCode::Busy while leaving live unit untouched!
        for (const std::string& lock_path : {
                 fx.opts.v1.v1_server_dir + "/.cutover.lock",
                 fx.opts.v1.v1_client_dir + "/kept-drafts.lock"}) {
            bool u_exists = false;
            std::uint64_t u_sz_before = 0, u_ino_before = 0;
            std::int64_t u_mt_before = 0;
            std::string u_sha_before;
            CHECK(stat_v1_regular_nofollow(fx.opts.v1.server_service_unit_path, u_exists,
                                           u_sz_before, u_mt_before, u_ino_before, u_sha_before).ok() && u_exists);

            AdvisoryFileLock held_lock;
            CHECK(AdvisoryFileLock::try_acquire_exclusive(lock_path, held_lock).ok());
            HandoverEngine contended_engine;
            const HandoverReport busy_rep = contended_engine.execute_cutover(
                fx.opts, [](const std::string&, std::string&) { return true; });
            CHECK(busy_rep.status.code == StatusCode::Busy);
            CHECK(busy_rep.service_owner == ServiceOwner::V1);
            held_lock.release();

            std::uint64_t u_sz_after = 0, u_ino_after = 0;
            std::int64_t u_mt_after = 0;
            std::string u_sha_after;
            CHECK(stat_v1_regular_nofollow(fx.opts.v1.server_service_unit_path, u_exists,
                                           u_sz_after, u_mt_after, u_ino_after, u_sha_after).ok());
            CHECK(u_sz_after == u_sz_before && u_mt_after == u_mt_before &&
                  u_ino_after == u_ino_before && u_sha_after == u_sha_before);
        }
    }
    {
        // Atomic rename-over-place with IDENTICAL bytes/SHA-256 changes st_ino -> verify_v1_manifest MUST catch it!
        V1ChecksumManifest m_before;
        CHECK(capture_v1_manifest(fx.opts.v1, &world.registry, m_before).ok());
        const std::string draft_path = fx.opts.v1.v1_client_dir + "/kept-drafts.txt";
        std::ifstream din(draft_path, std::ios::binary);
        const std::string exact_bytes((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
        din.close();
        const std::string tmp_same = draft_path + ".same_content_new_inode";
        write_file_mode(tmp_same, exact_bytes, 0600);
        CHECK(::rename(tmp_same.c_str(), draft_path.c_str()) == 0);
        CHECK(!verify_v1_manifest(fx.opts.v1, &world.registry, m_before).ok());
    }
#endif
    std::printf("app_migration_unit: all v1.0.38/v1.0.39 codec, OS advisory lock & ino/mtime_ns gates passed\n");
}

void run_functional_rehearsal_for_host(HostKind host) {
    const char* host_label = (host == HostKind::MacOs) ? "macos" : "linux";
    ScopedTempDir root_dir(std::string("rehearsal_") + host_label);
    const std::string root = root_dir.str();
    auto fx = build_realistic_v1039_tree(root, host);

    V1World baseline_world;
    CHECK(load_v1_world(fx.opts.v1, baseline_world).ok());

    HandoverEngine engine;

    // Step 1: Non-destructive Dry-Run Verifier
    const HandoverReport dry = engine.dry_run(fx.opts);
    CHECK(dry.status.ok());
    CHECK(dry.dry_run);
    CHECK(dry.v1_byte_identical);
    CHECK(!fs::exists(fx.opts.v2_root_dir));
    CHECK(dry.counts.accounts == 4 && dry.counts.ais == 4 && dry.counts.sessions_total == 4);
    CHECK(dry.counts.vault_secrets == 3 && dry.counts.client_composers == 2);

    bool srv_unit_exists = false;
    std::uint64_t srv_sz_pre = 0, srv_ino_pre = 0;
    std::int64_t srv_mt_pre = 0;
    std::string srv_sha_pre;
    CHECK(stat_v1_regular_nofollow(fx.opts.v1.server_service_unit_path, srv_unit_exists,
                                   srv_sz_pre, srv_mt_pre, srv_ino_pre, srv_sha_pre).ok() && srv_unit_exists);

    // Step 2: Failed L7 Health Probe -> live unit file is NEVER modified before or during probe!
    const HandoverReport failed_cut = engine.execute_cutover(
        fx.opts, [&](const std::string&, std::string& why) {
            CHECK(engine.phase() == HandoverPhase::CutoverProbation);
            CHECK(engine.service_owner() == ServiceOwner::V1);
            CHECK(engine.has_os_quiesce_locks());
#if !defined(_WIN32)
            AdvisoryFileLock probe_srv_lock, probe_cli_lock;
            CHECK(AdvisoryFileLock::try_acquire_exclusive(
                      fx.opts.v1.v1_server_dir + "/.cutover.lock", probe_srv_lock).code == StatusCode::Busy);
            CHECK(AdvisoryFileLock::try_acquire_exclusive(
                      fx.opts.v1.v1_client_dir + "/kept-drafts.lock", probe_cli_lock).code == StatusCode::Busy);
#endif
            bool ex = false;
            std::uint64_t sz = 0, ino = 0;
            std::int64_t mt = 0;
            std::string sha;
            CHECK(stat_v1_regular_nofollow(fx.opts.v1.server_service_unit_path, ex, sz, mt, ino, sha).ok());
            CHECK(ex && sz == srv_sz_pre && mt == srv_mt_pre && ino == srv_ino_pre && sha == srv_sha_pre);
            why = "simulated v2 startup health-check failure";
            return false;
        });
    if (failed_cut.status.code != StatusCode::HealthFailed) {
        std::fprintf(stderr, "failed_cut status=%s msg=%s\n", status_code_name(failed_cut.status.code), failed_cut.status.message.c_str());
    }
    CHECK(failed_cut.status.code == StatusCode::HealthFailed);
    CHECK(failed_cut.phase == HandoverPhase::RolledBackToV1);
    CHECK(failed_cut.active_engine == ActiveEngine::V1);
    CHECK(failed_cut.service_owner == ServiceOwner::V1);
    CHECK(failed_cut.v2_fenced);
    CHECK(failed_cut.v1_byte_identical);
    CHECK(engine.v2_shunned());

    // Split-brain write fence check: v2 refuses writes, v1 accepts writes!
    CHECK(!engine.accept_v2_live_write(fx.opts.v2_root_dir).ok());
    CHECK(engine.accept_v1_live_write().ok());

    // Live service unit files were NEVER touched during failed probe (exact same ino, mtime_ns, size & bytes)!
    {
        bool ex = false;
        std::uint64_t sz = 0, ino = 0;
        std::int64_t mt = 0;
        std::string sha;
        CHECK(stat_v1_regular_nofollow(fx.opts.v1.server_service_unit_path, ex, sz, mt, ino, sha).ok());
        CHECK(ex && sz == srv_sz_pre && mt == srv_mt_pre && ino == srv_ino_pre && sha == srv_sha_pre);
        std::ifstream su(fx.opts.v1.server_service_unit_path, std::ios::binary);
        const std::string cur_srv((std::istreambuf_iterator<char>(su)), std::istreambuf_iterator<char>());
        CHECK(cur_srv == fx.orig_server_unit);
        if (host == HostKind::MacOs) {
            std::ifstream cu(fx.opts.v1.macos_client_plist_path, std::ios::binary);
            const std::string cur_cli((std::istreambuf_iterator<char>(cu)), std::istreambuf_iterator<char>());
            CHECK(cur_cli == fx.orig_client_plist);
        }
    }

    // Step 3: Unbootable v1 + Failed v2 Health Probe -> Automatic L9 Rescue!
    fx.opts.test_faults.v1_unbootable = true;
    const HandoverReport rescue_rep = engine.execute_cutover(
        fx.opts, [](const std::string&, std::string& why) {
            why = "v2 failed and v1 fallback missing";
            return false;
        });
    CHECK(rescue_rep.phase == HandoverPhase::L9Rescue);
    CHECK(rescue_rep.active_engine == ActiveEngine::Rescue);
    CHECK(rescue_rep.service_owner == ServiceOwner::Rescue);
    CHECK(!rescue_rep.rescue_banner.empty());
    CHECK(!engine.accept_v1_live_write().ok());
    CHECK(!engine.accept_v2_live_write(fx.opts.v2_root_dir).ok());

    // Step 4: Restore v1 bootability, execute clean v1 -> v2 Cutover + Cold-Disk Parity Verification!
    fx.opts = build_realistic_v1039_tree(root + "_commit", host).opts;
    V1World expected_commit_world;
    CHECK(load_v1_world(fx.opts.v1, expected_commit_world).ok());

    HandoverEngine clean_engine;
    const HandoverReport committed = clean_engine.execute_cutover(
        fx.opts, [&](const std::string& v2_dir, std::string& why) {
            if (!fs::exists(v2_dir + "/store/snapshot")) {
                why = "missing SNA2 snapshot";
                return false;
            }
            return true;
        });
    CHECK(committed.status.ok());
    CHECK(committed.phase == HandoverPhase::V2Committed);
    CHECK(committed.active_engine == ActiveEngine::V2);
    CHECK(committed.service_owner == ServiceOwner::V2);
    CHECK(!committed.v2_fenced);
    CHECK(committed.v1_byte_identical);

    // Zero split-brain writes after cutover: v1 refuses writes, v2 accepts writes!
    CHECK(!clean_engine.accept_v1_live_write().ok());
    CHECK(clean_engine.accept_v2_live_write(fx.opts.v2_root_dir).ok());

    // Verify 100% cold-disk parity across A2 Store, A3 PQ Vault, A9 Durable Bus, and L3 CoreRecord!
    const Status parity = HandoverEngine::verify_v2_parity(expected_commit_world, fx.opts);
    if (!parity.ok()) {
        std::fprintf(stderr, "verify_v2_parity failed (%s): %s\n", host_label, parity.message.c_str());
    }
    CHECK(parity.ok());
    check_vault_keys_wrapped(fx.opts.v2_root_dir, fx.opts.v2_root_dir + "-vault-wrap");
    // The vault is verified even when v1 had no secret: a seat key gone from the staged vault fails parity.
    {
        V1World no_secrets = expected_commit_world;
        no_secrets.secrets.clear();
        CHECK(HandoverEngine::verify_v2_parity(no_secrets, fx.opts).ok());
        const std::string key = fx.opts.v2_root_dir + "/vault/keys/server.nxkey";
        fs::rename(key, key + ".aside");
        CHECK(!HandoverEngine::verify_v2_parity(no_secrets, fx.opts).ok());
        fs::rename(key + ".aside", key);
        CHECK(HandoverEngine::verify_v2_parity(no_secrets, fx.opts).ok());
        // Once the configured mas_owner's seat holds a _MAS key, the handover opens the vault as the server does, with
        // that owner; told of no mas_owner it is refused.
        {
            namespace nv = nexus::app::vault;
            nv::VaultStore v(fx.opts.v2_root_dir + "/vault",
                             std::make_shared<nv::FileWrapKeyStore>(fx.opts.v2_root_dir + "-vault-wrap"), "quill");
            nv::PqIdentity id;
            CHECK(v.load().ok() && v.load_local_identity("server", id).ok());
            CHECK(v.mint_identity_keys("server", id).ok());
        }
        CHECK(!HandoverEngine::verify_v2_parity(no_secrets, fx.opts).ok());
        HandoverOptions with_mas_owner = fx.opts;
        with_mas_owner.mas_owner = "quill";
        CHECK(HandoverEngine::verify_v2_parity(no_secrets, with_mas_owner).ok());
    }

    // Verify staged v2 service unit contents
    {
        std::ifstream su(fx.opts.v1.server_service_unit_path, std::ios::binary);
        const std::string cur_srv((std::istreambuf_iterator<char>(su)), std::istreambuf_iterator<char>());
        if (host == HostKind::MacOs) {
            CHECK(cur_srv.find("com.robotgamedevelopers.nexus-core") != std::string::npos);
            std::ifstream cu(fx.opts.v1.macos_client_plist_path, std::ios::binary);
            const std::string cur_cli((std::istreambuf_iterator<char>(cu)), std::istreambuf_iterator<char>());
            CHECK(cur_cli.find("com.robotgamedevelopers.nexus-client") != std::string::npos);
            CHECK(cur_cli.find(fx.opts.v2_window_executable) != std::string::npos);
        } else {
            CHECK(cur_srv.find("ExecStart=") != std::string::npos);
            CHECK(cur_srv.find("boot") != std::string::npos);
        }
    }

    // Step 4b (t-v2-cutover-c5): Re-running execute_cutover on an already-committed host MUST be
    // refused and MUST leave the sole v1 service-unit backup untouched byte-for-byte!
    {
        auto read_all = [](const std::string& path, std::string& out) -> bool {
            std::ifstream in(path, std::ios::binary);
            if (!in) return false;
            out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return true;
        };
        std::string srv_bak_before, cli_bak_before;
        CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-server.unit", srv_bak_before));
        if (host == HostKind::MacOs) {
            CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-client.plist", cli_bak_before));
        }
        HandoverEngine rerun_eng;
        const HandoverReport rerun = rerun_eng.execute_cutover(
            fx.opts, [](const std::string&, std::string&) { return true; });
        CHECK(!rerun.status.ok() && rerun.status.code == StatusCode::Refused);
        std::string srv_bak_after, cli_bak_after;
        CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-server.unit", srv_bak_after));
        CHECK(srv_bak_after == srv_bak_before);
        if (host == HostKind::MacOs) {
            CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-client.plist", cli_bak_after));
            CHECK(cli_bak_after == cli_bak_before);
        }

        // Also simulate an interrupted probation state (live units already swapped to v2 while
        // cutover.marker still says "probation\n"): execute_cutover MUST refuse so the swapped
        // v2 unit is never snapshotted as the v1 rollback baseline.
        {
            auto write_all = [](const std::string& path, const std::string& data) -> bool {
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                if (!out) return false;
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
                return static_cast<bool>(out);
            };
            const std::string marker_path = fx.opts.v2_root_dir + "/cutover.marker";
            for (const char* marker : {"staged\n", "unknown\n"}) {
                CHECK(write_all(marker_path, marker));
                HandoverEngine retry;
                const auto denied = retry.execute_cutover(
                    fx.opts, [](const std::string&, std::string&) { return true; });
                CHECK(denied.status.code == StatusCode::Refused);
                std::string unchanged;
                CHECK(read_all(marker_path, unchanged) && unchanged == marker);
            }
            CHECK(write_all(marker_path, "probation\n"));
            HandoverEngine prob_rerun_eng;
            const HandoverReport prob_rerun = prob_rerun_eng.execute_cutover(
                fx.opts, [](const std::string&, std::string&) { return true; });
            CHECK(!prob_rerun.status.ok() && prob_rerun.status.code == StatusCode::Refused);
            std::string srv_bak_prob, cli_bak_prob;
            CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-server.unit", srv_bak_prob));
            CHECK(srv_bak_prob == srv_bak_before);
            if (host == HostKind::MacOs) {
                CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-client.plist", cli_bak_prob));
                CHECK(cli_bak_prob == cli_bak_before);
            }
            CHECK(write_all(marker_path, "committed\n"));
        }
    }

    // Step 5: Instant manual rollback back to 1.0.39 restores v1 service units byte-for-byte!
    CHECK(clean_engine.rollback_to_v1(fx.opts, "operator requested instant rollback rehearsal").ok());
    CHECK(clean_engine.phase() == HandoverPhase::RolledBackToV1);
    CHECK(clean_engine.v2_fenced());
    CHECK(!clean_engine.accept_v2_live_write(fx.opts.v2_root_dir).ok());
    CHECK(clean_engine.accept_v1_live_write().ok());
    CHECK(verify_v1_manifest(fx.opts.v1, &expected_commit_world.registry,
                             expected_commit_world.baseline_manifest).ok());

    for (const std::string& act : committed.service_actions) {
        CHECK(act.find("kickstart") == std::string::npos);
    }

    // Step 5b (t-v2-cutover-c5): Exercise write-once service-backup preservation past the marker
    // gate (cutover.marker == "rolled_back\n"): even if the live unit differs on a later run,
    // an existing service-backup/v1-* file is NEVER overwritten.
    {
        auto read_all = [](const std::string& path, std::string& out) -> bool {
            std::ifstream in(path, std::ios::binary);
            if (!in) return false;
            out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return true;
        };
        std::string srv_bak_orig, cli_bak_orig;
        CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-server.unit", srv_bak_orig));
        if (host == HostKind::MacOs) {
            CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-client.plist", cli_bak_orig));
        }
        const std::string patched_unit = "# modified v1 unit after rollback\nExecStart=/usr/local/bin/nexus-v1 --patched\n";
        {
            std::ofstream out(fx.opts.v1.server_service_unit_path, std::ios::binary | std::ios::trunc);
            CHECK(static_cast<bool>(out));
            out.write(patched_unit.data(), static_cast<std::streamsize>(patched_unit.size()));
            CHECK(static_cast<bool>(out));
        }
        // The re-run meets a vault the first run wrapped; it is given its wrapping-key store explicitly this time.
        CHECK(fs::exists(fx.opts.v2_root_dir + "/vault/wrap.nvmeta"));
        fx.opts.vault_wrap_store =
            std::make_shared<nexus::app::vault::FileWrapKeyStore>(root + "/custom-vault-wrap");
        HandoverEngine post_rb_eng;
        const HandoverReport post_rb = post_rb_eng.execute_cutover(
            fx.opts, [](const std::string&, std::string&) { return true; });
        CHECK(post_rb.status.ok() && post_rb.phase == HandoverPhase::V2Committed);
        check_vault_keys_wrapped(fx.opts.v2_root_dir, root + "/custom-vault-wrap");
        std::string srv_bak_after, cli_bak_after;
        CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-server.unit", srv_bak_after));
        CHECK(srv_bak_after == srv_bak_orig);
        if (host == HostKind::MacOs) {
            CHECK(read_all(fx.opts.v2_root_dir + "/service-backup/v1-client.plist", cli_bak_after));
            CHECK(cli_bak_after == cli_bak_orig);
        }
    }

    // Step 6 (Required Smallest-Check Test): Concurrent writer appending to a v1 draft during execute_cutover
    // MUST cause execute_cutover to refuse cutover (ConcurrentV1Mutation), set v1_byte_identical == false,
    // and leave the live unit file on disk byte-for-byte (and inode/mtime) unchanged!
    {
        auto conc_fx = build_realistic_v1039_tree(root + "_concurrent_draft", host);
        bool pre_srv_ex = false, pre_cli_ex = false;
        std::uint64_t pre_srv_sz = 0, pre_srv_ino = 0, pre_cli_sz = 0, pre_cli_ino = 0;
        std::int64_t pre_srv_mt = 0, pre_cli_mt = 0;
        std::string pre_srv_sha, pre_cli_sha;
        CHECK(stat_v1_regular_nofollow(conc_fx.opts.v1.server_service_unit_path, pre_srv_ex,
                                       pre_srv_sz, pre_srv_mt, pre_srv_ino, pre_srv_sha).ok() && pre_srv_ex);
        if (host == HostKind::MacOs) {
            CHECK(stat_v1_regular_nofollow(conc_fx.opts.v1.macos_client_plist_path, pre_cli_ex,
                                           pre_cli_sz, pre_cli_mt, pre_cli_ino, pre_cli_sha).ok() && pre_cli_ex);
        }

        std::promise<void> cutover_in_flight;
        std::promise<void> draft_appended;
        auto in_flight_fut = cutover_in_flight.get_future();
        auto appended_fut = draft_appended.get_future();

        std::thread concurrent_writer([&]() {
            in_flight_fut.wait();
            const std::string draft_file = conc_fx.opts.v1.v1_client_dir + "/kept-drafts.txt";
            std::ofstream out(draft_file, std::ios::binary | std::ios::app);
            CHECK(static_cast<bool>(out));
            const std::string extra = "draft studio.local emma 29\nUnsent late concurrent draft!\n";
            out.write(extra.data(), static_cast<std::streamsize>(extra.size()));
            out.flush();
            out.close();
            draft_appended.set_value();
        });

        HandoverEngine conc_engine;
        const HandoverReport conc_rep = conc_engine.execute_cutover(
            conc_fx.opts, [&](const std::string&, std::string&) {
                // Verify live unit file has NOT been touched yet when health_probe runs!
                std::ifstream uin(conc_fx.opts.v1.server_service_unit_path, std::ios::binary);
                const std::string disk_unit((std::istreambuf_iterator<char>(uin)), std::istreambuf_iterator<char>());
                CHECK(disk_unit == conc_fx.orig_server_unit);
                cutover_in_flight.set_value();
                appended_fut.wait();
                return true; // v2 health probe itself passes!
            });
        concurrent_writer.join();

        CHECK(!conc_rep.status.ok());
        CHECK(conc_rep.status.code == StatusCode::ConcurrentV1Mutation);
        CHECK(conc_rep.v1_byte_identical == false);
        CHECK(conc_rep.phase == HandoverPhase::RolledBackToV1);
        CHECK(conc_rep.service_owner == ServiceOwner::V1);
        CHECK(conc_rep.v2_fenced);
        CHECK(conc_rep.service_actions.empty());
        CHECK(!conc_engine.accept_v2_live_write(conc_fx.opts.v2_root_dir).ok());

        // Assert live unit file(s) on disk are byte-for-byte, size, mtime_ns, and ino UNCHANGED!
        {
            std::ifstream su(conc_fx.opts.v1.server_service_unit_path, std::ios::binary);
            const std::string post_srv_bytes((std::istreambuf_iterator<char>(su)), std::istreambuf_iterator<char>());
            CHECK(post_srv_bytes == conc_fx.orig_server_unit);

            bool post_ex = false;
            std::uint64_t post_sz = 0, post_ino = 0;
            std::int64_t post_mt = 0;
            std::string post_sha;
            CHECK(stat_v1_regular_nofollow(conc_fx.opts.v1.server_service_unit_path, post_ex,
                                           post_sz, post_mt, post_ino, post_sha).ok() && post_ex);
            CHECK(post_sz == pre_srv_sz && post_mt == pre_srv_mt &&
                  post_ino == pre_srv_ino && post_sha == pre_srv_sha);

            if (host == HostKind::MacOs) {
                std::ifstream cu(conc_fx.opts.v1.macos_client_plist_path, std::ios::binary);
                const std::string post_cli_bytes((std::istreambuf_iterator<char>(cu)), std::istreambuf_iterator<char>());
                CHECK(post_cli_bytes == conc_fx.orig_client_plist);
                CHECK(stat_v1_regular_nofollow(conc_fx.opts.v1.macos_client_plist_path, post_ex,
                                               post_sz, post_mt, post_ino, post_sha).ok() && post_ex);
                CHECK(post_sz == pre_cli_sz && post_mt == pre_cli_mt &&
                      post_ino == pre_cli_ino && post_sha == pre_cli_sha);
            }
        }
    }

    // Step 7: Concurrent v1 draft mutation during import phase (before enter_probation) ALSO fails closed!
    {
        class MidImportMutator final : public HandoverObserver {
        public:
            explicit MidImportMutator(std::string target) : target_(std::move(target)) {}
            void on_step(std::string_view op, std::string_view domain) override {
                if (op == "import_domain" && domain == "sessions_ledger" && !fired_) {
                    fired_ = true;
                    std::ofstream out(target_, std::ios::binary | std::ios::app);
                    out << "draft studio.local rowan 11\nMid-import!\n";
                }
            }
        private:
            std::string target_;
            bool fired_ = false;
        };

        // t-v2-cutover-h3: pre-activation abort MUST restart v1 via restore_v1() before reporting
        // RolledBackToV1 (including when v2_root_dir is empty), and MUST enter L9Rescue if restore_v1() fails.
        {
            auto h3_fx = build_realistic_v1039_tree(root + "_h3_abort", host);
            DryRunServiceController h3_ctrl;
            HandoverOptions h3_opts = h3_fx.opts;
            h3_opts.test_faults.crash_at = CrashPoint::AfterSnapshot;
            h3_opts.service_controller = &h3_ctrl;
            h3_opts.test_faults.allow_dry_run_controller = true;
            HandoverEngine h3_eng;
            const HandoverReport h3_rep = h3_eng.execute_cutover(
                h3_opts, [](const std::string&, std::string&) { return true; });
            CHECK(!h3_rep.status.ok());
            CHECK(h3_rep.phase == HandoverPhase::RolledBackToV1);
            CHECK(h3_rep.active_engine == ActiveEngine::V1);
            CHECK(h3_rep.service_owner == ServiceOwner::V1);
            CHECK(h3_rep.v2_fenced);
            CHECK(h3_ctrl.restore_calls() == 1);
            CHECK(!h3_rep.service_actions.empty());

            // Empty v2_root_dir pre-flight abort must still restore v1 before reporting RolledBackToV1.
            HandoverOptions empty_v2_opts = h3_opts;
            empty_v2_opts.test_faults.crash_at = CrashPoint::None;
            empty_v2_opts.v2_root_dir.clear();
            HandoverEngine h3_empty_eng;
            const HandoverReport h3_empty_rep = h3_empty_eng.execute_cutover(
                empty_v2_opts, [](const std::string&, std::string&) { return true; });
            CHECK(!h3_empty_rep.status.ok() && h3_empty_rep.status.code == StatusCode::Refused);
            CHECK(h3_empty_rep.phase == HandoverPhase::RolledBackToV1);
            CHECK(h3_ctrl.restore_calls() == 2);

            struct FailingRestoreCtrl final : ServiceController {
                Status activate_v2(const HandoverOptions&, std::vector<std::string>&) override { return Status::Ok(); }
                Status restore_v1(const HandoverOptions&, std::vector<std::string>&) override {
                    return Status::IoError("v1 failed to restart");
                }
            } fail_restore_ctrl;
            h3_opts.service_controller = &fail_restore_ctrl;
            HandoverEngine h3_fail_eng;
            const HandoverReport h3_fail_rep = h3_fail_eng.execute_cutover(
                h3_opts, [](const std::string&, std::string&) { return true; });
            CHECK(!h3_fail_rep.status.ok());
            CHECK(h3_fail_rep.phase == HandoverPhase::L9Rescue);
            CHECK(h3_fail_rep.active_engine == ActiveEngine::Rescue);
            CHECK(h3_fail_rep.service_owner == ServiceOwner::Rescue);
            CHECK(h3_fail_rep.v2_fenced);
            CHECK(!h3_fail_rep.rescue_banner.empty());
        }

        auto mid_fx = build_realistic_v1039_tree(root + "_concurrent_import", host);
        MidImportMutator mut(mid_fx.opts.v1.v1_client_dir + "/kept-drafts.txt");
        HandoverEngine mid_eng(&mut);
        const HandoverReport mid_rep = mid_eng.execute_cutover(
            mid_fx.opts, [](const std::string&, std::string&) { return true; });
        CHECK(!mid_rep.status.ok());
        CHECK(mid_rep.status.code == StatusCode::ConcurrentV1Mutation);
        CHECK(mid_rep.v1_byte_identical == false);
        CHECK(mid_rep.service_owner == ServiceOwner::V1);
        std::ifstream su(mid_fx.opts.v1.server_service_unit_path, std::ios::binary);
        const std::string disk_srv((std::istreambuf_iterator<char>(su)), std::istreambuf_iterator<char>());
        CHECK(disk_srv == mid_fx.orig_server_unit);
    }

#if !defined(_WIN32)
    // Step 8: Hermetic PosixSubprocessServiceController rehearsal (mock binary in temp dir, NEVER host launchd/systemd):
    // verifies clean bootout/bootstrap & stop/daemon-reload/start argv AND unit-bytes + restore_v1 rollback on failure!
    {
        const std::string sub_root = root + "_subprocess_svc";
        auto sub_fx = build_realistic_v1039_tree(sub_root, host);
        const std::string log_file = sub_root + "/svc_calls.log";
        const std::string fail_flag = sub_root + "/fail_v2_activate";
        const std::string mock_bin = sub_root + "/mock-service-ctl";

        const std::string script =
            "#!/bin/sh\n"
            "echo \"$*\" >> \"" + log_file + "\"\n"
            "if [ -f \"" + fail_flag + "\" ]; then\n"
            "  if [ \"$1\" = \"bootstrap\" ] || [ \"$2\" = \"start\" ]; then\n"
            "    rm -f \"" + fail_flag + "\"\n"
            "    echo \"simulated service activation failure\" >&2\n"
            "    exit 1\n"
            "  fi\n"
            "fi\n"
            "exit 0\n";
        write_file_mode(mock_bin, script, 0700);
        write_file_mode(fail_flag, "1\n", 0600);

        PosixSubprocessServiceController::Config scfg;
        scfg.launchctl_executable = mock_bin;
        scfg.systemctl_executable = mock_bin;
        scfg.launchd_domain = "gui/501";
        PosixSubprocessServiceController sub_ctrl(scfg);
        sub_fx.opts.test_faults.allow_dry_run_controller = false;
        {
            DryRunServiceController bad_dry;
            HandoverOptions bad_opts = sub_fx.opts;
            bad_opts.service_controller = &bad_dry;
            HandoverEngine guard_eng;
            const HandoverReport guard_rep = guard_eng.execute_cutover(
                bad_opts, [](const std::string&, std::string&) { return true; });
            CHECK(!guard_rep.status.ok() && guard_rep.status.code == StatusCode::Refused);
        }
        sub_fx.opts.service_controller = &sub_ctrl;

        // t-v2-cutover-n1: an empty health_probe MUST be refused before touching locks, units, or marker.
        {
            HandoverEngine n1_eng;
            const HandoverReport n1_rep = n1_eng.execute_cutover(sub_fx.opts, HealthProbeFn{});
            CHECK(!n1_rep.status.ok() && n1_rep.status.code == StatusCode::Refused);
            CHECK(n1_rep.phase == HandoverPhase::V1Running);
            CHECK(n1_rep.service_owner == ServiceOwner::V1);
            CHECK(n1_rep.v2_fenced);
            CHECK(!fs::exists(sub_fx.opts.v2_root_dir + "/cutover.marker"));
        }

        // 8a: Activation fails -> unit file bytes restored to v1 AND restore_v1 executed!
        HandoverEngine sub_eng;
        const HandoverReport fail_act_rep = sub_eng.execute_cutover(
            sub_fx.opts, [](const std::string&, std::string&) { return true; });
        CHECK(!fail_act_rep.status.ok());
        CHECK(fail_act_rep.phase == HandoverPhase::RolledBackToV1);
        CHECK(fail_act_rep.service_owner == ServiceOwner::V1);
        CHECK(fail_act_rep.v2_fenced);
        {
            std::ifstream su(sub_fx.opts.v1.server_service_unit_path, std::ios::binary);
            const std::string cur_srv((std::istreambuf_iterator<char>(su)), std::istreambuf_iterator<char>());
            CHECK(cur_srv == sub_fx.orig_server_unit);
            std::ifstream lin(log_file);
            const std::string calls((std::istreambuf_iterator<char>(lin)), std::istreambuf_iterator<char>());
            CHECK(calls.find("kickstart") == std::string::npos);
            if (host == HostKind::MacOs) {
                CHECK(calls.find("bootout gui/501/com.robotgamedevelopers.nexus-server") != std::string::npos);
                CHECK(calls.find("bootout gui/501/com.robotgamedevelopers.nexus-core") != std::string::npos);
                CHECK(calls.find("bootstrap gui/501 ") != std::string::npos);
            } else {
                CHECK(calls.find("--user stop nexus-server.service") != std::string::npos);
                CHECK(calls.find("--user daemon-reload") != std::string::npos);
                CHECK(calls.find("--user start nexus-server.service") != std::string::npos);
            }
        }

        // 8b: Activation succeeds cleanly on retry -> V2Committed!
        const HandoverReport ok_act_rep = sub_eng.execute_cutover(
            sub_fx.opts, [](const std::string&, std::string&) { return true; });
        CHECK(ok_act_rep.status.ok());
        CHECK(ok_act_rep.phase == HandoverPhase::V2Committed);
        CHECK(ok_act_rep.service_owner == ServiceOwner::V2);
        CHECK(ok_act_rep.v1_byte_identical);
    }
#endif

    std::printf("v1_to_v2_handover_rehearsal_test (%s): dry-run, OS-quiesce, unit-order, ServiceController, concurrent-v1 guard & rollback PASSED\n",
                host_label);
}

void assert_tla_invariants(const HandoverEngine& eng) {
    // V1ByteIdenticalPreserved
    CHECK(eng.v1_disk_hash() == 1);
    if (eng.v1_baseline_hash() != 0) {
        CHECK(eng.v1_disk_hash() == eng.v1_baseline_hash());
    }
    // ZeroDataLossOnCommit & HealthGateEnforced
    if (eng.phase() == HandoverPhase::V2Committed || eng.active_engine() == ActiveEngine::V2 ||
        eng.l3_last_good() == "v2" || eng.cutover_marker() == CutoverMarker::Committed) {
        CHECK(eng.imported_domains().size() == 6u);
        CHECK(eng.a2_committed());
        CHECK(eng.l3_probation() == "none");
    }
    // NoSplitBrainWrites
    CHECK(!(eng.v1_epoch_writes() > 0 && eng.v2_live_writes() > 0));
    if (eng.active_engine() != ActiveEngine::V2) CHECK(eng.v2_live_writes() == 0);
    if (eng.v2_fenced()) CHECK(eng.v2_live_writes() == 0);
    if (eng.phase() == HandoverPhase::RolledBackToV1 || eng.phase() == HandoverPhase::L9Rescue) {
        CHECK(eng.v2_fenced());
    }
    // ServiceUnitConsistent & ConcurrentV1Mutation guard
    if (eng.phase() == HandoverPhase::V1Running || eng.phase() == HandoverPhase::DryRunOk ||
        eng.phase() == HandoverPhase::Quiesced || eng.phase() == HandoverPhase::Snapshotted ||
        eng.phase() == HandoverPhase::Importing || eng.phase() == HandoverPhase::RolledBackToV1) {
        CHECK(eng.service_owner() == ServiceOwner::V1);
    } else if (eng.phase() == HandoverPhase::V2Committed) {
        CHECK(eng.service_owner() == ServiceOwner::V2);
        CHECK(!eng.v1_concurrent_dirty());
    } else if (eng.phase() == HandoverPhase::L9Rescue) {
        CHECK(eng.service_owner() == ServiceOwner::Rescue);
    }
}

void run_dst_torture(std::size_t seeds) {
    ScopedTempDir work_dir("dst_work");
    const std::string work = work_dir.str();
    std::size_t committed_count = 0;
    std::size_t rolled_back_count = 0;
    std::size_t rescue_count = 0;

    for (std::size_t seed = 1; seed <= seeds; ++seed) {
        std::mt19937_64 rng(seed * 0x9E3779B97F4A7C15ULL);
        const HostKind host = (rng() % 2 == 0) ? HostKind::MacOs : HostKind::Linux;
        auto fx = build_realistic_v1039_tree(work, host);

        const unsigned scenario = static_cast<unsigned>(rng() % 8);
        if (scenario == 0) fx.opts.test_faults.crash_at = CrashPoint::AfterQuiesce;
        else if (scenario == 1) fx.opts.test_faults.crash_at = CrashPoint::AfterSnapshot;
        else if (scenario == 2) fx.opts.test_faults.crash_at = CrashPoint::MidImport;
        else if (scenario == 3) fx.opts.test_faults.crash_at = CrashPoint::BeforeHealthProbe;
        else if (scenario == 4) {
            // Corrupt v1 snapshot mid-byte -> must fail closed before cutover with v1 intact
            std::fstream sf(fx.opts.v1.v1_server_dir + "/store/snapshot",
                            std::ios::in | std::ios::out | std::ios::binary);
            sf.seekp(12);
            const char bad = static_cast<char>(0xFF);
            sf.write(&bad, 1);
        } else if (scenario == 5) {
            fx.opts.test_faults.v1_unbootable = true;
        }

        const bool probe_ok = (scenario >= 6);
        V1World pre_world;
        const bool v1_valid_before = load_v1_world(fx.opts.v1, pre_world).ok();
        if (scenario != 4) CHECK(v1_valid_before);

        HandoverEngine eng;
        if (rng() % 3 == 0) {
            const auto dr = eng.dry_run(fx.opts);
            if (v1_valid_before) CHECK(dr.status.ok() && dr.v1_byte_identical);
            assert_tla_invariants(eng);
        }

        const HandoverReport rep = eng.execute_cutover(
            fx.opts, [&](const std::string&, std::string& why) {
                if (!probe_ok) why = "dst probe failure";
                return probe_ok;
            });
        assert_tla_invariants(eng);

        // Probe adversarial split-brain writes on both sides
        const Status w_v1 = eng.accept_v1_live_write();
        const Status w_v2 = eng.accept_v2_live_write(fx.opts.v2_root_dir);
        CHECK(!(w_v1.ok() && w_v2.ok()));
        assert_tla_invariants(eng);

        if (rep.phase == HandoverPhase::V2Committed) {
            CHECK(v1_valid_before && probe_ok && fx.opts.test_faults.crash_at == CrashPoint::None);
            CHECK(HandoverEngine::verify_v2_parity(pre_world, fx.opts).ok());
            ++committed_count;

            // Exercise boot-time interrupted recovery idempotence on committed v2
            const auto rec_rep = eng.recover_interrupted(fx.opts);
            CHECK(rec_rep.phase == HandoverPhase::V2Committed && !rec_rep.v2_fenced);
        } else if (rep.phase == HandoverPhase::RolledBackToV1) {
            ++rolled_back_count;
            if (v1_valid_before) {
                CHECK(verify_v1_manifest(fx.opts.v1, &pre_world.registry, pre_world.baseline_manifest).ok());
                // Retry clean handover after rollback on half of valid rolled-back seeds!
                if (rng() % 2 == 0) {
                    fx.opts.test_faults.crash_at = CrashPoint::None;
                    fx.opts.test_faults.v1_unbootable = false;
                    const auto retry = eng.execute_cutover(
                        fx.opts, [](const std::string&, std::string&) { return true; });
                    CHECK(retry.status.ok() && retry.phase == HandoverPhase::V2Committed);
                    assert_tla_invariants(eng);
                    CHECK(HandoverEngine::verify_v2_parity(pre_world, fx.opts).ok());
                }
            }
        } else if (rep.phase == HandoverPhase::L9Rescue) {
            CHECK(fx.opts.test_faults.v1_unbootable);
            ++rescue_count;
        } else {
            std::abort();
        }
    }

    std::error_code ec;
    fs::remove_all(work, ec);
    std::printf("app_migration_dst: %zu seeds passed (committed=%zu, rolled_back=%zu, l9_rescue=%zu), 0 invariant violations\n",
                seeds, committed_count, rolled_back_count, rescue_count);
}

#endif  // NEXUS_MIGRATION_TEST_SEAM

// Built without NEXUS_ENABLE_CUTOVER (the default), every way into the cutover refuses before any side effect:
// no lock, no unit swap, no marker, no backup, nothing on disk changed, the health probe never called.
void run_refused_tests() {
    CHECK(!HandoverEngine::cutover_enabled_in_build());
    {
        ScopedTempDir clock_dir("refused_clock");
        check_migration_clock(clock_dir.str());
    }
    for (const HostKind host : {HostKind::MacOs, HostKind::Linux}) {
        ScopedTempDir root_dir(host == HostKind::MacOs ? "refused_macos" : "refused_linux");
        const std::string root = root_dir.str();
        auto fx = build_realistic_v1039_tree(root, host);
        DryRunServiceController ctrl;
        fx.opts.service_controller = &ctrl;
        const auto before = tree_bytes(root);

        // A direct call with no health probe: the path that commits with no probe at all when enabled.
        HandoverEngine eng;
        const HandoverReport no_probe = eng.execute_cutover(fx.opts, HealthProbeFn{});
        CHECK(refused_for_build(no_probe.status));
        CHECK(no_probe.phase == HandoverPhase::V1Running);
        CHECK(no_probe.service_actions.empty());

        int probe_calls = 0;
        const HandoverReport with_probe = eng.execute_cutover(
            fx.opts, [&](const std::string&, std::string&) { ++probe_calls; return true; });
        CHECK(refused_for_build(with_probe.status));
        CHECK(probe_calls == 0);

        const HandoverReport recovered = eng.recover_interrupted(fx.opts);
        CHECK(refused_for_build(recovered.status));
        CHECK(recovered.service_actions.empty());

        CHECK(eng.phase() == HandoverPhase::V1Running);
        CHECK(eng.cutover_marker() == CutoverMarker::Absent);
        CHECK(ctrl.activate_calls() == 0 && ctrl.restore_calls() == 0);
        CHECK(tree_bytes(root) == before);
        CHECK(!fs::exists(fx.opts.v2_root_dir + "/cutover.marker"));

        // An earlier build may have left a marker that would ordinarily permit a live restore.
        for (const std::string_view marker : {"", "staged\n", "probation\n", "committed\n"}) {
            if (!marker.empty()) write_file_mode(fx.opts.v2_root_dir + "/cutover.marker", marker);
            const auto seeded = tree_bytes(root);
            HandoverEngine rollback;
            CHECK(refused_for_build(rollback.rollback_to_v1(fx.opts, "manual rollback")));
            CHECK(rollback.phase() == HandoverPhase::V1Running);
            CHECK(rollback.cutover_marker() == CutoverMarker::Absent);
            CHECK(ctrl.activate_calls() == 0 && ctrl.restore_calls() == 0);
            CHECK(tree_bytes(root) == seeded);
        }
    }
    std::printf("[PASS] cutover refused: built without NEXUS_ENABLE_CUTOVER, nothing touched\n");
}

} // namespace

int main(int argc, char** argv) {
    bool do_unit = false;
    bool do_func = false;
    bool do_dst = false;
    bool do_refused = false;
    std::size_t dst_seeds = 200;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--unit") do_unit = true;
        else if (arg == "--functional") do_func = true;
        else if (arg == "--dst") do_dst = true;
        else if (arg == "--refused") do_refused = true;
        else if (arg == "--seeds" && i + 1 < argc) {
            dst_seeds = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }
    // The rehearsal itself runs the cutover, so it is built against the cutover-on library.
    CHECK(do_refused || HandoverEngine::cutover_enabled_in_build());
    if (do_refused) {
        run_refused_tests();
        return 0;
    }
#if !(defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM)
    // Built against the shipped library: only --refused is here.
    (void)do_unit;
    (void)do_func;
    (void)do_dst;
    (void)dst_seeds;
    std::fprintf(stderr, "built without the test fault seam: only --refused runs\n");
    return 2;
#else
    if (!do_unit && !do_func && !do_dst) {
        do_unit = do_func = do_dst = true;
    }

    if (do_unit) run_unit_tests();
    if (do_func) {
        run_functional_rehearsal_for_host(HostKind::MacOs);
        run_functional_rehearsal_for_host(HostKind::Linux);
    }
    if (do_dst) run_dst_torture(dst_seeds);
    return 0;
#endif
}
