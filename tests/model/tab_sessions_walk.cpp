// A seeded random walk of one AI's tab and its sessions (src/sync/tab_sessions.h, src/sync/mirror.h Mirror::show and
// awaitNew), written as a trace for TLC to check against models/TabSessions.tla (TabSessionsTrace.tla):
//
//   tab_sessions_walk <seed> <steps> <out.tla> [--faulty-new | --faulty-first | --faulty-reopen]
//
// The walk plays the server (it makes sessions with the AI, with the next id, archives them, reopens one as another
// window would, and answers the window's create or reopen by making or reopening its session or refusing it, moving
// Sessions::nextAction past it) and the person (a pick of a session by id, Command-N, Command-L's pick of an archived
// session), and drives the real Mirror over a real Model and the real newSession, as the window's
// frame does (frame_host.cpp). Each record names the step and the code's state after it: the server's sessions, the
// ids the window holds, the session the tab shows, and the new session it awaits. A choice the code refuses is recorded
// as such (nopick, nonew), and the spec must have no such step there either. After every step the tab's transcript must be the shown session's.
//
//   --faulty-new    Command-N sends the create and forgets to await it, so the tab would stay where it was when the
//                   new session comes: the wait the code records is not the spec's, and no step of the spec reaches
//                   that state (a deadlock).
//   --faulty-first  after every state the window shows the AI's first session again, whatever the person chose.
//                   No step of the spec reaches that state (a deadlock).
//   --faulty-reopen Command-L sends the reopen and forgets to await it, so the tab stays where it was when the session
//                   comes back: no step of the spec reaches that state (a deadlock).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "model.h"
#include "sync/hub.h"
#include "sync/mirror.h"
#include "sync/sessions.h"
#include "sync/tab_sessions.h"

namespace {

using nexus::AIInfo;
using nexus::EntryKind;
using nexus::Model;
using namespace nexus::sync;

// Enough ids that the sessions open reach the server's limit (Limits::sessions), where Command-N is refused.
constexpr SessionId kMaxId = 40;
const std::string kAI = "ada";

class Walk {
public:
    Walk(std::uint64_t seed, std::string fault) : rng_(seed), fault_(std::move(fault)), model_({AIInfo{kAI, ""}}) {
        tab_ = model_.tab(0).id;
        open_.insert(1);
        record("init", 0);
    }

    bool faultFired() const { return fired_; }

    void step() {
        switch (below(13)) {
        case 0:
        case 3:
            if (next_ > kMaxId) return receive();
            open_.insert(next_++);
            record("make", 0);
            return;
        case 1: {
            if (open_.empty()) return receive();
            auto it = open_.begin();
            std::advance(it, static_cast<long>(below(open_.size())));
            const SessionId id = *it;
            open_.erase(it);
            gone_.insert(id);
            record("close", static_cast<int>(id));
            return;
        }
        case 10: {
            // Command-L's pick: an archived session the window does not hold (a page of the server's named it), reopened
            // (sync::ActionKind::Reopen) and awaited back (Mirror::awaitReopen).
            if (asked_ != 0 || gone_.empty() || mirror_.session(tab_) == 0) return receive();
            auto it = gone_.begin();
            std::advance(it, static_cast<long>(below(gone_.size())));
            if (state_.find(*it) != nullptr) return receive();
            back_ = *it;
            asked_ = action_++;
            answered_ = false;
            if (fault_ == "reopen") fired_ = true;
            else mirror_.awaitReopen(tab_, back_, asked_);
            return record("reopen", static_cast<int>(back_));
        }
        case 11: {
            // Another window reopens one of the AI's archived sessions.
            if (gone_.empty()) return receive();
            auto it = gone_.begin();
            std::advance(it, static_cast<long>(below(gone_.size())));
            const SessionId id = *it;
            gone_.erase(it);
            open_.insert(id);
            return record("unarchive", static_cast<int>(id));
        }
        case 2:
            // The server answers the window's create: makes its session, or refuses it; or its reopen: opens the
            // archived session again, or refuses it (the limit, or another window reopened it first).
            if (asked_ == 0) return receive();
            if (back_ != 0) {
                const bool made = gone_.contains(back_) && open_.size() < Limits{}.sessions && below(4) != 0;
                if (made) {
                    gone_.erase(back_);
                    open_.insert(back_);
                }
                served_ = asked_ + 1;
                asked_ = 0;
                back_ = 0;
                answered_ = true;
                return record("serveback", made ? 1 : 0);
            }
            {
                const bool made = next_ <= kMaxId && below(3) != 0;
                if (made) open_.insert(next_++);
                served_ = asked_ + 1;
                asked_ = 0;
                answered_ = true;
                return record("serve", made ? 1 : 0);
            }
        case 4:
        case 5:
        case 6: {
            // The person picks a session of the AI by id, one the window holds or not (Mirror::show). Not while a create
            // is with the server: the walk keeps one create outstanding at a time.
            if (asked_ != 0) return receive();
            const SessionId id = SessionId(1 + below(next_));
            const bool held = state_.find(id) != nullptr;
            const SessionId before = mirror_.session(tab_);
            const bool moved = mirror_.show(model_, 0, id, state_);
            if (!held) {
                if (moved || mirror_.session(tab_) != before) fail("a session the window does not hold was shown");
                return record("nopick", static_cast<int>(id));
            }
            if (moved != (id != before)) fail("show moved the tab exactly when the session was not the shown one");
            mirror_.apply(model_, state_);
            return record("pick", static_cast<int>(id));
        }
        case 7:
            return receive();
        default: {
            if (asked_ != 0) return receive();
            Action create;
            SessionId mark = 0;
            std::string why;
            if (!newSession(state_, kAI, mirror_.session(tab_), mirror_.awaiting(tab_), &create, &mark, &why))
                return record("nonew", 0);
            if (create.kind != ActionKind::Create || create.aiName != kAI || create.session != mirror_.session(tab_))
                fail("Command-N's create does not copy the session the tab shows");
            asked_ = action_++;
            answered_ = false;
            if (fault_ == "new") fired_ = true;
            else mirror_.awaitNew(tab_, mark, asked_);
            return record("new", 0);
        }
        }
    }

    bool reachedLimit() const { return full_; }

    void write(const char* path, std::uint64_t seed) const {
        std::FILE* out = std::fopen(path, "w");
        if (!out) fail("cannot write the trace");
        std::fprintf(out, "---- MODULE TabSessionsTraceData ----\n\\* Written by tests/model/tab_sessions_walk.cpp, seed %llu%s.\n"
                          "EXTENDS Integers, Sequences\nTraceMaxId == %llu\nTraceMaxOpen == %llu\nTrace == <<\n",
                     static_cast<unsigned long long>(seed), fault_.empty() ? "" : (", --faulty-" + fault_).c_str(),
                     static_cast<unsigned long long>(kMaxId),
                     static_cast<unsigned long long>(Limits{}.sessions));
        for (std::size_t i = 0; i < trace_.size(); ++i)
            std::fprintf(out, "%s%s\n", trace_[i].c_str(), i + 1 < trace_.size() ? "," : "");
        std::fprintf(out, ">>\n====\n");
        std::fclose(out);
    }

private:
    std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng_); }

    // The server's newest state: each session of the AI with one prompt of the person's, naming its session.
    void receive() {
        std::vector<SessionRef> sessions;
        for (const SessionId id : open_) {
            SessionInfo info;
            info.aiName = kAI;
            info.harness = "claude";
            std::vector<EntryRef> transcript{std::make_shared<const SessionEntry>(
                SessionEntry{EntryKind::Person, "s" + std::to_string(id), true})};
            sessions.push_back(std::make_shared<const SessionView>(tailOf(id, info, transcript, {}, Tail{})));
        }
        state_ = Sessions(std::move(sessions));
        state_.setNextAction(served_);
        mirror_.apply(model_, state_);
        if (fault_ == "first" && !open_.empty() && mirror_.session(tab_) != *open_.begin()) {
            fired_ |= mirror_.show(model_, 0, *open_.begin(), state_);
            mirror_.apply(model_, state_);
        }
        record("receive", 0);
    }

    std::string set(const std::set<SessionId>& ids) const {
        std::string out = "{";
        for (const SessionId id : ids) out += (out.size() > 1 ? ", " : "") + std::to_string(id);
        return out + "}";
    }

    void record(const char* op, int arg) {
        std::set<SessionId> held;
        for (const auto& s : state_.sessions()) held.insert(s->id);
        full_ |= held.size() >= Limits{}.sessions;
        const SessionId shown = mirror_.session(tab_);
        // The tab's transcript is the shown session's, and nothing else.
        for (const auto& e : model_.tab(0).transcript)
            if (e.kind == EntryKind::Person && e.text != "s" + std::to_string(shown))
                fail("the tab shows " + e.text + " while it shows session " + std::to_string(shown));
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", arg |-> " << arg << ", open |-> " << set(open_) << ", nextId |-> " << next_
          << ", held |-> " << set(held) << ", shown |-> " << shown << ", want |-> " << mirror_.awaiting(tab_)
          << ", asked |-> " << (asked_ != 0 ? "TRUE" : "FALSE") << ", answered |-> " << (answered_ ? "TRUE" : "FALSE")
          << ", gone |-> " << set(gone_) << ", back |-> " << mirror_.reopening(tab_) << ", askedBack |-> " << back_
          << "]";
        trace_.push_back(r.str());
    }

    [[noreturn]] static void fail(const std::string& why) {
        std::fprintf(stderr, "tab_sessions_walk: %s\n", why.c_str());
        std::exit(1);
    }

    std::mt19937_64 rng_;
    std::string fault_;
    bool fired_ = false;
    bool full_ = false;
    Model model_;
    std::size_t tab_ = 0;
    Mirror mirror_;
    Sessions state_;
    std::set<SessionId> open_;
    std::set<SessionId> gone_;      // the AI's archived sessions the server keeps
    SessionId back_ = 0;            // the archived session the window's outstanding reopen names
    SessionId next_ = 2;
    // The server's side of the window's creates: the action number of the one outstanding (0 for none), the next
    // action number the window sends, the one the server takes next (Sessions::nextAction), and whether it answered the
    // last.
    std::uint64_t asked_ = 0;
    std::uint64_t action_ = 1;
    std::uint64_t served_ = 1;
    bool answered_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    std::string fault;
    if (argc == 5 && std::strcmp(argv[4], "--faulty-new") == 0) fault = "new";
    else if (argc == 5 && std::strcmp(argv[4], "--faulty-first") == 0) fault = "first";
    else if (argc == 5 && std::strcmp(argv[4], "--faulty-reopen") == 0) fault = "reopen";
    if (argc != 4 && fault.empty()) {
        std::fprintf(stderr, "usage: tab_sessions_walk <seed> <steps> <out.tla> [--faulty-new | --faulty-first | "
                             "--faulty-reopen]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    Walk walk(seed, fault);
    for (std::size_t i = 0; i < steps; ++i) walk.step();
    if (!fault.empty() && !walk.faultFired()) {
        std::fprintf(stderr, "tab_sessions_walk: the fault never fired in %zu steps\n", steps);
        return 1;
    }
    // A walk that never held as many sessions as the server keeps open would not check Command-N's refusal there.
    if (fault.empty() && !walk.reachedLimit()) {
        std::fprintf(stderr, "tab_sessions_walk: the walk never held %zu sessions in %zu steps\n",
                     Limits{}.sessions, steps);
        return 1;
    }
    walk.write(argv[3], seed);
    return 0;
}
