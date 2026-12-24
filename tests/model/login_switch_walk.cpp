// Trace walk: drives a conversation's login switch (src/sync/hub.cpp: the SignInClaim that names a session and another
// of its AI's accounts, switchTo, switchSignedIn, dropSwitches; the sign-in desk, the one-chance store of the login,
// and SignOut) over a MemoryStore with a seeded random walk, and writes the trace as LoginSwitchTraceData.tla, for TLC
// to check against models/LoginSwitch.tla (models/LoginSwitchTrace.tla). No files, no clock, no sockets, no processes.
//
//   login_switch_walk <seed> <steps> <out.tla> [--faulty-move-first | --faulty-keep-driver | --faulty-keep-refused | --faulty-stale-turn]
//
// AI f has accounts a1, a2 and a3 (claude, each with its own login) and two sessions, s1 on a1 and s2 on a2; a2 is
// signed in at the start (the probe), a1 and a3 are not.
//
// The seams, where the walk plays a part: the sign-in's process (the hub's start hook: it prints a made-up login,
// Hub::signInPrinted, and exits, or exits with none, Hub::signInExited); the login files (the hub's SecretKeeper, a
// set); and the driver processes. The hub's callbacks feed real Supervisors. A simulated driver reads its
// account from Start argv, answers with Hello, receives decoded sends and exits on CloseInput. No process runs.
//
// The steps it records, each with the code's state after it (each session's account, the accounts signed in, each
// account's sign-in running or not, the switches waiting on each account, each session's driver):
//   claim   the person runs /login of another of the AI's accounts in a session (a window's SignInClaim naming both)
//   ok      that account's sign-in prints its login, which is stored, and its process exits
//   fail    that account's sign-in exits with no login
//   decline its holder cancels and the stopped process exits
//   learn   the browser confirms a new email and the hub records it
//   refuse  the browser reports another account's email while learning this one
//   as      the helper already filed a login under its actual account
//   start   a prompt starts the session's driver on its account's login
//   turn    the driver receives a Send
//   done    the current turn ends
//   retire  the session's driver, on an account the session left, is ended
//   logout  /logout of the session's account (a window's SignOut)
//
// The faults, for the tests that show the check can fail:
//   --faulty-stale-turn   drop the mid-turn configuration callback so the next send uses the old driver
//   --faulty-move-first   the account picker before the fix: the session is set to the account first (SetAccount), and
//                         its sign-in claimed after
//   --faulty-keep-refused the sign-out hook leaves the refused login on disk
//   --faulty-keep-driver  a sign-out hook that deletes the login and leaves the driver that read it running

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <string_view>
#include <functional>
#include <utility>
#include <variant>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "server/supervisor.h"
#include "sync/actions.h"
#include "sync/hub.h"
#include "sync/secrets.h"
#include "sync/sessions.h"
#include "sync/signin.h"

namespace {

using namespace nexus;

const std::vector<std::string> kAccts{"a1", "a2", "a3"};
const std::vector<std::string> kSessions{"s1", "s2"};
const char* const kNone = "none";

enum class Fault { None, MoveFirst, KeepDriver, KeepRefused, StaleTurn };

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "login_switch_walk: %s\n", why.c_str());
    std::exit(1);
}

// A made-up login of a subscription's shape (never a real one).
std::string fakeLogin(char fill) {
    std::string s = "sk-ant-oat01-FAKEswitchWalkLoginQx7Lm2Vb9Nc4Zr8Tw3Ys6Ud1Pe5Kf0HgJj";
    s.resize(sync::kSubscriptionTokenBytes, fill);
    return s;
}

std::uint64_t rngState = 0;
std::uint64_t rnd() {
    rngState ^= rngState >> 12;
    rngState ^= rngState << 25;
    rngState ^= rngState >> 27;
    return rngState * 2685821657736338717ULL;
}
std::size_t pick(std::size_t n) { return static_cast<std::size_t>(rnd() % n); }

std::string q(const std::string& s) { return "\"" + s + "\""; }

std::string address(const std::string& a) { return a + "@example.test"; }

struct Keeper : sync::SecretKeeper {
    std::set<std::string> files;    // the accounts whose login is stored
    sync::Kept keep(const std::string& account, const std::string&, const sync::SecretValue&, std::string*) override {
        files.insert(account);
        return sync::Kept::Durable;
    }
};

struct Events : sync::SecretEvents {
    void answered(const sync::SecretReply&) override {}
    void logged(const sync::SecretLog&) override {}
    void signInLogged(const std::string&) override {}
};

// Only sessions with an existing supervisor receive a configuration update (Drivers::configured).
struct Responder : sync::Responder {
    std::function<void(sync::SessionId, const std::string&)> configure;
    std::function<void(sync::SessionId)> switched;
    sync::SessionInfo defaults(const std::string& aiName) const override {
        return sync::SessionInfo{aiName, sync::kDefaultHarness, "", "", ""};
    }
    std::vector<sync::SessionChange> send(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> queue(sync::SessionId, const std::string&) override { return {}; }
    std::vector<sync::SessionChange> stop(sync::SessionId) override { return {}; }
    void sent(sync::SessionId, bool) override {}
    void configured(sync::SessionId id, const sync::SessionInfo& info) override {
        if (configure) configure(id, info.account);
    }
    void accountSwitched(sync::SessionId id) override { if (switched) switched(id); }
};

class Walk {
public:
    explicit Walk(Fault fault) : fault_(fault) {
        hub_ = std::make_unique<sync::Hub>(store_, sync::Limits{}, &responder_);
        std::string why;
        sync::Action ensure;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "f";
        if (!hub_->apply(ensure, &why)) fail("ensure: " + why);
        accounts::Registry r;
        for (const std::string& a : kAccts) r.accounts.push_back(accounts::Account{a, "claude"});
        r.ais = {accounts::AI{"f", {"a1", "a2", "a3"}, "a1"}};
        // The login files the helper keeps (nexus-claude-auth): a2's at the start, and each one an "as" step files.
        keeper_.files.insert("a2");
        hub_->identityWith([this](const accounts::Account&) { return identity_; });
        hub_->probeSignInWith([this](const accounts::Account& a) { return keeper_.files.contains(a.name); });
        if (!hub_->useAccounts(r, nullptr).empty()) fail("useAccounts");
        hub_->adoptDefaults();
        hub_->secretsWith(&keeper_, &events_, [] { return true; }, [this] { return now_; });
        hub_->signOutWith([this](const accounts::Account& account) {
            // Drivers::retireForSignOut, then the login's file removed (server.cpp signOutWith).
            if (fault_ != Fault::KeepDriver) {
                for (auto& [id, d] : driver_) {
                    if (d != account.name) continue;
                    auto& sup = *slots_.at(id);
                    const auto out = sup.retireIdleLogin(now_);
                    if (out.commands.size() != 1 || out.commands.front().kind != server::Command::Kind::CloseInput)
                        fail("logout did not retire the idle driver");
                    if (!sup.exited("exited with status 0", now_).commands.empty() || sup.alive())
                        fail("logout restarted the driver");
                    d = kNone;
                }
            } else {
                for (auto& [id, d] : driver_) {
                    if (d == account.name) fired_ = true;
                }
            }
            if (fault_ == Fault::KeepRefused && !identity_.empty()) fired_ = true;
            else keeper_.files.erase(account.name);
            return std::string();
        });
        sync::SignInHooks hooks;
        hooks.start = [this](std::uint64_t id, const std::string& account) { process_[account] = id; };
        hooks.stop = [](const std::string&) {};
        hub_->signInWith(std::move(hooks), "server");
        // s2, a second session of f's, on a2.
        sync::Action create;
        create.kind = sync::ActionKind::Create;
        create.session = 1;
        create.aiName = "f";
        if (!hub_->apply(create, &why)) fail("create: " + why);
        ids_ = store_.ids();
        if (ids_.size() != 2) fail("two sessions expected");
        sync::Action set;
        set.kind = sync::ActionKind::SetAccount;
        set.session = ids_[1];
        set.text = "a2";
        if (!hub_->apply(set, &why)) fail("set s2 on a2: " + why);
        for (std::size_t k = 0; k < 2; ++k) {
            driver_[ids_[k]] = kNone;
        }
        responder_.configure = [this](sync::SessionId id, const std::string& account) {
            if (!slots_.contains(id)) return;
            auto& sup = *slots_.at(id);
            if (fault_ == Fault::StaleTurn && sup.state().openTurn && account != sup.account()) {
                fired_ = true;
                return;
            }
            enqueue(id, sup.setAccount(account, now_));
        };
        responder_.switched = [this](sync::SessionId id) {
            if (slots_.contains(id)) enqueue(id, slots_.at(id)->accountSwitched(now_));
        };
        if (on(0) != "a1" || on(1) != "a2" || hub_->signedIn() != std::set<std::string>{"a2"}) {
            fail("the start is not s1 on a1, s2 on a2, a2 signed in");
        }
        initOn_ = fnOf([this](std::size_t k) { return q(on(k)); });
        initSignedIn_ = setOf(hub_->signedIn());
    }

    void run(std::size_t steps) {
        // Require a first send after a mid-turn switch on every clean seed. The old driver may
        // finish its turn. Only the supervisor can order its retirement and start a replacement.
        if (fault_ == Fault::None || fault_ == Fault::StaleTurn) {
            step("prompt", 1, "", "");
            step("claim", 1, "a3", "");
            step("ok", 0, "a3", "");
            step("done", 1, "", "");
            step("prompt", 1, "", "");
            if (fault_ == Fault::StaleTurn) return;
            step("done", 1, "", "");
            step("claim", 1, "a2", "");   // idle switch, implicit continuation
            if (!open(1)) fail("idle switch missed its first turn");
        }
        for (std::size_t n = 0; n < steps; ++n) {
            ++now_;
            struct Op {
                std::string op;
                std::size_t k;
                std::string a;
                std::string c = {};     // "as": the account the person signed in as
            };
            std::vector<Op> ops;
            for (std::size_t k = 0; k < 2; ++k) {
                for (const std::string& a : kAccts) {
                    if (a != on(k)) ops.push_back({"claim", k, a});
                }
                if (open(k)) ops.push_back({"done", k, ""});
                else if (hub_->signedIn().contains(on(k))) ops.push_back({"prompt", k, ""});
                // /logout of the session's account, signed in and no sign-in of it running, and (the hub refuses
                // otherwise, which the model does not) no other conversation on it.
                const std::string a = on(k);
                const bool busy = (open(k) && driver_.at(ids_[k]) == a) ||
                    (open(1 - k) && driver_.at(ids_[1 - k]) == a);
                if (hub_->signedIn().contains(a) && !running(a) && on(1 - k) != a && !busy)
                    ops.push_back({"logout", k, a});
            }
            for (const std::string& a : kAccts) {
                if (running(a)) {
                    if (email(a).empty()) {
                        ops.push_back({"learn", 0, a});
                        for (const auto& c : kAccts) {
                            if (!email(c).empty()) ops.push_back({"refuse", 0, a, c});
                        }
                    }
                    ops.push_back({"decline", 0, a});
                    ops.push_back({"ok", 0, a});
                    ops.push_back({"fail", 0, a});
                    // The person signs in as another of the accounts than the one the sign-in was started for.
                    for (const std::string& c : kAccts) {
                        if (c != a) ops.push_back({"as", 0, a, c});
                    }
                }
            }
            const Op& o = ops[pick(ops.size())];
            step(o.op, o.k, o.a, o.c);
            if (fired_) return;
        }
    }

    // The walk did what its check is about (the faulty walks: the fault fired).
    bool fired() const {
        if (fault_ != Fault::None) return fired_;
        return movedOnOk_ > 0 && movedAtOnce_ > 0 && stayedOnFail_ > 0 && logouts_ > 0 && retires_ > 0 &&
               bothWaiting_ > 0 && movedOnAs_ > 0 && learned_ && refused_ && declined_ && printed_;
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE LoginSwitchTraceData ----\n"
            << "\\* Written by tests/model/login_switch_walk.cpp, seed " << seed
            << (fault_ == Fault::MoveFirst ? ", --faulty-move-first" : fault_ == Fault::KeepDriver ? ", --faulty-keep-driver" :
                fault_ == Fault::KeepRefused ? ", --faulty-keep-refused" :
                fault_ == Fault::StaleTurn ? ", --faulty-stale-turn" : "")
            << ".\nEXTENDS Naturals, Sequences, TLC\nTraceAccounts == {\"a1\", \"a2\", \"a3\"}\n"
            << "TraceSessions == {\"s1\", \"s2\"}\nTraceOn == " << initOn_ << "\nTraceSignedIn == " << initSignedIn_
            << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    std::string on(std::size_t k) const {
        const sync::StoredSession* s = store_.find(ids_[k]);
        if (s == nullptr) fail("a session left the store");
        return s->info.account;
    }

    std::string email(const std::string& a) const { return hub_->accounts()->account(a)->email; }

    bool running(const std::string& a) const {
        const auto flow = hub_->signIns().flowOf(a);
        return flow && sync::signInRunning(flow->second);
    }

    bool apply(sync::Action a, std::string* why) {
        a.num = ++num_;
        return hub_->apply(a, why, "c1");
    }

    bool open(std::size_t k) const {
        const auto it = slots_.find(ids_[k]);
        return it != slots_.end() && it->second->state().openTurn != 0;
    }

    void enqueue(sync::SessionId id, server::Output output) {
        for (auto& cmd : output.commands) commands_[id].push_back(std::move(cmd));
    }

    // Project the hub commit before applying the commands it caused. A CloseInput plus the
    // synthetic exit is one Retire. The next Start and actual protocol send are separate steps.
    void drain(std::size_t k) {
        using Kind = server::Command::Kind;
        const auto id = ids_[k];
        auto& queue = commands_[id];
        while (!queue.empty()) {
            auto cmd = std::move(queue.front());
            queue.pop_front();
            auto& sup = *slots_.at(id);
            auto& account = driver_.at(id);
            if (cmd.kind == Kind::CloseInput) {
                if (open(k) || account == kNone) fail("retired a working or absent driver");
                account = kNone;
                enqueue(id, sup.exited("exited with status 0", now_));
                record("retire", k, "", "");
                ++retires_;
            } else if (cmd.kind == Kind::Start) {
                const auto arg = std::find(cmd.argv.begin(), cmd.argv.end(), "--account");
                if (account != kNone || arg == cmd.argv.end() || arg + 1 == cmd.argv.end())
                    fail("overlapping or unbound driver start");
                account = *(arg + 1);
                if (account != sup.driverAccount()) fail("launch and supervisor disagree");
                record("start", k, "", "");
                enqueue(id, sup.message(driver::Hello{1, "claude", {"limit"}}, now_));
            } else if (cmd.kind == Kind::Write) {
                const auto d = driver::decodeServerMessage(std::string_view(cmd.line).substr(0, cmd.line.size() - 1));
                if (!d.message) fail(d.error);
                if (const auto* send = std::get_if<driver::Send>(&*d.message)) {
                    if (send->turn != sup.state().openTurn || !open(k)) fail("send outside its turn");
                    ++sends_;
                    record("turn", k, "", "");
                }
            } else fail("unexpected driver signal");
        }
    }

    void step(const std::string& op, std::size_t k, const std::string& a, const std::string& c) {
        const sync::SessionId id = ids_[k];
        std::string why;
        if (op == "claim") {
            const bool signedBefore = hub_->signedIn().contains(a);
            if (fault_ == Fault::MoveFirst && !signedBefore) {
                sync::Action set;
                set.kind = sync::ActionKind::SetAccount;
                set.session = id;
                set.text = a;
                if (apply(set, &why) && on(k) == a) fired_ = true;
            }
            sync::Action claim;
            claim.kind = sync::ActionKind::SignInClaim;
            claim.session = id;
            claim.account = a;
            claim.text = "w1";
            if (!apply(claim, &why) && fault_ == Fault::None) {
                fail("the hub refused a claim of " + a + " in " + kSessions[k] + ": " + why);
            }
            if (signedBefore && on(k) == a) ++movedAtOnce_;
            const auto& w = hub_->switchesWaiting();
            if (const auto it = w.find(a); it != w.end() && it->second.size() == 2) ++bothWaiting_;
        } else if (op == "ok") {
            const auto& w = hub_->switchesWaiting();
            const std::set<sync::SessionId> waiting = w.contains(a) ? w.at(a) : std::set<sync::SessionId>{};
            const std::uint64_t flow = hub_->signIns().flowOf(a)->first;
            if (email(a).empty()) {
                hub_->signInPrinted(a, sync::SecretValue(fakeLogin(static_cast<char>('p' + (a.back() - '1')))));
                hub_->signInExited(a, flow, "it exited 0");
                printed_ = true;
            } else {
                keeper_.files.insert(a);
                hub_->signInEnrolled(a, "claude", flow);
            }
            if (!keeper_.files.contains(a)) fail("a printed login was not stored for " + a);
            for (sync::SessionId s : waiting) {
                if (store_.find(s)->info.account == a) ++movedOnOk_;
            }
        } else if (op == "learn" || op == "refuse") {
            // Unlike "as", this helper stored the login under the requested account. The hub must
            // check the reported identity before moving any waiting session, removing a refused login.
            identity_ = address(op == "learn" ? a : c);
            keeper_.files.insert(a);
            hub_->signInEnrolled(a, "claude", hub_->signIns().flowOf(a)->first);
            identity_.clear();
            if (op == "learn") learned_ = true;
            else refused_ = true;
        } else if (op == "decline") {
            sync::Action cancel;
            cancel.kind = sync::ActionKind::SignInCancel;
            cancel.request = hub_->signIns().flowOf(a)->first;
            cancel.text = "w1";
            if (!apply(cancel, &why) || hub_->signIns().flowOf(a)->second != sync::SignInState::Cancelling)
                fail("holder could not cancel " + a + ": " + why);
            hub_->signInExited(a, cancel.request, "cancelled");
            declined_ = true;
        } else if (op == "fail") {
            const auto& w = hub_->switchesWaiting();
            const bool waited = w.contains(a) && !w.at(a).empty();
            hub_->signInExited(a, hub_->signIns().flowOf(a)->first, "it exited 1");
            if (waited) ++stayedOnFail_;
        } else if (op == "as") {
            // The helper kept the login under c before the hub hears of it (nexus-claude-auth file_login), and the
            // runner says which account that was (Hub::signInEnrolledAs).
            const auto& w = hub_->switchesWaiting();
            const std::set<sync::SessionId> waiting = w.contains(a) ? w.at(a) : std::set<sync::SessionId>{};
            const std::uint64_t flow = hub_->signIns().flowOf(a)->first;
            keeper_.files.insert(c);
            hub_->signInEnrolledAs(a, c, "claude", flow);
            if (!hub_->signedIn().contains(c)) fail("the login kept under " + c + " did not sign it in");
            if (running(a)) fail("the sign-in of " + a + " still runs after it ended as " + c);
            for (sync::SessionId s : waiting) {
                if (store_.find(s)->info.account != c) fail("a session waiting on " + a + " is not on " + c);
                ++movedOnAs_;
            }
        } else if (op == "prompt") {
            auto& slot = slots_[id];
            if (!slot) {
                server::Config config;
                config.name = "f";
                config.account = on(k);
                config.cwd = "/work";
                config.command = {"synthetic", "--account", config.account};
                server::Output out;
                slot = std::make_unique<server::Supervisor>(config, sync::DriverState{}, now_, &out);
                enqueue(id, std::move(out));
            }
            const auto before = sends_;
            enqueue(id, slot->prompt("prompt", now_));
            drain(k);
            if (!open(k) || sends_ != before + 1)
                fail("prompt did not reach its driver");
            return;
        } else if (op == "done") {
            auto& sup = *slots_.at(id);
            const auto turn = sup.state().openTurn;
            if (!turn) fail("no turn to finish");
            enqueue(id, sup.message(driver::Text{turn, "reply"}, now_));
            enqueue(id, sup.message(driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt}, now_));
        } else if (op == "logout") {
            sync::Action out;
            out.kind = sync::ActionKind::SignOut;
            out.session = id;
            out.account = a;
            if (!apply(out, &why) || !why.empty()) fail("the hub refused /logout of " + a + ": " + why);
            ++logouts_;
        }
        record(op, k, a, c);
        for (std::size_t j = 0; j < ids_.size(); ++j) drain(j);
    }

    template <class F>
    std::string fnOf(F f) const {
        return "(\"s1\" :> " + f(0) + " @@ \"s2\" :> " + f(1) + ")";
    }

    std::string setOf(const std::set<std::string>& s) const {
        std::string out = "{";
        for (const std::string& a : s) {
            if (std::find(kAccts.begin(), kAccts.end(), a) == kAccts.end()) continue;
            out += (out.size() > 1 ? ", " : "") + q(a);
        }
        return out + "}";
    }

    void record(const std::string& op, std::size_t k, const std::string& a, const std::string& c) {
        std::string flow = "(", pending = "(";
        for (std::size_t j = 0; j < kAccts.size(); ++j) {
            const std::string& acct = kAccts[j];
            flow += (j ? " @@ " : "") + q(acct) + " :> " + q(running(acct) ? "running" : "none");
            std::set<std::string> names;
            const auto& w = hub_->switchesWaiting();
            if (const auto it = w.find(acct); it != w.end()) {
                for (sync::SessionId s : it->second) {
                    const auto at = std::find(ids_.begin(), ids_.end(), s);
                    if (at == ids_.end()) fail("a switch waits for a session the walk does not know");
                    names.insert(kSessions[static_cast<std::size_t>(at - ids_.begin())]);
                }
            }
            std::string set = "{";
            for (const std::string& n : names) set += (set.size() > 1 ? ", " : "") + q(n);
            pending += (j ? " @@ " : "") + q(acct) + " :> " + set + "}";
        }
        flow += ")";
        pending += ")";
        std::set<std::string> learned;
        for (const auto& acct : kAccts) {
            if (email(acct).empty()) continue;
            if (email(acct) != address(acct)) fail("wrong learned email for " + acct);
            learned.insert(acct);
        }
        std::ostringstream r;
        r << "[op |-> " << q(op) << ", s |-> " << q(kSessions[k]) << ", a |-> " << q(a.empty() ? kNone : a)
          << ", c |-> " << q(c.empty() ? kNone : c) << ", on |-> " << fnOf([this](std::size_t j) { return q(on(j)); })
          << ", learned |-> " << setOf(learned) << ", files |-> " << setOf(keeper_.files)
          << ", signedIn |-> " << setOf(hub_->signedIn()) << ", flow |-> " << flow << ", pending |-> " << pending
          << ", active |-> " << fnOf([this](std::size_t j) { return std::string(open(j) ? "TRUE" : "FALSE"); })
          << ", driver |-> " << fnOf([this](std::size_t j) { return q(driver_.at(ids_[j])); }) << "]";
        trace_.push_back(r.str());
    }

    Fault fault_;
    sync::MemoryStore store_;
    Responder responder_;
    std::unique_ptr<sync::Hub> hub_;
    Keeper keeper_;
    Events events_;
    std::uint64_t now_ = 1000;
    std::uint64_t num_ = 0;
    std::vector<sync::SessionId> ids_;
    std::map<sync::SessionId, std::unique_ptr<server::Supervisor>> slots_;
    std::map<sync::SessionId, std::deque<server::Command>> commands_;
    std::map<sync::SessionId, std::string> driver_;
    std::map<std::string, std::uint64_t> process_;
    std::string initOn_, initSignedIn_;
    std::size_t movedOnOk_ = 0, movedAtOnce_ = 0, stayedOnFail_ = 0, logouts_ = 0, retires_ = 0, bothWaiting_ = 0;
    std::size_t movedOnAs_ = 0;         // sessions moved to the account a sign-in ended as
    std::string identity_;
    bool learned_ = false, refused_ = false, declined_ = false, printed_ = false;
    std::size_t sends_ = 0;
    bool fired_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faultArg = argc == 5 && (std::strcmp(argv[4], "--faulty-move-first") == 0 ||
                                        std::strcmp(argv[4], "--faulty-keep-driver") == 0 ||
                                        std::strcmp(argv[4], "--faulty-keep-refused") == 0 ||
                                        std::strcmp(argv[4], "--faulty-stale-turn") == 0);
    if (argc < 4 || argc > 5 || (argc == 5 && !faultArg)) {
        std::fprintf(stderr,
                     "usage: login_switch_walk <seed> <steps> <out.tla> [--faulty-move-first | --faulty-keep-driver | --faulty-keep-refused | --faulty-stale-turn]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const Fault fault = argc < 5 ? Fault::None
        : std::strcmp(argv[4], "--faulty-move-first") == 0 ? Fault::MoveFirst :
          std::strcmp(argv[4], "--faulty-keep-driver") == 0 ? Fault::KeepDriver :
          std::strcmp(argv[4], "--faulty-keep-refused") == 0 ? Fault::KeepRefused : Fault::StaleTurn;
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        rngState = (seed * 1000 + attempt) * 0x9E3779B97F4A7C15ull + 1;
        Walk walk(fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}
