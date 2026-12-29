// What v1's server was given, on the made-up v1 of importer_v1_fixture.h make_v1_given (row 5.3): the kinds cairns,
// credential_names, reserve, tool_grants, fleet_config and services.
//
//   stopped     every file is at its place, byte for byte and this login's alone; the runs, the leases and a write cut short
//               are not; the pool has v1's slots and no lease; what nothing in v2 reads is named
//   running     while v1 holds its store lock (a stand-in here), the grants, the fleet's configuration and the services are
//               left, each with one notice, and the rest is carried
//   grants      a tool-grants v1 grants nothing by (others can read it, a link, two names, too long) gives v2 an empty one,
//               never its lines; a v1 with none gives an empty one; the state directory owns its grants from then on, also
//               when the file is deleted; not after an import of a running v1
//   untrusted   a fleet file, a directory or a manifest another login could write is left and named, and so is one with two
//               names or a link; the journal goes only with its state; a damaged capacity or credentials.json is left and the import goes on
#include "../importer.h"
#include "../importer_gate.h"
#include "importer_v1_fixture.h"

#include "../../engine/jobs_store.h"
#include "../../store/fs.h"
#include "../../store/store.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <fcntl.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;
namespace store = nexus::app::store;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Run {
    std::string path, v1, to;
    ImportReport rep;
    Run() {
        std::string tmpl = (fs::current_path() / "given-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        v1 = path + "/v1";
        to = path + "/v2";
        make_v1_whole(v1);
        make_v1_given(v1);
    }
    ~Run() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    void import() {
        ImportOptions o;
        o.from = v1;
        o.to = to;
        o.home_dir = path + "/home";
        fs::create_directories(o.home_dir);
        const Status st = run_import(o, rep);
        check(st.ok(), "the import succeeds: " + st.message);
    }
    std::string notices(const std::string& kind) const {
        std::string all;
        for (const auto& [name, line] : rep.notices) {
            if (name == kind) all += line + "\n";
        }
        return all;
    }
    std::uint64_t count(const std::string& kind) const {
        for (const auto& [name, tally] : rep.kinds) {
            if (name == kind) return tally.count;
        }
        check(false, "the report has the kind " + kind);
        return 0;
    }
    Status release() const {
        GateOptions g;
        g.from = v1;
        g.to = to;
        GateReport gate;
        return release_v1_gate(g, gate);
    }
    bool same(const std::string& rel) const {
        struct stat st {};
        return ::lstat((to + "/" + rel).c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0077) == 0 &&
               slurp(to + "/" + rel) == slurp(v1 + "/" + rel);
    }
    bool has(const std::string& rel) const { return fs::exists(fs::symlink_status(to + "/" + rel)); }
};

const std::vector<std::string> kAlways{"cairn/1/sessions/nexus-1.md", "cairn/1/entries/nexus-1/beans.json",
                                       "cairn/1/log.jsonl", "nexus-config/credentials.json"};
const std::vector<std::string> kAtSwitch{"tool-grants", "fleet-config/state.json", "fleet-config/history.jsonl",
                                         "fleet-config/commit-guard",
                                         "fleet-config/profiles/shed/profile.json",
                                         "fleet-config/profiles/shed/inventory.yml", "services.json"};

void stopped() {
    Run r;
    r.import();
    for (const auto* list : {&kAlways, &kAtSwitch}) {
        for (const std::string& rel : *list) check(r.same(rel), rel + " is v1's, and this login's alone");
    }
    check(!r.has("fleet-config/runs") && !r.has("reserve") && !r.has("cairn/1/entries/nexus-1/beans.json.0a1b.tmp"),
          "no finished run, no lease, no write cut short");
    check(r.count("cairns") == 3 && r.count("credential_names") == 2 && r.count("reserve") == 1 &&
              r.count("tool_grants") == 2 && r.count("fleet_config") == 5 && r.count("services") == 1,
          "the counts are v1's");
    check(slurp(r.to + "/nexus-config/driver-launch.json") ==
              "{\"binaries\":{\"claude\":\"/made/up/claude\",\"codex\":\"/made/up/codex\"},\"version\":1}\n",
          "each harness's program is the one v1's drivers names: " + slurp(r.to + "/nexus-config/driver-launch.json"));
    check(slurp(r.to + "/config") == "machine shed-1\nasked-every 7\ndashboard http://127.0.0.1:8080/ Fences\n",
          "the config has the machine's name, how often the questions are asked and the dashboard, nothing else");
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, r.to + "/store", opts, st).is_ok(), "the v2 store opens");
    int capacity = 0;
    std::vector<nexus::app::jobs::ReserveLease> leases;
    check(st && nexus::app::engine::A2ReserveStore(*st).load(capacity, leases).ok() && capacity == 8 && leases.empty(),
          "the pool has eight slots, all free");
    check(r.notices("cairns").find("does not read them yet") != std::string::npos &&
              r.notices("services").find("nothing in v2 starts services yet") != std::string::npos,
          "what nothing in v2 uses yet is named");
    check(r.notices("tool_grants").find("give nothing yet: birch reserve.set") != std::string::npos &&
              r.notices("tool_grants").find("registry.machine.set") == std::string::npos,
          "so is a power v2 does not ask the grants for: " + r.notices("tool_grants"));
    check(r.notices("fleet_config").find("do not read it yet") != std::string::npos &&
              r.notices("reserve").find("does not use that pool yet") != std::string::npos &&
              r.notices("dashboards").find("`asked-every` is carried") != std::string::npos &&
              r.notices("credential_names").empty(),
          "and what else is carried for later");
    check(state_dir_owns_grants(r.to), "the state directory owns its grants");
    fs::remove(r.to + "/tool-grants");
    check(state_dir_owns_grants(r.to), "also once the person deleted them all: v1's never come back");
}

void running() {
    Run r;
    const int lock = ::open((r.v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
    check(lock >= 0 && ::flock(lock, LOCK_EX | LOCK_NB) == 0, "a stand-in for v1 holds its store lock");
    r.import();
    for (const std::string& rel : kAlways) check(r.same(rel), rel + " is carried from a running v1");
    for (const std::string& rel : kAtSwitch) check(!r.has(rel), rel + " is not");
    for (const char* kind : {"tool_grants", "fleet_config", "services"}) {
        const std::string said = r.notices(kind);
        check(said.find("at the switch only") != std::string::npos && said.find('\n') + 1 == said.size() && r.count(kind) == 0,
              std::string(kind) + " says so, once: " + said);
    }
    check(!state_dir_owns_grants(r.to), "v2 still reads v1's grants");
    ::close(lock);
    const Status refused = r.release();
    check(refused.code == StatusCode::Refused && refused.message.find("made while v1 ran") != std::string::npos,
          "and such an import is not released: " + refused.message);
    Run whole;
    whole.import();
    const Status st = whole.release();
    check(st.ok(), "one of a stopped v1 is: " + st.message);
}

// A release under a limit of open files far below the number of notes kept: it holds none of them open.
void many_notes() {
    Run r;
    for (int i = 0; i < 100; ++i) {
        fixture_put(r.v1 + "/cairn/1/entries/nexus-1/note" + std::to_string(i) + ".json", "{\"id\":\"n\"}\n");
        check(::chmod((r.v1 + "/cairn/1/entries/nexus-1/note" + std::to_string(i) + ".json").c_str(), 0600) == 0, "chmod");
    }
    r.import();
    check(r.count("cairns") == 103, "every note is carried");
    struct rlimit was {};
    check(::getrlimit(RLIMIT_NOFILE, &was) == 0, "getrlimit");
    struct rlimit tight = was;
    tight.rlim_cur = tight.rlim_max = 40;
    check(::setrlimit(RLIMIT_NOFILE, &tight) == 0, "the hard limit goes to 40");  // last of all: it cannot go up again
    const Status st = r.release();
    check(st.ok(), "the release succeeds: " + st.message);
}

void grants() {
    const std::vector<std::pair<std::string, std::function<void(const std::string&)>>> bad{
        {"one others can read", [](const std::string& p) { check(::chmod(p.c_str(), 0640) == 0, "chmod"); }},
        {"a link", [](const std::string& p) { fs::rename(p, p + ".real"); fs::create_symlink("tool-grants.real", p); }},
        {"one with two names", [](const std::string& p) { fs::create_hard_link(p, p + ".too"); }},
        {"one over 64 KiB", [](const std::string& p) {
             std::ofstream(p, std::ios::app) << "#" << std::string(65536, 'x') << "\n";
         }},
    };
    for (const auto& [what, spoil] : bad) {
        Run r;
        spoil(r.v1 + "/tool-grants");
        r.import();
        check(r.has("tool-grants") && slurp(r.to + "/tool-grants").empty() && r.count("tool_grants") == 0,
              what + " gives v2 no grant");
        check(r.notices("tool_grants").find("v1 grants nothing") != std::string::npos, "and says why: " + what);
    }
    const std::string secret = "birch secrets.exec-name.MADE_UP_" + std::string(60, 'A');
    for (const auto& [line, good] : {std::pair<std::string, bool>{secret, true}, {"_x registry.machine.set", false}, {"birch", false}}) {
        Run r;
        std::ofstream(r.v1 + "/tool-grants", std::ios::app) << line << "\n";
        r.import();
        const std::string said = r.notices("tool_grants");
        check(r.same("tool-grants") && (said.find("grants nothing in v2") == std::string::npos) == good &&
                  (said.find(secret) != std::string::npos) == (line == secret),
              "a line v1 takes or not (" + line + "): " + said);
    }
    Run none;
    fs::remove(none.v1 + "/tool-grants");
    none.import();
    check(none.has("tool-grants") && slurp(none.to + "/tool-grants").empty() && none.notices("tool_grants").empty(),
          "a v1 with no grants gives an empty file, and no notice");
}

void untrusted() {
    Run r;
    const std::string fleet = r.v1 + "/fleet-config";
    check(::chmod((fleet + "/state.json").c_str(), 0666) == 0 && ::chmod((fleet + "/profiles/shed").c_str(), 0777) == 0 &&
              ::chmod((r.v1 + "/services.json").c_str(), 0620) == 0,
          "chmod");
    fs::create_symlink("log.jsonl", r.v1 + "/cairn/1/other.jsonl");
    fs::create_hard_link(r.v1 + "/cairn/1/log.jsonl", r.v1 + "/cairn/1/log2");
    fixture_put(r.v1 + "/reserve/capacity", "many\n");
    fixture_put(r.v1 + "/nexus-config/credentials.json", "{\"version\":");
    fixture_put(r.v1 + "/drivers", "driver claude /made/up/node /made/up/main.js --claude /made/up/old-claude\n"
                                   "driver claude /made/up/node /made/up/main.js\n"
                                   "primary-driver codex [\"/made/up/python\", \"--binary\", \"/made/up/two  words\"]\n"
                                   "primary-driver grok [\"/made/up/python\", 7, \"--binary\", \"/made/up/grok\"]\n"
                                   "primary-driver muse [\"python\", \"--binary\", \"/made/up/muse\"]\n"
                                   "driver antigravity [\"/made/up/python\", \"--binary\", \"/made/up/agy\"]\n");
    fixture_put(r.v1 + "/config", "claude /made/up/other claude\nclaude /made/up/third\n");
    // two names, and beside them another file named as a write's own; a third name, which may be anywhere
    fixture_put(r.v1 + "/cairn/1/log.jsonl.5.tmp", "another\n");
    fixture_put(r.v1 + "/cairn/1/three.json", "{}\n");
    fs::create_hard_link(r.v1 + "/cairn/1/three.json", r.v1 + "/cairn/1/three.json.6.tmp");
    fs::create_hard_link(r.v1 + "/cairn/1/three.json", r.path + "/outside");
    fs::create_hard_link(r.v1 + "/cairn/1/entries/nexus-1/beans.json", r.v1 + "/cairn/1/entries/nexus-1/beans.json.77.tmp");
    r.import();
    const std::string said = r.notices("fleet_config") + r.notices("services") + r.notices("cairns") + r.notices("reserve") +
                             r.notices("credential_names");
    for (const char* rel : {"fleet-config/state.json", "fleet-config/profiles/shed", "services.json", "cairn/1/other.jsonl",
                            "cairn/1/log.jsonl", "cairn/1/log2", "cairn/1/three.json", "nexus-config/credentials.json"}) {
        check(!r.has(rel) && said.find(std::string(rel) + " is not carried: ") != std::string::npos,
              std::string(rel) + " is left and named");
    }
    check(said.find("reserve/capacity is not a number") != std::string::npos, "and so is the capacity");
    check(slurp(r.to + "/nexus-config/driver-launch.json") ==
              "{\"binaries\":{\"claude\":\"/made/up/other claude\",\"codex\":\"/made/up/two  words\"},\"version\":1}\n",
          "the last line of a harness counts, then the installing AI's own command, then the config's claude; a line v1 refuses "
          "names none: " + slurp(r.to + "/nexus-config/driver-launch.json"));
    check(r.same("cairn/1/entries/nexus-1/beans.json") && !r.has("cairn/1/entries/nexus-1/beans.json.77.tmp"),
          "a note whose write was cut after it was whole is carried, once");
    fs::remove(r.v1 + "/drivers");
    fs::remove(r.v1 + "/config");
    fs::remove_all(r.to);
    r.import();
    check(!r.has("nexus-config/driver-launch.json") &&
              r.notices("driver_launch").find("names no program for claude") != std::string::npos,
          "with none named, the harness the AIs run is named: " + r.notices("driver_launch"));
    check(!r.has("fleet-config/history.jsonl") && said.find("history.jsonl is not carried: it and fleet-config/state.json") !=
                                                      std::string::npos,
          "the journal does not go without its state");
    check(::chmod((fleet + "/state.json").c_str(), 0600) == 0 && ::chmod((r.v1 + "/nexus-config/credentials.json").c_str(), 0664) == 0 &&
              ::chmod((fleet + "/profiles/shed").c_str(), 0700) == 0 && ::chmod(fleet.c_str(), 0775) == 0,
          "chmod");
    fixture_put(r.v1 + "/nexus-config/credentials.json", "{\"version\":1,\"mail\":{\"birch\":\"BIRCH_MAIL\"}}\n");
    fs::remove_all(r.to);
    r.import();
    check(!r.has("nexus-config/credentials.json") &&
              r.notices("credential_names").find("another login could write it") != std::string::npos,
          "names another login could have written are left, though they read");
    check(!r.has("fleet-config/profiles") &&
              r.notices("fleet_config").find("fleet-config/profiles is not carried: another login could write in fleet-config") != std::string::npos,
          "and so are the profiles in a directory another login can write in: " + r.notices("fleet_config"));
    check(r.same("fleet-config/state.json") && r.same("fleet-config/history.jsonl") && r.same("fleet-config/commit-guard"),
          "but not the files v1 looks at by themselves");
    check(::chmod((r.v1 + "/nexus-config/credentials.json").c_str(), 0600) == 0 &&
              ::chmod((r.v1 + "/nexus-config").c_str(), 0775) == 0,
          "chmod");
    fs::remove_all(r.to);
    r.import();
    check(r.same("nexus-config/credentials.json"), "nor the names, whoever can write beside them");
}

}  // namespace

int main() {
    stopped();
    running();
    grants();
    untrusted();
    many_notes();  // last: its limit stays
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_given_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_given_test: all checks passed\n");
    return 0;
}
