// Trace walk: drives the real hub carrying out /merge and /close all (src/sync/hub_merge.cpp, over src/sync/merge.h
// Run) with a seeded random walk, and writes the trace as MergeTraceData.tla, for TLC to check against
// models/Merge.tla (models/MergeTrace.tla; docs/merge.md). No processes, no clock, no sockets: the store is in memory,
// the AI is the walk's own responder, and the walk plays the person (who types the command, sends prompts, archives a
// session, sends to the new one), the sessions' drivers (whose turns end), the summary pass (which answers or goes
// down) and the server (which serves its merges, and restarts: a new hub over the same store).
//
//   merge_walk <seed> <steps> <out.tla> [--faulty-nostop]
//
// The steps it records, each with what the code holds after it (the phase, the hub's; the sessions busy, a turn the
// walk began and the store holds, until it ends or the hub stops it (the merge's stop: what waits for its driver
// dropped, open or archived); the sessions archived, the store's; the summary passes the AI was sent in this server
// life; whether the merged session was sent its opening, and whether it was sent anything before it):
//   start    the person types /merge or /close all in a session (the hub's first tick runs at once: every session
//            archived, a busy one stopped first)
//   end      a busy session's turn ends
//   begin    the person sends a prompt to a session not archived
//   gone     the person archives a session while the merge waits
//   loadback the person loads back a session archived while the merge runs (Command-L)
//   mail     another AI's message to the AI is held (the AI off duty), in its first session
//   archivenew the person archives the new session while the merge runs (the merge goes on in it)
//   loadnew  the person loads the new session back (an opening that waited for it goes)
//   archivepass the person archives the summary pass's session before it answered (the merge ends, nothing back)
//   clear    the person types /clear in the new session before its opening (the merge goes on as /close all)
//   crashmove the server stops between the two steps of moving that message to the new session (the copy made, the
//            mark that it moved not), in the tick that archives its session (the command's own, typed now, or a later
//            one), then starts again (recorded as crashmove, then restart)
//   hold     the person sends a prompt to the new session before its opening
//   tick     the server's pass: Hub::serveMerges
//   opened   the summary pass answers, and the server's pass opens the merged session
//   fail     the summary pass goes down, or the person archives the new session, and the server's pass fails it
//   restart  the server stops and starts again: a new hub over the same store (Hub::serverStarted)
//   again    the AI's open sessions are archived, three new ones made, some at work: the next merge's sessions
//
// The fault, for the test that shows the check can fail:
//   --faulty-nostop    the stop does nothing (the AI as a responder whose stop is lost), so the hub
//                      archives a session whose turn still runs

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "sync/client.h"
#include "sync/hub.h"
#include "sync/merge.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

constexpr std::size_t kSessions = 3;
constexpr std::size_t kBegins = 6;
constexpr std::size_t kRestarts = 2;
constexpr std::size_t kMerges = 4;
const std::string kAi = "ada";

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "merge_walk: %s\n", why.c_str());
    std::exit(1);
}

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(next() % n); }
};

EntryRef make(EntryKind kind, std::string text) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, std::move(text), true});
}

// The AI: a send leaves its prompt waiting for a driver (the turn about to begin); everything sent is recorded.
class Ai : public Responder {
public:
    explicit Ai(bool faulty) : faulty_(faulty) {}
    SessionInfo defaults(const std::string& aiName) const override { return SessionInfo{aiName, "claude", "", "", ""}; }
    std::vector<SessionChange> send(SessionId id, const std::string& prompt) override {
        sends.push_back({id, prompt});
        DriverState d;
        d.waiting.push_back(prompt);
        return {SessionChange{make(EntryKind::Person, prompt), {}}, SessionChange{nullptr, {}, d}};
    }
    std::vector<SessionChange> queue(SessionId id, const std::string& prompt) override {
        sends.push_back({id, prompt});
        return {SessionChange{nullptr, prompt}};
    }
    // A plain stop, as Supervisor::stop makes it, which the blank slate's per-session stop runs first (/merge's and
    // /close all's: Responder::blankSlate): a turn about to begin (its
    // prompt waiting for the driver) is cancelled; a turn open stays open until its done. Lost in the faulty walk.
    std::vector<SessionChange> stop(SessionId id) override {
        const StoredSession* s = store != nullptr ? store->find(id) : nullptr;
        if (faulty_ || s == nullptr || s->driver.openTurn != 0 || s->driver.waiting.empty()) return {};
        DriverState d = s->driver;
        d.waiting.erase(d.waiting.begin());
        d.waitingGoals.clear();
        return {SessionChange{nullptr, {}, d}};
    }
    const MemoryStore* store = nullptr;
    std::vector<SessionChange> blankSlate(SessionId id, std::size_t queued, const DriverState& state,
                                          const std::string& clearGoal) override {
        if (faulty_) return {};
        return Responder::blankSlate(id, queued, state, clearGoal);
    }
    std::vector<SessionChange> prepareBus(SessionId, const std::string&, std::string& why) override {
        why.clear();
        return {};
    }
    void sent(SessionId, bool) override {}
    void configured(SessionId, const SessionInfo&) override {}
    std::vector<std::pair<SessionId, std::string>> sends;

private:
    bool faulty_;
};

std::string set(const std::set<std::size_t>& ids) {
    std::string out = "{";
    for (auto it = ids.begin(); it != ids.end(); ++it) out += (it == ids.begin() ? "" : ", ") + std::to_string(*it);
    return out + "}";
}

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_{seed * 2654435761u + 1}, ai_(faulty) {
        ai_.store = &store_;
        hub_ = newHub();
        if (!apply(ActionKind::Create, 0, {}, "bea")) fail("no session made for bea");
        bea_ = store_.ids().back();
        prepare();
        busy0_ = busy_;
        fresh0_ = fresh_;
    }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[rng_.below(ops.size())]);
        }
    }

    std::string module(const std::string& name) const {
        std::ostringstream out;
        out << "---- MODULE " << name << " ----\n";
        out << "\\* Written by tests/sync/merge_walk.cpp.\n";
        out << "TraceN == " << kSessions << "\nTraceBegins == " << kBegins << "\nTraceRestarts == " << kRestarts
            << "\nTraceMerges == " << kMerges << "\n";
        out << "TraceBusy == " << set(busy0_) << "\n";
        out << "TraceFresh == " << (fresh0_ ? "TRUE" : "FALSE") << "\n";
        out << "Trace == <<\n";
        for (std::size_t i = 0; i < records_.size(); ++i) out << "  " << records_[i] << (i + 1 < records_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        return out.str();
    }

    std::size_t length() const { return records_.size(); }
    std::size_t merges() const { return merges_; }

private:
    struct Op {
        std::string name;
        std::size_t s = 0;
    };

    std::unique_ptr<Hub> newHub() {
        auto hub = std::make_unique<Hub>(store_, Limits{}, &ai_, [] { return std::string(); });
        hub->goalsWith([this] { return now_; });
        accounts::Registry registry;
        registry.accounts = {{"one", "claude"}};
        registry.ais = {{kAi, {"one"}, "one"}, {"bea", {"one"}, "one"}};
        hub->useAccounts(registry, nullptr);
        hub->reportSignedIn("one", true);
        return hub;
    }

    bool apply(ActionKind kind, SessionId id, const std::string& text = {}, const std::string& aiName = {}) {
        Action a;
        a.kind = kind;
        a.session = id;
        a.text = text;
        a.aiName = aiName;
        now_ += 1000;
        return hub_->apply(a);
    }

    // The next merge's sessions: the AI's open ones archived (the person's Command-W), three made, some at work.
    void prepare() {
        // Every turn ends and every queued prompt is taken, then what was held goes, so every session can be archived.
        for (const SessionId id : store_.ids()) {
            const auto* s = store_.find(id);
            if (s->info.aiName != kAi) continue;
            std::vector<SessionChange> settle(s->queue.size(), takeQueued());
            settle.push_back(SessionChange{nullptr, {}, DriverState{}});
            (void)hub_->commit(id, settle);
        }
        // The last tab's close below is the blank slate, which stops the AI (stay stopped, #1272) and so holds what comes
        // for it until the person prompts it: the walk's person prompts it first, so what was held goes now.
        hub_->setStopped(kAi, false, "the walk: the person prompts the AI");
        (void)hub_->deliverHeld();
        for (const SessionId id : store_.ids())
            if (store_.find(id)->info.aiName == kAi) (void)apply(ActionKind::Close, id, std::string(kArchiveClose));
        ids_.clear();
        busy_.clear();
        for (std::size_t s = 1; s <= kSessions; ++s) {
            if (!apply(ActionKind::Create, 0, {}, kAi)) fail("no session made");
            ids_.push_back(store_.ids().back());
            if (rng_.below(2)) {
                (void)apply(ActionKind::Send, ids_.back(), "work " + std::to_string(s));
                busy_.insert(s);
            }
        }
        fresh_ = rng_.below(3) == 0;
        back_.clear();
        mails_ = 0;
        started_ = false;
        made_ = 0;
        sendsAtStart_ = ai_.sends.size();
    }

    std::string phase() const { return started_ ? hub_->mergePhase(kAi) : "none"; }
    bool archived(std::size_t s) const { return store_.archived(ids_[s - 1]); }

    std::vector<Op> enabled() {
        std::vector<Op> ops;
        const std::string p = phase();
        if (p == "none") ops.push_back({"start"});
        for (std::size_t s = 1; s <= kSessions; ++s) {
            if (busy_.contains(s)) ops.push_back({"end", s});
            else if (!archived(s) && begins_ < kBegins) ops.push_back({"begin", s});
            if (p == "waiting" && !archived(s) && !back_.contains(s) && !holds(ids_[s - 1])) ops.push_back({"gone", s});
            if ((p == "waiting" || p == "compacting") && archived(s)) ops.push_back({"loadback", s});
        }
        if (p == "waiting") {
            ops.push_back({"tick"});
            ops.push_back({"tick"});
            ops.push_back({"tick"});
        }
        if ((p == "waiting" || p == "compacting") && !fresh_ && made_ != 0 && store_.find(made_) != nullptr)
            ops.push_back({"hold"});
        if ((p == "none" || p == "waiting") && !archived(1) && !back_.contains(1) && mails_ < 2 && !movedAway(ids_[0]))
            ops.push_back({"mail"});
        // The model moves a session's held messages as one: the walk's crash comes with exactly one held.
        if ((p == "none" || p == "waiting") && heldCount(ids_[0]) == 1 && !archived(1) && !back_.contains(1) &&
                !(made_ != 0 && store_.archived(made_)) && restarts_ < kRestarts)
            for (int k = 0; k < 2; ++k) ops.push_back({"crashmove"});
        if (p == "compacting") {
            ops.push_back({"opened"});
            ops.push_back({"opened"});
            ops.push_back({"fail"});
            if (!fresh_) ops.push_back({"archivepass"});
        }
        const bool madeOpen = made_ != 0 && store_.find(made_) != nullptr;
        const bool madeArchived = made_ != 0 && store_.archived(made_);
        if ((p == "waiting" || p == "compacting") && madeOpen) ops.push_back({"archivenew"});
        if (madeArchived) ops.push_back({"loadnew"});
        if ((p == "waiting" || p == "compacting") && madeOpen && !fresh_) ops.push_back({"clear"});
        if ((p == "waiting" || p == "compacting") && restarts_ < kRestarts) ops.push_back({"restart"});
        if ((p == "done" || p == "failed") && merges_ < kMerges && !madeArchived) ops.push_back({"again"});
        return ops;
    }

    void answer(SessionId id, const std::string& text) {
        std::vector<SessionChange> c;
        if (!text.empty()) c.push_back({make(EntryKind::AI, text), {}});
        c.push_back(SessionChange{nullptr, {}, DriverState{}});
        now_ += 1000;
        (void)hub_->commit(id, c);
    }

    void start() {
        const SessionId next = store_.nextId();
        if (!apply(ActionKind::Send, ids_[0], fresh_ ? "/close all" : "/merge")) fail("the command was refused");
        started_ = true;
        made_ = next;      // the command's first tick may have made the summary pass's session after it
        ++merges_;
    }

    // A session the walk knows at work whose turn the hub stopped (what waited for its driver dropped, the session
    // open or archived) is at work no more.
    void stopped() {
        std::erase_if(busy_, [&](std::size_t s) {
            const auto* open = store_.find(ids_[s - 1]);
            const auto kept = open ? std::optional<StoredSession>(*open) : store_.archivedSession(ids_[s - 1]);
            return kept && kept->driver.waiting.empty() && kept->driver.openTurn == 0;
        });
    }

    void step(const Op& op) {
        if (op.name == "start") {
            start();
        } else if (op.name == "end") {
            answer(ids_[op.s - 1], "done");
            busy_.erase(op.s);
        } else if (op.name == "begin") {
            (void)apply(ActionKind::Send, ids_[op.s - 1], "more");
            busy_.insert(op.s);
            ++begins_;
        } else if (op.name == "gone") {
            (void)apply(ActionKind::Close, ids_[op.s - 1], std::string(kArchiveClose));
            busy_.erase(op.s);
        } else if (op.name == "loadback") {
            (void)apply(ActionKind::Load, ids_[op.s - 1]);
            back_.insert(op.s);
        } else if (op.name == "mail") {
            std::string why;
            Hub::LedgerAsk off;
            off.action = "duty";
            off.state = "off";
            const std::string duty = hub_->ledgerAsk(anyOpen(), off, why);
            const std::string receipt = hub_->sendBus(bea_, nonce(++nonce_), kAi, "a note", "hello", {}, why);
            (void)duty;
            Hub::LedgerAsk on = off;
            on.state = "on";
            (void)hub_->ledgerAsk(anyOpen(), on, why);
            ++mails_;
        } else if (op.name == "crashmove") {
            hub_->testCrashAfterMailCopy();
            if (phase() == "none") start();
            else (void)hub_->serveMerges();
            stopped();
            record(op);
            olds_.push_back(std::move(hub_));
            hub_ = newHub();
            hub_->serverStarted();
            passesBefore_ = countPasses();
            ++restarts_;
            record(Op{"restart"});
            return;
        } else if (op.name == "hold") {
            (void)apply(ActionKind::Send, made_, "early");
        } else if (op.name == "tick") {
            (void)hub_->serveMerges();
        } else if (op.name == "opened") {
            const auto* m = hub_->mergeOf(kAi);
            if (!m || m->summary == 0) fail("no summary pass to answer");
            answer(m->summary, "The summary.");
            (void)hub_->serveMerges();
        } else if (op.name == "fail") {
            const auto* m = hub_->mergeOf(kAi);
            if (m && m->summary != 0) (void)hub_->setActivity(m->summary, Activity::Down);
            (void)hub_->serveMerges();
        } else if (op.name == "archivepass") {
            const auto* m = hub_->mergeOf(kAi);
            if (!m || m->summary == 0) fail("no summary pass to archive");
            (void)apply(ActionKind::Close, m->summary, std::string(kArchiveClose));
            (void)hub_->serveMerges();
            fresh_ = true;      // ended as /clear ends it: no summary, no opening
        } else if (op.name == "archivenew") {
            (void)apply(ActionKind::Close, made_, std::string(kArchiveClose));
        } else if (op.name == "loadnew") {
            (void)apply(ActionKind::Load, made_);
        } else if (op.name == "clear") {
            (void)apply(ActionKind::Send, made_, "/clear");
            fresh_ = true;
        } else if (op.name == "restart") {
            olds_.push_back(std::move(hub_));
            hub_ = newHub();
            hub_->serverStarted();
            passesBefore_ = countPasses();
            ++restarts_;
        } else if (op.name == "again") {
            prepare();
        }
        stopped();
        record(op);
    }

    // An open session of the AI, to ask the ledger from (its duty is the AI's).
    SessionId anyOpen() const {
        for (const SessionId id : store_.ids())
            if (store_.find(id)->info.aiName == kAi) return id;
        return ids_[0];
    }

    // A send's nonce: 32 lowercase hex digits.
    static std::string nonce(std::size_t n) {
        char buf[40];
        std::snprintf(buf, sizeof buf, "%032zx", n);
        return buf;
    }

    // Whether a message held for session `id` moved away to a merge's new session (and was not given back).
    bool movedAway(SessionId id) const {
        for (const auto& [key, n] : store_.appliedFrom("nexus:merge-moved:" + std::to_string(id) + ":"))
            if (n % 2 == 1) return true;
        return false;
    }

    std::size_t heldCount(SessionId id) const {
        std::size_t n = 0;
        const std::string prefix = "nexus:held:" + std::to_string(id) + ":";
        for (const auto& [key, count] : store_.appliedFrom(prefix)) {
            const std::string mail = key.substr(prefix.size());
            n += count && !store_.applied("nexus:mail:" + std::to_string(id) + ":" + mail) &&
                 store_.applied(merge::movedKey(id, mail)) % 2 == 0 && !store_.applied(merge::mailBackKey(id, mail));
        }
        return n;
    }

    // Whether session `id` holds another AI's message not yet given to it (nor moved by a merge).
    bool holds(SessionId id) const {
        const std::string prefix = "nexus:held:" + std::to_string(id) + ":";
        for (const auto& [key, n] : store_.appliedFrom(prefix)) {
            const std::string mail = key.substr(prefix.size());
            if (n && !store_.applied("nexus:mail:" + std::to_string(id) + ":" + mail) &&
                    store_.applied(merge::movedKey(id, mail)) % 2 == 0 && !store_.applied(merge::mailBackKey(id, mail)))
                return true;
        }
        return false;
    }

    std::size_t countPasses() const {
        std::size_t n = 0;
        for (std::size_t i = sendsAtStart_; i < ai_.sends.size(); ++i) {
            const auto* kept = store_.find(ai_.sends[i].first);
            const auto archived = store_.archivedSession(ai_.sends[i].first);
            const std::string name = kept ? kept->info.name : archived ? archived->info.name : std::string();
            n += name == merge::kSummaryName ? 1 : 0;
        }
        return n;
    }

    void record(const Op& op) {
        if (op.name == "again") passesBefore_ = 0;
        bool opened = false, early = false;
        for (std::size_t i = sendsAtStart_; i < ai_.sends.size() && made_ != 0; ++i) {
            if (ai_.sends[i].first != made_) continue;
            if (ai_.sends[i].second.starts_with("You are ")) opened = true;
            else if (!opened) early = true;
        }
        // Before the opening means while the merge runs: what a failed merge releases afterwards is no turn too early.
        const std::string p = phase();
        if (p == "waiting" || p == "compacting" || op.name == "again" || op.name == "start") early_ = early;
        early = early_;
        std::set<std::size_t> archived, busy, heldIn;
        for (std::size_t s = 1; s <= kSessions; ++s) {
            if (this->archived(s)) archived.insert(s);
            if (busy_.contains(s)) busy.insert(s);
            if (holds(ids_[s - 1])) heldIn.insert(s);
        }
        const bool heldMade = made_ != 0 && holds(made_);
        std::ostringstream r;
        r << "[op |-> \"" << op.name << "\", s |-> " << op.s << ", fresh |-> " << (fresh_ ? "TRUE" : "FALSE")
          << ", phase |-> \"" << phase() << "\", busy |-> " << set(busy) << ", archived |-> " << set(archived)
          << ", passes |-> " << countPasses() - passesBefore_ << ", opened |-> " << (opened ? "TRUE" : "FALSE")
          << ", early |-> " << (early ? "TRUE" : "FALSE") << ", back |-> " << set(back_) << ", heldIn |-> " << set(heldIn)
          << ", heldMade |-> " << (heldMade ? "TRUE" : "FALSE") << ", madeArchived |-> "
          << (made_ != 0 && store_.archived(made_) ? "TRUE" : "FALSE") << "]";
        records_.push_back(r.str());
    }

    Rng rng_;
    Ai ai_;
    MemoryStore store_;
    std::unique_ptr<Hub> hub_;
    std::vector<std::unique_ptr<Hub>> olds_;
    std::uint64_t now_ = 1796762460000ull;
    std::vector<SessionId> ids_;
    std::set<std::size_t> busy_, busy0_;
    bool fresh_ = false, fresh0_ = false, started_ = false, early_ = false;
    SessionId made_ = 0, bea_ = 0;
    std::set<std::size_t> back_;
    std::size_t mails_ = 0, nonce_ = 0;
    std::size_t begins_ = 0, restarts_ = 0, merges_ = 0, passesBefore_ = 0, sendsAtStart_ = 0;
    std::vector<std::string> records_;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) fail("usage: merge_walk <seed> <steps> <out.tla> [--faulty-nostop]");
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string out = argv[3];
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-nostop") == 0;
    if (argc > 4 && !faulty) fail(std::string("unknown option ") + argv[4]);
    Walk walk(seed, faulty);
    walk.run(steps);
    std::string name = out.substr(out.find_last_of('/') + 1);
    if (name.size() > 4 && name.ends_with(".tla")) name.resize(name.size() - 4);
    std::ofstream file(out);
    file << walk.module(name);
    if (!file) fail("could not write " + out);
    std::printf("merge_walk: %zu steps, %zu merges, to %s\n", walk.length(), walk.merges(), out.c_str());
    return 0;
}
