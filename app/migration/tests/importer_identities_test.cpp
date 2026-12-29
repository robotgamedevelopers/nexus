// identities.json, the file that says where the AIs' definitions are asked for (importer_identities.cpp), from a profile
// beside a made-up v1 and outside every directory the import is given (importer_v1_fixture.h make_v1_profile).
//
//   carried     the file is where v2 reads it, byte for byte, and v2's own reader takes it; the receipt names its path and no
//               other of the profile; the import and the release say what is to be checked, and for whom
//   none        no profile, no file in it, a line that is not the launcher's, a profile that is a link: every AI of the roster
//               is named first, by the import and the release, as starting with no definition
//   some        an AI whose harness starts by no profile is named alone; one v2 runs on another harness than v1 is named
//   two_harnesses  each harness an AI has an account of counts, not its first alone
//   refused     a file v2's reader refuses, two that differ, one that is a link or too long: nothing is written
//   since       a file changed, removed, made or named after the import refuses the release; one put in v2 is not called missing
//   changed_meanwhile  a file changed while the import reads is read again
#include "../importer.h"
#include "../importer_gate.h"
#include "../v1_parsers.h"
#include "importer_v1_fixture.h"

#include "../../drivers/registry_definition.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include <stdlib.h>
#include <unistd.h>  // mkdtemp on macOS
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;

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

bool starts(const std::string& s, const std::string& head) { return s.compare(0, head.size(), head) == 0; }

struct Run {
    std::string path, v1, profile, to, choice;
    ImportReport rep;
    Run() {
        std::string tmpl = (fs::current_path() / "identities-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        v1 = path + "/v1";
        profile = v1 + "-profile";
        to = path + "/v2";
        make_v1_for_gate(v1);
        make_v1_profile(v1);
        fs::create_directories(path + "/home");
        fs::create_directories(path + "/window");
    }
    ~Run() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    Status import() {
        ImportOptions o;
        o.from = v1;
        o.to = to;
        o.home_dir = path + "/home";
        o.client_dir = path + "/window";
        o.profile = choice;
        rep = ImportReport{};
        return run_import(o, rep);
    }
    Status release(std::vector<std::string>& notices) const {
        GateOptions g;
        g.from = v1;
        g.to = to;
        GateReport gate;
        const Status st = release_v1_gate(g, gate);
        notices = gate.notices;
        return st;
    }
    std::vector<std::string> said() const {
        std::vector<std::string> out;
        for (const auto& [kind, line] : rep.notices) {
            if (kind == "identities") out.push_back(line);
        }
        return out;
    }
    std::uint64_t count() const {
        for (const auto& [kind, tally] : rep.kinds) {
            if (kind == "identities") return tally.count;
        }
        return 99;
    }
    std::string file() const { return slurp(to + "/nexus-config/identities.json"); }
};

void carried() {
    Run r;
    fixture_put(r.profile + "/work-routes.json", "{\"birch\":{\"ghConfig\":\"PLANTED\"}}\n");
    const Status st = r.import();
    check(st.ok(), "the import succeeds: " + st.message);
    check(r.file() == kFixtureIdentities && r.count() == 1, "the file is v1's, byte for byte");
    std::vector<std::string> command;
    check(nexus::app::drivers::parse_identities_config(r.file(), command).is_ok() &&
              command == std::vector<std::string>{"/made/up/nova-config"},
          "and v2's reader takes the command from it");
    const std::string receipt = slurp(r.to + "/" + kImportReceiptName);
    check(receipt.find("read\tprofile:" + r.profile + "/identities.json\t") != std::string::npos, "the receipt names it");
    check(receipt.find("policy.star") == std::string::npos && receipt.find("PLANTED") == std::string::npos,
          "and reads nothing else of the profile");
    const auto said = r.said();
    check(said.size() == 3 && said[0].find("/made/up/nova-config answers") != std::string::npos &&
              said[0].find("alder (claude), birch (claude)") != std::string::npos && said[2].find("work-routes.json") != std::string::npos,
          "what is to be checked is said, and that the routes come");
    check(slurp(r.to + "/profile/work-routes.json") == slurp(r.profile + "/work-routes.json"), "byte for byte");
    check(said[1].rfind("NO SERVER CONFIG", 0) == 0 && !fs::exists(r.to + "/profile/config.json"), "a profile with no config.json is said");
    check(receipt.find("no_definition") == std::string::npos, "no AI is left without one");
    std::vector<std::string> again;
    const Status rs = r.release(again);
    check(rs.ok() && again.size() >= 2 && again[0] == said[0], "the release says it again: " + rs.message);
}

// The server's config.json, which may hold a secret: where v2 reads it, byte for byte, this login's alone, and nothing of
// it anywhere else. The release sees one that changed.
void server_config() {
    const std::string config = "{\"git_hosts\":{\"git.example\":{\"token\":\"PLANTED-9\"}},\"ssh_logins\":[]}\n";
    Run r;
    fixture_put(r.profile + "/config.json", config);
    const Status st = r.import();
    check(st.ok(), "the import succeeds: " + st.message);
    const std::string at = r.to + "/profile/config.json";
    check(slurp(at) == config, "it is v1's, byte for byte");
    check((fs::status(at).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write) &&
              (fs::status(r.to + "/profile").permissions() & fs::perms::all) == fs::perms::owner_all,
          "and this login's alone");
    const std::string receipt = slurp(r.to + "/" + kImportReceiptName);
    const std::string line = "read\tprofile:" + r.profile + "/config.json\t";
    check(receipt.find(line) != std::string::npos && receipt.find("PLANTED") == std::string::npos &&
              receipt.find(sha256_hex_str(config)) == std::string::npos,
          "the receipt names it, and has nothing of what is in it");
    for (const auto& said : r.said()) check(said.find("PLANTED") == std::string::npos, "nor a notice");
    std::vector<std::string> said;
    fixture_put(r.profile + "/config.json", config + " ");
    const Status changed = r.release(said);
    check(changed.code == StatusCode::Refused && changed.message.find("config.json") != std::string::npos &&
              changed.message.find("PLANTED") == std::string::npos,
          "changed since, it refuses the release: " + changed.message);

    // Two profiles, as two harnesses' lines name them: never settled unsaid.
    for (const bool named : {false, true}) {
        Run two;
        const std::string other = two.v1 + "-other";
        fixture_put(two.profile + "/config.json", "{\"git_hosts\":{\"a\":\"PLANTED-1, }\"},\"ssh_logins\":[\"x\"],\"same\":1}\n");
        fixture_put(other + "/config.json", "{\"same\": 1, \"git_hosts\":{\"a\":\"PLANTED-2\"}}\n");
        fixture_put(other + "/identities.json", kFixtureIdentities);
        std::ofstream(two.v1 + "/drivers", std::ios::app) << fixture_ai_driver("codex", other);
        std::string accounts = slurp(two.v1 + "/nexus-config/accounts.json"), ais = slurp(two.v1 + "/nexus-config/ais.json");
        accounts.insert(accounts.find("\"accounts\":[") + 12, "{\"name\":\"acct-codex\",\"provider\":\"codex\",\"billing\":\"subscription\"},");
        ais.insert(ais.find("\"accounts\":[") + 12, "\"acct-codex\",");
        fixture_put(two.v1 + "/nexus-config/accounts.json", accounts);
        fixture_put(two.v1 + "/nexus-config/ais.json", ais);
        if (named) two.choice = two.profile + "/";
        const Status st = two.import();
        std::string all = st.message;
        for (const auto& line : two.said()) all += "\n" + line;
        check(all.find("differ (only in the first: ssh_logins; not the same: git_hosts)") != std::string::npos ||
                  all.find("differ (only in the second: ssh_logins; not the same: git_hosts)") != std::string::npos,
              "how they differ is said, by name: " + all);
        check(all.find("PLANTED") == std::string::npos, "and by nothing else");
        check(named ? st.ok() : st.code == StatusCode::Refused && st.fix.find("--profile") != std::string::npos,
              named ? "with --profile it imports" : "without it, it refuses");
        if (named) check(slurp(two.to + "/profile/config.json").find("PLANTED-1") != std::string::npos, "the one named is taken");
    }
    Run none_of_them;
    none_of_them.choice = "/made/up/elsewhere";
    check(none_of_them.import().code == StatusCode::Refused, "a --profile v1 does not name is refused");

    Run big;
    fixture_put(big.profile + "/config.json", std::string(64 * 1024 + 1, ' '));
    check(big.import().code == StatusCode::Refused, "one over 64 KiB is refused");
}

void none() {
    const std::vector<std::pair<std::string, std::function<void(Run&)>>> cases{
        {"no drivers file", [](Run& r) { fs::remove(r.v1 + "/drivers"); }},
        {"no file in the profile", [](Run& r) { fs::remove(r.profile + "/identities.json"); }},
        {"no profile there", [](Run& r) { fs::remove_all(r.profile); }},
        {"a line of another launcher", [](Run& r) {
             fixture_put(r.v1 + "/drivers", "driver claude /made/up/node /made/up/main.js --profile " + r.profile + "\n");
         }},
        {"a later line that names none", [](Run& r) {
             std::ofstream(r.v1 + "/drivers", std::ios::app) << "driver claude /made/up/node /made/up/main.js\n";
         }},
        {"a line in a form not known", [](Run& r) {
             std::string line = fixture_ai_driver("claude", r.profile);
             line.replace(line.find("/made/up/venv/bin/python"), 24, "/usr/bin/env python3");
             fixture_put(r.v1 + "/drivers", line);
         }},
        {"a profile that is a link, by its slash", [](Run& r) {
             fs::rename(r.profile, r.path + "/elsewhere");
             fs::create_symlink(r.path + "/elsewhere", r.profile);
             fixture_put(r.v1 + "/drivers", fixture_ai_driver("claude", r.profile + "/"));
         }},
        {"a profile that is a link", [](Run& r) {
             fs::rename(r.profile, r.path + "/elsewhere");
             fs::create_symlink(r.path + "/elsewhere", r.profile);
         }},
    };
    for (const auto& [what, spoil] : cases) {
        Run r;
        spoil(r);
        const Status st = r.import();
        const auto said = r.said();
        check(st.ok() && r.count() == 0 && !fs::exists(r.to + "/nexus-config/identities.json"), what + ": none is carried: " + st.message);
        check(!said.empty() && starts(said[0], "NO DEFINITION: alder, birch will start on v2 with no definition"),
              what + ": both are named first: " + (said.empty() ? "" : said[0]));
        check(what != "a line in a form not known" || (!said.empty() && said[0].find("of a form this import knows") != std::string::npos),
              what + ": and why");
        const std::string receipt = slurp(r.to + "/" + kImportReceiptName);
        check(receipt.find("note\tno_definition\talder\n") != std::string::npos &&
                  receipt.find("note\tno_definition\tbirch\n") != std::string::npos,
              what + ": and each is in the receipt");
        std::vector<std::string> again;
        check(r.release(again).ok() && !again.empty() && again[0] == said[0], what + ": and the release says so first");
    }
}

void some() {
    Run r;
    // birch runs codex by v1's `ai` line, whose driver starts by no profile, and has an account of claude, by which v2 runs
    // her; wrappers before the launcher do not hide it
    std::string line = fixture_ai_driver("claude", r.profile);
    line.insert(line.find(" /made"), " /made/up/with-github /made/up/with-guard");
    fixture_put(r.v1 + "/drivers", line + "driver codex /made/up/python -m nexus_rpc.driver codex\nai birch codex\n");
    const Status st = r.import();
    const auto said = r.said();
    check(st.ok() && r.count() == 1 && said.size() == 4 && starts(said[0], "NO DEFINITION in v1 for birch on codex: ") &&
              said[1].find("birch (codex in v1, claude in v2)") != std::string::npos &&
              said[2].find("alder (claude), birch (claude)") != std::string::npos,
          "the one without is named, and that v2 runs her on another harness: " + (said.empty() ? st.message : said[0]));
}

// An AI of the roster with no account and no `ai` line runs on nothing in v1 (docs/accounts.md).
void no_account() {
    Run r;
    std::string ais = fixture_ais();
    ais.insert(ais.rfind("]}"), ",{\"name\":\"cedar\",\"accounts\":[],\"admin\":false}");
    fixture_put(r.v1 + "/nexus-config/ais.json", ais);
    const Status st = r.import();
    const auto said = r.said();
    check(st.ok() && said.size() == 3 && starts(said[0], "NO DEFINITION in v1 for cedar with no account: ") &&
              said[1].find("cedar (no account)") != std::string::npos &&
              slurp(r.to + "/" + kImportReceiptName).find("note\tno_definition\tcedar\n") != std::string::npos,
          "it is named as what it is: " + (said.empty() ? st.message : said[0]));
}

// birch has two accounts, claude's first: v1 runs a conversation of hers on each, by each harness's own line.
void two_harnesses() {
    const auto linked = [](Run& r) {
        std::string accounts = fixture_accounts(), ais = fixture_ais();
        accounts.insert(accounts.rfind("]"), ",{\"name\":\"acct-south\",\"provider\":\"codex\",\"billing\":\"subscription\"}");
        const std::string one = "\"accounts\":[\"acct-north\"]";
        ais.replace(ais.rfind(one), one.size(), "\"accounts\":[\"acct-north\",\"acct-south\"],\"default\":\"acct-north\"");
        fixture_put(r.v1 + "/nexus-config/accounts.json", accounts);
        fixture_put(r.v1 + "/nexus-config/ais.json", ais);
    };
    const std::string bare = "driver codex /made/up/python -m nexus_rpc.driver codex\n";
    {
        Run r;
        linked(r);
        std::ofstream(r.v1 + "/drivers", std::ios::app) << bare;
        const Status st = r.import();
        const auto said = r.said();
        check(st.ok() && r.count() == 1 && said.size() == 3 && starts(said[0], "NO DEFINITION in v1 for birch on codex: "),
              "her other harness, which names none, is named: " + (said.empty() ? st.message : said[0]));
    }
    {
        Run r;
        linked(r);
        fixture_put(r.v1 + "/drivers", "driver claude /made/up/node /made/up/main.js\n" + fixture_ai_driver("codex", r.profile));
        const Status st = r.import();
        const auto said = r.said();
        check(st.ok() && r.count() == 1 && r.file() == kFixtureIdentities && said.size() == 3 &&
                  starts(said[0], "NO DEFINITION in v1 for alder on claude, birch on claude: "),
              "a profile only her other harness names is carried: " + (said.empty() ? st.message : said[0]));
    }
    for (const bool same : {true, false}) {
        Run r;
        linked(r);
        fixture_put(r.path + "/second/identities.json", same ? kFixtureIdentities : "{\"nova_config\":[\"/made/up/other\"]}\n");
        // by the name the launcher had before
        std::string line = fixture_ai_driver("codex", r.path + "/second");
        line.replace(line.find("ai-driver"), 9, "friend-driver");
        std::ofstream(r.v1 + "/drivers", std::ios::app) << line;
        const Status st = r.import();
        check(st.ok() == same, std::string(same ? "two profiles that say the same are one" : "two that differ are refused") + ": " + st.message);
    }
}

void refused() {
    const std::vector<std::pair<std::string, std::function<void(Run&)>>> cases{
        {"not an object", [](Run& r) { fixture_put(r.profile + "/identities.json", "[]"); }},
        {"no command", [](Run& r) { fixture_put(r.profile + "/identities.json", "{\"nova_config\":\"PLANTED\"}"); }},
        {"empty", [](Run& r) { fixture_put(r.profile + "/identities.json", ""); }},
        {"too long", [](Run& r) { fixture_put(r.profile + "/identities.json", "{}" + std::string(65536, ' ')); }},
        {"a link", [](Run& r) {
             fs::rename(r.profile + "/identities.json", r.path + "/other");
             fs::create_symlink(r.path + "/other", r.profile + "/identities.json");
         }},
        {"two that differ", [](Run& r) {
             fixture_put(r.path + "/second/identities.json", "{\"nova_config\":[\"/made/up/other\"]}\n");
             std::ofstream(r.v1 + "/drivers", std::ios::app)
                 << fixture_ai_driver("codex", r.path + "/second") << "ai birch codex\n";
         }},
    };
    for (const auto& [what, spoil] : cases) {
        Run r;
        spoil(r);
        const Status st = r.import();
        check(st.code == StatusCode::Refused && st.message.find("PLANTED") == std::string::npos, what + " is refused: " + st.message);
        check(!fs::exists(r.to), what + ": and nothing is made");
    }
}

void since() {
    const std::vector<std::tuple<std::string, std::function<void(Run&)>, std::function<void(Run&)>>> cases{
        {"changed", [](Run&) {}, [](Run& r) { fixture_put(r.profile + "/identities.json", "{\"nova_config\":[\"/made/up/later\"]}\n"); }},
        {"removed", [](Run&) {}, [](Run& r) { fs::remove(r.profile + "/identities.json"); }},
        {"removed with its directory", [](Run&) {}, [](Run& r) { fs::remove_all(r.profile); }},
        {"made", [](Run& r) { fs::remove(r.profile + "/identities.json"); },
         [](Run& r) { fixture_put(r.profile + "/identities.json", kFixtureIdentities); }},
        {"made with its directory", [](Run& r) { fs::remove_all(r.profile); },
         [](Run& r) { fixture_put(r.profile + "/identities.json", kFixtureIdentities); }},
        {"named since", [](Run& r) { fs::remove(r.v1 + "/drivers"); },
         [](Run& r) { fixture_put(r.v1 + "/drivers", fixture_ai_driver("claude", r.profile)); }},
    };
    for (const auto& [what, before, after] : cases) {
        Run r;
        before(r);
        check(r.import().ok(), what + ": the import succeeds");
        after(r);
        std::vector<std::string> notices;
        const Status st = r.release(notices);
        check(st.code == StatusCode::Refused, "a file " + what + " is not released: " + st.message);
    }
    // put into v2's own directory by the person, as the notice says
    Run r;
    fs::remove(r.v1 + "/drivers");
    const Status st = r.import();
    const std::string said = r.said().empty() ? st.message : r.said()[0];
    check(st.ok() && said.find("; put one at " + r.to + "/nexus-config/identities.json") != std::string::npos,
          "the notice says where to put one: " + said);
    fixture_put(r.to + "/nexus-config/identities.json", kFixtureIdentities);
    std::vector<std::string> notices;
    check(r.release(notices).ok() && !notices.empty() && notices[0].find("NO DEFINITION") == std::string::npos &&
              notices[0].find("was put there after the import") != std::string::npos,
          "and the release then does not say there is none");
}

// The file is changed while the import reads v1: what is carried is what stood there when nothing changed any more.
class Meanwhile final : public ImportKind {
public:
    explicit Meanwhile(std::function<void()> act) : act_(std::move(act)) {}
    std::string_view name() const noexcept override { return "meanwhile"; }
    Status read(V1Source&) override {
        if (act_) act_();
        act_ = nullptr;
        return Status::Ok();
    }
    Status write(V1Source&, ImportSink&) override { return Status::Ok(); }
    KindTally tally() const override { return {0, sha256_hex_str("")}; }

private:
    std::function<void()> act_;
};

void changed_meanwhile() {
    const std::string later = "{\"nova_config\":[\"/made/up/later\"]}\n";
    Run r;
    std::vector<std::unique_ptr<ImportKind>> kinds;
    kinds.push_back(make_identities_kind());
    kinds.push_back(std::make_unique<Meanwhile>([&] { fixture_put(r.profile + "/identities.json", later); }));
    ImportOptions o;
    o.from = r.v1;
    o.to = r.to;
    o.kinds = &kinds;
    const Status st = run_import(o, r.rep);
    check(st.ok() && r.file() == later, "a file changed during the import is read again: " + st.message);
}

}  // namespace

int main() {
    carried();
    server_config();
    none();
    some();
    no_account();
    two_harnesses();
    refused();
    since();
    changed_meanwhile();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_identities_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_identities_test: all checks passed\n");
    return 0;
}
