// The registry kind: v1's nova-registry.json into <to>/nexus-config/nova-registry.json, where v2's nexus_ssh reads it.
//
//   carried    the bytes as v1 has them, count 1, though they are no JSON v1 would take: v2 refuses them as v1 does
//   none       a v1 without the file: count 0 and none in v2, so the default holds in both
//   refused    over v1's 64 KiB, a link, or a file others may write (v1 ReadOwned; another login's is the same check): the import refuses and says so, with nothing carried
//
// Made-up addresses only; everything lives under the test's own working directory.
#include "../importer.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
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
        std::string tmpl = (fs::current_path() / "registry-XXXXXX").string();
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

void carried_or_none() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    fixture_put(v1 + "/house/rough-edges", "edge\n");
    ImportReport rep;
    check(import(v1, t.path + "/none", rep).ok(), "a v1 with no registry file imports");
    const KindTally* tally = tally_of(rep, "registry");
    check(tally != nullptr && tally->count == 0 && !fs::exists(t.path + "/none/nexus-config/nova-registry.json"),
          "none in v1: none in v2");
    int n = 0;
    for (const std::string& text : {std::string("{\"dsn\": \"postgres://reader@db.example/fleet\",\n \"passwordSecret\": \"PW\"}\n"),
                                   std::string("not json")}) {
        const std::string to = t.path + "/v2-" + std::to_string(++n);
        fixture_put(v1 + "/nova-registry.json", text);
        check(import(v1, to, rep).ok(), "it imports");
        tally = tally_of(rep, "registry");
        check(tally != nullptr && tally->count == 1, "one file carried");
        check(slurp(to + "/nexus-config/nova-registry.json") == text, "byte for byte");
        check(slurp(v1 + "/nova-registry.json") == text, "v1's own is unchanged");
    }
}

void refused() {
    TempDir t;
    const std::string v1 = t.path + "/v1", file = v1 + "/nova-registry.json";
    ImportReport rep;
    fixture_put(file, std::string(64u * 1024u + 1u, 'x'));
    check(!import(v1, t.path + "/big", rep).ok() && !fs::exists(t.path + "/big/nexus-config"), "over 64 KiB is refused");
    fixture_put(file, "{\"dsn\": \"postgres://reader@db.example/fleet\"}\n");
    for (const mode_t mode : {static_cast<mode_t>(0664), static_cast<mode_t>(0646)}) {
        check(::chmod(file.c_str(), mode) == 0, "chmod");
        const std::string to = t.path + "/mode-" + std::to_string(mode);
        const Status st = import(v1, to, rep);
        check(!st.ok() && st.message.find("only it can write") != std::string::npos, "a file others may write is refused: " + st.message);
        check(!fs::exists(to + "/nexus-config"), "and nothing is carried");
    }
    check(::chmod(file.c_str(), 0644) == 0 && import(v1, t.path + "/mode-ok", rep).ok(), "one others may only read is carried");
    fs::remove(file);
    fixture_put(t.path + "/elsewhere", "{}");
    fs::create_symlink(t.path + "/elsewhere", file);
    check(!import(v1, t.path + "/link", rep).ok() && !fs::exists(t.path + "/link/nexus-config"), "a link is refused");
}

}  // namespace

int main() {
    carried_or_none();
    refused();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_registry_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_registry_test: all checks passed\n");
    return 0;
}
