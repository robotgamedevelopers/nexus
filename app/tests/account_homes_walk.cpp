// Trace walk binding app/engine/models/AccountHomes.tla to the real engine: a seeded walk of the person and of drivers that
// renew their logins, over a UnifiedServerEngine on a state directory of its own. After every step it records what is
// there: the login in each home on the disk, each tab's account, and which of its drivers run or still end.
//
// The drivers are this file's: each works in the home its environment names, as Codex does with its auth.json, and one that
// was asked to end stores what it had renewed first. The sign-in's run is this file's too, and writes where the engine
// tells it. The provider is a counter for each account.
//
//   app_engine_account_homes_walk SEED STEPS OUT.tla [--faulty-stay]
//
// --faulty-stay: one switch never reaches the engine, and TLC refuses the trace.
#include "app/drivers/json.h"
#include "app/engine/engine.h"
#include "app/engine/secret_service.h"
#include "app/signin/login_run.h"
#include "walk.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace drv = nexus::app::drivers;
namespace fs = std::filesystem;
using namespace nexus::app;

namespace {

const std::vector<std::string> kAccounts = {"one", "two"};
constexpr const char* kLogin = ".codex/auth.json";

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "account_homes_walk: %s\n", why.c_str());
    std::exit(1);
}

std::string get(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    fs::permissions(p.parent_path(), fs::perms::owner_all);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    fs::permissions(p, fs::perms::owner_read | fs::perms::owner_write);
}

struct Provider {
    std::mutex mu;
    std::map<std::string, int> seen;
    std::string next(const std::string& account) {
        const std::lock_guard<std::mutex> lock(mu);
        return account + ":" + std::to_string(++seen[account]);
    }
};

struct Process {
    std::int64_t pid = 0;
    std::string home;
    std::string renewed;    // held in memory, not stored yet
    bool asked = false;     // its input was closed
    std::uint64_t asked_ms = 0;
    bool gone = false;
    std::vector<std::string> says;
    std::string turn;       // the one it runs, by its own name
    void store() {
        if (!renewed.empty()) put(fs::path(home) / kLogin, std::exchange(renewed, {}));
    }
};

class Host final : public drv::ProcessHost {
public:
    std::map<std::int64_t, std::shared_ptr<Process>> all;
    bool ends_when_asked = false;   // the server ends: nobody plays "ended" for it
    int threads = 0;
    const std::thread::id loop = std::this_thread::get_id();
    std::function<std::uint64_t()> now_ms;

    drv::Status spawn(const drv::HarnessLaunchSpec& spec, const std::vector<int>&, std::unique_ptr<drv::ProcessHandle>& out) override {
        // A look at what an account has used (vendor_usage.h) asks from a thread of its own: it is no driver.
        if (std::this_thread::get_id() != loop) return drv::Status::refused("no look here");
        auto p = std::make_shared<Process>();
        p->pid = 1'000'000'000 + static_cast<std::int64_t>(all.size());
        const auto home = spec.env.find("HOME");
        if (home == spec.env.end()) fail("a driver with no home");
        p->home = home->second;
        all[p->pid] = p;
        out = std::make_unique<Handle>(*this, p);
        return drv::Status::ok();
    }
    drv::Status adopt(const drv::HandoverProcessState&, std::unique_ptr<drv::ProcessHandle>&) override {
        return drv::Status::refused("none is handed over");
    }

private:
    class Handle final : public drv::ProcessHandle {
    public:
        Handle(Host& host, std::shared_ptr<Process> p) : host_(host), p_(std::move(p)) {}
        drv::Status write_line(std::string_view line) override {
            drv::JsonValue doc;
            if (!drv::parse_json(line, doc).is_ok() || !doc.get_u64("id").has_value()) return drv::Status::ok();
            const std::string method = doc.get_str("method").value_or("");
            std::string result = "{}";
            if (method == "account/read") result = R"({"account":{"type":"chatgpt","planType":"plus"}})";
            else if (method == "thread/start") result = "{\"thread\":{\"id\":\"th-" + std::to_string(++host_.threads) + "\"}}";
            else if (method == "thread/resume") result = "{\"thread\":{\"id\":\"" + (doc.get("params") ? doc.get("params")->get_str("threadId").value_or("") : "") + "\"}}";
            else if (method == "turn/start") result = "{\"turn\":{\"id\":\"" + (p_->turn = "turn-" + std::to_string(++host_.threads)) + "\"}}";
            else if (method != "initialize") return drv::Status::ok();
            p_->says.push_back("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(*doc.get_u64("id")) + ",\"result\":" + result + "}");
            return drv::Status::ok();
        }
        drv::Status close_stdin() override {
            p_->asked = true;
            p_->asked_ms = host_.now_ms ? host_.now_ms() : 0;
            if (host_.ends_when_asked) {
                p_->store();
                p_->gone = true;
            }
            return drv::Status::ok();
        }
        drv::Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
            out = std::exchange(p_->says, {});
            eof = p_->gone;
            return drv::Status::ok();
        }
        drv::ProcessExit poll_exit() override {
            drv::ProcessExit e;
            e.exited = p_->gone;
            if (p_->gone) e.status = 0;
            return e;
        }
        // A signal ends it where it stands: what it had not stored is lost.
        drv::Status terminate(bool) override {
            p_->gone = true;
            return drv::Status::ok();
        }
        std::int64_t pid() const override { return p_->pid; }

    private:
        Host& host_;
        std::shared_ptr<Process> p_;
    };
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rnd(args.seed);
    const fs::path base = fs::absolute("account-homes-walk-" + std::to_string(args.seed) + args.faulty);
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "bin");
    fs::create_directories(base / "nexus-config");
    for (const char* p : {"codex", "nexus-wall-exec"}) {
        put(base / "bin" / p, "#!/bin/sh\nexit 0\n");
        fs::permissions(base / "bin" / p, fs::perms::owner_all);
    }
    put(base / "nexus-config/driver-launch.json",
        "{\"version\":1,\"binaries\":{\"codex\":\"" + (base / "bin/codex").generic_string() + "\"}}");
    put(base / "nexus-config/accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"one","provider":"codex","billing":"subscription"},)"
        R"({"name":"two","provider":"codex","billing":"subscription"}]})");
    put(base / "nexus-config/ais.json", R"({"version":2,"ais":[{"name":"bo","accounts":["one","two"],"admin":true}]})");
    const std::map<std::string, fs::path> homes = {{"one", base / "harness/codex/bo"}, {"two", base / "harness-accounts/codex/bo/two"}};

    Host host;
    Provider provider;
    bus::ManualClock clock(1'800'000'000'000ULL);
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    host.now_ms = [&] { return clock.now_ms(); };
    const auto tick = [&](int n) {
        for (int i = 0; i < n; ++i) {
            clock.advance(1);
            (void)eng->tick_bus();
        }
    };
    const auto start = [&] {
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.game_dir = NEXUS_REPO_ROOT;
        cfg.driver_process_host_override = &host;
        cfg.clock_override = &clock;
        cfg.login_reaches_drivers = true;
        cfg.wall_exec_bin = (base / "bin/nexus-wall-exec").string();
        cfg.sign_in_run_override = [&](const signin::LoginJob& job) {
            put(fs::path(job.home) / kLogin, provider.next(job.account));
            signin::LoginEnd end;
            end.kind = signin::LoginEnd::Kind::SignedIn;
            return end;
        };
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        if (const auto st = eng->open(); !st.ok()) fail("open: " + st.what);
        tick(1);
    };
    start();
    std::map<std::string, std::string> tabs;    // t1, t2: the session of each
    {
        const auto ids = eng->drivers().session_ids();
        if (ids.size() != 1) fail("no main tab");
        tabs["t1"] = ids[0];
        std::uint64_t sid = 0;
        if (!eng->bus().open_session("bo", sid, {}, "local", true).ok) fail("no second tab");
        auto cfg = eng->drivers().session(ids[0])->config;
        cfg.session_id = std::to_string(sid);
        if (!eng->drivers().create_or_update_session(cfg).is_ok()) fail("no second tab");
        tabs["t2"] = cfg.session_id;
    }
    std::map<std::int64_t, std::string> tab_of;     // every driver seen running, by its pid
    std::map<std::string, bool> worn;               // the tab's driver has the login from before a sign-in: replaced at its next turn
    const auto snap = [&](const std::string& t) -> const drv::SessionSnapshot& { return *eng->drivers().session(tabs.at(t)); };
    const auto account_of_home = [&](const std::string& home) -> std::string {
        for (const auto& [account, at] : homes) if (fs::path(home) == at) return account;
        fail("a driver in " + home);
    };
    const auto running = [&](const std::string& t) -> std::shared_ptr<Process> {
        const auto pid = eng->drivers().driver_pid(tabs.at(t));
        const auto it = host.all.find(pid);
        if (it == host.all.end() || it->second->gone) return nullptr;
        tab_of[pid] = t;
        return it->second;
    };
    const auto ending = [&](const std::string& t) -> std::shared_ptr<Process> {
        for (const auto& [pid, p] : host.all) if (p->asked && !p->gone && tab_of[pid] == t) return p;
        return nullptr;
    };
    const auto file_of = [&](const std::string& account) { return get(homes.at(account) / kLogin); };

    std::vector<std::string> records;
    std::map<std::string, int> done;
    const auto record = [&](const std::string& op, const std::string& t, const std::string& b) {
        ++done[op];
        std::string acct, run, old, files;
        for (const auto& [name, sid] : tabs) {
            const auto live = running(name);
            const auto ends = ending(name);
            const std::string sep = acct.empty() ? "" : ", ";
            acct += sep + name + " |-> \"" + snap(name).config.account + "\"";
            run += sep + name + " |-> \"" + (snap(name).open_turn != 0 ? "turn" : live ? "idle" : "none") + "\"";
            old += sep + name + " |-> \"" + (ends ? account_of_home(ends->home) : "no") + "\"";
            if (live && account_of_home(live->home) != snap(name).config.account) fail(name + "'s driver is in another account's home");
        }
        for (const auto& account : kAccounts) {
            const std::string text = file_of(account);
            const auto colon = text.find(':');
            files += std::string(files.empty() ? "" : ", ") + account + " |-> [a |-> \"" + (text.empty() ? "no" : text.substr(0, colon)) +
                     "\", n |-> " + (text.empty() ? "0" : text.substr(colon + 1)) + "]";
        }
        records.push_back("[op |-> \"" + op + "\", t |-> \"" + t + "\", b |-> \"" + b + "\", acct |-> [" + acct + "], run |-> [" + run +
                          "], old |-> [" + old + "], files |-> [" + files + "]]");
    };
    record("start", "", "");

    const auto left = [&](const std::string& account) {     // a driver that a tab left on it still ends
        for (const auto& [name, sid] : tabs) if (const auto p = ending(name); p != nullptr && account_of_home(p->home) == account) return true;
        return false;
    };
    const auto held = [&](const std::string& account) {     // a driver holds a renewed login of it
        for (const auto& [pid, p] : host.all) if (!p->gone && !p->renewed.empty() && account_of_home(p->home) == account) return true;
        return false;
    };
    const auto claim = [&](const std::string& t, const std::string& account, const std::string& ai) {
        signin::PrivateAction a;
        a.kind = signin::PrivateActionKind::SignInClaim;
        a.session = std::stoull(tabs.at(t));
        a.account = account;
        a.ai = ai;
        return eng->secrets()->hub().act("window", a);
    };
    const auto end_one = [&](const std::string& t) {
        const auto p = ending(t);
        p->store();
        p->gone = true;
        tick(2);
        record("ended", t, "");
    };
    const auto open_turn = [&](const std::string& t, const std::string& on) {     // the one that was asked for
        tick(12);
        // What a start looks up first is read by a job, on a thread of its own: no time of the walk's clock passes.
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
             snap(t).open_turn == 0 && std::chrono::steady_clock::now() < end;) {
            (void)eng->tick_bus();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (snap(t).open_turn == 0) {
            fail("no turn: record " + std::to_string(records.size()) + ", " + t + " on " + on + ", waits " +
                 std::to_string(eng->drivers().start_waits(tabs.at(t))) + ", definition " +
                 std::to_string(static_cast<int>(eng->drivers().definition_wait(tabs.at(t)))) + ", down " +
                 std::to_string(snap(t).driver_down) + ", held " + std::to_string(snap(t).sign_in_held) + ", queued " +
                 std::to_string(snap(t).queue.size()) + ", " + snap(t).last_error_code + " " + snap(t).last_error_message);
        }
    };
    bool faulted = false;
    for (int tries = 0; static_cast<int>(records.size()) - 1 < args.steps && tries < args.steps * 200; ++tries) {
        const std::string t = rnd.below(2) == 0 ? "t1" : "t2";
        const std::string account = kAccounts[rnd.below(2)];
        const std::string mine = snap(t).config.account;
        const auto live = running(t);
        const bool turn = snap(t).open_turn != 0;
        // One asked to end is given its seconds (driver_ending.h) and is over well within them.
        std::string late;
        for (const auto& [name, sid] : tabs) {
            if (const auto p = ending(name); p != nullptr && clock.now_ms() - p->asked_ms > 1000) late = name;
        }
        if (!late.empty()) {
            end_one(late);
            continue;
        }
        switch (rnd.below(10)) {
            case 0: {   // the person signs `account` in
                if (held(account)) break;
                auto& hub = eng->secrets()->hub();
                hub.report_signed_in(account, false);
                const std::string before = file_of(account);
                if (const auto why = claim(t, account, "bo"); !why.empty()) fail("a sign-in to " + account + ": " + why);
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                while (file_of(account) == before || hub.sign_ins().live(account)) {
                    if (std::chrono::steady_clock::now() > end) fail("no login of " + account);
                    tick(1);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                for (const auto& [name, sid] : tabs) worn[name] = worn[name] || (running(name) && snap(name).config.account == account);
                record("signin", "", account);
                break;
            }
            case 1: case 2:
                // A start waits while a driver that left the account ends (AppSessionAccount.tla has that wait). A tab whose own
                // driver holds the login from before a sign-in starts anew too; any other running driver takes the prompt at once.
                if (turn || file_of(mine).empty() || ((!live || worn[t]) && left(mine)) || (live && !live->renewed.empty() && worn[t])) break;
                if (!eng->drivers().submit_prompt(tabs[t], "words", nullptr, false, clock.now_ms()).is_ok()) fail("a prompt");
                open_turn(t, mine);
                worn[t] = false;
                record("prompt", t, "");
                break;
            case 3: case 4: {
                if (!turn) break;
                if (!live) fail("a turn with no driver");
                live->says.push_back(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"threadId":")" + snap(t).vendor_session_id +
                                     "\",\"turn\":{\"id\":\"" + live->turn + "\",\"status\":\"completed\"}}}");
                for (int i = 0; i < 40 && snap(t).open_turn != 0; ++i) tick(1);
                if (snap(t).open_turn != 0) fail("the turn did not end: record " + std::to_string(records.size()) + ", last " + records.back());
                record("answer", t, "");
                break;
            }
            case 5:
                if (!live || worn[t] || held(mine)) break;
                live->renewed = provider.next(mine);
                record("renew", t, "");
                break;
            case 6:
                if (!live || live->renewed.empty()) break;
                live->store();
                record("store", t, "");
                break;
            case 7: case 8: {
                if (turn || account == mine || (live && ending(t))) break;
                // An AI that had a turn goes on at once after the switch: only where its next driver need not wait (as above).
                const bool goes_on = snap(t).next_turn > 1;
                if (goes_on && (file_of(account).empty() || left(account))) break;
                eng->secrets()->hub().report_signed_in(account, true);
                bool switched = true;
                if (args.faulty == "stay" && !faulted && records.size() > 5) {
                    faulted = true;
                    switched = false;
                } else if (const auto why = claim(t, account, ""); !why.empty()) {
                    fail("a switch to " + account + ": " + why);
                }
                worn[t] = false;
                tick(2);
                if (goes_on && switched) {
                    open_turn(t, account);
                }
                record(goes_on ? "goes-on" : "switch", t, account);
                break;
            }
            default:
                if (ending(t) != nullptr && rnd.below(4) != 0) {
                    end_one(t);
                } else if (rnd.below(3) != 0 && snap("t1").open_turn == 0 && snap("t2").open_turn == 0) {
                    // Between turns: one that is cut is told to go on at once, which is the restart's own walk to check.
                    host.ends_when_asked = true;
                    for (const auto& [pid, old] : host.all) {       // those asked already end with the server
                        if (!old->asked || old->gone) continue;
                        old->store();
                        old->gone = true;
                    }
                    eng->stop();        // as the server ends: each driver is asked, and has its seconds (close() alone cuts them)
                    host.ends_when_asked = false;
                    worn.clear();
                    start();
                    tick(4);
                    record("restart", "", "");
                }
                break;
        }
    }
    host.ends_when_asked = true;
    eng->close();
    eng.reset();
    fs::remove_all(base, ec);
    for (const char* op : {"signin", "prompt", "answer", "renew", "store", "goes-on", "ended", "restart"}) {
        std::fprintf(stderr, "%s %d; ", op, done[op]);
        if (args.faulty.empty() && args.steps >= 100 && done[op] == 0) fail(std::string("a walk with no ") + op + " checks too little");
    }
    std::fprintf(stderr, "\n");
    return walk::write(args.out, "AccountHomesTraceData", records, "") ? 0 : 1;
}
