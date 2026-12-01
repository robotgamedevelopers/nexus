// Trace walk: drives the real UI voice's session (src/ui_audio_session.h) with a seeded random walk, and writes the
// trace as UiAudioTraceData.tla, for TLC to check against models/UiAudio.tla (models/UiAudioTrace.tla).
// No thread, no audio device, no clock: the walk plays the person, the worker of UiAudio::run (src/ui_audio.cpp), the
// output and its render (UiAudio::render's taking of the cue in hand and ending of a tone), the default device, and
// the time.
//
//   ui_audio_walk <seed> <steps> <out.tla> [--faulty-untaken | --faulty-busy | --faulty-primed]
//
// The steps it records, each with the session's state and the walk's output after it:
//   request  the person asks for a cue (UiAudio::play: none while quiet)
//   toggle   /quiet or /loud (setQuiet)
//   device   the default device changes: it works, refuses to start, or starts and never renders
//   die      the open output stops rendering under the worker
//   want     the worker sees a cue waiting (wantsOpen) and lets the lock go to open an output for it
//   opened   it says how that went (opened): a refusal, or an output that started
//   take     the worker hands the waiting cue to the open output (take)
//   render   the output renders with no tone to start or end
//   start    a render takes the cue in hand and starts its tone
//   end      a render ends the tone
//   hear     the worker's look hears renders and keeps the output (check: Keep)
//   drain, quiet, lost
//            the look lets the output go (check: Drained, Quiet, Lost); the worker takes back the cue the output
//            never took and destroys the output, the lock let go
//   closed   the worker takes the lock again and says the output is closed (closed)
//
// As UiAudio::run does, the worker takes before it waits and looks after the wait, at most 150 ms later or at once
// when a cue waits or quiet comes; an alive output renders between two looks (every ~10 ms, so never stalls).
//
// The faults, for the tests that show the check can fail:
//   --faulty-untaken  the worker forgets the cue the lost output never took (closed gets 0): the cue is not replayed
//   --faulty-busy     the worker tells the look the output is busy only with a cue in hand, not with a tone playing:
//                     a burst is let go with its tone cut
//   --faulty-primed   the session is told no renders at open, so the output's priming renders are heard at the first
//                     look and reset the replays: the code before 2026-11-30, whose replays never ended

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "ui_audio_session.h"

namespace {

using namespace nexus;
using Check = UiAudioSession::Check;

constexpr int kRequests = 60;
constexpr int kFaults = 16;
constexpr int kToggles = 8;

enum class Fault { None, Untaken, Busy, Primed };
enum class Device { Ok, Refuses, Stops };
enum class Pc { Wait, Opening, Take, Look, Closing };

const char* name(Device d) { return d == Device::Ok ? "ok" : d == Device::Refuses ? "refuses" : "stops"; }

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "ui_audio_walk: %s\n", why.c_str());
    std::exit(1);
}

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_(seed), fault_(fault) {
        device_ = Device(below(3));
        device0_ = device_;
    }

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps; ++i) {
            const auto ops = enabled();
            if (ops.empty()) break;
            step(ops[below(ops.size())]);
        }
    }

    // The walk did what its check is about: a refusal, a lost output's cue replayed, a cue dropped after its replays,
    // a tone played, a drained burst and a quiet one (the faulty walks: the fault fired).
    bool fired() const {
        if (fault_ != Fault::None) return fired_;
        return refused_ && replayed_ && droppedAfterReplays_ && played_ && drained_ && quietClosed_;
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE UiAudioTraceData ----\n"
            << "\\* Written by tests/model/ui_audio_walk.cpp, seed " << seed
            << (fault_ == Fault::Untaken ? ", --faulty-untaken" : fault_ == Fault::Busy ? ", --faulty-busy"
                : fault_ == Fault::Primed ? ", --faulty-primed" : "")
            << ".\nEXTENDS Naturals, Sequences\nTraceRequests == " << kRequests << "\nTraceFaults == " << kFaults
            << "\nTraceToggles == " << kToggles << "\nTraceReplays == " << kUiAudioReplays << "\nTraceDevice == \""
            << name(device0_) << "\"\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng_); }

    bool isOpen() const { return pc_ == Pc::Take || pc_ == Pc::Look; }
    bool unheard() const { return isOpen() && renders_ != s_.heard(); }

    std::vector<const char*> enabled() const {
        std::vector<const char*> ops;
        if (requests_ > 0) ops.push_back("request");
        if (toggles_ > 0) ops.push_back("toggle");
        if (faults_ > 0) ops.push_back("device");
        if (faults_ > 0 && isOpen() && alive_) ops.push_back("die");
        if (pc_ == Pc::Wait && s_.wantsOpen()) ops.insert(ops.end(), {"want", "want", "want"});
        if (pc_ == Pc::Opening) ops.insert(ops.end(), {"opened", "opened", "opened"});
        if (pc_ == Pc::Take) ops.insert(ops.end(), {"take", "take", "take"});
        // The output renders while it lives; the worker looks once it has (an alive output never stalls).
        if (isOpen() && alive_) ops.insert(ops.end(), {"render", "render", "render", "render", "render"});
        if (pc_ == Pc::Look && (!alive_ || unheard())) ops.insert(ops.end(), {"look", "look", "look"});
        if (pc_ == Pc::Closing) ops.insert(ops.end(), {"closed", "closed", "closed"});
        return ops;
    }

    void step(const std::string& op) {
        if (op == "request") {
            --requests_;
            // UiAudio::play: no cue at all while quiet.
            if (!s_.quiet()) s_.request(nextCue_++);
            record("request");
        } else if (op == "toggle") {
            --toggles_;
            s_.setQuiet(!s_.quiet());
            record("toggle");
        } else if (op == "device") {
            --faults_;
            device_ = Device((int(device_) + 1 + below(2)) % 3);
            record("device");
        } else if (op == "die") {
            --faults_;
            alive_ = false;
            record("die");
        } else if (op == "want") {
            pc_ = Pc::Opening;
            record("want");
        } else if (op == "opened") {
            // A fresh output on the default device: the tone and the cue in hand start from nothing, and a started one
            // has rendered its buffers once, before its device ran (src/ui_audio_queue.cpp start): not a render heard.
            const bool started = device_ != Device::Refuses;
            renders_ = started ? 3 : 0;
            pending_ = 0;
            playing_ = false;
            left_ = 0;
            alive_ = device_ == Device::Ok;
            if (!started) refused_ = true;
            s_.opened(started, fault_ == Fault::Primed ? 0 : renders_, now_);
            if (fault_ == Fault::Primed && started) fired_ = true;
            pc_ = started ? Pc::Take : Pc::Wait;
            if (s_.open() != started) fail("the session's open does not follow the output's start");
            record("opened");
        } else if (op == "take") {
            if (const auto cue = s_.take()) {
                pending_ = cue;
                record("take");
            }
            pc_ = Pc::Look;
        } else if (op == "render") {
            render();
        } else if (op == "look") {
            look();
        } else if (op == "closed") {
            const int replays = s_.replays();
            const bool waiting = s_.waiting();
            const bool had = waiting || untaken_;
            s_.closed(why_, fault_ == Fault::Untaken ? 0 : untaken_);
            if (why_ == Check::Lost && s_.replays() > replays) replayed_ = true;
            if (why_ == Check::Lost && had && !s_.quiet() && !s_.waiting() && replays == kUiAudioReplays)
                droppedAfterReplays_ = true;
            if (fault_ == Fault::Untaken && why_ == Check::Lost && untaken_ && !waiting && !s_.quiet() &&
                replays < kUiAudioReplays)
                fired_ = true;
            if (why_ == Check::Drained) drained_ = true;
            if (why_ == Check::Quiet) quietClosed_ = true;
            untaken_ = 0;
            pc_ = Pc::Wait;
            record("closed");
        }
    }

    // One render call of the output, as UiAudio::render keeps its tone: a tone lasts one to three renders; at its end,
    // or with none, the cue in hand starts the next.
    void render() {
        ++renders_;
        if (playing_ && --left_ > 0) {
            record("render");
            return;
        }
        if (playing_) {
            playing_ = false;
            record("end");
            if (!pending_) return;
        }
        if (!pending_) {
            record("render");
            return;
        }
        pending_ = 0;
        playing_ = true;
        left_ = 1 + int(below(3));
        played_ = true;
        record("start");
    }

    // The worker's wait and look (UiAudio::run): the wait ends at once when a cue waits or quiet is on, else after
    // 150 ms; the look lets the output go, or keeps it.
    void look() {
        const bool woke = s_.quiet() || s_.waiting();
        now_ += woke ? 1 : 150;
        const bool busy = fault_ == Fault::Busy ? pending_ != 0 : (playing_ || pending_ != 0);
        const auto why = s_.check(renders_, busy, !woke, now_);
        if (why == Check::Keep) {
            pc_ = Pc::Take;
            record("hear");
            return;
        }
        if (fault_ == Fault::Busy && why == Check::Drained && playing_) fired_ = true;
        // The cue the output never took comes back under the lock; the output is destroyed without it.
        why_ = why;
        untaken_ = pending_;
        pending_ = 0;
        playing_ = alive_ = false;
        pc_ = Pc::Closing;
        record(why == Check::Drained ? "drain" : why == Check::Quiet ? "quiet" : "lost");
    }

    // A step whose state is the one before it is no step of the spec: it is not recorded.
    void record(const char* op) {
        const char* phase = pc_ == Pc::Wait ? "closed" : pc_ == Pc::Opening ? "opening"
                            : pc_ == Pc::Closing ? "closing" : "open";
        // The session is open from opened to closed: while the worker destroys the output, too.
        if ((pc_ == Pc::Take || pc_ == Pc::Look || pc_ == Pc::Closing) != s_.open())
            fail("the session's open does not follow the worker");
        const char* why = pc_ != Pc::Closing ? "none" : why_ == Check::Drained ? "drained"
                          : why_ == Check::Quiet ? "quiet" : "lost";
        const auto b = [](bool v) { return v ? "TRUE" : "FALSE"; };
        std::ostringstream st;
        st << "phase |-> \"" << phase << "\", why |-> \"" << why << "\", queued |-> " << b(s_.waiting())
           << ", inHand |-> " << b(pending_ != 0) << ", untaken |-> " << b(untaken_ != 0) << ", playing |-> "
           << b(playing_) << ", alive |-> " << b(alive_) << ", unheard |-> " << b(unheard()) << ", quiet |-> "
           << b(s_.quiet()) << ", device |-> \"" << name(device_) << "\", replays |-> " << s_.replays();
        // The environment's steps always count; the others are recorded only when they change something.
        const bool env = !std::strcmp(op, "request") || !std::strcmp(op, "toggle") || !std::strcmp(op, "device") ||
                         !std::strcmp(op, "die");
        if (!env && st.str() == last_) return;
        last_ = st.str();
        trace_.push_back("[op |-> \"" + std::string(op) + "\", " + st.str() + "]");
    }

    std::mt19937_64 rng_;
    Fault fault_;
    UiAudioSession s_;
    Device device_, device0_;
    Pc pc_ = Pc::Wait;
    double now_ = 1000;
    int requests_ = kRequests, faults_ = kFaults, toggles_ = kToggles;
    std::uint64_t nextCue_ = 1;
    // The output: its render count, the cue in hand, the tone, and whether it renders at all.
    std::uint64_t renders_ = 0, pending_ = 0, untaken_ = 0;
    bool playing_ = false, alive_ = false;
    int left_ = 0;
    Check why_ = Check::Keep;
    bool fired_ = false, refused_ = false, replayed_ = false, droppedAfterReplays_ = false, played_ = false,
         drained_ = false, quietClosed_ = false;
    std::string last_;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faultArg = argc == 5 && (std::strcmp(argv[4], "--faulty-untaken") == 0 ||
                                        std::strcmp(argv[4], "--faulty-busy") == 0 ||
                                        std::strcmp(argv[4], "--faulty-primed") == 0);
    if (argc < 4 || argc > 5 || (argc == 5 && !faultArg)) {
        std::fprintf(stderr, "usage: ui_audio_walk <seed> <steps> <out.tla> [--faulty-untaken | --faulty-busy | "
            "--faulty-primed]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const Fault fault = argc < 5 ? Fault::None
        : std::strcmp(argv[4], "--faulty-untaken") == 0 ? Fault::Untaken
        : std::strcmp(argv[4], "--faulty-busy") == 0     ? Fault::Busy
                                                         : Fault::Primed;
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}
