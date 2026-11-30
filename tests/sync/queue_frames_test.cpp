// A queue of any length reaches a window whole and in order, every frame within what mosh carries (src/sync/pacer.h,
// models/QueueFrames.tla). A session holds 10 MiB of queued prompts, past the 4 MiB one diff can be; the server's end
// of a link (the pacer, as link::ServerSession drives it) and a copy of mosh's bookkeeping (fake_mosh.h) carry it to a
// fresh window, and again to a window that reconnects. Logic only: no time, no sockets, no network, no files.
//
//   queue_frames_test            runs every case
//   queue_frames_test <case>     runs one

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "fake_mosh.h"
#include "sync/codec.h"
#include "sync/formats.h"
#include "sync/pacer.h"
#include "sync/sessions.h"

namespace {

using namespace nexus;
using namespace nexus::sync;
using nexus::test::FakeReceiver;
using nexus::test::FakeSender;
using nexus::test::Packet;
using nexus::test::Rng;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::size_t kQueued = 10 * 1024 * 1024;

// Prompt i: its number first, then text to 24 KiB (within the hub's 32 KiB per text), every third with a character
// outside ASCII so the tables' text path is taken too.
std::string prompt(std::uint64_t i) {
    std::string text = "prompt " + std::to_string(i) + (i % 3 == 0 ? " \xc3\xa9t\xc3\xa9 " : " ");
    text.resize(24 * 1024, static_cast<char>('a' + i % 26));
    return text;
}

// The server's side: one session's queue as the hub holds it, and the hub's state for a window (tailOf, as
// Hub::stateFor builds it). The hub's own queueing is tested in sync_unit (hub_queue_has_no_limit); here the queue is
// built directly, so that the test spends its time on the link.
struct Server {
    std::vector<std::string> q;
    std::uint64_t made = 0;     // prompts queued so far

    void queueBytes(std::size_t bytes) {
        std::size_t total = 0;
        while (total < bytes) {
            q.push_back(prompt(++made));
            total += q.back().size();
        }
    }
    void take(int n) {
        q.erase(q.begin(), q.begin() + n);
    }
    Sessions state() const {
        SessionView v = tailOf(1, SessionInfo{"ada", "claude", {}, {}, {}}, {}, q, Tail{});
        Sessions s({std::make_shared<const SessionView>(v)});
        s.setFormat(kStateFormat);
        return s;
    }
    const std::vector<std::string>& queue() const { return q; }
};

std::size_t bytesOf(const std::vector<std::string>& queue) {
    std::size_t n = 0;
    for (const std::string& q : queue) {
        n += q.size();
    }
    return n;
}

// Whether `shown` is `of` from its index `from`, in order: what a window holds of a queue it has not caught up with.
bool runOf(const std::vector<std::string>& shown, const std::vector<std::string>& of, std::size_t from) {
    if (from > of.size() || shown.size() > of.size() - from) {
        return false;
    }
    for (std::size_t i = 0; i < shown.size(); ++i) {
        if (shown[i] != of[from + i]) {
            return false;
        }
    }
    return true;
}

struct Link {
    Sessions initial;
    Pacer pacer;
    FakeSender<Sessions> sender;
    FakeReceiver<Sessions> receiver;
    std::uint64_t recorded = 0;
    std::size_t frames = 0;
    std::size_t largest = 0;
    int refused = 0;

    static Sessions empty() {
        Sessions s;
        s.setFormat(kStateFormat);
        return s;
    }
    Link() : initial(empty()), pacer(initial), sender(initial), receiver(initial) {}

    // One round as link::ServerSession runs it: the acknowledged state, the step, one send (lost when `lose`), the
    // receiver's acknowledgement. Every diff is checked against what one frame carries, and the receiver applies it as
    // a window does, which refuses a diff longer than mosh carries (codec::checkDiffSize).
    void round(Rng& rng, bool lose) {
        pacer.acknowledged(sender.acknowledged());
        sender.current = pacer.step();
        const Packet p = sender.send(rng, rng.chance(4));
        if (p.newNum != recorded) {
            pacer.sent(p.newNum, sender.current);
            recorded = p.newNum;
        }
        ++frames;
        largest = std::max(largest, p.diff.size());
        CHECK(p.diff.size() <= kFrameDiffBytes);
        if (lose) {
            return;
        }
        try {
            sender.acknowledge(receiver.receive(p));
        } catch (const BadDiff& e) {
            if (refused++ == 0) {
                std::fprintf(stderr, "the window refused a frame: %s\n", e.what());
            }
        }
    }

    // Rounds until the window holds `want`, checking after each that the window's queue is a run of the server's
    // queue, in order, from the oldest prompt not yet taken (`taken` of them are). False after `most` rounds.
    bool syncTo(const Sessions& want, Rng& rng, std::size_t taken, const std::vector<std::string>& all, int most) {
        pacer.target(want);
        for (int r = 0; r < most; ++r) {
            if (receiver.latest() == want) {
                return true;
            }
            round(rng, rng.chance(5));
            const SessionView* v = receiver.latest().find(1);
            if (v != nullptr) {
                CHECK(runOf(v->queue, all, taken));
            }
        }
        return receiver.latest() == want;
    }
};

// Every prompt the server ever queued, in order, by number: what a window's queue must be a run of.
std::vector<std::string> everyPrompt(std::uint64_t made) {
    std::vector<std::string> all;
    for (std::uint64_t i = 1; i <= made; ++i) {
        all.push_back(prompt(i));
    }
    return all;
}

// A fresh window: 10 MiB of queued prompts arrive whole and in order over several frames, each within one frame, with
// loss; then a prompt taken and one added cost a frame of about one prompt, not the queue again.
void ten_mib_to_a_fresh_window() {
    Server server;
    server.queueBytes(kQueued);
    CHECK(bytesOf(server.queue()) >= kQueued);
    CHECK(bytesOf(server.queue()) > codec::kMaxDiffBytes * 2);
    Rng rng{1};
    Link link;
    const std::vector<std::string> all = everyPrompt(server.made);
    CHECK(link.syncTo(server.state(), rng, 0, all, 400));
    CHECK(link.refused == 0);
    CHECK(link.receiver.latest().find(1) != nullptr && link.receiver.latest().find(1)->queue == server.queue());
    CHECK(link.frames >= 3);       // 10 MiB in frames of at most 4 MiB
    CHECK(link.pacer.caughtUp());
    CHECK(link.pacer.problem().empty());

    // Settled: one taken, one added. The frames after carry the new prompt, never the whole queue again.
    server.take(1);
    server.queueBytes(1);
    const std::size_t before = link.largest;
    link.largest = 0;
    const std::vector<std::string> later = everyPrompt(server.made);
    CHECK(link.syncTo(server.state(), rng, 1, later, 200));
    CHECK(link.refused == 0);
    CHECK(link.receiver.latest().find(1) != nullptr && link.receiver.latest().find(1)->queue == server.queue());
    CHECK(link.largest < 64 * 1024);
    CHECK(before > link.largest);
}

// A window that reconnects: its new link starts from mosh's empty state 0, as link::ServerSession's does, while the
// server takes prompts and queues more. The whole queue arrives again, in order, within one frame each.
void ten_mib_to_a_reconnecting_window() {
    Server server;
    server.queueBytes(kQueued);
    Rng rng{2};
    {
        Link first;
        CHECK(first.syncTo(server.state(), rng, 0, everyPrompt(server.made), 400));
        CHECK(first.refused == 0);
        // The link is lost part way through a change: the server takes three and queues 2 MiB more.
        server.take(3);
        server.queueBytes(2 * 1024 * 1024);
        first.pacer.target(server.state());
        for (int r = 0; r < 2; ++r) {
            first.round(rng, false);
        }
    }
    Link again;
    const std::vector<std::string> all = everyPrompt(server.made);
    CHECK(again.syncTo(server.state(), rng, 3, all, 400));
    CHECK(again.refused == 0);
    CHECK(again.receiver.latest().find(1) != nullptr && again.receiver.latest().find(1)->queue == server.queue());
    CHECK(again.receiver.latest().find(1) != nullptr && bytesOf(again.receiver.latest().find(1)->queue) >= kQueued);
    CHECK(again.frames >= 3);      // about 12 MiB
    CHECK(again.pacer.problem().empty());
}

// A window of format 6 takes a changed queue whole in every diff, so a queue past one frame cannot reach it: it gets the
// longest prefix that fits, every frame still within one, and the pacer names the problem once.
void older_window_gets_a_prefix_and_a_problem() {
    Server server;
    server.queueBytes(kQueued);
    Sessions initial;
    initial.setFormat(6);
    Pacer pacer(initial);
    Sessions want = server.state();
    want.setFormat(6);
    pacer.target(want);
    FakeSender<Sessions> sender(initial);
    FakeReceiver<Sessions> receiver(initial);
    Rng rng{3};
    std::uint64_t recorded = 0;
    for (int r = 0; r < 20; ++r) {
        pacer.acknowledged(sender.acknowledged());
        sender.current = pacer.step();
        const Packet p = sender.send(rng);
        if (p.newNum != recorded) {
            pacer.sent(p.newNum, sender.current);
            recorded = p.newNum;
        }
        CHECK(p.diff.size() <= kFrameDiffBytes);
        sender.acknowledge(receiver.receive(p));
    }
    const SessionView* v = receiver.latest().find(1);
    CHECK(v != nullptr && !v->queue.empty() && v->queue.size() < server.queue().size());
    CHECK(v != nullptr && runOf(v->queue, server.queue(), 0));
    const std::string problem = pacer.problem();
    CHECK(problem.find("format 6") != std::string::npos && problem.find("session 1") != std::string::npos);
    CHECK(pacer.problem().empty());     // once
}

// The queue's run on the wire (format 7): a diff keeps the run of the queue the window holds, a reader refuses a run it
// does not hold, and a diff of 6 still sends the queue whole.
void queue_runs_on_the_wire() {
    auto state = [](std::vector<std::string> queue, std::uint32_t format) {
        SessionView v = tailOf(1, SessionInfo{"ada", "claude", {}, {}, {}}, {}, std::move(queue), Tail{});
        Sessions s({std::make_shared<const SessionView>(v)});
        s.setFormat(format);
        return s;
    };
    const std::string big(100 * 1024, 'x');
    const Sessions a = state({big + "1", big + "2", big + "3"}, kStateFormat);
    const Sessions b = state({big + "2", big + "3", "4"}, kStateFormat);
    const std::string diff = b.diff_from(a);
    CHECK(diff.size() < 1024);          // one prompt taken, one added: the run kept, "4" sent
    Sessions got = a;
    got.apply_string(diff);
    CHECK(got == b);
    Sessions other = state({big + "1"}, kStateFormat);   // holds less than the run the diff keeps
    bool refused = false;
    try {
        other.apply_string(diff);
    } catch (const BadDiff& e) {
        refused = std::strstr(e.what(), "keeps 2 queued prompts from prompt 1 of a queue of 1") != nullptr;
    }
    CHECK(refused);
    CHECK(other == state({big + "1"}, kStateFormat));   // unchanged
    const Sessions a6 = state({big + "1", big + "2", big + "3"}, 6);
    const Sessions b6 = state({big + "2", big + "3", "4"}, 6);
    const std::string whole = b6.diff_from(a6);
    CHECK(whole.size() > 2 * big.size());
    Sessions got6 = a6;
    got6.apply_string(whole);
    CHECK(got6 == b6);
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"ten_mib_to_a_fresh_window", ten_mib_to_a_fresh_window},
    {"ten_mib_to_a_reconnecting_window", ten_mib_to_a_reconnecting_window},
    {"older_window_gets_a_prefix_and_a_problem", older_window_gets_a_prefix_and_a_problem},
    {"queue_runs_on_the_wire", queue_runs_on_the_wire},
};

} // namespace

int main(int argc, char** argv) {
    bool ran = false;
    for (const Case& c : kCases) {
        if (argc > 1 && std::strcmp(argv[1], c.name) != 0) {
            continue;
        }
        ran = true;
        const int before = failures;
        c.fn();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
    }
    if (!ran) {
        std::fprintf(stderr, "queue_frames_test: no case named %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
