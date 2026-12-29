// v1's server config as v1.0.80 reads it (app/migration/v1_parsers.cpp parse_v1_server_config).
//
//   dashboard_lines   `dashboard <url> <name>` and v1.0.80's `dashboard id=<id> <url> <name>`: the id is the profile
//                     key, never part of the address; the name is whole, spaces and words like id=x in it; an id=
//                     with nothing after it, or no id, refuses (src/sync/dashboards.cpp parseDashboardLine)
//
//   login_recipients  each account's one login goes to one AI: whose default it is, else the first that lists it
//
// Made-up addresses only; no files, no time, no network.
#include "../v1_json.h"
#include "../v1_parsers.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace nexus::app::migration;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

void dashboard_lines() {
    V1ServerSettings s;
    const Status st = parse_v1_server_config(
        "dashboard http://board.example:8080/ Sprint board\n"
        "dashboard id=fleet https://fleet.example/view Fleet  view id=x\n"
        "dashboard\tid=cards\t http://cards.example/ Cards\n",
        s);
    check(st.ok(), "three dashboard lines read: " + st.message);
    check(s.dashboards.size() == 3, "three dashboards");
    if (s.dashboards.size() != 3) return;
    check(s.dashboards[0].url == "http://board.example:8080/" && s.dashboards[0].name == "Sprint board" &&
              s.dashboards[0].id.empty(),
          "a line without an id: its address and name, no id");
    check(s.dashboards[1].id == "fleet" && s.dashboards[1].url == "https://fleet.example/view" &&
              s.dashboards[1].name == "Fleet  view id=x",
          "id=<id> is the id, not the address; the name is whole");
    check(s.dashboards[2].id == "cards" && s.dashboards[2].url == "http://cards.example/" &&
              s.dashboards[2].name == "Cards",
          "tabs between the fields");

    for (const char* bad : {"dashboard id= http://x.example/ X\n", "dashboard id=only\n",
                            "dashboard id=a http://x.example/\n"}) {
        V1ServerSettings b;
        check(!parse_v1_server_config(bad, b).ok(), std::string("refused: ") + bad);
    }
}

}  // namespace

void login_recipients() {
    const std::vector<std::string> ais = {"ada", "bo", "cy"};
    const std::vector<std::string> defaults = {"one", "two", "two"};
    const std::vector<std::vector<std::string>> linked = {{"one", "spare"}, {"two", "one", "spare"}, {"two", "last"}};
    const auto to = [&](const char* account) { return designated_login_seed_recipient(account, ais, defaults, linked); };
    check(to("one") == "ada" && to("two") == "bo", "the AI whose default it is, the first of two");
    check(to("spare") == "ada" && to("last") == "cy", "no AI's default: the first that lists it");
    check(to("nobodys").empty() && to("").empty(), "one that no AI has goes nowhere");
    check(designated_login_seed_recipient("spare", ais, defaults).empty(), "with no lists given, a default's alone");
}

int main() {
    dashboard_lines();
    login_recipients();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_v1_config_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_v1_config_test: all checks passed\n");
    return 0;
}
