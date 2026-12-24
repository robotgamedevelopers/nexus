// Trace walk binding app/engine/models/LoginSeed.tla to the real seed_harness_login_once and
// announce_failed_login_seeds: a seeded walk over a UnifiedServerEngine on a state directory of its own. After every
// step it records what is really there: the marker's bytes, each AI's login file, the receipt's lines, the sessions,
// and the notices in their transcripts. TLC checks the record against the model (LoginSeedTrace).
//
// A server that ends inside a copy cannot be stopped at a chosen write from here, so those steps ("empty", "claimed",
// "copied") put on disk what the code has written by then, in the code's own order; the next real call then meets it.
// "announce" is sometimes the engine's own at a new open, after a close.
//
// --faulty-heard records one hearer too many at one step: Matches must be violated.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/engine/engine.h"
#include "app/engine/wall_enforcer.h"
#include "walk.h"

namespace drv = nexus::app::drivers;
namespace engine = nexus::app::engine;
namespace fs = std::filesystem;

namespace {

const std::vector<std::string> kAis = {"ada", "ben"};
constexpr char kAdmin[] = "pam";
constexpr char kLogin[] = "{\"tok\":\"made-up\"}";

void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    fs::permissions(p, fs::perms::owner_read | fs::perms::owner_write);
}

std::string get(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string tla_set(const std::set<std::string>& names) {
    std::string out = "{";
    for (const std::string& n : names) out += (out.size() > 1 ? ", \"" : "\"") + n + "\"";
    return out + "}";
}

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    const fs::path base = fs::absolute("login-seed-walk-" + std::to_string(args.seed) + args.faulty);
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path marker = base / "migration/login-seeded/shared";
    auto home = [&](const std::string& ai) { return base / "harness/codex" / ai; };
    auto login = [&](const std::string& ai) { return home(ai) / ".codex/auth.json"; };
    put(base / "nexus-config/accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"shared","provider":"codex","billing":"subscription"},)"
        R"({"name":"adm","provider":"claude","billing":"subscription"}]})");
    put(base / "nexus-config/ais.json",
        R"({"version":2,"ais":[{"name":"pam","accounts":["adm"],"admin":true},)"
        R"({"name":"ada","accounts":["shared"],"admin":false},{"name":"ben","accounts":["shared"],"admin":false}]})");
    put(base / "accounts/shared/.codex/auth.json", kLogin);
    for (const std::string& ai : kAis) {
        fs::create_directories(home(ai));
        fs::permissions(home(ai), fs::perms::owner_all);
    }

    drv::MockProcessHost host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    auto open_engine = [&]() -> bool {
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.driver_process_host_override = &host;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        return eng->open().ok();
    };
    if (!open_engine()) {
        std::fprintf(stderr, "engine_login_seed_walk: engine open failed\n");
        return 1;
    }

    std::vector<std::string> records;
    std::set<std::string> blocked;
    bool faulted = false;
    bool broken = false;
    auto notices_in = [&](const std::string& who) {
        std::size_t n = 0;
        if (const auto* s = eng->drivers().session("s-" + who)) {
            for (const auto& item : s->transcript) {
                if (item.text.find("could not copy the saved codex sign-in") != std::string::npos) ++n;
            }
        }
        return n;
    };
    auto record = [&](const char* op, const std::string& who, const char* stop) {
        std::string kind = "none";
        std::string whose = "-";
        if (fs::exists(marker)) {
            const std::string text = get(marker);
            const std::string line = text.substr(0, text.find('\n'));
            for (const char* k : {"claimed", "failed"}) {
                const std::string head = std::string(k) + "\t";
                if (line.rfind(head, 0) == 0) {
                    kind = k;
                    whose = line.substr(head.size(), line.find('\t', head.size()) - head.size());
                }
            }
            if (text.empty()) kind = "empty";
            else if (kind == "none") {
                kind = "ok";
                whose = line;
            }
        }
        std::set<std::string> logins;
        for (const std::string& ai : kAis) {
            if (fs::is_regular_file(login(ai)) && get(login(ai)) == kLogin) logins.insert(ai);
        }
        const std::string receipt = get(base / "migration/login-seed-notices.txt");
        const auto lines = std::count(receipt.begin(), receipt.end(), '\n');
        std::set<std::string> sessions;
        std::set<std::string> heard;
        std::size_t most = 0;
        for (const std::string& s : {std::string("ada"), std::string("ben"), std::string(kAdmin)}) {
            if (eng->drivers().session("s-" + s) != nullptr) sessions.insert(s);
            const std::size_t n = notices_in(s);
            if (n > 0) heard.insert(s);
            most = std::max(most, n);
        }
        if (args.faulty == "heard" && !faulted && heard.size() == 1) {
            heard.insert(heard.count("ada") ? "ben" : "ada");
            faulted = true;
        }
        records.push_back(std::string("[op |-> \"") + op + "\", who |-> \"" + who + "\", stop |-> \"" + stop +
                          "\", marker |-> [k |-> \"" + kind + "\", ai |-> \"" + whose + "\"], login |-> " +
                          tla_set(logins) + ", blocked |-> " + tla_set(blocked) + ", sessions |-> " +
                          tla_set(sessions) + ", logged |-> " + std::to_string(lines) + ", told |-> " +
                          std::to_string(most) + ", heard |-> " + tla_set(heard) + "]");
    };
    auto seed = [&](const std::string& ai) {
        engine::PlatformWallEnforcer::seed_harness_login_once(base.string(), (base / "nobody").string(),
                                                              drv::Harness::Codex, "shared", ai, home(ai).string(),
                                                              {"pam", "ada", "ben"});
        record("seed", ai, "end");
    };
    // What the code has written when the server ends at `stop`, where the code would have come that far.
    auto seed_cut = [&](const std::string& ai, const std::string& stop) -> bool {
        const bool has = fs::exists(login(ai));
        const bool fresh = !fs::exists(marker);
        const std::string was = fresh ? "" : get(marker);
        const std::string claim = "claimed\t" + ai + "\tcodex\n";
        if (!(fresh ? !has : (was.empty() || was == claim))) return false;
        if (stop == "empty") {
            if (!fresh) return false;
            put(marker, "");
        } else if (stop == "claimed") {
            put(marker, claim);
        } else {
            if (has || blocked.count(ai) != 0) return false;
            put(marker, claim);
            put(login(ai), kLogin);
            fs::permissions(home(ai) / ".codex", fs::perms::owner_all);
        }
        fs::permissions(marker.parent_path(), fs::perms::owner_all);
        fs::permissions(marker.parent_path().parent_path(), fs::perms::owner_all);
        record("seed", ai, stop.c_str());
        return true;
    };
    auto announce = [&](bool by_reopen) {
        if (by_reopen) {
            eng->close();
            eng.reset();
            if (!open_engine()) broken = true;  // open announces
        } else {
            (void)eng->announce_failed_login_seeds();
        }
        if (!broken) record("announce", "-", "end");
    };
    auto open_session = [&](const std::string& who) {
        drv::SessionConfig sc;
        sc.session_id = "s-" + who;
        sc.ai_name = who;
        sc.harness = who == kAdmin ? drv::Harness::Claude : drv::Harness::Codex;
        sc.account = who == kAdmin ? "adm" : "shared";
        sc.binary = "/bin/sh";
        sc.account_home = (base / "harness" / (who == kAdmin ? "claude" : "codex") / who).string();
        sc.project_dir = (base / "work" / who).string();
        fs::create_directories(sc.project_dir);
        if (!eng->drivers().create_or_update_session(sc).is_ok()) broken = true;
        record("open", who, "end");
    };
    auto block = [&](const std::string& ai) -> bool {
        if (fs::exists(login(ai))) return false;
        fs::remove_all(home(ai) / ".codex", ec);
        put(home(ai) / ".codex", "not a directory");
        blocked.insert(ai);
        record("block", ai, "end");
        return true;
    };
    auto sign_out = [&](const std::string& ai) -> bool {
        if (!fs::exists(login(ai))) return false;
        fs::remove(login(ai), ec);
        record("signout", ai, "end");
        return true;
    };

    record("init", "-", "end");
    walk::Random rnd(args.seed);
    // By seed, one opening always played, then the seeded walk: (0) a copy cut short and taken up, the other AI asked
    // for in between; (1) a failure with nobody to tell, then another AI there, then the admin; (2) a failure told to
    // the AI itself.
    switch (args.seed % 3) {
        case 0:
            (void)seed_cut("ada", "copied");
            seed("ben");
            (void)sign_out("ada");
            seed("ada");
            break;
        case 1:
            (void)block("ben");
            (void)seed_cut("ben", "empty");
            seed("ben");
            announce(false);
            open_session("ada");
            announce(true);
            open_session(kAdmin);
            announce(false);
            announce(true);
            break;
        default:
            (void)block("ada");
            open_session("ada");
            open_session("ben");
            seed("ada");
            announce(false);
            break;
    }
    while (!broken && static_cast<int>(records.size()) - 1 < args.steps) {
        const std::string ai = kAis[rnd.below(2)];
        switch (rnd.below(8)) {
            case 0: seed(ai); break;
            case 1: (void)seed_cut(ai, "empty"); break;
            case 2: (void)seed_cut(ai, "claimed"); break;
            case 3: (void)seed_cut(ai, "copied"); break;
            case 4: announce(rnd.below(3) == 0); break;
            case 5: open_session(rnd.below(3) == 0 ? std::string(kAdmin) : ai); break;
            case 6: (void)block(ai); break;
            default: (void)sign_out(ai); break;
        }
    }
    if (eng) eng->close();
    eng.reset();
    fs::remove_all(base, ec);
    if (broken) {
        std::fprintf(stderr, "engine_login_seed_walk: the engine did not open or take a session\n");
        return 1;
    }
    return walk::write(args.out, "LoginSeedTraceData", records, "") ? 0 : 1;
}
