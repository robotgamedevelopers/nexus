// v1 parity, PORTS row 52 (v1.0.72, PR #1764): automatic config pushes are deferred during macOS background startup.
// Drives v2's config-repository push (row's v2 home: A12 app/edges, config repo; S5) with the step script in
// tests/fixtures/v1-parity/row-52/cases.tsv. Done check: a background start sees no push until the deferral ends, then
// one push carrying the deferred upgrade and the later edit.
//
// Usage: row52_startup_push_deferral_test <cases.tsv> <scratch dir>
// Exit 0: every case passes. Exit 1: a case failed, or v2 has no config-repository push to drive (today's state).
// Exit 2: usage or a malformed fixture.
//
// Remotes are local bare repositories under the scratch dir; nothing touches the network, a keychain or credentials.
// The adapter below is the one place a port fills in: Row52Repo's ops over v2's config repository. Until
// app/edges/config_repo.h exists, the adapter reports every case as unported.

#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "../common/v1_check.h"

namespace {

struct Step {
    std::string kase;
    int step = 0;
    std::string op;
    std::string arg;
    std::string expect;
};

// One case's config repository with its remote, as the ops of cases.tsv see it. Every answer is the fixture's text:
// "ok", "1"/"0", a note or log line, "(empty)", "(none)", a registry name ("seed"/"other"), or a push result.
class Row52Repo {
public:
    virtual ~Row52Repo() = default;
    virtual std::string run(const std::string& op, const std::string& arg) = 0;
};

// The macOS end-of-startup check, as v1's Server::restoreAll does it (main 01058c7a src/server/server.cpp:1084-1091):
// one log line when a push is wanted and the deferral took it.
const char* const kDeferLog =
    "nexus-server: config push: startup outside the login session; the upgrade is committed locally and the next "
    "config commit will push it too";

}  // namespace

#if defined(__has_include)
#if __has_include("app/edges/config_repo.h")
#define ROW52_V2_CONFIG_REPO 1
#endif
#endif

#if defined(ROW52_V2_CONFIG_REPO)
#include "app/edges/config_repo.h"
// Port adapter: map each op onto v2's config repository. v1's names (main 01058c7a src/server/config_repo.h) are
// open, setRemote, keepSeed, keep, pushWanted, pushRunning, notes, deferStartupPush, committed, pushStart/pushServe;
// a port that keeps them only has to fill in make_repo's construction and the two registries.
#include "tests/behaviour/v1-parity/row-52/row52_adapter.h"
#else
namespace {
std::unique_ptr<Row52Repo> make_repo(const std::string& /*dir*/, const std::string& /*remote*/) { return nullptr; }
}  // namespace
#endif

namespace {

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
        s.replace(at, from.size(), to);
    }
    return s;
}

bool read_cases(const std::string& path, std::vector<Step>* out, std::string* why) {
    std::ifstream in(path);
    if (!in) {
        *why = "cannot read " + path;
        return false;
    }
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) f.push_back(cell);
        if (f.size() == 4) f.push_back("");
        if (f.size() != 5) {
            *why = path + ":" + std::to_string(n) + ": want 5 tab-separated fields";
            return false;
        }
        Step s;
        s.kase = f[0];
        s.step = std::stoi(f[1]);
        s.op = f[2];
        s.arg = f[3];
        s.expect = f[4];
        out->push_back(s);
    }
    if (out->empty()) {
        *why = path + ": no cases";
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row52_startup_push_deferral");
    // Startup push deferral is not ported (row 3.8).
    v1p::expected_fail({
        {"A", "startup push deferral is not ported"},
        {"B", "startup push deferral is not ported"},
        {"C", "startup push deferral is not ported"},
        {"D", "startup push deferral is not ported"},
        {"E", "startup push deferral is not ported"},
    });
    SETUP(argc == 3, "usage: row52_startup_push_deferral_test <cases.tsv> <scratch dir>");
    std::vector<Step> steps;
    std::string why;
    SETUP(read_cases(argv[1], &steps, &why), "row52: " + why);
    const std::string scratch = argv[2];
    std::map<std::string, std::vector<Step>> cases;
    std::vector<std::string> order;
    for (const auto& s : steps) {
        if (cases.find(s.kase) == cases.end()) order.push_back(s.kase);
        cases[s.kase].push_back(s);
    }

    int failed = 0;
    for (const auto& name : order) {
        v1p::Case in_case(name);
        const std::string dir = scratch + "/" + name + "/nexus-config";
        const std::string remote = scratch + "/" + name + "/remote.git";
        std::unique_ptr<Row52Repo> repo = make_repo(dir, remote);
        if (!CHECK_V1(repo != nullptr, "row52 case " + name + ": v2 has no config-repository push to drive (no "
                                       "app/edges/config_repo.h); PORTS row 52 is unported")) {
            ++failed;
            continue;
        }
        bool ok = true;
        std::string detail;
        for (const auto& s : cases[name]) {
            const std::string arg = replace_all(s.arg, "{remote}", remote);
            const std::string want = replace_all(s.expect, "{remote}", remote);
            std::string got = repo->run(s.op, arg);
            if (s.op == "startup" && got == "log") got = kDeferLog;
            if (got != want) {
                detail = "row52 case " + name + " step " + std::to_string(s.step) + " (" + s.op + " " + arg +
                         "): want [" + want + "] got [" + got + "]";
                ok = false;
                break;
            }
        }
        if (CHECK_V1(ok, detail)) {
            std::printf("PASS row52 case %s\n", name.c_str());
        } else {
            ++failed;
        }
    }
    std::printf("row52: %zu cases, %d failed\n", order.size(), failed);
    return v1p::finish();
}
