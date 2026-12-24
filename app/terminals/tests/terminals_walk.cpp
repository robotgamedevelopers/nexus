// Drives the real code of the server's terminals with a seeded random walk and writes AppTerminalsTraceData.tla for
// models/AppTerminalsTrace.tla: a TerminalCentre a run of the server, each with an epoch of its own, a
// TerminalServerLink and a TerminalWindowLink for each window over a link that drops what is on it, and terminal_fate
// for what a tab shows. The shells are the walk's (a TerminalHost that records what it is given). A terminal's slot is
// the low half of its id; the input's bytes name its window and its number.
//
//   app_terminals_walk SEED STEPS OUT.tla [--faulty-count | --faulty-fate | --faulty-epoch]
//   app_terminals_walk --covers STEPS SEED...     fails unless these walks keep, reopen, expire and evict terminals
//
// --faulty-count makes the server forget, on a window's new link, how many of its actions it applied; --faulty-fate
// asks terminal_fate with the server's epoch for the tab's, so a terminal lost to a restart reads as closed;
// --faulty-epoch gives every run of the server the same epoch. The trace check must refuse all three.
#include "terminal_link.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::terminals;
namespace sync_ns = nexus::app::sync;

constexpr int kClients = 2;
constexpr std::uint32_t kSlots = 4;     // creates a run at most
constexpr std::uint32_t kRestarts = 3;
constexpr std::uint32_t kMostKept = 2;
constexpr int kSends = 60;              // actions a window at most

struct Delivered { int client; int key; std::uint32_t run; };

// The shells: they only remember.
struct Shells {
    std::uint32_t run = 0;
    std::map<TerminalId, std::shared_ptr<TerminalView>> views;
    std::vector<std::pair<TerminalId, std::string>> ended;
    std::vector<Delivered> given[kSlots + 1];
    std::uint32_t spawned = 0;          // the slot of the last spawn
    bool changed = false;
};

class WalkHost final : public TerminalHost {
public:
    explicit WalkHost(std::shared_ptr<Shells> shells) : s_(std::move(shells)) {}
    void post(TerminalEffect e) override {
        const auto slot = static_cast<std::uint32_t>(e.id);
        s_->changed = true;
        if (e.kind == TerminalEffect::Kind::Spawn) {
            auto v = std::make_shared<TerminalView>();
            v->id = e.id;
            v->opener = e.opener;
            v->columns = e.columns;
            v->rows = e.rows;
            v->lines.assign(e.rows, std::make_shared<const std::string>("x"));
            s_->views[e.id] = v;
            s_->spawned = slot;
            if (slot <= kSlots) s_->given[slot].clear();
        } else if (e.kind == TerminalEffect::Kind::Write && slot <= kSlots) {
            const std::string text(e.input.begin(), e.input.end());
            const std::size_t colon = text.find(':');
            const std::size_t second = text.find(':', colon + 1);
            s_->given[slot].push_back({std::atoi(text.c_str()), std::atoi(text.c_str() + colon + 1),
                                       static_cast<std::uint32_t>(std::atoi(text.c_str() + second + 1))});
        } else if (e.kind == TerminalEffect::Kind::Resize) {
            auto v = std::make_shared<TerminalView>(*s_->views[e.id]);
            v->columns = e.columns;
            s_->views[e.id] = v;
        } else if (e.kind == TerminalEffect::Kind::Close) {
            s_->views.erase(e.id);
        }
    }
    bool pull(TerminalReport& out) override {
        if (!s_->changed) return false;
        s_->changed = false;
        for (const auto& [id, v] : s_->views) out.views.push_back(v);
        out.ended = std::move(s_->ended);
        s_->ended.clear();
        return true;
    }

private:
    std::shared_ptr<Shells> s_;
};

struct Tab {
    std::string seen = "absent";
    std::uint32_t run = 0;
    TerminalId id = 0;
};

struct Window {
    sync_ns::MemoryChannelPair pair;
    std::unique_ptr<TerminalServerLink> server;
    std::unique_ptr<TerminalWindowLink> window;
    std::string token;
    bool linked = true;
    int sends = 0;
    std::uint32_t knows = 0;            // the run it last linked to
    int creates = 0;                    // not yet applied
    int unsent = 0;                     // of them, made with no link since
    Tab tabs[kSlots + 1];
};

class Walk {
public:
    Walk(unsigned seed, const std::string& fault) : rng_(seed), fault_(fault) {
        start_run();
        for (int c = 0; c < kClients; ++c) {
            Window& w = windows_[c];
            w.token = "w" + std::to_string(c + 1);
            w.window = std::make_unique<TerminalWindowLink>(w.pair.window_side(), w.token);
            w.server = std::make_unique<TerminalServerLink>(*centre_, w.pair.server_side(), true);
            settle(w);
        }
    }

    bool fine() const { return fine_; }
    struct Covers { int kept = 0, reopened = 0, expired = 0, evicted = 0, restarted = 0; };
    const Covers& covers() const { return covers_; }
    std::size_t records() const { return steps_.size(); }

    void step() {
        static constexpr char kOps[] = "cciiiiiirrkkKKoooaaaaaaaaaetddlllRxsssss";
        for (int tries = 0; tries < 400; ++tries) {
            const int c = static_cast<int>(below(kClients));
            const std::uint32_t x = below(kSlots) + 1;
            Window& w = windows_[c];
            Tab& t = w.tabs[x];
            const bool room = w.sends < kSends;
            const bool mine = room && t.run == w.knows;
            const bool live = t.seen == "running" || t.seen == "ended";
            switch (kOps[below(sizeof kOps - 1)]) {
                case 'c': {
                    int waiting = 0;
                    for (const Window& o : windows_) waiting += o.creates;
                    if (!room || made_ + waiting >= static_cast<int>(kSlots)) break;
                    if (w.linked) ack(c);
                    else ++w.unsent;
                    w.window->create("o", "", 1, 1);
                    ++w.creates;
                    return did(c, "create", 0, 0);
                }
                case 'i':
                    if (!mine || t.seen != "running") break;
                    if (w.linked) ack(c);
                    w.window->input(t.id, std::to_string(c + 1) + ":" + std::to_string(w.sends + 1) + ":" +
                                              std::to_string(t.run));
                    return did(c, "input", x, 0);
                case 'r': {
                    if (!mine || !live) break;
                    if (w.linked) ack(c);
                    const std::uint32_t z = below(2) + 1;
                    w.window->resize(t.id, z, z);
                    return did(c, "resize", x, z);
                }
                case 'k':
                case 'K': {
                    if (!mine || !live) break;
                    if (w.linked) ack(c);
                    const std::uint32_t keep = below(kMostKept + 1);
                    w.window->close(t.id, keep == 0 ? 0 : 100, keep);
                    return did(c, "close", x, keep);
                }
                case 'o':
                    if (!room || (kept_now().empty() && below(8) != 0)) break;     // few with none kept
                    if (w.linked) ack(c);
                    w.window->reopen("again");
                    return did(c, "reopen", 0, 0);
                case 't':
                    if (expire()) return;
                    break;
                case 'a':
                    if (w.linked && deliver(c)) return;
                    break;
                case 'e':
                    if (exit_one()) return;
                    break;
                case 'd':
                    if (w.linked && below(6) == 0) {
                        unlink(w);
                        record("detach", c);
                        return;
                    }
                    break;
                case 'l':
                    if (!w.linked) return attach(c);
                    break;
                case 'R':
                    if (run_ < kRestarts && below(8) == 0) {
                        for (Window& o : windows_) {
                            unlink(o);
                            o.creates = o.unsent;       // the others were sent to this run, and go with it
                        }
                        ++run_;
                        start_run();
                        ++covers_.restarted;
                        record("restart", 0);
                        return;
                    }
                    break;
                case 'x':
                    if (t.seen != "restarted") break;
                    t.seen = "absent";
                    record("dismiss", c, x);
                    return;
                default:
                    if (w.linked && sync(c)) return;
                    break;
            }
        }
    }

    void record(const char* op, int c, std::uint32_t x = 0, std::uint32_t z = 0) {
        std::ostringstream o;
        o << "[op |-> \"" << op << "\", c |-> " << c + 1 << ", x |-> " << x << ", z |-> " << z << ", epoch |-> " << run_;
        const auto entry = [&](std::uint32_t s) {
            return centre_->book().find((TerminalId(centre_->epoch()) << 32) | s);
        };
        list(o, "live", kSlots, [&](std::uint32_t s) {
            const auto* e = entry(s);
            o << '"' << (!e ? "none" : e->kept ? "kept" : e->state == TerminalBook::State::Running ? "running" : "ended") << '"';
        });
        list(o, "size", kSlots, [&](std::uint32_t s) { o << (entry(s) ? entry(s)->columns : 0); });
        list(o, "delivered", kSlots, [&](std::uint32_t s) {
            // What an earlier run's shell was given stays the record of its slot until the slot is taken again.
            const auto& given = shells_->given[s].empty() && !taken_.count(s) ? old_[s] : shells_->given[s];
            o << "<<";
            for (std::size_t k = 0; k < given.size(); ++k) {
                o << (k ? ", " : "") << "[c |-> " << given[k].client << ", key |-> " << given[k].key << ", ep |-> "
                  << given[k].run << "]";
            }
            o << ">>";
        });
        list(o, "applied", kClients, [&](std::uint32_t i) { o << centre_->client(windows_[i - 1].token).applied; });
        list(o, "linked", kClients, [&](std::uint32_t i) { o << (windows_[i - 1].linked ? "TRUE" : "FALSE"); });
        list(o, "held", kClients, [&](std::uint32_t i) { o << held_[i - 1]; });
        list(o, "seen", kClients, [&](std::uint32_t i) {
            o << "<<";
            for (std::uint32_t s = 1; s <= kSlots; ++s) o << (s > 1 ? ", " : "") << '"' << windows_[i - 1].tabs[s].seen << '"';
            o << ">>";
        });
        list(o, "seenEp", kClients, [&](std::uint32_t i) {
            o << "<<";
            for (std::uint32_t s = 1; s <= kSlots; ++s) o << (s > 1 ? ", " : "") << windows_[i - 1].tabs[s].run;
            o << ">>";
        });
        o << "]";
        steps_.push_back(o.str());
    }

    std::string data() const {
        std::ostringstream o;
        o << "------------------------ MODULE AppTerminalsTraceData ------------------------\n"
          << "\\* Written by app_terminals_walk; do not edit.\nEXTENDS Integers, Sequences\n\n"
          << "TraceClients == 1.." << kClients << "\nTraceSlots == 1.." << kSlots << "\nTraceMaxSends == " << kSends
          << "\nTraceRestarts == " << kRestarts << "\nTraceMostKept == " << kMostKept << "\n\nTrace == <<\n";
        for (std::size_t i = 0; i < steps_.size(); ++i) o << "  " << steps_[i] << (i + 1 < steps_.size() ? ",\n" : "\n");
        o << ">>\n=============================================================================\n";
        return o.str();
    }

private:
    std::uint32_t below(std::size_t n) { return static_cast<std::uint32_t>(rng_() % n); }

    template <typename Each>
    static void list(std::ostringstream& o, const char* name, std::uint32_t n, Each each) {
        o << ", " << name << " |-> <<";
        for (std::uint32_t i = 1; i <= n; ++i) {
            if (i > 1) o << ", ";
            each(i);
        }
        o << ">>";
    }

    void start_run() {
        if (shells_) {
            for (std::uint32_t s = 1; s <= kSlots; ++s) {
                if (taken_.count(s)) old_[s] = shells_->given[s];
            }
        }
        taken_.clear();
        shells_ = std::make_shared<Shells>();
        const auto shells = shells_;
        const std::uint32_t epoch = fault_ == "epoch" ? 7 : 7 + run_;
        centre_ = std::make_unique<TerminalCentre>(epoch, [shells] { return std::make_unique<WalkHost>(shells); },
                                                   [this] { return now_ms_; });
        made_ = 0;
    }

    void unlink(Window& w) {
        w.pair.set_outage(true);
        w.pair.drop_channel_queues(kChannelTerminals);
        w.server.reset();
        w.linked = false;
    }

    // Both ends until the link is quiet.
    void settle(Window& w) {
        for (int i = 0; i < 6; ++i) {
            w.window->tick();
            w.server->tick();
        }
        w.window->tick();
    }

    void did(int c, const char* op, std::uint32_t x, std::uint32_t z) {
        Window& w = windows_[c];
        ++w.sends;
        held_[c] = w.window->unanswered();
        if (w.linked) w.window->tick();         // it goes on the link; ack() read all that waited
        record(op, c, x, z);
    }

    // The window reads what the server sent: the server's count may take actions off its hands.
    void ack(int c) {
        Window& w = windows_[c];
        w.window->tick();
        if (w.window->unanswered() == held_[c]) return;
        held_[c] = w.window->unanswered();
        record("ack", c);
    }

    // The server reads frames until one is an action it had not applied.
    bool deliver(int c) {
        Window& w = windows_[c];
        const auto& client = centre_->client(w.token);
        const std::uint64_t before = client.applied;
        now_ms_ += 3;       // no two closes at one time
        const std::set<TerminalId> kept = kept_now();
        shells_->spawned = 0;
        for (int i = 0; i < 200 && client.applied == before; ++i) w.server->tick(1);
        if (client.applied == before) return false;
        if (shells_->spawned != 0) {
            ++made_;
            --w.creates;
            taken_.insert(shells_->spawned);
        }
        for (const TerminalId id : kept_now()) covers_.kept += kept.count(id) == 0;
        for (const TerminalId id : kept) {
            const auto* e = centre_->book().find(id);
            covers_.evicted += e == nullptr;
            covers_.reopened += e != nullptr && !e->kept;
        }
        record("deliver", c, shells_->spawned);
        return true;
    }

    std::set<TerminalId> kept_now() const {
        std::set<TerminalId> out;
        for (const auto& [id, e] : centre_->book().terminals()) {
            if (e.kept) out.insert(id);
        }
        return out;
    }

    // The kept terminals' time passes: the oldest kept goes.
    bool expire() {
        const std::set<TerminalId> before = kept_now();
        if (before.empty()) return false;
        // Each was closed at a time of its own (deliver), so one goes; the clock is then set back, so that the others do
        // not go with the next step, unrecorded.
        const std::uint64_t now = now_ms_;
        TerminalId gone = 0;
        while (gone == 0 && now_ms_ < now + 200000) {
            ++now_ms_;
            centre_->pull();
            for (const TerminalId id : before) {
                if (centre_->book().find(id) == nullptr) gone = id;
            }
        }
        now_ms_ = now;
        if (gone == 0) {
            fine_ = false;
            return false;
        }
        ++covers_.expired;
        record("expire", 0, static_cast<std::uint32_t>(gone));
        return true;
    }

    bool exit_one() {
        std::vector<TerminalId> running;
        for (const auto& [id, e] : centre_->book().terminals()) {
            if (e.state == TerminalBook::State::Running) running.push_back(id);
        }
        if (running.empty()) return false;
        const TerminalId id = running[below(running.size())];
        const bool kept = centre_->book().find(id)->kept;       // it goes, as one whose time is past
        auto v = std::make_shared<TerminalView>(*shells_->views[id]);
        v->ended = ended_code(false, 0);
        shells_->ended.emplace_back(id, v->ended);
        shells_->views[id] = v;
        shells_->changed = true;
        centre_->pull();
        record(kept ? "expire" : "exit", 0, static_cast<std::uint32_t>(id));
        return true;
    }

    void attach(int c) {
        Window& w = windows_[c];
        w.pair.set_outage(false);
        w.server = std::make_unique<TerminalServerLink>(*centre_, w.pair.server_side(), true);
        if (fault_ == "count") centre_->client(w.token).applied = 0;
        w.window->link_up();
        w.linked = true;
        // What was sent to an earlier run, or is for a terminal of one, is dropped at the welcome.
        if (w.knows != run_) held_[c] = static_cast<std::size_t>(w.unsent);
        w.unsent = 0;
        w.knows = run_;
        record("attach", c);
        // Hello and welcome, with no action read by the server yet.
        for (int i = 0; i < 6; ++i) {
            w.window->tick();
            if (w.window->served() && w.window->current()) break;       // what it holds is on the link now
            w.server->tick(1);
        }
        ack(c);
        if (w.window->epoch() != centre_->epoch()) fine_ = false;
    }

    // The window takes the newest state, once the server has nothing of its to read before that.
    bool sync(int c) {
        Window& w = windows_[c];
        ack(c);
        if (w.window->unanswered() != 0) return false;
        settle(w);
        if (w.window->unanswered() != held_[c]) fine_ = false;
        const std::vector<TerminalRef>& views = w.window->terminals();
        // What the window holds is what the server shows.
        if (views.size() != centre_->views().size()) fine_ = false;
        for (std::size_t i = 0; fine_ && i < views.size(); ++i) fine_ = *views[i] == *centre_->views()[i];
        const std::uint32_t epoch = centre_->epoch();
        bool changed = false;
        for (std::uint32_t x = 1; x <= kSlots; ++x) {
            Tab& t = w.tabs[x];
            const Tab was = t;
            const TerminalId now = (TerminalId(epoch) << 32) | x;
            if (t.seen == "running" || t.seen == "ended") {
                const std::uint32_t held = fault_ == "fate" ? epoch : epoch_of(t.id);
                switch (terminal_fate(t.id, held, w.window->epoch(), views)) {
                    case TerminalFate::Running: t.seen = "running"; break;
                    case TerminalFate::Ended: t.seen = "ended"; break;
                    case TerminalFate::Restarted: t.seen = "restarted"; break;
                    case TerminalFate::Closed: t.seen = "absent"; break;
                }
            } else if (t.seen == "absent") {
                for (const TerminalRef& v : views) {
                    if (v->id != now) continue;
                    t = {v->ended.empty() ? "running" : "ended", run_, now};
                }
            }
            changed = changed || t.seen != was.seen || t.run != was.run;
        }
        if (changed) record("sync", c);
        return changed;
    }

    std::mt19937 rng_;
    std::string fault_;
    std::uint32_t run_ = 0;
    std::uint64_t now_ms_ = 1000;
    int made_ = 0;
    bool fine_ = true;
    Covers covers_;
    std::set<std::uint32_t> taken_;             // slots taken in this run
    std::vector<Delivered> old_[kSlots + 1];
    std::shared_ptr<Shells> shells_;
    std::unique_ptr<TerminalCentre> centre_;
    Window windows_[kClients];
    std::size_t held_[kClients] = {};
    std::vector<std::string> steps_;
};

}  // namespace

void run(Walk& walk, std::size_t steps) {
    walk.record("init", 0);
    for (std::size_t i = 0; i < 20 * steps && walk.records() < steps; ++i) walk.step();
}

int main(int argc, char** argv) {
    if (argc >= 4 && std::strcmp(argv[1], "--covers") == 0) {
        Walk::Covers all;
        for (int i = 3; i < argc; ++i) {
            Walk walk(static_cast<unsigned>(std::strtoul(argv[i], nullptr, 10)), {});
            run(walk, static_cast<std::size_t>(std::strtoul(argv[2], nullptr, 10)));
            all.kept += walk.covers().kept;
            all.reopened += walk.covers().reopened;
            all.expired += walk.covers().expired;
            all.evicted += walk.covers().evicted;
            all.restarted += walk.covers().restarted;
        }
        std::printf("app_terminals_walk: kept %d, reopened %d, expired %d, evicted %d, restarted %d\n", all.kept,
                    all.reopened, all.expired, all.evicted, all.restarted);
        return all.kept != 0 && all.reopened != 0 && all.expired != 0 && all.evicted != 0 && all.restarted != 0 ? 0 : 1;
    }
    std::string fault;
    if (argc == 5 && std::strncmp(argv[4], "--faulty-", 9) == 0) fault = argv[4] + 9;
    if (argc < 4 || (argc == 5 && fault != "count" && fault != "fate" && fault != "epoch") || argc > 5) {
        std::fprintf(stderr, "usage: app_terminals_walk SEED STEPS OUT.tla [--faulty-count|--faulty-fate|--faulty-epoch]\n");
        return 2;
    }
    Walk walk(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)), fault);
    const auto steps = static_cast<std::size_t>(std::strtoul(argv[2], nullptr, 10));
    run(walk, steps);
    if (fault.empty() && !walk.fine()) {
        std::fprintf(stderr, "app_terminals_walk: a window holds other terminals than the server shows\n");
        return 1;
    }
    std::ofstream out(argv[3]);
    out << walk.data();
    if (!out) return 1;
    std::printf("app_terminals_walk: records %zu\n", walk.records());
    return 0;
}
