// A bad entry in accounts.json or ais.json is set aside. The other accounts and AIs still load.
// Made-up names only: pat, ada, bee. recovery, a.b, claude, Main and main are the entries under test.
#include "app/engine/engine.h"
#include "app/drivers/child_process.h"
#include "app/sync/prompt_outbox.h"
#include "app/store/codec.h"
#include "app/engine/roster_aside.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failed = 0;

void check_impl(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "roster_aside_test.cpp:%d: FAILED: %s\n", line, expr);
    }
}

#define CHECK(c) check_impl((c), #c, __LINE__)

std::string read_all(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Written {
    fs::path root;
    std::string accounts;
    std::string ais;
};

Written write_roster(const std::string& accounts, const std::string& ais) {
    static int n = 0;
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    Written w;
    w.accounts = accounts;
    w.ais = ais;
    w.root = fs::temp_directory_path() /
             ("nexus-roster-aside-" + std::to_string(tick) + "-" + std::to_string(n++));
    fs::create_directories(w.root / "nexus-config");
    {
        std::ofstream out(w.root / "nexus-config" / "accounts.json", std::ios::binary);
        out << accounts;
    }
    {
        std::ofstream out(w.root / "nexus-config" / "ais.json", std::ios::binary);
        out << ais;
    }
    return w;
}

void check_bytes(const Written& w) {
    CHECK(read_all(w.root / "nexus-config" / "accounts.json") == w.accounts);
    CHECK(read_all(w.root / "nexus-config" / "ais.json") == w.ais);
}

bool has_line(const nexus::app::engine::OpenRosterDecision& d, const std::string& line) {
    for (const auto& n : d.notices) {
        if (n == line) return true;
    }
    return false;
}

const nexus::app::migration::V1Ai* find_ai(const nexus::app::engine::OpenRosterDecision& d,
                                           const std::string& name) {
    for (const auto& ai : d.registry.ais) {
        if (ai.name == name) return &ai;
    }
    return nullptr;
}

bool has_account(const nexus::app::engine::OpenRosterDecision& d, const std::string& name) {
    for (const auto& a : d.registry.accounts) {
        if (a.name == name) return true;
    }
    return false;
}

template <typename F>
void expect_open(const Written& w, F&& body) {
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
    } else {
        body(eng);
        eng.close();
    }
    check_bytes(w);
}

const char* kNoAdmin = "nexus-server: ais.json: no AI is marked admin and none was made admin";

void test_bad_account_object() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"},{"name":"not a name","provider":"claude"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    CHECK(has_account(d, "pat"));
    CHECK(!has_account(d, "not a name"));
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && ada->admin);
    CHECK(ada != nullptr && ada->accounts.size() == 1 && ada->accounts[0] == "pat");
    CHECK(has_line(d, "nexus-server: accounts.json: the account \"not a name\" is set aside (bad name); the other accounts stay"));
    CHECK(!has_line(d, kNoAdmin));
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.admin_name == "ada");
    CHECK(roster.ais.size() == 1 && roster.ais[0] == "ada" && roster.is_admin.size() == 1 && roster.is_admin[0]);
    bool saw_pat = false;
    bool saw_bad = false;
    for (const auto& name : roster.account_names) {
        if (name == "pat") saw_pat = true;
        if (name == "not a name") saw_bad = true;
    }
    CHECK(saw_pat && !saw_bad);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && ada_seat->is_admin);
        CHECK(eng.seat_is_admin("ada"));
        CHECK(eng.vault().find_seat("not a name") == nullptr);
    });
    fs::remove_all(w.root);
}

void test_ais_not_json() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais = "{";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    CHECK(d.registry.ais.empty());
    CHECK(has_account(d, "pat"));
    CHECK(std::any_of(d.notices.begin(), d.notices.end(), [](const std::string& line) {
        return line.find("nexus-server: ais.json: the file is not a JSON object (line 1: ") == 0 &&
               line.find(") and is set aside; no AIs are loaded from it") != std::string::npos;
    }));
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.ais.empty());
    CHECK(roster.admin_name.empty());
    CHECK(roster.account_names.size() == 1 && roster.account_names[0] == "pat");

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        CHECK(!eng.has_configured_roster());
        CHECK(eng.vault().find_seat("ada") == nullptr);
        CHECK(eng.vault().find_seat("pat") == nullptr);
    });
    fs::remove_all(w.root);
}

void test_no_admin() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":false}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && !ada->admin);
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.admin_name.empty());
    CHECK(roster.ais.size() == 1 && roster.ais[0] == "ada" && !roster.is_admin[0]);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && !ada_seat->is_admin);
        CHECK(!eng.seat_is_admin("ada"));
    });
    fs::remove_all(w.root);
}

void test_recovery_not_admin_on_ada() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":false},{"name":"recovery","accounts":["pat"],"admin":true}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && !ada->admin);
    CHECK(find_ai(d, "recovery") == nullptr);
    CHECK(has_line(d, "nexus-server: ais.json: the AI \"recovery\" is set aside (seat name reserved); the other AIs stay"));
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.admin_name.empty());
    CHECK(roster.ais.size() == 1 && roster.ais[0] == "ada" && !roster.is_admin[0]);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && !ada_seat->is_admin);
        CHECK(!eng.seat_is_admin("ada"));
        CHECK(eng.vault().find_seat("recovery") == nullptr);
        CHECK(!eng.seat_is_admin("recovery"));
    });
    fs::remove_all(w.root);
}

void test_dotted_name_not_admin_on_ada() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":false},{"name":"a.b","accounts":["pat"],"admin":true}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && !ada->admin);
    CHECK(find_ai(d, "a.b") == nullptr);
    CHECK(has_line(d, "nexus-server: ais.json: the AI \"a.b\" is set aside (not a seat name); the other AIs stay"));
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && !ada_seat->is_admin);
        CHECK(eng.vault().find_seat("a.b") == nullptr);
        CHECK(!eng.seat_is_admin("a.b"));
        CHECK(!eng.seat_is_admin("ada"));
    });
    fs::remove_all(w.root);
}

void test_mixed_harness_set_aside() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true},{"name":"claude","accounts":["pat"],"admin":false}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && ada->admin);
    CHECK(find_ai(d, "claude") == nullptr);
    CHECK(has_line(d, "nexus-server: ais.json: the AI \"claude\" is set aside (harness name in a mixed roster); the other AIs stay"));
    CHECK(!has_line(d, kNoAdmin));
    check_bytes(w);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && ada_seat->is_admin);
        CHECK(eng.seat_is_admin("ada"));
        CHECK(eng.vault().find_seat("claude") == nullptr);
        CHECK(!eng.seat_is_admin("claude"));
    });
    fs::remove_all(w.root);
}

void test_only_harness_kept() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"claude","accounts":["pat"],"default":"pat","admin":true}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    const auto* claude = find_ai(d, "claude");
    CHECK(claude != nullptr && claude->admin);
    CHECK(d.notices.empty());
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.admin_name == "claude");
    CHECK(roster.ais.size() == 1 && roster.ais[0] == "claude" && roster.is_admin[0]);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* seat = eng.vault().find_seat("claude");
        CHECK(seat != nullptr && seat->is_admin);
        CHECK(eng.seat_is_admin("claude"));
    });
    fs::remove_all(w.root);
}

void test_folded_account_names() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"Main","provider":"claude","billing":"subscription"},{"name":"main","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["main"],"default":"main","admin":false}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    CHECK(!has_account(d, "Main"));
    CHECK(!has_account(d, "main"));
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && !ada->admin);
    CHECK(ada != nullptr && ada->accounts.empty());
    CHECK(ada != nullptr && ada->preferred.empty());
    CHECK(has_line(d, "nexus-server: accounts.json: the accounts \"Main\" and \"main\" are set aside (their names read alike; rename one); the other accounts stay"));
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.admin_name.empty());
    CHECK(roster.ais.size() == 1 && roster.ais[0] == "ada" && !roster.is_admin[0]);
    CHECK(roster.accounts.size() == 1 && roster.accounts[0].empty());
    CHECK(roster.account_names.empty());

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && !ada_seat->is_admin);
        CHECK(!eng.seat_is_admin("ada"));
    });
    fs::remove_all(w.root);
}

void test_nonbool_admin_does_not_spread() {
    // owner is not an AI, so both ada and pat stay and the non-bool mark cannot land on either.
    const std::string accounts =
        R"({"version":3,"owner":"solo","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":"yes"},{"name":"pat","accounts":["pat"],"admin":false}]})";
    const Written w = write_roster(accounts, ais);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    const auto* ada = find_ai(d, "ada");
    const auto* pat = find_ai(d, "pat");
    CHECK(ada != nullptr && !ada->admin);
    CHECK(pat != nullptr && !pat->admin);
    CHECK(has_line(d, "nexus-server: ais.json: the AI \"ada\" has \"admin\" that is not a boolean; it is not admin"));
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        const auto* ada_seat = eng.vault().find_seat("ada");
        const auto* pat_seat = eng.vault().find_seat("pat");
        CHECK(ada_seat != nullptr && !ada_seat->is_admin);
        CHECK(pat_seat != nullptr && !pat_seat->is_admin);
        CHECK(!eng.seat_is_admin("ada"));
        CHECK(!eng.seat_is_admin("pat"));
    });
    fs::remove_all(w.root);
}

std::string transcript_text(nexus::app::engine::UnifiedServerEngine& eng, const std::string& ai,
                          std::string* sid_out) {
    std::string text;
    for (const std::string& id : eng.drivers().session_ids()) {
        const auto* snap = eng.drivers().session(id);
        if (snap == nullptr || snap->config.ai_name != ai) continue;
        if (sid_out != nullptr && sid_out->empty()) *sid_out = id;
        for (const auto& item : snap->transcript) {
            if (!text.empty()) text.push_back('\n');
            text += item.text;
        }
    }
    return text;
}

void write_text(const fs::path& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << data;
}

void test_incomplete_accounts_preserve_usage_until_confirmed_removal() {
    using nexus::app::drivers::UsageBook;
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"},{"name":"spare","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true}]})";
    Written w = write_roster(accounts, ais);
    const auto put_accounts = [&](const std::string& text) {
        w.accounts = text;
        write_text(w.root / "nexus-config" / "accounts.json", text);
    };
    const std::string kind(UsageBook::kAccountKind);
    nexus::app::store::Bytes original;
    expect_open(w, [&](nexus::app::engine::UnifiedServerEngine& eng) {
        UsageBook book(eng.store());
        const auto login = UsageBook::login_key("claude", "");
        CHECK(book.set_known_accounts({{"pat", login}, {"spare", login}}).is_ok());
        CHECK(book.report_quota("spare", true, 10080, 42, "", 1'700'000'000'000ull).is_ok());
        CHECK(book.flush().is_ok());
        const auto stored = eng.store().get(kind, "spare");
        CHECK(stored.has_value());
        if (stored) original = stored->value;
    });
    const auto check_usage = [&](nexus::app::engine::UnifiedServerEngine& eng) {
        CHECK(eng.has_configured_roster());
        const auto stored = eng.store().get(kind, "spare");
        CHECK(stored.has_value() && stored->value == original);
    };

    put_accounts("{");
    expect_open(w, check_usage);
    put_accounts(
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"},{"name":"spare","provider":false}]})");
    expect_open(w, check_usage);
    put_accounts(accounts);
    expect_open(w, check_usage);

    put_accounts(R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})");
    expect_open(w, [&](nexus::app::engine::UnifiedServerEngine& eng) {
        CHECK(eng.has_configured_roster());
        CHECK(!eng.store().get(kind, "spare").has_value());
    });
    fs::remove_all(w.root);
}

// An absolute stand-in program so open provisions ada's primary driver session. Nothing is started.
void write_launch(const fs::path& root) {
    const fs::path binary = root / "claude-bin";
    write_text(binary, "exit\n");
    const std::string path = binary.string();
    CHECK(binary.is_absolute());
    CHECK(path.find('"') == std::string::npos);
    CHECK(path.find('\\') == std::string::npos);
    write_text(root / "nexus-config" / "driver-launch.json",
               std::string("{\"version\":1,\"binaries\":{\"claude\":\"") + path + "\"}}");
}

bool no_vault_admin_except(nexus::app::engine::UnifiedServerEngine& eng, const std::string& allowed) {
    for (const auto& seat : eng.vault().list_seats()) {
        if (seat.is_server || !seat.is_admin) continue;
        if (seat.seat != allowed) return false;
    }
    return true;
}

// ada is admin and kept. bee is set aside for a bad memory path. The person must see that line in ada's
// driver transcript. Mending bee seats her, not as admin, and does not rewrite ada's conversation.
void test_person_sees_aside_and_bee_returns() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true},{"name":"bee","accounts":["pat"],"admin":false,"memory":"not-a-path"}]})";
    const std::string aside =
        "nexus-server: ais.json: the AI \"bee\" is set aside (invalid memory path); the other AIs stay";
    const Written w = write_roster(accounts, ais);
    write_launch(w.root);
    const auto d = nexus::app::engine::decide_open_roster(w.accounts, w.ais, "");
    CHECK(d.ok);
    CHECK(has_line(d, aside));

    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
        fs::remove_all(w.root);
        return;
    }
    std::string ada_sid;
    const std::string before = transcript_text(eng, "ada", &ada_sid);
    if (ada_sid.empty()) {
        std::fprintf(stderr, "roster_aside_test: open did not leave a driver session for ada\n");
    }
    CHECK(!ada_sid.empty());
    CHECK(before.find(aside) != std::string::npos);
    const auto* ada_seat = eng.vault().find_seat("ada");
    CHECK(ada_seat != nullptr && ada_seat->is_admin);
    CHECK(eng.seat_is_admin("ada"));
    CHECK(eng.vault().find_seat("bee") == nullptr);
    CHECK(!eng.seat_is_admin("bee"));

    const std::string mended =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true},{"name":"bee","accounts":["pat"],"admin":false}]})";
    write_text(w.root / "nexus-config" / "ais.json", mended);
    const auto reloaded = eng.reload_configured_roster();
    CHECK(reloaded.ok());
    if (!reloaded.ok()) std::fprintf(stderr, "reload failed: %s\n", reloaded.what.c_str());
    const auto* bee_seat = eng.vault().find_seat("bee");
    CHECK(bee_seat != nullptr && !bee_seat->is_admin);
    CHECK(!eng.seat_is_admin("bee"));
    const auto* ada_after = eng.vault().find_seat("ada");
    CHECK(ada_after != nullptr && ada_after->is_admin);
    CHECK(eng.seat_is_admin("ada"));
    CHECK(no_vault_admin_except(eng, "ada"));
    std::string still;
    CHECK(transcript_text(eng, "ada", &still) == before);
    CHECK(still == ada_sid);
    bool sid_kept = false;
    for (const std::string& id : eng.drivers().session_ids()) {
        if (id == ada_sid) sid_kept = true;
    }
    CHECK(sid_kept);
    CHECK(read_all(w.root / "nexus-config" / "accounts.json") == accounts);
    CHECK(read_all(w.root / "nexus-config" / "ais.json") == mended);
    CHECK(fs::is_regular_file(w.root / "nexus-config" / "driver-launch.json"));
    eng.close();
    fs::remove_all(w.root);
}

// An incomplete roster preserves the persisted admin bit while denying runtime authority. Repair restores
// authority and keeps the existing conversation. A complete roster can confirm a removal and clear the bit.
void test_incomplete_roster_preserves_vault_admin_until_confirmed_removal() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais_admin =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true}]})";
    const Written w = write_roster(accounts, ais_admin);
    write_launch(w.root);

    std::string ada_sid;
    {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
            fs::remove_all(w.root);
            return;
        }
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && ada_seat->is_admin);
        CHECK(eng.seat_is_admin("ada"));
        CHECK(eng.drivers().seat_is_admin("ada"));
        (void)transcript_text(eng, "ada", &ada_sid);
        if (ada_sid.empty()) {
            std::fprintf(stderr, "roster_aside_test: open did not leave a driver session for ada\n");
        }
        CHECK(!ada_sid.empty());
        eng.close();
    }

    const std::string ais_aside =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true,"memory":"not-a-path"},{"name":"bee","accounts":["pat"],"admin":true,"memory":"not-a-path"}]})";
    write_text(w.root / "nexus-config" / "ais.json", ais_aside);
    fs::remove(w.root / "nexus-config" / "roster.last");

    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
        fs::remove_all(w.root);
        return;
    }
    const auto* ada_seat = eng.vault().find_seat("ada");
    CHECK(ada_seat != nullptr && ada_seat->is_admin);
    CHECK(!eng.seat_is_admin("ada"));
    CHECK(!eng.drivers().seat_is_admin("ada"));
    CHECK(eng.handle_rpc("ada", R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")
              .find("caller is not a configured seat") != std::string::npos);
    const auto* bee_seat = eng.vault().find_seat("bee");
    CHECK(bee_seat == nullptr || !bee_seat->is_admin);
    CHECK(!eng.seat_is_admin("bee"));
    CHECK(no_vault_admin_except(eng, "ada"));
    CHECK(read_all(w.root / "nexus-config" / "accounts.json") == accounts);
    CHECK(read_all(w.root / "nexus-config" / "ais.json") == ais_aside);
    bool sid_kept = false;
    for (const std::string& id : eng.drivers().session_ids()) {
        if (id == ada_sid) sid_kept = true;
    }
    CHECK(sid_kept);
    std::string ignored;
    const std::string before = transcript_text(eng, "ada", &ignored);

    const std::string ais_back =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true}]})";
    write_text(w.root / "nexus-config" / "ais.json", ais_back);
    const auto reloaded = eng.reload_configured_roster();
    CHECK(reloaded.ok());
    if (!reloaded.ok()) std::fprintf(stderr, "reload failed: %s\n", reloaded.what.c_str());
    const auto* ada_back = eng.vault().find_seat("ada");
    CHECK(ada_back != nullptr && ada_back->is_admin);
    CHECK(eng.seat_is_admin("ada"));
    CHECK(eng.drivers().seat_is_admin("ada"));
    const auto* bee_after = eng.vault().find_seat("bee");
    CHECK(bee_after == nullptr || !bee_after->is_admin);
    CHECK(!eng.seat_is_admin("bee"));
    CHECK(no_vault_admin_except(eng, "ada"));
    CHECK(transcript_text(eng, "ada", &ignored) == before);
    sid_kept = false;
    for (const std::string& id : eng.drivers().session_ids()) {
        if (id == ada_sid) sid_kept = true;
    }
    CHECK(sid_kept);
    CHECK(read_all(w.root / "nexus-config" / "accounts.json") == accounts);
    CHECK(read_all(w.root / "nexus-config" / "ais.json") == ais_back);

    write_text(w.root / "nexus-config" / "ais.json", ais_aside);
    fs::remove(w.root / "nexus-config" / "roster.last");    // no last files: the entry is set aside
    CHECK(eng.reload_configured_roster().ok());
    const auto* ada_aside = eng.vault().find_seat("ada");
    CHECK(ada_aside != nullptr && ada_aside->is_admin);
    CHECK(!eng.seat_is_admin("ada"));
    CHECK(!eng.drivers().seat_is_admin("ada"));

    write_text(w.root / "nexus-config" / "ais.json", R"({"version":2,"ais":[]})");
    CHECK(eng.reload_configured_roster().ok());
    const auto* ada_removed = eng.vault().find_seat("ada");
    CHECK(ada_removed != nullptr && !ada_removed->is_admin);
    CHECK(!eng.seat_is_admin("ada"));
    CHECK(!eng.drivers().seat_is_admin("ada"));
    eng.close();
    fs::remove_all(w.root);
}

// Both files absent is not "every entry was set aside". The admin was created while the files were present;
// removing both, then opening, must leave that vault admin in place.
void test_absent_files_keep_vault_admin() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true}]})";
    const Written w = write_roster(accounts, ais);
    {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
            fs::remove_all(w.root);
            return;
        }
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && ada_seat->is_admin);
        CHECK(eng.seat_is_admin("ada"));
        eng.close();
    }
    fs::remove(w.root / "nexus-config" / "accounts.json");
    fs::remove(w.root / "nexus-config" / "ais.json");
    {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
            fs::remove_all(w.root);
            return;
        }
        const auto* ada_seat = eng.vault().find_seat("ada");
        CHECK(ada_seat != nullptr && ada_seat->is_admin);
        CHECK(eng.seat_is_admin("ada"));
        CHECK(!fs::exists(w.root / "nexus-config" / "accounts.json"));
        CHECK(!fs::exists(w.root / "nexus-config" / "ais.json"));
        eng.close();
    }
    fs::remove_all(w.root);
}

}  // namespace



// The window paints one session. A driver session that only sorts first in the map is not it.
// With no saved selection, the line goes to the primary session of the first AI tab. A saved
// selection names the session the window shows, and the line goes there instead.
void test_aside_line_is_on_the_window_session() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais_ok =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true},{"name":"bee","accounts":["pat"],"admin":false,"memory":"not-a-path"}]})";
    const std::string aside =
        "nexus-server: ais.json: the AI \"bee\" is set aside (invalid memory path); the other AIs stay";
    const Written w = write_roster(accounts, ais_ok);
    write_launch(w.root);

    std::string primary;
    std::string earlier;
    std::string shown;
    std::uint64_t shown_id = 0;
    {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
            fs::remove_all(w.root);
            return;
        }
        (void)transcript_text(eng, "ada", &primary);
        CHECK(!primary.empty());
        const auto* snap = eng.drivers().session(primary);
        CHECK(snap != nullptr);
        if (snap == nullptr) {
            eng.close();
            fs::remove_all(w.root);
            return;
        }
        earlier = "0";
        CHECK(earlier < primary);
        shown = primary + "0";
        CHECK(primary < shown);
        shown_id = std::stoull(shown);
        auto earlier_cfg = snap->config;
        earlier_cfg.session_id = earlier;
        auto shown_cfg = snap->config;
        shown_cfg.session_id = shown;
        CHECK(eng.drivers().create_or_update_session(earlier_cfg).is_ok());
        CHECK(eng.drivers().create_or_update_session(shown_cfg).is_ok());
        const auto rec = eng.store().get("roster", "primary:ada");
        CHECK(rec.has_value());
        if (rec) {
            const std::string published(rec->value.begin(), rec->value.end());
            CHECK(published == primary);
        }
        eng.close();
    }

    write_text(w.root / "nexus-config" / "ais.json", ais);
    fs::remove(w.root / "nexus-config" / "roster.last");    // as at a first open: the rest of the file is used
    auto count_in = [&](nexus::app::engine::UnifiedServerEngine& eng, const std::string& sid) {
        int n = 0;
        const auto* snap = eng.drivers().session(sid);
        if (snap == nullptr) return 0;
        for (const auto& item : snap->transcript) {
            if (item.text == aside) ++n;
        }
        return n;
    };
    {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
            fs::remove_all(w.root);
            return;
        }
        CHECK(count_in(eng, primary) == 1);
        CHECK(count_in(eng, earlier) == 0);
        CHECK(count_in(eng, shown) == 0);
        eng.close();
    }

    {
        nexus::app::store::Writer writer;
        writer.u32(1);
        writer.str("ada");
        writer.u64(shown_id);
        const auto& bytes = writer.out();
        std::ofstream out(w.root / "l6-roster-selection.bin", std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        CHECK(opened.ok());
        if (!opened.ok()) {
            std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
            fs::remove_all(w.root);
            return;
        }
        // The earlier open already left the line on the primary session. This open adds it
        // once, on the session the saved selection names, and does not add a second copy.
        CHECK(count_in(eng, shown) == 1);
        CHECK(count_in(eng, primary) == 1);
        CHECK(count_in(eng, earlier) == 0);
        eng.close();
    }
    fs::remove_all(w.root);
}

void test_incomplete_roster_keeps_stored_ai_and_tab() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string complete =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true},{"name":"bee","accounts":["pat"]}]})";
    const std::string incomplete =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true},{"name":"bee","accounts":["pat"],"memory":"not-a-path"}]})";
    const std::string removed =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true}]})";
    const Written w = write_roster(accounts, complete);
    write_launch(w.root);
    const auto ais_path = w.root / "nexus-config" / "ais.json";

    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        fs::remove_all(w.root);
        return;
    }

    const auto primary = eng.store().get("roster", "primary:bee");
    CHECK(primary.has_value());
    if (!primary) {
        eng.close();
        fs::remove_all(w.root);
        return;
    }
    const std::string session(primary->value.begin(), primary->value.end());
    CHECK(!session.empty());
    const auto check_row = [&](const std::string& key, const std::string& value) {
        const auto rec = eng.store().get("roster", key);
        CHECK(rec && std::string(rec->value.begin(), rec->value.end()) == value);
    };
    const auto check_bee_rows = [&] {
        check_row("ai:bee", "member");
        check_row("primary:bee", session);
        check_row("session:" + session, "bee");
    };
    check_bee_rows();
    const auto bus_state = eng.bus().snapshot();
    const auto endpoint = std::find_if(bus_state.sessions.begin(), bus_state.sessions.end(), [&](const auto& row) {
        return std::to_string(row.id) == session;
    });
    CHECK(endpoint != bus_state.sessions.end());
    if (endpoint == bus_state.sessions.end()) {
        eng.close();
        fs::remove_all(w.root);
        return;
    }
    // Match an accepted create request waiting for provisioning at the time of the roster read.
    const std::string request = "held-create";
    const std::string outbox = "session_create_outbox";
    nexus::app::store::Writer writer;
    writer.str("bee");
    writer.u64(endpoint->id);
    writer.u64(0);
    const auto waiting = writer.take();
    CHECK(eng.store().transact([&](nexus::app::store::Transaction& tx) {
        return tx.put(outbox, request, waiting);
    }).is_ok());

    write_text(ais_path, incomplete);
    fs::remove(w.root / "nexus-config" / "roster.last");    // no last files: the entry is set aside
    CHECK(eng.reload_configured_roster().ok());
    check_row("ai:ada", "admin");
    check_bee_rows();
    eng.close();

    const auto reopened = eng.open();
    CHECK(reopened.ok());
    if (reopened.ok()) {
        check_row("ai:ada", "admin");
        check_bee_rows();
        (void)eng.tick_bus();
        const auto deferred = eng.store().get(outbox, request);
        CHECK(deferred && deferred->value == waiting);
        CHECK(!eng.store().get("roster", "failed:" + request));
        eng.close();
    }

    write_text(ais_path, removed);
    const auto after_removal = eng.open();
    CHECK(after_removal.ok());
    if (after_removal.ok()) {
        check_row("ai:ada", "admin");
        CHECK(!eng.store().get("roster", "ai:bee"));
        CHECK(!eng.store().get("roster", "primary:bee"));
        CHECK(!eng.store().get("roster", "session:" + session));
        (void)eng.tick_bus();
        CHECK(!eng.store().get(outbox, request));
        CHECK(eng.store().get("roster", "failed:" + request).has_value());
        eng.close();
    }
    fs::remove_all(w.root);
}

// The person sees an aside line once. A second session of the admin, and a reload that
// changes nothing, do not add it again.
void test_aside_line_is_once() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const std::string ais =
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true},{"name":"bee","accounts":["pat"],"admin":false,"memory":"not-a-path"}]})";
    const std::string aside =
        "nexus-server: ais.json: the AI \"bee\" is set aside (invalid memory path); the other AIs stay";
    const Written w = write_roster(accounts, ais);
    write_launch(w.root);
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    nexus::app::engine::UnifiedServerEngine eng(cfg);
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "open failed: %s\n", opened.what.c_str());
        fs::remove_all(w.root);
        return;
    }
    std::string ada_sid;
    (void)transcript_text(eng, "ada", &ada_sid);
    CHECK(!ada_sid.empty());
    const auto* first = eng.drivers().session(ada_sid);
    CHECK(first != nullptr);
    auto count_in = [&](const std::string& sid) {
        int n = 0;
        const auto* snap = eng.drivers().session(sid);
        if (snap == nullptr) return 0;
        for (const auto& item : snap->transcript) {
            if (item.text == aside) ++n;
        }
        return n;
    };
    CHECK(count_in(ada_sid) == 1);
    const std::string tab = ada_sid + "-tab";
    auto tab_cfg = first->config;
    tab_cfg.session_id = tab;
    CHECK(eng.drivers().create_or_update_session(tab_cfg).is_ok());
    CHECK(count_in(tab) == 0);
    const auto again = eng.reload_configured_roster();
    CHECK(again.ok());
    CHECK(count_in(ada_sid) == 1);
    CHECK(count_in(tab) == 0);
    const auto third = eng.reload_configured_roster();
    CHECK(third.ok());
    CHECK(count_in(ada_sid) == 1);
    CHECK(count_in(tab) == 0);
    eng.close();
    fs::remove_all(w.root);
}

// A mistake in a file that was right before: nothing of the edit is used, the last files go on, and the person reads what is
// wrong and where. What a later right edit took away does not come back.
void test_a_mistake_goes_back_to_the_last_files() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const auto roster = [](const std::string& more) {
        return R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"default":"pat","admin":true})" + more + "]}";
    };
    const std::string three = roster(R"(,{"name":"bee","admin":true},{"name":"cy"})");
    const std::string two = roster(R"(,{"name":"cy"})");
    const Written w = write_roster(accounts, three);
    write_launch(w.root);
    const fs::path ais_json = w.root / "nexus-config" / "ais.json", accounts_json = w.root / "nexus-config" / "accounts.json";
    const auto open = [&](const std::string& what, const std::vector<std::string>& ais, const std::string& said) {
        nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
        nexus::app::engine::EngineConfig cfg;
        cfg.state_dir = w.root.string();
        cfg.clock_override = &clock;
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        const auto opened = eng.open();
        if (!opened.ok()) std::fprintf(stderr, "%s: %s\n", what.c_str(), opened.what.c_str());
        CHECK(opened.ok());
        if (!opened.ok()) return;
        nexus::app::engine::ConfiguredRoster r;
        CHECK(nexus::app::engine::load_configured_roster(w.root.string(), r).ok());
        if (r.ais != ais) std::fprintf(stderr, "%s: other AIs\n", what.c_str());
        CHECK(r.ais == ais);
        CHECK(eng.seat_is_admin("ada"));
        CHECK(eng.seat_is_admin("bee") == (std::find(ais.begin(), ais.end(), "bee") != ais.end()));
        const std::string transcript = transcript_text(eng, "ada", nullptr);
        if (!said.empty()) {
            if (transcript.find(said) == std::string::npos) std::fprintf(stderr, "%s: said %s\n", what.c_str(), transcript.c_str());
            CHECK(transcript.find(said) != std::string::npos);
            CHECK(transcript.find("the last ones that were right") != std::string::npos);
            CHECK(!eng.reload_configured_roster().ok());    // and a reload applies nothing, as v1's
        }
        eng.close();
    };
    const std::vector<std::string> all{"ada", "bee", "cy"}, rest{"ada", "cy"};
    open("right", all, "");
    write_text(ais_json, two);
    open("bee is gone", rest, "");
    write_text(ais_json, "{\n\"version\": 2,\n\"ais\": [,]\n}");
    open("a comma too many", rest, "line 3");
    write_text(ais_json, roster(R"(,{"name":"cy"},{"name":"bee","admin":true},{"name":"dot.ted"})"));
    open("bee comes back beside a mistake", rest, "dot.ted");
    write_text(ais_json, R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":"yes"},{"name":"cy","admin":true}]})");
    open("admin is no yes", rest, "\"admin\" that is not a boolean");
    write_text(ais_json, R"({"version":2,"ais":[{"name":"Ada","accounts":["pat"],"default":"pat","admin":true},{"name":"cy"}]})");
    open("a name in other letters", rest, "an AI keeps its name");
    fs::remove(ais_json);
    open("one file is gone", rest, "empty or missing");
    fs::remove(accounts_json);
    open("both are gone", rest, "empty or missing");
    write_text(accounts_json, accounts);
    write_text(ais_json, two);
    write_text(w.root / "nexus-config" / "driver-launch.json", "{\"version\":1,\"binaries\":{\"claude\":3}}");
    open("a drivers file that does not read", rest, "");
    fs::remove_all(w.root);
}

// No name that stops v2 stopped v1, and one that is not to be used takes nobody else with it.
void test_names_never_stop_the_open() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"my.acct","provider":"claude"},{"name":"my-acct","provider":"claude"},{"name":"My_Acct","provider":"codex"},{"name":"fine","provider":"claude"}]})";
    std::string ais = R"({"version":2,"ais":[{"name":"ada","accounts":["my.acct","my-acct","fine"],"default":"my-acct","admin":true})";
    for (const char* name : {"claude", "a.b", "recovery", "server", "Ada", "pat", "con", "", "../x", "12345678-1234-1234-1234-123456789abc"})
        ais += std::string(",{\"name\":\"") + name + "\"}";
    const Written w = write_roster(accounts, ais + "]}");
    write_launch(w.root);
    expect_open(w, [](nexus::app::engine::UnifiedServerEngine& eng) {
        CHECK(eng.seat_is_admin("ada"));
        CHECK(!transcript_text(eng, "ada", nullptr).empty());
    });
    fs::remove_all(w.root);
}

// The person's prompt to an AI that is then set aside waits, whole, and is sent once when the entry is mended.
void test_a_prompt_to_a_set_aside_ai_waits() {
    namespace sync = nexus::app::sync;
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const auto ais = [](const std::string& bee) {
        return R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true},{"name":"bee","accounts":["pat"])" + bee + "}]}";
    };
    const Written w = write_roster(accounts, ais(""));
    write_launch(w.root);
    const auto ais_path = w.root / "nexus-config" / "ais.json";
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::drivers::MockProcessHost host;
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;
    const std::string words = "what bee was asked";
    const auto left = [](nexus::app::engine::UnifiedServerEngine& eng) {
        return eng.store().list(sync::kKindPromptOutbox, "p/").size();
    };
    const auto times = [&](nexus::app::engine::UnifiedServerEngine& eng, const std::string& sid) {
        int n = 0;
        const auto* snap = eng.drivers().session(sid);
        if (snap == nullptr) return n;
        for (const auto& item : snap->transcript) n += item.text == words;
        for (const auto& waiting : snap->queue) n += waiting.text == words && !waiting.shown;
        return n;
    };
    std::string bee, ada;
    const auto enqueue = [&](nexus::app::engine::UnifiedServerEngine& eng, const std::string& sid, std::uint64_t n) {
        CHECK(eng.store().transact([&](nexus::app::store::Transaction& tx) {
            sync::SyncCommand cmd;
            cmd.client_id = "window";
            cmd.cmd_seq = n;
            cmd.name = sync::kCmdSessionSubmitPrompt;
            std::string id;
            return sync::enqueue_prompt_in_tx(tx, cmd, {sid, words}, id);
        }).is_ok());
    };
    {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        (void)transcript_text(eng, "ada", &ada);
        (void)transcript_text(eng, "bee", &bee);
        CHECK(!ada.empty() && !bee.empty());
        enqueue(eng, bee, 1);
        enqueue(eng, ada, 2);
        eng.close();
    }
    write_text(ais_path, ais(R"(,"memory":"not-a-path")"));
    fs::remove(w.root / "nexus-config" / "roster.last");    // no last files: the entry is set aside
    {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        for (int i = 0; i < 5; ++i) (void)eng.tick_bus();
        CHECK(times(eng, bee) == 0);
        CHECK(times(eng, ada) == 1);    // the others go on
        // Whatever would start bee's driver meets the same door: a message from another AI, its account's credits, a start.
        const auto of_bee = [&] {
            return std::count_if(host.spawned_specs().begin(), host.spawned_specs().end(),
                                 [](const auto& spec) { return spec.cwd.find("/work/bee") != std::string::npos; });
        };
        const auto before = of_bee();
        nexus::app::bus::SendRequest mail;
        mail.from_session = std::stoull(ada);
        mail.to = "bee";
        mail.subject = "wake";
        mail.body = "are you there";
        CHECK(eng.bus().send(mail).status.ok);
        for (int i = 0; i < 5; ++i) (void)eng.tick_bus();
        CHECK(of_bee() == before);
        (void)eng.drivers().clear_account_credits("pat");
        for (int i = 0; i < 5; ++i) (void)eng.tick_bus();
        CHECK(of_bee() == before);
        const auto started = eng.drivers().start_driver(bee);
        CHECK(!started.is_ok() && started.message().find("ais.json says of bee cannot be used") != std::string::npos);
        CHECK(of_bee() == before);
        CHECK(left(eng) == 1);
        eng.close();
    }
    write_text(ais_path, ais(""));
    for (int opens = 0; opens < 2; ++opens) {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        for (int i = 0; i < 5; ++i) (void)eng.tick_bus();
        CHECK(times(eng, bee) == 1);
        CHECK(left(eng) == 0);
        eng.close();
    }
    fs::remove_all(w.root);
}

// An AI taken out of ais.json is no AI of this nexus from the next start: a message to it is refused in v1's words, and
// what waited for it is returned to its sender. Put back, it is the same AI, in the session it had.
void test_an_ai_taken_out_and_put_back() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const auto ais = [](bool bee) {
        return std::string(R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true})") +
               (bee ? R"(,{"name":"bee","accounts":["pat"]})" : "") + "]}";
    };
    const Written w = write_roster(accounts, ais(true));
    write_launch(w.root);
    const fs::path ais_path = w.root / "nexus-config" / "ais.json";
    CHECK(fs::exists(ais_path));
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    std::string ada, bee, waited;
    const auto send = [&](nexus::app::engine::UnifiedServerEngine& eng) {
        nexus::app::bus::SendRequest mail;
        mail.from_session = std::stoull(ada);
        mail.to = "bee";
        mail.subject = "plan";
        mail.body = "are you there";
        return eng.bus().send(mail);
    };
    {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        (void)transcript_text(eng, "ada", &ada);
        (void)transcript_text(eng, "bee", &bee);
        CHECK(!ada.empty() && !bee.empty());
        CHECK(eng.bus().set_duty("bee", nexus::app::bus::Duty::Off).ok);
        const auto sent = send(eng);
        CHECK(sent.status.ok);
        waited = sent.message_id;
        eng.close();
    }
    write_text(ais_path, ais(false));
    for (int opens = 0; opens < 2; ++opens) {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        const auto refused = send(eng);
        CHECK(!refused.status.ok && refused.status.message.find("bee is not an AI of this nexus") == 0);
        CHECK(eng.bus().delivery_status("ada", waited).find("RETURNED: bee is no longer an AI of this nexus") == 0);
        eng.close();
    }
    write_text(ais_path, ais(true));
    for (int opens = 0; opens < 2; ++opens) {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        const auto sent = send(eng);
        CHECK(sent.status.ok && sent.target_session == std::stoull(bee));
        std::string again;
        (void)transcript_text(eng, "bee", &again);
        CHECK(again == bee);
        eng.close();
    }
    fs::remove_all(w.root);
}

// The line about a damaged store goes to a tab that is open, and is not taken for told in one nobody sees.
void test_store_damage_is_told_in_an_open_tab() {
    const std::string accounts =
        R"({"version":3,"owner":"pat","accounts":[{"name":"pat","provider":"claude","billing":"subscription"}]})";
    const Written w = write_roster(accounts,
        R"({"version":2,"ais":[{"name":"ada","accounts":["pat"],"admin":true},{"name":"bee","accounts":["pat"]}]})");
    write_launch(w.root);
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);
    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = w.root.string();
    cfg.clock_override = &clock;
    std::string ada, bee;
    {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(fs::exists(w.root / "store" / "snapshot"));       // the first open leaves one to go on from
        (void)transcript_text(eng, "ada", &ada);
        (void)transcript_text(eng, "bee", &bee);
        CHECK(!ada.empty() && !bee.empty());
        CHECK(eng.bus().archive_session(std::stoull(ada)).ok);
        CHECK(!eng.drivers().tab_is_open(ada));
        CHECK(eng.store().transact([](nexus::app::store::Transaction& tx) {
            return tx.put("made", "last", nexus::app::store::Bytes{1, 2, 3});
        }).is_ok());
        eng.close();
    }
    {
        std::fstream log(w.root / "store" / "log", std::ios::in | std::ios::out | std::ios::binary);
        log.seekp(-1, std::ios::end);
        log.put('\x7f');
    }
    for (int opens = 0; opens < 2; ++opens) {
        nexus::app::engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        (void)eng.tick_bus();
        int open_tabs = 0;
        for (const auto& sid : eng.drivers().session_ids()) {
            const auto* snap = eng.drivers().session(sid);
            int n = 0;
            for (const auto& item : snap->transcript) n += item.text.find("could not be read and are not in use") != std::string::npos;
            if (sid == ada) CHECK(n == 0);
            else if (eng.drivers().tab_is_open(sid)) open_tabs += n;
        }
        CHECK(open_tabs == 1);
        CHECK(!eng.store().get("made", "last"));
        eng.close();
    }
    fs::remove_all(w.root);
}

int main() {
    test_an_ai_taken_out_and_put_back();
    test_store_damage_is_told_in_an_open_tab();
    test_a_prompt_to_a_set_aside_ai_waits();
    test_a_mistake_goes_back_to_the_last_files();
    test_names_never_stop_the_open();
    test_bad_account_object();
    test_incomplete_accounts_preserve_usage_until_confirmed_removal();
    test_aside_line_is_on_the_window_session();
    test_incomplete_roster_keeps_stored_ai_and_tab();
    test_aside_line_is_once();
    test_ais_not_json();
    test_no_admin();
    test_recovery_not_admin_on_ada();
    test_dotted_name_not_admin_on_ada();
    test_mixed_harness_set_aside();
    test_only_harness_kept();
    test_folded_account_names();
    test_nonbool_admin_does_not_spread();
    test_person_sees_aside_and_bee_returns();
    test_incomplete_roster_preserves_vault_admin_until_confirmed_removal();
    test_absent_files_keep_vault_admin();
    std::printf("roster_aside_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
