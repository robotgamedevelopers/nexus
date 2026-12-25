// Trace walk: a seeded random walk over the real LoginHome (login_home.h) on a real directory of its own, written as
// LoginJournalTraceData.tla for TLC to check against models/LoginJournal.tla (LoginJournalTrace.tla).
//
//   login_journal_walk <seed> <steps> <out.tla> [confirms] [--faulty-silent]
//
// The walk plays what is not LoginHome's: the vendor's program (a login written into the stage, or none), the vendor's
// word on one (yes, yes with the login renewed by the asking, no, out of reach), a chat that renews the account's own
// login, and the kill, before the n-th change of the disk from any point on, as a SIGKILL would land: nothing of the
// run happens after it. Each change LoginHome makes is one record, read back from the disk after it.
//
//   --faulty-silent  a login is renewed once without a record of it: the trace must be refused.
#include "login_home.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using nexus::app::signin::LoginHome;
namespace status = nexus::app::signin::login_status;

std::uint64_t rng = 0;
std::size_t pick(std::size_t n) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return static_cast<std::size_t>((rng * 2685821657736338717ULL) >> 33) % n;
}

[[noreturn]] void fail(const std::string& what) {
    std::fprintf(stderr, "login_journal_walk: %s\n", what.c_str());
    std::exit(1);
}

struct Killed {};
constexpr int kMaxStage = 60;
constexpr int kMaxGrant = 160;

struct Walk {
    fs::path home;
    fs::path work;      // beside it: the record and the stages
    bool confirms = false;
    std::unique_ptr<LoginHome> run;
    std::map<std::string, int> grants;      // a login's bytes to its number
    std::map<std::string, int> stamps;      // its stamp to its number, as the record names it
    std::map<std::string, int> stages;      // a stage's name to its number, in the order made
    std::string pending;                    // the change under way: its record is written once it lies on the disk
    int kill_in = 0;                        // the kill lands before this many more changes; 0: none
    std::vector<std::string> records;
    std::map<std::string, int> count;

    static std::string text(const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    // A new login, whole, over whatever is there. Its length differs from every other's, so that no two have one stamp.
    void write_login(const fs::path& under) {
        const int n = static_cast<int>(grants.size()) + 1;
        const std::string body = R"({"providers":{"meta":{"mechanism":"oauth","access_token":")" +
                                 std::string(static_cast<std::size_t>(n), 'g') + "\"}}}";
        grants[body] = n;
        fs::create_directories(under / ".config/muse");
        for (const char* d : {".config", ".config/muse"}) fs::permissions(under / d, fs::perms::owner_all);
        const fs::path file = under / ".config/muse/auth.json";
        std::ofstream(file, std::ios::binary | std::ios::trunc) << body;
        fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    }
    int login_in(const fs::path& under) const {
        const auto it = grants.find(text(under / ".config/muse/auth.json"));
        return it == grants.end() ? 0 : it->second;
    }
    // The number of the login a stamp names: its size is its number's.
    static int of_stamp(const std::string& stamp) {
        if (stamp == "-") return 0;
        static const int plain = static_cast<int>(std::strlen(R"({"providers":{"meta":{"mechanism":"oauth","access_token":""}}})"));
        const std::size_t a = stamp.find(':', stamp.find(':') + 1) + 1;
        return std::atoi(stamp.c_str() + a) - plain;
    }
    void record(const std::string& op, const std::string& more = {}) {
        ++count[op];
        std::string rec = "[prior |-> 0, stamp |-> 0, stage |-> 0, conf |-> FALSE]";
        if (const std::string raw = text(work / "record"); !raw.empty()) {
            std::vector<std::string> lines;
            for (std::size_t from = 0, nl; (nl = raw.find('\n', from)) != std::string::npos; from = nl + 1) lines.push_back(raw.substr(from, nl - from));
            if (lines.size() != 7) fail("a record of another shape");
            rec = "[prior |-> " + std::to_string(of_stamp(lines[2])) + ", stamp |-> " + std::to_string(of_stamp(lines[3])) +
                  ", stage |-> " + std::to_string(stages.at(lines[4])) + ", conf |-> " + (lines[6] == "confirming" ? "TRUE" : "FALSE") + "]";
        }
        for (const auto& e : fs::directory_iterator(work)) {
            const std::string name = e.path().filename().string();
            if (name.rfind("stage-", 0) == 0 && stages.count(name) == 0) stages[name] = static_cast<int>(stages.size()) + 1;
        }
        std::string lying = "<<";
        std::map<int, std::string> by;
        for (const auto& [name, n] : stages) by[n] = name;
        for (int s = 1; s <= kMaxStage; ++s) {
            const bool there = by.count(s) != 0 && fs::exists(work / by[s]);
            lying += (s > 1 ? ", " : "") + std::to_string(there ? login_in(work / by[s]) : -1);
        }
        records.push_back("[op |-> \"" + op + "\", home |-> " + std::to_string(login_in(home)) + ", rec |-> " + rec +
                          ", stage |-> " + lying + ">>" + more + "]");
    }
    void flush() {
        if (pending.empty()) return;
        const std::string op = pending;
        pending.clear();
        record(op);
    }
    void changes(const char* change) {
        flush();
        if (kill_in != 0 && --kill_in == 0) throw Killed{};
        pending = change;
    }

    unsigned asks = 0;
    bool open() {
        LoginHome::Env env;
        env.step = [this](const char* change) { changes(change); };
        if (confirms) {
            env.confirm = [this](const std::string& stage) {
                flush();
                if (pick(5) == 0 && login_in(home) != 0 && static_cast<int>(grants.size()) + 4 < kMaxGrant) {
                    write_login(home);      // a chat renews the old one while the vendor is asked
                    record("renew");
                    ++count["renewed-meanwhile"];
                }
                const auto drawn = pick(6);  // each answer once first, whatever is drawn; then as drawn
                switch (asks < 3 ? asks++ : drawn) {
                    case 0: ++count["said-no"]; return LoginHome::Confirmed::No;
                    case 1: ++count["out-of-reach"]; return LoginHome::Confirmed::Unreachable;
                    case 2:
                        if (static_cast<int>(grants.size()) < kMaxGrant) {
                            write_login(stage);
                            record("asked");
                        }
                        return LoginHome::Confirmed::Yes;
                    default: return LoginHome::Confirmed::Yes;
                }
            };
        }
        std::string why;
        run = LoginHome::open(home.string(), "muse", std::move(env), &why);
        if (!run) fail("not opened: " + why);
        return true;
    }
    void end(bool done) {
        run->close();
        flush();
        run.reset();
        record("end", std::string(", done |-> ") + (done ? "TRUE" : "FALSE"));
    }
    // One run, from its start to its end, or to where it is killed.
    void one(bool silent) {
        if (pick(3) == 0) kill_in = 1 + static_cast<int>(pick(8));
        try {
            open();
            record("begin");
            if (run->settle() == status::kOk) return end(true);
            flush();
            std::string why;
            if (run->make_stage(&why).empty()) fail("no stage: " + why);
            flush();
            if (pick(5) != 0) {
                write_login(run->stage());
                record("granted");
            }
            if (silent) write_login(home);
            else if (login_in(home) != 0 && pick(5) == 0) {
                write_login(home);
                record("renew");
            }
            if (login_in(run->stage()) == 0 || pick(6) == 0) return end(false);     // cancelled, or the vendor refused
            const int got = run->commit();
            flush();
            if (got == status::kUnconfirmed) record("unsure");
            end(got == status::kOk);
        } catch (const Killed&) {
            run->killed();
            run.reset();
            pending.clear();
            record("crash");
        }
        kill_in = 0;
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    bool silent = false;
    Walk w;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-silent") == 0) silent = true;
        else if (std::strcmp(argv[i], "confirms") == 0) w.confirms = true;
        else args.emplace_back(argv[i]);
    }
    if (args.size() != 3) return std::fprintf(stderr, "usage: login_journal_walk <seed> <steps> <out.tla> [confirms] [--faulty-silent]\n"), 2;
    rng = std::strtoull(args[0].c_str(), nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const std::size_t steps = std::strtoull(args[1].c_str(), nullptr, 10);
    w.home = fs::current_path() / "home";
    w.work = LoginHome::beside(w.home.string());
    fs::remove_all(w.home);
    fs::remove_all(w.work);
    fs::create_directories(w.home);
    fs::permissions(w.home, fs::perms::owner_all);
    for (int runs = 0; w.records.size() < steps && w.stages.size() + 1 < kMaxStage && w.grants.size() + 4 < kMaxGrant; ++runs) {
        w.one(silent && runs == 4);
        w.kill_in = 0;
        if (w.login_in(w.home) != 0 && pick(6) == 0) {
            w.write_login(w.home);
            w.record("renew");
        }
    }
    std::ofstream out(args[2]);
    out << "---- MODULE LoginJournalTraceData ----\n\\* tests/login_journal_walk: seed " << args[0] << (silent ? ", faulty" : "")
        << ".\nEXTENDS Integers\nTraceMaxGrant == " << kMaxGrant << "\nTraceMaxStage == " << kMaxStage << "\nTraceConfirms == "
        << (w.confirms ? "TRUE" : "FALSE") << "\nTrace == <<\n";
    for (std::size_t i = 0; i < w.records.size(); ++i) out << "  " << w.records[i] << (i + 1 < w.records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::string said;
    for (const auto& [name, n] : w.count) said += " " + name + "=" + std::to_string(n);
    std::printf("login_journal_walk: records %zu; taken:%s\n", w.records.size(), said.c_str());
    // A walk that never met one of these says nothing about it.
    std::vector<std::string> must{"begin", "stage", "granted", "publish", "promote", "forget", "rmstage", "renew", "crash", "end"};
    if (w.confirms) must.insert(must.end(), {"unsure", "said-no", "asked", "renewed-meanwhile"});
    for (const std::string& m : must) {
        if (!silent && w.count[m] == 0) fail("the walk never took: " + m);
    }
    return 0;
}
