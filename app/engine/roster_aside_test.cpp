// A bad entry in accounts.json or ais.json is set aside. The other accounts and AIs still load.
// Made-up names only: pat, ada. recovery, a.b, claude, Main and main are the entries under test.
#include "app/engine/engine.h"
#include "app/engine/roster_aside.h"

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
    CHECK(has_line(d, "nexus-server: ais.json: the file is not a JSON object and is set aside; no AIs are loaded from it"));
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
    CHECK(has_account(d, "Main"));
    CHECK(!has_account(d, "main"));
    const auto* ada = find_ai(d, "ada");
    CHECK(ada != nullptr && !ada->admin);
    CHECK(ada != nullptr && ada->accounts.empty());
    CHECK(ada != nullptr && ada->preferred.empty());
    CHECK(has_line(d, "nexus-server: accounts.json: the account \"main\" is set aside (vault name collides with \"Main\"); the other accounts stay"));
    CHECK(has_line(d, kNoAdmin));
    check_bytes(w);

    nexus::app::engine::ConfiguredRoster roster;
    const auto loaded = nexus::app::engine::load_configured_roster(w.root.string(), roster);
    CHECK(loaded.ok());
    CHECK(roster.admin_name.empty());
    CHECK(roster.ais.size() == 1 && roster.ais[0] == "ada" && !roster.is_admin[0]);
    CHECK(roster.accounts.size() == 1 && roster.accounts[0].empty());
    CHECK(roster.account_names.size() == 1 && roster.account_names[0] == "Main");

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

}  // namespace

int main() {
    test_bad_account_object();
    test_ais_not_json();
    test_no_admin();
    test_recovery_not_admin_on_ada();
    test_dotted_name_not_admin_on_ada();
    test_mixed_harness_set_aside();
    test_only_harness_kept();
    test_folded_account_names();
    test_nonbool_admin_does_not_spread();
    std::printf("roster_aside_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
