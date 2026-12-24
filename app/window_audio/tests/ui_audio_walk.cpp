// Trace walks: seeded random walks over the real UI voice (UiAudio, made with no thread), for TLC to check.
//
//   app_ui_audio_walk       <seed> <steps> <out.tla> [--faulty-untaken]
//   app_ui_audio_slots_walk <seed> <steps> <out.tla> [--faulty-claim]       (built with UI_AUDIO_WALK_SLOTS)
//
// app_ui_audio_walk writes UiAudioTraceData.tla (models/UiAudioTrace.tla): the worker's turns in the order UiAudio::run takes
// them, the real render, and what the walk plays: the person, the default device, the time. Its steps, each with the
// voice's own state after it:
//   request, toggle  the person asks for a cue (UiAudio::play), or /quiet or /loud (setQuiet)
//   device           the default device changes: it works, refuses to start, or starts and never renders
//   die              the open output stops rendering
//   want, opened     the worker sees a cue waiting, and says how the opening went
//   take             the worker hands the waiting cue to the open output
//   render, start, end
//                    a render: nothing new, the cue in hand starting (cutting one that sounds), the last tone over
//   hear             the worker's look hears renders and keeps the output
//   quiet, lost      the look lets the output go; the worker takes back the cue it never took and destroys it
//   closed           the worker says the output is closed
//
// app_ui_audio_slots_walk writes UiAudioSlotsTraceData.tla (models/UiAudioSlotsTrace.tla): presses, hand-overs, renders
// and lost outputs in any order; renders in the middle of a press's writing of its slot, and presses, up to more than the
// ring has slots, in the middle of a render's reading of one; and whose cue, word by word, each render starts.
//
// The faults, for the tests that show the checks can fail:
//   --faulty-untaken  the worker forgets the cue a lost output never took: it is not replayed
//   --faulty-claim    a slot a newer cue took while a render read it says it is still the older ticket's: the render
//                     starts half of each
#include "ui_audio_steps.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

namespace {

using namespace nexus::app::window_audio;
using Check = UiAudioSession::Check;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "ui_audio_walk: %s\n", why.c_str());
    std::exit(1);
}

const char* tla(bool v) { return v ? "TRUE" : "FALSE"; }

struct Random {
    std::mt19937_64 rng;
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(rng() % n); }
};

// What both walks share: the voice, its silent output, the trace.
struct Rig {
    explicit Rig(std::uint64_t seed) : random{std::mt19937_64(seed)} {}
    Random random;
    std::shared_ptr<Tape> tape = std::make_shared<Tape>();
    UiAudio voice{silentOutput(tape), false};
    UiAudioSteps steps{voice};
    double now = 1000;
    std::vector<std::string> trace;

    void write(const std::string& path, const std::string& head) const {
        std::ofstream out(path);
        out << head << "Trace == <<\n";
        for (std::size_t i = 0; i < trace.size(); ++i) out << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        out.close();
        if (!out) fail("cannot write " + path);
        std::printf("ui_audio_walk records %zu\n", trace.size());
    }
};

#if !defined(UI_AUDIO_WALK_SLOTS)

constexpr int kFaults = 40;
constexpr int kToggles = 16;

enum class Device { Ok, Refuses, Stops };
const char* name(Device d) { return d == Device::Ok ? "ok" : d == Device::Refuses ? "refuses" : "stops"; }

class SessionWalk : Rig {
public:
    SessionWalk(std::uint64_t seed, bool faulty) : Rig(seed), faulty_(faulty) {
        device_ = first_ = Device(random.below(3));
    }

    void run(std::size_t want) {
        while (trace.size() < want) step();
    }

    // The walk did what its check is about: a refusal, a lost output's cue replayed, a cue dropped after its replays, a
    // tone played, one cut, one over with the output kept, and a quiet close (the faulty walk: the fault fired).
    bool fired() const {
        if (faulty_) return faultFired_;
        return refused_ && replayed_ && dropped_ && played_ && cut_ && keptOpen_ && quieted_;
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ostringstream head;
        head << "---- MODULE UiAudioTraceData ----\n\\* Written by app/window_audio/tests/ui_audio_walk.cpp, seed "
             << seed << (faulty_ ? ", --faulty-untaken" : "") << ".\nEXTENDS Naturals, Sequences\nTraceRequests == "
             << requests_ << "\nTraceFaults == " << kFaults << "\nTraceToggles == " << kToggles
             << "\nTraceReplays == " << kUiAudioReplays << "\nTraceDevice == \"" << name(first_) << "\"\n";
        Rig::write(path, head.str());
    }

private:
    enum class Pc { Wait, Opening, Take, Look, Closing };
    bool isOpen() const { return pc_ == Pc::Take || pc_ == Pc::Look; }
    bool unheard() const { return isOpen() && steps.renders() != steps.session().heard(); }

    void step() {
        std::vector<const char*> ops;
        // Never so many presses that the ring takes back the slot of the cue in hand: that is the slots walk's.
        if (steps.pending() == 0 || steps.tickets() - steps.pending() + 1 < UiAudioSteps::slots()) ops.push_back("request");
        const auto often = [&](const char* op, int times) { for (int i = 0; i < times; ++i) ops.push_back(op); };
        if (toggles_ > 0) ops.push_back("toggle");
        if (faults_ > 0) ops.push_back("device");
        if (faults_ > 0 && isOpen() && alive_) ops.push_back("die");
        if (pc_ == Pc::Wait && steps.wantsOpen()) often("want", 6);
        if (pc_ == Pc::Opening) often("opened", 6);
        if (pc_ == Pc::Take) often("take", 6);
        if (isOpen() && alive_) often("render", 8);
        // An alive output never stalls: the worker looks once it has rendered.
        if (pc_ == Pc::Look && (!alive_ || unheard())) often("look", 6);
        if (pc_ == Pc::Closing) often("closed", 6);
        if (ops.empty()) fail("nothing can happen");
        take(ops[random.below(ops.size())]);
    }

    void take(const std::string& op) {
        const auto& session = steps.session();
        if (op == "request") {
            ++requests_;
            // 10 to 40 ms, longer than one render: a tone starts and ends in different ones.
            voice.play(Chirp{440, 660, static_cast<float>(10 + random.below(30)), 0.1f});
            record("request");
        } else if (op == "toggle") {
            --toggles_;
            voice.setQuiet(!session.quiet());
            record("toggle");
        } else if (op == "device") {
            --faults_;
            device_ = Device((static_cast<std::size_t>(device_) + 1 + random.below(2)) % 3);
            record("device");
        } else if (op == "die") {
            --faults_;
            alive_ = false;
            record("die");
        } else if (op == "want") {
            pc_ = Pc::Opening;
            record("want");
        } else if (op == "opened") {
            tape->refuses = device_ == Device::Refuses;
            steps.create();
            const bool open = steps.opened(now);
            if (open == tape->refuses) fail("the voice's output does not follow the device");
            refused_ = refused_ || !open;
            alive_ = device_ == Device::Ok;
            pc_ = open ? Pc::Take : Pc::Wait;
            if (!open) alive_ = false;
            record("opened");
        } else if (op == "take") {
            steps.handOver();
            pc_ = Pc::Look;
            record("take");
        } else if (op == "render") {
            const bool hand = steps.pending() != 0, sounding = steps.sounding();
            (void)tape->frames(240);
            played_ = played_ || hand;
            cut_ = cut_ || (hand && sounding);
            record(hand ? "start" : sounding && !steps.sounding() ? "end" : "render");
        } else if (op == "look") {
            const bool woke = session.quiet() || session.waiting();
            now += woke ? 1 : 150;
            if (steps.look(!woke, now)) {
                keptOpen_ = keptOpen_ || steps.why() == Check::Drained;
                pc_ = Pc::Take;
                record("hear");
                return;
            }
            steps.takeBack();
            steps.destroy();
            alive_ = false;
            pc_ = Pc::Closing;
            record(steps.why() == Check::Quiet ? "quiet" : "lost");
        } else if (op == "closed") {
            const bool lost = steps.why() == Check::Lost;
            const int before = session.replays();
            const bool waiting = session.waiting(), untaken = steps.untaken() != 0;
            if (faulty_ && lost && untaken && !waiting && !session.quiet() && before < kUiAudioReplays) {
                steps.forgetUntaken();
                faultFired_ = true;
            }
            steps.closed();
            replayed_ = replayed_ || (lost && session.replays() > before);
            dropped_ = dropped_ || (lost && (waiting || untaken) && !session.quiet() && before == kUiAudioReplays &&
                                    !session.waiting());
            quieted_ = quieted_ || !lost;
            pc_ = Pc::Wait;
            record("closed");
        }
    }

    // A step of the worker or the output that changes nothing is no step of the spec: it is not recorded.
    void record(const std::string& op) {
        const auto& session = steps.session();
        if ((isOpen() || pc_ == Pc::Closing) != session.open()) fail("the session's open does not follow the worker");
        const char* phase = pc_ == Pc::Wait ? "closed" : pc_ == Pc::Opening ? "opening"
                            : pc_ == Pc::Closing ? "closing" : "open";
        const char* why = pc_ != Pc::Closing ? "none" : steps.why() == Check::Quiet ? "quiet" : "lost";
        std::ostringstream st;
        st << "phase |-> \"" << phase << "\", why |-> \"" << why << "\", queued |-> " << tla(session.waiting())
           << ", inHand |-> " << tla(isOpen() && steps.pending() != 0) << ", untaken |-> "
           << tla(pc_ == Pc::Closing && steps.untaken() != 0) << ", playing |-> " << tla(isOpen() && steps.sounding())
           << ", alive |-> " << tla(alive_) << ", unheard |-> " << tla(unheard()) << ", quiet |-> "
           << tla(session.quiet()) << ", device |-> \"" << name(device_) << "\", replays |-> " << session.replays();
        const bool person = op == "request" || op == "toggle" || op == "device" || op == "die";
        if (!person && st.str() == last_) return;
        last_ = st.str();
        trace.push_back("[op |-> \"" + op + "\", " + last_ + "]");
    }

    bool faulty_;
    Device device_, first_;
    Pc pc_ = Pc::Wait;
    bool alive_ = false;
    int requests_ = 0, faults_ = kFaults, toggles_ = kToggles;
    bool refused_ = false, replayed_ = false, dropped_ = false, played_ = false, cut_ = false, keptOpen_ = false,
         quieted_ = false, faultFired_ = false;
    std::string last_;
};

#else

class SlotsWalk : Rig {
public:
    SlotsWalk(std::uint64_t seed, bool faulty) : Rig(seed), faulty_(faulty) { steps.halfWay(half_way, this); }

    void run(std::size_t want) {
        play();
        steps.press(now);
        record("hand");
        while (trace.size() < want) {
            const auto r = random.below(20);
            if (r < 11) {
                play();
            } else if (r < 14) {
                if (!steps.session().waiting()) continue;
                steps.handOver();
                record("hand");
            } else if (r < 19) {
                render();
            } else {
                loseOutput();
            }
        }
    }

    // A render met a slot a newer cue had taken, before it read and while it read; one met a slot half written; one
    // started its own; and an output was lost.
    bool fired() const { return faulty_ ? faultFired_ : skipped_ && torn_ && met_ && started_ && back_; }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ostringstream head;
        head << "---- MODULE UiAudioSlotsTraceData ----\n\\* Written by app/window_audio/tests/ui_audio_walk.cpp (slots), seed "
             << seed << (faulty_ ? ", --faulty-claim" : "") << ".\nEXTENDS Naturals, Sequences\nTraceSlots == "
             << UiAudioSteps::slots() << "\nTracePlays == " << steps.tickets() << "\n";
        Rig::write(path, head.str());
    }

private:
    static constexpr float kBaseHz = 40;

    // A cue whose two words both name its ticket: its pitch, and its fall.
    void play() {
        Chirp cue{kBaseHz + static_cast<float>(steps.tickets() + 1), 440, 50, 0.1f};
        cue.decayMs = static_cast<float>(steps.tickets() + 1);
        voice.play(cue);
        record("play");
    }

    // The other thread's turn, half way through play's writing of a slot or a render's reading of one.
    static void half_way(void* context, bool writing) {
        auto& self = *static_cast<SlotsWalk*>(context);
        self.record(writing ? "half-written" : "half-read");
        if (self.nested_) return;
        self.nested_ = true;
        if (writing && self.random.below(3) == 0) {
            self.met_ = self.met_ || self.steps.pending() != 0;
            self.render();
        } else if (!writing && self.random.below(2) == 0) {
            const auto slot = self.hand_ % UiAudioSteps::slots();
            for (auto more = self.random.below(UiAudioSteps::slots() + 2); more > 0; --more) self.play();
            const auto holds = self.steps.slotTicket(slot);
            if (holds != self.hand_) {
                self.torn_ = true;
                if (self.faulty_) {
                    self.steps.claimSlot(slot, self.hand_);
                    self.claimed_ = holds;
                    self.faultFired_ = true;
                }
            }
        }
        self.nested_ = false;
    }

    void render() {
        const auto hand = steps.pending();
        if (hand == 0) return;
        const auto slot = hand % UiAudioSteps::slots();
        const bool own = steps.slotTicket(slot) == hand;
        const auto outer = hand_;
        hand_ = hand;
        claimed_ = 0;
        (void)tape->frames(48);
        if (claimed_ != 0) steps.claimSlot(slot, claimed_);
        hand_ = outer;
        skipped_ = skipped_ || !own;
        started_ = started_ || (own && steps.started().startHz == kBaseHz + static_cast<double>(hand));
        record(own ? "render" : "skip");
    }

    // The output dies with a cue in hand: the worker finds it lost and opens another, which renders (so the replays
    // start afresh); only the ring's step is recorded.
    void loseOutput() {
        if (steps.pending() == 0) return;
        if (!steps.look(false, now)) fail("an output just heard is not kept");
        now += 2 * kUiAudioStallMs;
        if (steps.look(true, now) || steps.why() != Check::Lost) fail("a dead output with a cue in hand is not lost");
        steps.takeBack();
        steps.destroy();
        steps.closed();
        if (!steps.wantsOpen()) fail("a lost output's cue does not wait");
        steps.create();
        if (!steps.opened(now)) fail("the next output did not open");
        (void)tape->frames(48);
        if (!steps.look(false, now)) fail("the next output is not kept");
        back_ = true;
        record("back");
    }

    void record(const char* op) {
        const auto& cue = steps.started();
        const auto first = cue.startHz > 0 ? static_cast<std::uint64_t>(cue.startHz - kBaseHz) : 0;
        std::ostringstream st;
        st << "[op |-> \"" << op << "\", tickets |-> " << steps.tickets() << ", waiting |-> "
           << tla(steps.session().waiting()) << ", pending |-> " << steps.pending() << ", content |-> <<" << first << ", "
           << cue.decay / 48 << ">>, slots |-> <<";
        for (std::uint64_t i = 0; i < UiAudioSteps::slots(); ++i) st << (i ? ", " : "") << steps.slotTicket(i);
        st << ">>]";
        trace.push_back(st.str());
    }

    bool faulty_;
    bool nested_ = false;
    std::uint64_t hand_ = 0, claimed_ = 0;      // the ticket the render under way reads; what a claimed slot truly holds
    bool started_ = false, skipped_ = false, torn_ = false, met_ = false, back_ = false, faultFired_ = false;
};

#endif

template <typename Walk>
int walk(std::uint64_t seed, std::size_t steps, const std::string& path, bool faulty) {
    // A walk that never did what its check is about would pass for the wrong reason: the seed's next attempts are tried
    // until one does.
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk one(seed * 1000 + attempt, faulty);
        one.run(steps);
        if (!one.fired()) continue;
        one.write(path, seed);
        return 0;
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts");
}

}  // namespace

int main(int argc, char** argv) {
#if defined(UI_AUDIO_WALK_SLOTS)
    using Walk = SlotsWalk;
    const std::string fault = "--faulty-claim";
#else
    using Walk = SessionWalk;
    const std::string fault = "--faulty-untaken";
#endif
    if (argc < 4 || argc > 5 || (argc == 5 && argv[4] != fault)) {
        std::fprintf(stderr, "usage: %s <seed> <steps> <out.tla> [%s]\n", argv[0], fault.c_str());
        return 2;
    }
    return walk<Walk>(static_cast<std::uint64_t>(std::strtoull(argv[1], nullptr, 10)),
                      static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10)), argv[3], argc == 5);
}
