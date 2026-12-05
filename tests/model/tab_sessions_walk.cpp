// A seeded random walk of one AI's tab and its sessions (src/sync/tab_sessions.h, src/sync/mirror.h Mirror::show and
// awaitNew), written as a trace for TLC to check against models/TabSessions.tla (TabSessionsTrace.tla):
//
//   tab_sessions_walk <seed> <steps> <out.tla> [--faulty-new | --faulty-first]
//
// The walk plays the server (it makes sessions with the AI, with the next id, closes them, and answers the window's
// create by making its session or refusing it, moving Sessions::nextAction past it) and the person (a pick
// of a session by id, Command-N, Command-W on the new session's page before it came: Mirror::closeNewPage, and the
// archive and deferred create FrameHost::newPagesAfterApply sends, a prompt entered on the new page: PageQueue::enter),
// and the opening prompt Command-N puts first on its page (PageQueue::open, settled as FrameHost::sendAfterCreate
// does at each wait's end), and drives the real Mirror over a real Model and the real newSession, as the window's
// frame does (frame_host.cpp). Each record names the step and the code's state after it: the server's sessions, the
// ids the window holds, the session the tab shows, and the new session it awaits. A choice the code refuses is recorded
// as such (nopick, nonew), and the spec must have no such step there either. After every step the tab's transcript must be the shown session's.
//
//   --faulty-new    Command-N sends the create and forgets to await it, so the tab would stay where it was when the
//                   new session comes: the wait the code records is not the spec's, and no step of the spec reaches
//                   that state (a deadlock).
//   --faulty-first  after every state the window shows the AI's first session again, whatever the person chose.
//                   No step of the spec reaches that state (a deadlock).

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
constexpr SessionId kMaxId = 200;
const std::string kAI = "ada";
const std::string kOpening = "Let's begin";     // ui_text session_new_prompt as shipped

class Walk {
public:
    Walk(std::uint64_t seed, std::string fault) : rng_(seed), fault_(std::move(fault)), model_({AIInfo{kAI, ""}}) {
        tab_ = model_.tab(0).id;
        open_.insert(1);
        record("init", 0);
    }

    bool faultFired() const { return fired_; }

    void step() {
        // On a new page, half the picks are a prompt entered there instead, so pages often hold one when they settle.
        std::size_t op = below(13);
        if (op >= 4 && op <= 6 && mirror_.pending(tab_) && below(2) == 0) op = 11;
        switch (op) {
        case 0:
        case 3:
            // The walk climbs to the server's limit on sessions (Command-N refused there), then a make is a close until
            // it is down to a few, so Command-N works again; and again.
            if (open_.size() >= Limits{}.sessions) climbing_ = false;
            else if (open_.size() <= 4) climbing_ = true;
            if (next_ <= kMaxId && climbing_) {
                open_.insert(next_++);
                record("make", 0);
                return;
            }
            [[fallthrough]];
        case 1: {
            if (open_.empty()) return receive();
            auto it = open_.begin();
            std::advance(it, static_cast<long>(below(open_.size())));
            const SessionId id = *it;
            open_.erase(it);
            record("close", static_cast<int>(id));
            return;
        }
        case 2:
        case 12:
            // The server answers the window's create: makes its session, or refuses it. The closed page's first, if
            // it is out (the window keeps one of its creates with the server at a time).
            if (asked_ == 0 && dropAsked_ == 0) return receive();
            {
                const bool made = next_ <= kMaxId && below(3) != 0;
                const SessionId id = made ? next_ : 0;
                if (made) open_.insert(next_++);
                if (dropAsked_ != 0) {
                    served_ = dropAsked_ + 1;
                    dropAsked_ = 0;
                    dropAnswered_ = true;
                    doomed_ = dropKeep_ ? 0 : id;
                    if (id && !dropKeep_) doomedAll_.insert(id);
                } else {
                    served_ = asked_ + 1;
                    asked_ = 0;
                    answered_ = true;
                    lastMade_ = id;
                }
                return record("serve", made ? 1 : 0);
            }
        case 9:
        case 10:
            // Command-W on the new session's page before its session came (Mirror::closeNewPage).
            if (!mirror_.pending(tab_)) return receive();
            {
                const bool deferred = mirror_.deferred(tab_);
                if (!mirror_.closeNewPage(model_, 0, state_)) fail("a pending page did not close");
                if (mirror_.pending(tab_) || mirror_.awaiting(tab_) != 0) fail("the closed page still waits");
                if (!deferred) {
                    dropKeep_ = false;
                    dropAsked_ = asked_;
                    dropAnswered_ = asked_ == 0;
                    doomed_ = asked_ == 0 ? lastMade_ : 0;
                    if (asked_ == 0 && lastMade_) doomedAll_.insert(lastMade_);
                    asked_ = 0;
                }
                settlePage();       // as FrameHost's closeNewSession: sendAfterCreate at once
                return record("closenew", 0);
            }
        case 4:
        case 5:
        case 6: {
            // The person picks a session of the AI by id, one the window holds or not (Mirror::show). A new page left
            // so has its create kept in mind as a left page's (kept, never archived).
            const SessionId id = SessionId(1 + below(next_));
            const bool held = state_.find(id) != nullptr;
            const SessionId before = mirror_.session(tab_);
            const bool page = mirror_.pending(tab_);   // a new session's page: any pick leaves it, the old one too
            const bool sentPage = page && !mirror_.deferred(tab_);
            const bool moved = mirror_.show(model_, 0, id, state_);
            if (!held) {
                if (moved || mirror_.session(tab_) != before) fail("a session the window does not hold was shown");
                return record("nopick", static_cast<int>(id));
            }
            if (mirror_.archived(id)) {
                if (moved || mirror_.session(tab_) != before) fail("a session the window archived was shown");
                return record("nopick", static_cast<int>(id));
            }
            if (moved != (id != before || page))
                fail("show moved the tab exactly when the session was not the shown one, or it left a new page");
            if (sentPage) {
                dropAsked_ = asked_;
                dropAnswered_ = asked_ == 0;
                dropKeep_ = true;
                asked_ = 0;
            }
            mirror_.apply(model_, state_);
            settlePage();
            return record("pick", static_cast<int>(id));
        }
        case 7:
            return receive();
        case 11: {
            // The person enters a prompt on the new page before its session came (FrameHost's submit): it waits.
            if (!mirror_.pending(tab_)) return receive();
            Action typed;
            typed.kind = ActionKind::Send;
            typed.text = "typed";
            queue_.enter(tab_, std::move(typed));
            return record("type", 0);
        }
        default: {
            if (asked_ != 0) return receive();
            settlePage();           // as FrameHost's newSession: a left page's entries settled first
            Action create;
            SessionId mark = 0;
            std::string why;
            if (!newSession(state_, kAI, mirror_.session(tab_), mirror_.newOnItsWay(tab_), &create, &mark, &why))
                return record("nonew", 0);
            if (create.kind != ActionKind::Create || create.aiName != kAI || create.session != mirror_.session(tab_))
                fail("Command-N's create does not copy the session the tab shows");
            // As FrameHost's newSession: while a closed page's create is out, the page now and the create later.
            if (mirror_.dropping(tab_)) {
                mirror_.awaitNewDeferred(model_, 0);
                if (mirror_.pending(tab_)) queue_.open(tab_, kOpening);    // FrameHost::queueOpening
                return record("new", 0);
            }
            asked_ = action_++;
            answered_ = false;
            if (fault_ == "new") fired_ = true;
            else mirror_.awaitNewShown(model_, 0, mark, asked_);
            if (mirror_.pending(tab_)) queue_.open(tab_, kOpening);
            return record("new", 0);
        }
        }
    }

    bool reachedLimit() const { return full_; }
    // Whether the walk archived a closed page's session and sent a create that waited for one.
    bool closedPages() const { return !archivesSent_.empty() && deferredSent_; }
    // Whether the walk sent an opening prompt with a typed one behind it, and dropped one.
    bool openings() const { return typedBehind_ && droppedOpening_; }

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
        // As FrameHost::newPagesAfterApply: the closed pages' sessions archived, each once; a deferred create sent,
        // or given up at the limit on sessions.
        for (const SessionId id : mirror_.takeArchives()) {
            twice_ |= !archivesSent_.insert(id).second;
            if (mirror_.session(tab_) == id) fail("a session the window archived is shown");
        }
        if (!mirror_.dropping(tab_)) dropAnswered_ = dropKeep_ = false;
        if (mirror_.createDue(tab_)) {
            Action create;
            SessionId mark = 0;
            std::string why;
            if (newSession(state_, kAI, mirror_.session(tab_), 0, &create, &mark, &why)) {
                asked_ = action_++;
                answered_ = false;
                mirror_.createSent(tab_, mark, asked_);
                deferredSent_ = true;
            } else {
                mirror_.createRefused(model_, 0, state_);
            }
        }
        settlePage();
        if (fault_ == "first" && !open_.empty() && mirror_.session(tab_) != *open_.begin()) {
            fired_ |= mirror_.show(model_, 0, *open_.begin(), state_);
            mirror_.apply(model_, state_);
        }
        record("receive", 0);
    }

    // As FrameHost::sendAfterCreate: once the page's wait ends, what waits on it settles. Made: everything goes to
    // the session, in order; the walk records the sessions the wait ended with, those the opening went to, whether
    // it went twice to one, and whether a typed prompt went before it. Otherwise the opening is dropped.
    void settlePage() {
        if (queue_.tabs().empty()) return;
        const auto [end, made] = mirror_.takeWaitEnd(tab_);
        if (end == Mirror::WaitEnd::None && mirror_.pending(tab_)) return;
        const bool due = queue_.due(tab_);
        const auto settled = queue_.settle(tab_, end == Mirror::WaitEnd::Made, made);
        if (end == Mirror::WaitEnd::Made) newMade_.insert(made);
        bool seenOpening = false;
        for (const auto& action : settled.send) {
            if (action.session != made) fail("a prompt on the new page went to another session");
            if (action.opening) {
                openedTwice_ |= !opened_.insert(made).second;
                typedBehind_ |= settled.send.size() > 1;
                seenOpening = true;
            } else if (due && !seenOpening) {
                early_ = true;
            }
        }
        droppedOpening_ |= !settled.dropped.empty();
        if (!settled.send.empty() && !settled.back.empty()) fail("a settled page both sent and gave back");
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
          << ", drop |-> " << mirror_.dropping(tab_) << ", dropAsked |-> " << (dropAsked_ != 0 ? "TRUE" : "FALSE")
          << ", dropAnswered |-> " << (dropAnswered_ ? "TRUE" : "FALSE")
          << ", dropKeep |-> " << (dropKeep_ ? "TRUE" : "FALSE")
          << ", deferred |-> " << (mirror_.deferred(tab_) ? "TRUE" : "FALSE")
          << ", archived |-> " << set(mirror_.archivedSessions()) << ", twice |-> " << (twice_ ? "TRUE" : "FALSE")
          << ", lastMade |-> " << lastMade_ << ", doomed |-> " << doomed_ << ", doomedAll |-> " << set(doomedAll_)
          << ", due |-> " << (queue_.due(tab_) ? "TRUE" : "FALSE")
          << ", typed |-> " << (queue_.typed(tab_) ? "TRUE" : "FALSE")
          << ", opened |-> " << set(opened_) << ", newMade |-> " << set(newMade_)
          << ", early |-> " << (early_ ? "TRUE" : "FALSE") << ", openedTwice |-> " << (openedTwice_ ? "TRUE" : "FALSE")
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
    SessionId next_ = 2;
    // The server's side of the window's creates: the action number of the one outstanding (0 for none), the next
    // action number the window sends, the one the server takes next (Sessions::nextAction), and whether it answered the
    // last.
    std::uint64_t asked_ = 0;
    std::uint64_t action_ = 1;
    std::uint64_t served_ = 1;
    bool answered_ = false;
    // The closed page's create (Mirror::closeNewPage): its action number while it is out (0 for none), whether the
    // server answered it and the window has not yet seen that; the sessions the server made for the window's last live
    // create and for the closed page's (0 for none), every such session, and the archives the window sent.
    std::uint64_t dropAsked_ = 0;
    bool dropAnswered_ = false;
    bool dropKeep_ = false;
    SessionId lastMade_ = 0;
    SessionId doomed_ = 0;
    std::set<SessionId> doomedAll_;
    std::set<SessionId> archivesSent_;
    bool twice_ = false;
    bool deferredSent_ = false;
    bool climbing_ = true;
    // What waits on the new page (FrameHost's afterCreate_), and what the walk saw of the opening prompt go.
    PageQueue queue_;
    std::set<SessionId> opened_;
    std::set<SessionId> newMade_;
    bool early_ = false;
    bool openedTwice_ = false;
    bool typedBehind_ = false;
    bool droppedOpening_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    std::string fault;
    if (argc == 5 && std::strcmp(argv[4], "--faulty-new") == 0) fault = "new";
    else if (argc == 5 && std::strcmp(argv[4], "--faulty-first") == 0) fault = "first";
    if (argc != 4 && fault.empty()) {
        std::fprintf(stderr, "usage: tab_sessions_walk <seed> <steps> <out.tla> [--faulty-new | --faulty-first]\n");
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
    // Nor one that never closed a new page whose session it then archived, and sent a create that waited for it.
    if (fault.empty() && !walk.closedPages()) {
        std::fprintf(stderr, "tab_sessions_walk: the walk never archived a closed page's session and sent a deferred "
                             "create in %zu steps\n", steps);
        return 1;
    }
    // Nor one that never sent an opening prompt with a typed one behind it, or never dropped one.
    if (fault.empty() && !walk.openings()) {
        std::fprintf(stderr, "tab_sessions_walk: the walk never sent an opening prompt before a typed one and dropped "
                             "another in %zu steps\n", steps);
        return 1;
    }
    walk.write(argv[3], seed);
    return 0;
}
