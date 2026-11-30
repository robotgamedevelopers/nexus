// Drives the real pacer (src/sync/pacer.h), with Sessions' diffs of format 7 (src/sync/sessions.cpp queueRun) and the
// window's apply, through a copy of mosh's bookkeeping (fake_mosh.h) with a seeded random walk, and writes the trace as a
// TLA+ module (QueueFramesTraceData.tla) for models/QueueFramesTrace.tla, under which TLC checks that the trace is a
// behaviour of models/QueueFrames.tla.
//
//   queue_frames_walk <seed> <steps> <out.tla> [--faulty-unpaced | --faulty-whole]
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64), and nothing reads
// a clock. One session; every prompt the same size, kPrompt bytes of ASCII, and the pacer's frame kFrame prompts and
// room for the rest of the state, less than one prompt more, so that a frame holds kFrame prompts (the model counts
// prompts). The pacer measures every
// step (its unpaced threshold 0), so each one is bound. Each record is the state after one step, read from the code:
// the server's queue, the states the pacer holds as the sender's, the diffs on the wire (the prompts each carries read
// back from its bytes), and the window's newest state. It ends by letting mosh deliver everything, and fails unless the
// window then holds the server's queue.
//
// --faulty-unpaced sends the server's state with no pacer (main before it); --faulty-whole sends diffs of format 6, which
// carry a changed queue whole, under a pacer that counts runs. TLC must reject both.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fake_mosh.h"
#include "sync/codec.h"
#include "sync/formats.h"
#include "sync/pacer.h"
#include "sync/sessions.h"

namespace {

using namespace nexus::sync;
using nexus::test::FakeReceiver;
using nexus::test::FakeSender;
using nexus::test::Packet;
using nexus::test::Rng;

constexpr std::size_t kPrompt = 1000;
constexpr std::size_t kFrame = 2;
constexpr std::size_t kMaxFlight = 3;
constexpr int kMaxLinks = 2;
constexpr std::uint64_t kMaxPrompts = 12;
constexpr std::uint64_t kMaxTakes = 6;
constexpr int kMaxLoss = 4;

std::string promptText(std::uint64_t n) {
    std::string text = "p" + std::to_string(n) + " ";
    text.resize(kPrompt, 'x');
    return text;
}

std::uint64_t promptNumber(const std::string& text) {
    return std::strtoull(text.c_str() + 1, nullptr, 10);
}

Sessions stateOf(const std::vector<std::uint64_t>& queue, std::uint32_t format) {
    std::vector<std::string> texts;
    for (std::uint64_t n : queue) {
        texts.push_back(promptText(n));
    }
    SessionView v = tailOf(1, SessionInfo{"ada", "claude", {}, {}, {}}, {}, std::move(texts), Tail{});
    Sessions s({std::make_shared<const SessionView>(v)});
    s.setFormat(format);
    return s;
}

Sessions empty(std::uint32_t format) {
    Sessions s;
    s.setFormat(format);
    return s;
}

std::string seqOf(const Sessions& s) {
    std::string out = "<<";
    const SessionView* v = s.find(1);
    if (v != nullptr) {
        for (std::size_t i = 0; i < v->queue.size(); ++i) {
            out += (i == 0 ? "" : ", ") + std::to_string(promptNumber(v->queue[i]));
        }
    }
    return out + ">>";
}

std::string seqOf(const std::vector<std::uint64_t>& q) {
    std::string out = "<<";
    for (std::size_t i = 0; i < q.size(); ++i) {
        out += (i == 0 ? "" : ", ") + std::to_string(q[i]);
    }
    return out + ">>";
}

// The prompts a diff carries, read back from its bytes: what the model calls its cost.
std::size_t carried(const std::string& diff, std::uint32_t format) {
    if (diff.empty()) {
        return 0;
    }
    int unknown = 0;
    const codec::SessionsChange c = format >= kTablesFormat ? codec::readTables(diff, &unknown) :
        codec::readLegacy(diff, format);
    std::size_t n = 0;
    for (const codec::SessionChange& s : c.sessions) {
        if (s.changed && s.queueChanged) {
            n += s.queue.size();
        }
    }
    return n;
}

struct Wire {
    std::uint64_t oldNum;
    std::uint64_t newNum;
    std::string q;
    std::size_t cost;
    Packet packet;
};

struct Walk {
    bool unpaced = false;
    bool whole = false;
    std::vector<std::uint64_t> q;
    std::uint64_t made = 0;
    std::uint64_t taken = 0;
    int links = 0;
    int lost = 0;
    std::unique_ptr<Pacer> pacer;
    std::unique_ptr<FakeSender<Sessions>> sender;
    std::unique_ptr<FakeReceiver<Sessions>> receiver;
    std::uint64_t recorded = 0;
    std::vector<Wire> flight;
    std::vector<std::string> records;
    // kFrame prompts and room for the rest of the state, under one prompt more: the pacer takes exactly kFrame.
    std::size_t frameBytes = kFrame * (kPrompt + 16) + 900;

    std::uint32_t sendFormat() const { return whole ? 6 : kStateFormat; }

    void makeLink() {
        pacer = std::make_unique<Pacer>(empty(kStateFormat), frameBytes, 0);
        sender = std::make_unique<FakeSender<Sessions>>(empty(sendFormat()));
        receiver = std::make_unique<FakeReceiver<Sessions>>(empty(sendFormat()));
        recorded = 0;
        flight.clear();
        pacer->target(stateOf(q, kStateFormat));
    }

    void record(const char* op) {
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", q |-> " << seqOf(q) << ", made |-> " << made << ", taken |-> " << taken
          << ", sent |-> <<";
        bool first = true;
        pacer->eachHeld([&](std::uint64_t num, const Sessions& s) {
            r << (first ? "" : ", ") << "[num |-> " << num << ", q |-> " << seqOf(s) << "]";
            first = false;
        });
        r << ">>, flight |-> {";
        for (std::size_t i = 0; i < flight.size(); ++i) {
            r << (i == 0 ? "" : ", ") << "[old |-> " << flight[i].oldNum << ", new |-> " << flight[i].newNum
              << ", q |-> " << flight[i].q << ", cost |-> " << flight[i].cost << "]";
        }
        r << "}, rnum |-> " << receiver->latestNum() << ", rq |-> " << seqOf(receiver->latest()) << ", links |-> "
          << links << ", lost |-> " << lost << "]";
        records.push_back(r.str());
    }

    void enqueue() {
        q.push_back(++made);
        pacer->target(stateOf(q, kStateFormat));
        record("enqueue");
    }

    void take() {
        q.erase(q.begin());
        ++taken;
        pacer->target(stateOf(q, kStateFormat));
        record("take");
    }

    void send(Rng& rng, bool fromAcknowledged) {
        Sessions step = unpaced ? stateOf(q, kStateFormat) : pacer->step();
        step.setFormat(sendFormat());
        sender->current = step;
        const Packet p = sender->send(rng, fromAcknowledged);
        if (p.newNum != recorded) {
            Sessions kept = step;
            kept.setFormat(kStateFormat);
            pacer->sent(p.newNum, kept);
            recorded = p.newNum;
        }
        bool known = false;
        for (const Wire& w : flight) {
            known = known || (w.oldNum == p.oldNum && w.newNum == p.newNum);
        }
        if (!known) {
            Sessions applied = step;
            flight.push_back(Wire{p.oldNum, p.newNum, seqOf(applied), carried(p.diff, sendFormat()), p});
        }
        record("send");
    }

    // A diff off the wire: lost, or received (applied, or ignored by a receiver that holds newer or lacks its base).
    void arrive(std::size_t i, bool lose) {
        const Wire w = flight[i];
        flight.erase(flight.begin() + static_cast<std::ptrdiff_t>(i));
        const std::uint64_t before = receiver->latestNum();
        if (!lose) {
            try {
                receiver->receive(w.packet);
            } catch (const BadDiff&) {
                // refused, as mosh's receiver refuses a frame past its buffer: it changes nothing
            }
        }
        if (receiver->latestNum() != before) {
            record("deliver");
            return;
        }
        if (w.newNum > before) {
            ++lost;
        }
        record("drop");
    }

    void ack() {
        const std::size_t before = pacer->held();
        sender->acknowledge(receiver->latestNum());
        pacer->acknowledged(sender->acknowledged());
        if (pacer->held() != before) {
            record("ack");
        }
    }

    void reconnect() {
        ++links;
        makeLink();
        record("reconnect");
    }

    bool settled() { return receiver->latest() == stateOf(q, kStateFormat); }
};

} // namespace

int main(int argc, char** argv) {
    Walk walk;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-unpaced") == 0) {
            walk.unpaced = true;
        } else if (std::strcmp(argv[i], "--faulty-whole") == 0) {
            walk.whole = true;
        } else {
            args.push_back(argv[i]);
        }
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: queue_frames_walk <seed> <steps> <out.tla> [--faulty-unpaced | --faulty-whole]\n");
        return 2;
    }
    Rng rng{std::strtoull(args[0], nullptr, 10)};
    const long steps = std::strtol(args[1], nullptr, 10);

    walk.makeLink();
    walk.record("init");
    for (long s = 0; s < steps; ++s) {
        switch (rng.below(8)) {
            case 0:
            case 1:
                if (walk.made < kMaxPrompts) walk.enqueue();
                break;
            case 2:
                if (walk.taken < kMaxTakes && !walk.q.empty() && rng.chance(2)) walk.take();
                break;
            case 3:
            case 4:
                if (walk.flight.size() < kMaxFlight && walk.pacer->held() < 30) walk.send(rng, rng.chance(3));
                break;
            case 5:
                if (!walk.flight.empty()) {
                    const std::size_t i = rng.below(walk.flight.size());
                    walk.arrive(i, walk.lost < kMaxLoss && rng.chance(6));
                }
                break;
            case 6:
                walk.ack();
                break;
            default:
                if (walk.links < kMaxLinks && rng.chance(40)) walk.reconnect();
                break;
        }
    }
    // Settle: mosh delivers everything, from the acknowledged state (its timeout), until the window holds the queue.
    for (int round = 0; round < 200 && !walk.settled(); ++round) {
        while (!walk.flight.empty()) walk.arrive(0, false);
        walk.ack();
        walk.send(rng, true);
        walk.arrive(walk.flight.size() - 1, false);
        walk.ack();
    }
    const bool settled = walk.settled();

    std::ofstream out(args[2]);
    out << "---- MODULE QueueFramesTraceData ----\n"
        << "EXTENDS Sequences\n"
        << "TracePrompts == " << (walk.made == 0 ? 1 : walk.made) << "\n"
        << "TraceFrame == " << kFrame << "\n"
        << "TraceMaxTakes == " << walk.taken << "\n"
        << "TraceMaxLinks == " << walk.links << "\n"
        << "TraceMaxLoss == " << walk.lost << "\n"
        << "TraceMaxFlight == " << kMaxFlight << "\n"
        << "Trace == <<\n";
    for (std::size_t i = 0; i < walk.records.size(); ++i) {
        out << "  " << walk.records[i] << (i + 1 < walk.records.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    if (!out) {
        std::fprintf(stderr, "queue_frames_walk: cannot write %s\n", args[2]);
        return 1;
    }
    if (!settled && !walk.unpaced && !walk.whole) {
        std::fprintf(stderr, "queue_frames_walk: the window does not hold the server's queue after settling\n");
        return 1;
    }
    std::printf("queue_frames_walk: %zu records, %llu prompts, %llu taken, %d links, %d lost\n", walk.records.size(),
                static_cast<unsigned long long>(walk.made), static_cast<unsigned long long>(walk.taken), walk.links,
                walk.lost);
    return 0;
}
