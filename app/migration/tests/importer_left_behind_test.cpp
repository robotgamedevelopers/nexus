// What the import says it leaves behind (row 5.3, importer_left_behind.cpp), on the made-up v1 of importer_v1_fixture.h.
//
//   named      each setting, drivers line, vault job and installed file v2 does not take is in the receipt by its name, once,
//              and no value of any is anywhere in the receipt; a word v1 does not know is its line's number
//   rules      a policy bundle of the rules v1.0.80 packages (argv[1]: its policy/rules) is not mentioned, for the server and
//              for the window; one with a file changed, missing or added, another setting, or that is no bundle is, with why
//   nothing    a v1 with none of it: no notice
#include "../importer.h"
#include "../v1_json.h"
#include "importer_v1_fixture.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include <stdlib.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;

namespace {

int failures = 0;
std::string rules;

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
    std::string path, v1, client;
    int n = 0;
    ImportReport rep;
    std::string receipt;
    Run() {
        std::string tmpl = (fs::current_path() / "left-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        v1 = path + "/v1";
        client = path + "/client";
        fixture_put(v1 + "/house/edges", "nexus-house-edges 1\n");
        fixture_put(client + "/hide-mode.txt", "nexus hide mode 1\nshow\n");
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
        o.client_dir = client;
        o.to = path + "/v2-" + std::to_string(++n);
        rep = ImportReport{};
        const Status st = run_import(o, rep);
        check(st.ok(), "the import succeeds: " + st.message);
        receipt = slurp(o.to + "/" + kImportReceiptName);
    }
    std::string said() const {
        std::string all;
        for (const auto& [kind, line] : rep.notices) {
            if (kind == "left_behind") all += line + "\n";
        }
        return all;
    }
    std::vector<std::string> left() const {
        std::vector<std::string> out;
        const std::string head = "note\tleft\t";
        for (std::size_t at = 0; at < receipt.size();) {
            const std::size_t nl = std::min(receipt.find('\n', at), receipt.size());
            const std::string line = receipt.substr(at, nl - at);
            if (line.compare(0, head.size(), head) == 0) out.push_back(line.substr(head.size()));
            at = nl + 1;
        }
        return out;
    }
};

void named() {
    Run r;
    make_v1_whole(r.v1);
    make_v1_given(r.v1);
    fixture_put(r.v1 + "/config", "machine shed-1\nbus-names PLANTED\nretire-at-idle PLANTED\nbus-names PLANTED\n"
                                  "PLANTED-word PLANTED\nasked-every 7\nclaude /PLANTED\n");
    fixture_put(r.v1 + "/drivers", "driver claude /PLANTED --claude /PLANTED/claude\nsignin codex /PLANTED\n"
                                   "ai birch claude /PLANTED\nprimary codex PLANTED /PLANTED\nPLANTED x\nsignin /PLANTED x\n");
    fixture_put(r.v1 + "/vault-jobs/birch/acct-north/water.json", "{\"argv\":[\"PLANTED\"]}\n");
    fixture_put(r.v1 + "/vault-jobs/birch/acct-north/notes.txt", "PLANTED\n");
    fixture_put(r.v1 + "/vault-jobs/loose.json", "PLANTED\n");
    fixture_put(r.v1 + "/nightly/token", "PLANTED\n");
    fixture_put(r.v1 + "/ssh-identities.json", "PLANTED\n");
    fixture_put(r.client + "/config", "server PLANTED\nserver-command PLANTED\n");
    fixture_put(r.v1 + "/policy.bundle.json", "PLANTED");
    r.import();
    const std::vector<std::string> want{
        "drivers\tai birch", "drivers\tline 5 (not one v1 has)", "drivers\tprimary", "drivers\tsignin",
        "drivers\tsignin codex", "installed\tnightly", "installed\tssh-identities.json", "policy\tserver",
        "setting\tbus-names", "setting\tline 5 (not a setting v1 has)", "setting\tretire-at-idle",
        "vault_job\tbirch/acct-north/water", "window_setting\tserver", "window_setting\tserver-command"};
    std::string got;
    for (const std::string& l : r.left()) got += l + "\n";
    check(r.left() == want, "the receipt names what is left, once each:\n" + got);
    // driver_launch's programs are carried, not told; everything else planted stays out of every notice and note.
    check(r.said().find("PLANTED") == std::string::npos && got.find("PLANTED") == std::string::npos,
          "no value is repeated:\n" + r.said());
    const std::string said = r.said();
    check(static_cast<std::size_t>(std::count(said.begin(), said.end(), '\n')) == 6, "one notice a group:\n" + said);
    for (const auto& [kind, tally] : r.rep.kinds) {
        if (kind == "left_behind") check(tally.count == want.size(), "the count is the names");
    }
}

// What `nexus-policy apply <side> policy/rules` writes: the entry point, every module it loads, the config.
JsonValue bundle(const std::string& side) {
    const auto text = [](const std::string& s) {
        JsonValue v;
        v.kind = JsonValue::Kind::String;
        v.s = s;
        return v;
    };
    JsonValue doc, version, sources, config;
    doc.kind = sources.kind = JsonValue::Kind::Object;
    version.kind = JsonValue::Kind::Int;
    version.i = 1;
    std::vector<std::string> pending{side + ".star"};
    while (!pending.empty()) {
        const std::string name = pending.back();
        pending.pop_back();
        if (sources.find(name) != nullptr) continue;
        const std::string source = slurp(rules + "/" + name);
        check(!source.empty(), "v1.0.80's rules are at " + rules + ": " + name);
        for (std::size_t at = source.rfind("load(", 0) == 0 ? 0 : source.find("\nload("); at != std::string::npos;
             at = source.find("\nload(", at + 1)) {
            const std::size_t from = source.find('"', at) + 1;
            pending.push_back(source.substr(from, source.find('"', from) - from));
        }
        sources.obj.emplace_back(name, text(source));
    }
    check(parse_json(slurp(rules + "/config.json"), config).ok(), "and their config reads");
    doc.obj.emplace_back("version", version);
    doc.obj.emplace_back("side", text(side));
    doc.obj.emplace_back("sources", sources);
    doc.obj.emplace_back("config", config);
    return doc;
}

void packaged_rules() {
    Run r;
    fixture_put(r.v1 + "/policy.bundle.json", encode_json_canonical(bundle("server")));
    fixture_put(r.client + "/policy.bundle.json", encode_json_canonical(bundle("client")));
    r.import();
    check(r.said().empty() && r.left().empty(), "the packaged rules are no change of his: " + r.said());

    const std::vector<std::pair<std::string, std::function<void(JsonValue&)>>> changes{
        {"its server/wall.star differs", [](JsonValue& b) {
             for (auto& [name, source] : b.obj[2].second.obj) {
                 if (name == "server/wall.star") source.s += "\n";
             }
         }},
        {"it lacks server.star", [](JsonValue& b) { b.obj[2].second.obj.erase(b.obj[2].second.obj.begin()); }},
        {"it has a file v1.0.80 does not package", [](JsonValue& b) {
             b.obj[2].second.obj.emplace_back("server/mine.star", b.obj[1].second);
         }},
        {"its config differs", [](JsonValue& b) { b.obj[3].second.obj.emplace_back("made_up", b.obj[0].second); }},
        {"it is not a version 1 server bundle", [](JsonValue& b) { b.obj[1].second.s = "client"; }},
        {"it is not a version 1 server bundle", [](JsonValue& b) { b.obj.emplace_back("more", b.obj[0].second); }},
    };
    for (const auto& [why, change] : changes) {
        JsonValue b = bundle("server");
        change(b);
        fixture_put(r.v1 + "/policy.bundle.json", encode_json_canonical(b));
        r.import();
        check(r.left() == std::vector<std::string>{"policy\tserver"} && r.said().find("(" + why + ")") != std::string::npos,
              "a changed bundle is named, with why (" + why + "): " + r.said());
    }
    fs::remove(r.v1 + "/policy.bundle.json");
    fs::rename(r.client + "/policy.bundle.json", r.client + "/other.json");
    fs::create_hard_link(r.client + "/other.json", r.client + "/policy.bundle.json");
    r.import();
    check(r.left() == std::vector<std::string>{"policy\tclient"}, "one with two names is named: " + r.said());
    fs::remove(r.client + "/policy.bundle.json");
    fs::create_symlink("other.json", r.client + "/policy.bundle.json");
    r.import();
    check(r.left() == std::vector<std::string>{"policy\tclient"} && r.said().find("not a plain file") != std::string::npos,
          "a link in its place is named and does not stop the import: " + r.said());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    rules = argv[1];
    named();
    packaged_rules();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_left_behind_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_left_behind_test: all checks passed\n");
    return 0;
}
