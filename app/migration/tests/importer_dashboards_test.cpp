// The dashboards kind (row 5.3): v1's config dashboard lines into <to>/config, read with v1.0.80's rules.
//
//   carried    a plain line and an id=<id> line land in <to>/config in v1's order and form; the count is two; the
//              config's other settings are not carried
//   refused    a line v1.0.80 refuses (not http, an id with a space-less tail, a name given twice, an id given twice,
//              a line with no value) is not carried, and each is a notice naming its line, in the report and the
//              receipt
//   none       a v1 with no config, or none with a dashboard line: count 0 and no <to>/config
//
// Made-up addresses only; everything lives under the test's own working directory.
#include "../importer.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using nexus::app::migration::testing::fixture_put;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "dash-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        char buf[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), buf) != nullptr) path = buf;
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

const KindTally* tally_of(const ImportReport& rep, const std::string& kind) {
    for (const auto& [name, t] : rep.kinds) {
        if (name == kind) return &t;
    }
    return nullptr;
}

Status import(const std::string& from, const std::string& to, ImportReport& rep) {
    ImportOptions o;
    o.from = from;
    o.to = to;
    return run_import(o, rep);
}

void carried_and_refused() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    fixture_put(v1 + "/config",
                "# made-up settings\n"
                "machine studio-a\n"
                "dashboard http://board.example:8080/ Sprint board\n"           // line 3: carried
                "dashboard  id=fleet\thttps://fleet.example/v  Fleet view \r\n"  // line 4: carried
                "dashboard ftp://files.example/ Files\n"                         // line 5: not http
                "dashboard id=x\n"                                               // line 6: no address
                "dashboard https://other.example/ Sprint board\n"                // line 7: name twice
                "dashboard id=fleet https://third.example/ Third\n"              // line 8: id twice
                "dashboard\n");                                                  // line 9: no value
    ImportReport rep;
    const Status st = import(v1, to, rep);
    check(st.ok(), "the import succeeds: " + st.message);
    check(slurp(to + "/config") ==
              "machine studio-a\ndashboard http://board.example:8080/ Sprint board\ndashboard id=fleet https://fleet.example/v Fleet view\n",
          "the machine's name and the two lines v1.0.80 takes are in <to>/config, in v1's order and form: " + slurp(to + "/config"));
    const KindTally* tally = tally_of(rep, "dashboards");
    check(tally != nullptr && tally->count == 2, "two dashboards carried");
    std::vector<std::string> lines;
    for (const auto& [kind, line] : rep.notices) {
        if (kind == "dashboards") lines.push_back(line);  // the roster's memories have one of their own
    }
    check(lines.size() == 5, "five lines refused, each a notice (" + std::to_string(lines.size()) + ")");
    const char* want[] = {"config line 5: ", "config line 6: ", "config line 7: ", "config line 8: ",
                          "config line 9: "};
    for (std::size_t i = 0; i < lines.size() && i < 5; ++i) {
        check(lines[i].rfind(want[i], 0) == 0 && lines[i].find("not carried") != std::string::npos,
              "notice " + std::to_string(i) + " names its line: " + lines[i]);
    }
    check(lines.size() == 5 && lines[0].find("not http:// or https://") != std::string::npos &&
              lines[2].find("given twice") != std::string::npos && lines[3].find("id fleet") != std::string::npos,
          "each notice says why, as v1.0.80 would");
    const std::string receipt = slurp(to + "/" + kImportReceiptName);
    check(receipt.find("notice\tdashboards\tconfig line 5: ") != std::string::npos &&
              receipt.find("notice\tdashboards\tconfig line 9: ") != std::string::npos,
          "the receipt holds the notices");
}

void none() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    fixture_put(v1 + "/house/rough-edges", "edge\n");
    ImportReport rep;
    check(import(v1, t.path + "/v2a", rep).ok(), "a v1 with no config imports");
    const KindTally* tally = tally_of(rep, "dashboards");
    check(tally != nullptr && tally->count == 0 && !fs::exists(t.path + "/v2a/config"), "no config: nothing carried");
    fixture_put(v1 + "/config", "machine studio-a\nasked-every 7\nmachine studio-b\n");
    check(import(v1, t.path + "/v2b", rep).ok(), "a v1 config with no dashboard imports");
    check(slurp(t.path + "/v2b/config") == "machine studio-a\nasked-every 7\n" &&
              std::count_if(rep.notices.begin(), rep.notices.end(), [](const auto& n) { return n.first == "dashboards"; }) == 2 &&
              std::any_of(rep.notices.begin(), rep.notices.end(),
                          [](const auto& n) { return n.second.find("config line 3: `machine` is set again") == 0; }),
          "no dashboard line: the machine's first name and how often the questions are asked");
    check(std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.first == "dashboards" &&
                     n.second == "`asked-every` is carried in config: v2 asks the AIs the three questions every 7 days";
          }), "and that v2 asks them so");
    fixture_put(v1 + "/config", "asked-every weekly\n");
    check(import(v1, t.path + "/v2c", rep).ok() && !fs::exists(t.path + "/v2c/config"), "an asked-every v1 refuses is left");
    check(std::any_of(rep.notices.begin(), rep.notices.end(), [](const auto& n) {
              return n.first == "dashboards" && n.second.find("config line 1: `asked-every`") == 0;
          }), "and named");
}

}  // namespace

int main() {
    carried_and_refused();
    none();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_dashboards_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_dashboards_test: all checks passed\n");
    return 0;
}
