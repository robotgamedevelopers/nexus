// Trace walk: drives the window's account state for one conversation (src/frame_host.cpp: startLogin through /account
// and the sign-in card's own sign-in (loginAccount), activateSignIn through the sign-in card, accountAction through a
// row of the card ("sign_in:"), switchAccount through the account menu, and pollLink's taking of
// each state, a lost link and a cut action, with settleLogin after it) with a seeded random walk, and writes the trace
// as WindowLoginTraceData.tla for models/WindowLoginTrace.tla, under which TLC checks it is a behaviour of
// models/WindowLogin.tla.
//
//   window_login_walk <seed> <steps> <out.tla>
//
// The walk plays the server, as models/WindowLogin.tla's environment: the conversation's account, which of its two
// accounts need signing in, each one's flow (none, offered to any window, held by this window, held by another), and
// the window's actions applied one at a time in order (a switch applied while its previous account is still the
// conversation's and its target signed in, as Hub::set; a claim taken while the account needs signing in, minting a
// flow when none, as Hub::signInAction). It plays the person (a browser sign-in finished, a flow that ends unsigned,
// another window's claim, a sign-out elsewhere) and the link (lost, its unapplied actions sent again when it is back or
// cut and reported in LinkState::cut). After each step it records the server's state, FrameHost::loginTrace, and the one
// action the window sent in it, if any. No clock, no socket, no process: the link is FakeLink, each state handed over
// whole with pollLink.

#include "test_link_port.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace nexus;

constexpr sync::SessionId kSession = 37;
const std::vector<std::string> kAccts = {"a", "b"};
const std::string kOther = "another-window";

struct Flow {
    std::uint64_t id = 0;
    std::string by = "none";    // none, open, mine, other
};

struct Walk {
    std::mt19937_64 rng;
    std::ostringstream rows;
    std::size_t records = 0;
    Model model{{}};
    View view;
    test::FakeLink link;
    FrameHost host;
    // The server.
    std::string acct = "a";
    std::map<std::string, bool> need;
    std::map<std::string, Flow> offer;
    std::uint64_t flows = 0, applied = 0;
    bool up = true;
    std::set<std::uint64_t> dropped;    // actions the link cut: never applied
    std::size_t seen = 0;               // link.sent read so far
    std::uint64_t base = 0;             // the Ensure actions the first state made it send: applied, and not the model's

    explicit Walk(std::uint64_t seed) : rng(seed) {
        view.model = &model;
        host.model = &model;
        host.view = &view;
        host.strip = sync::AIStrip({}, "chat", {});
        host.connect(&link, "studio");
        need["a"] = pick(2) == 0;
        need["b"] = pick(2) == 0;
        for (const auto& x : kAccts) offer[x] = {};
        publish();
        if (model.tab_count() == 0 || model.tab(model.active()).name != "chat")
            throw std::runtime_error("the conversation's tab is not the one shown");
        // The first state makes the window ensure each AI it shows has a session (sync::takeAIs): the server applies
        // those, and the model's actions are numbered after them.
        for (const auto& a : link.sent)
            if (a.kind != sync::ActionKind::Ensure)
                throw std::runtime_error("the first state made the window send an action other than Ensure");
        seen = link.sent.size();
        base = applied = seen;
        publish();
        if (link.sent.size() != seen) throw std::runtime_error("the first state, applied, made the window send again");
        record("init", "");
    }

    // An action's number as the model numbers them (0: none).
    std::uint64_t num(std::uint64_t n) const { return n ? n - base : 0; }

    std::uint64_t pick(std::uint64_t n) { return std::uniform_int_distribution<std::uint64_t>(0, n - 1)(rng); }

    void publish() {
        link.state.phase = sync::LinkPhase::Connected;
        link.state.cut.clear();
        auto chat = std::make_shared<sync::SessionView>();
        chat->id = kSession;
        chat->info = {"chat", "claude", acct, "", ""};
        link.state.sessions = sync::Sessions({chat});
        std::vector<sync::AccountChoice> roster;
        for (const auto& x : kAccts) roster.push_back({x, "", need[x]});
        link.state.sessions.setAIs({{"chat", roster}});
        std::vector<sync::SignInOffer> offers;
        for (const auto& x : kAccts) {
            const auto& f = offer[x];
            if (f.by == "none") continue;
            offers.push_back(sync::SignInOffer{.id = f.id, .account = x, .provider = "claude",
                .opener = f.by == "mine" ? host.signIn.opener.token() : f.by == "other" ? kOther : std::string()});
        }
        link.state.sessions.setOffers(std::move(offers));
        link.state.sessions.setNextAction(applied + 1);
        link.changed = true;
        host.pollLink();
    }

    // The action the window sent in this step, as the model's `out`; more than one, or another kind, fails the walk.
    std::string out() {
        if (link.sent.size() == seen) return "[k |-> \"\", x |-> \"\", prev |-> \"\", f |-> 0, n |-> 0]";
        if (link.sent.size() > seen + 1) throw std::runtime_error("one step sent two actions");
        const auto& a = link.sent[seen];
        const auto n = num(++seen);
        std::ostringstream o;
        if (a.kind == sync::ActionKind::SetAccount)
            o << "[k |-> \"set\", x |-> \"" << a.text << "\", prev |-> \"" << a.account << "\", f |-> 0, n |-> " << n << "]";
        else if (a.kind == sync::ActionKind::SignInClaim)
            o << "[k |-> \"" << (a.aiName.empty() ? "card" : "claim") << "\", x |-> \"" << a.account
              << "\", prev |-> \"\", f |-> " << a.request << ", n |-> " << n << "]";
        else
            throw std::runtime_error("the window sent an action the model has no step for");
        return o.str();
    }

    void record(const std::string& op, const std::string& x) {
        const auto t = host.loginTrace(kSession);
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", x |-> \"" << x << "\", acct |-> \"" << acct << "\", need |-> [";
        for (std::size_t i = 0; i < kAccts.size(); ++i)
            r << (i ? ", " : "") << kAccts[i] << " |-> " << (need[kAccts[i]] ? "TRUE" : "FALSE");
        r << "], offer |-> [";
        for (std::size_t i = 0; i < kAccts.size(); ++i)
            r << (i ? ", " : "") << kAccts[i] << " |-> [id |-> " << offer[kAccts[i]].id << ", by |-> \""
              << offer[kAccts[i]].by << "\"]";
        r << "], applied |-> " << num(applied) << ", link |-> \"" << (up ? "up" : "down") << "\", login |-> [x |-> \""
          << t.account << "\", from |-> \"" << (t.account.empty() ? "-" : t.from) << "\", act |-> " << num(t.action)
          << ", flow |-> " << t.flow << "], claim |-> [";
        for (std::size_t i = 0; i < kAccts.size(); ++i) {
            const auto c = t.claims.find(kAccts[i]);
            r << (i ? ", " : "") << kAccts[i] << " |-> [on |-> " << (c != t.claims.end() ? "TRUE" : "FALSE")
              << ", flow |-> " << (c != t.claims.end() ? c->second.first : 0) << ", act |-> "
              << (c != t.claims.end() ? num(c->second.second) : 0) << "]";
        }
        r << "], owned |-> {";
        for (std::size_t i = 0; i < t.owned.size(); ++i) r << (i ? ", " : "") << "\"" << t.owned[i] << "\"";
        r << "}, sel |-> " << num(t.selection) << ", picked |-> \"" << t.picked << "\", out |-> " << out() << "]";
        rows << (records++ ? ",\n" : "") << "  " << r.str();
    }

    // The server applies the window's oldest action not yet applied or cut.
    bool apply() {
        std::uint64_t n = applied + 1;
        while (n <= link.sent.size() && dropped.count(n)) ++n;
        if (!up || n > link.sent.size()) return false;
        const auto& a = link.sent[n - 1];
        applied = n;
        if (a.kind == sync::ActionKind::SetAccount) {
            if (acct == a.account && !need[a.text]) acct = a.text;
        } else {
            const auto& x = a.account;
            const bool ok = need[x] && (!a.aiName.empty() || (acct == x && (a.request == 0 || offer[x].id == a.request)));
            if (ok && offer[x].by == "none") offer[x] = {++flows, "mine"};
            else if (ok && offer[x].by != "other") offer[x].by = "mine";
        }
        publish();
        record("apply", "");
        return true;
    }

    void serverStep(const std::string& op, const std::string& x) {
        publish();
        record(op, x);
    }

    void step() {
        const auto& x = kAccts[pick(kAccts.size())];
        switch (pick(up ? 13 : 1)) {
        case 0:
            if (up) {
                if (pick(4) == 0) {     // lost; its unapplied actions sent again when it is back, or cut
                    const bool cut = pick(2) == 0;
                    up = false;
                    for (auto& [name, f] : offer)
                        if (f.by == "mine") f.by = "open";
                    LinkState s = link.state;
                    s.phase = sync::LinkPhase::Failed;
                    s.problem = "the link ended";
                    s.cut.clear();
                    if (cut)
                        for (std::uint64_t n = applied + 1; n <= link.sent.size(); ++n)
                            if (!dropped.count(n)) { dropped.insert(n); s.cut.push_back(n); }
                    link.state = s;
                    link.changed = true;
                    host.pollLink();
                    record(cut ? "lost-cut" : "lost-resend", "");
                } else {
                    apply();
                }
            } else {
                up = true;
                publish();
                record("back", "");
            }
            return;
        case 1: case 2:
            if (!apply()) step();
            return;
        case 3:
            if (need[x] && (offer[x].by == "mine" || offer[x].by == "other")) {
                need[x] = false;
                offer[x] = {};
                serverStep("signedin", x);
            }
            return;
        case 4:
            if (offer[x].by != "none") {
                offer[x] = {++flows, "open"};
                serverStep("flowends", x);
            }
            return;
        case 5:
            if (offer[x].by == "open") {
                offer[x].by = "other";
                serverStep("othertakes", x);
            }
            return;
        case 6:
            if (!need[x] && pick(2) == 0) {
                need[x] = true;
                offer[x] = {++flows, "open"};
                serverStep("signout", x);
            }
            return;
        case 7: case 8:
            view.selectAccount(x);
            record("select", x);
            return;
        case 9:
            view.loginAccount(x);
            record("login", x);
            return;
        case 10:
            view.activateSignIn();
            record("card", "");
            return;
        case 11:
            view.accountAction("sign_in:" + x);     // a row of the sign-in card, or its Enter
            record("choose", x);
            return;
        default:
            view.switchAccount(x);
            record("pick", x);
            return;
        }
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: window_login_walk <seed> <steps> <out.tla>\n");
        return 2;
    }
    Walk walk(std::strtoull(argv[1], nullptr, 10));
    const auto steps = std::strtoull(argv[2], nullptr, 10);
    for (std::uint64_t i = 0; i < steps; ++i) walk.step();
    std::ofstream out(argv[3]);
    out << "---- MODULE WindowLoginTraceData ----\nEXTENDS Integers\n"
        << "TraceMaxAct == " << std::max<std::uint64_t>(walk.link.sent.size() - walk.base, 1) << "\n"
        << "TraceMaxFlow == " << std::max<std::uint64_t>(walk.flows, 1) << "\n"
        << "Trace == <<\n" << walk.rows.str() << "\n>>\n====\n";
    std::printf("window_login_walk: %zu records, %zu actions, %llu flows\n", walk.records, walk.link.sent.size(),
                static_cast<unsigned long long>(walk.flows));
    return out ? 0 : 1;
}
