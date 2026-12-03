// A seeded random walk of the WSL2 foreground helper's life (src/wsl_foreground.h, WslForeground), written as a trace for
// TLC to check against models/WslForeground.tla (WslForegroundTrace.tla):
//
//   wsl_foreground_walk <seed> <steps> <out.tla> [--faulty-keep]
//
// The walk plays the I/O half (src/foreground.cpp Helper on Windows) and the helper: it launches (or fails to), the
// helper says "ready" and answers each request it reads in turn, the window asks and takes, and the clock passes a
// deadline (the window then ends the helper with its pipes) or a retry time. Each answer carries its request's id in its
// bytes, so the trace shows which request an answer the code took was for.
//
//   --faulty-keep  at a deadline the window ends its record of the helper but not the helper's pipes: what the old
//                  helper had still to say is read by the next one's window. No step of the spec reaches that state (a
//                  deadlock).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "wsl_foreground.h"

namespace {

using nexus::WslForeground;

constexpr int kMaxAsks = 40;

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_(seed), faulty_(faulty) { record("init", 0, 0); }

    bool step() {
        std::vector<int> enabled;
        const auto st = h_.state();
        if (h_.shouldLaunch(now_)) {
            enabled.push_back(0);   // launch
            enabled.push_back(1);   // launch fails
        }
        if (st == WslForeground::State::Starting && !said_) enabled.push_back(2);
        if (st == WslForeground::State::Starting && !out_.empty() && out_.front() == 0) enabled.push_back(3);
        if (st == WslForeground::State::Ready && !h_.asking() && nextAsk_ <= kMaxAsks) enabled.push_back(4);
        if (!in_.empty()) enabled.push_back(5);
        if (st == WslForeground::State::Ready && h_.asking() && !out_.empty() && out_.front() != 0) enabled.push_back(6);
        if (st == WslForeground::State::Starting || (st == WslForeground::State::Ready && h_.asking()))
            enabled.push_back(7);
        if (st == WslForeground::State::Off && !h_.shouldLaunch(now_)) enabled.push_back(8);
        if (enabled.empty()) return false;
        // Deadlines are rarer than the rest, so that requests are answered as often as not.
        int pick = enabled[std::uniform_int_distribution<std::size_t>(0, enabled.size() - 1)(rng_)];
        if (pick == 7 && std::uniform_int_distribution<int>(0, 3)(rng_) != 0) {
            pick = enabled.front();
        }
        switch (pick) {
        case 0:
            h_.launched(now_);
            if (!faultFired_) {
                in_.clear();
                out_.clear();
            }
            said_ = false;
            asked_ = 0;
            record("launch", 0, 0);
            break;
        case 1:
            h_.launchFailed(now_);
            record("launchfail", 0, 0);
            break;
        case 2:
            out_.push_back(0);
            said_ = true;
            record("sayready", 0, 0);
            break;
        case 3:
            out_.pop_front();
            h_.received("ready\n");
            if (h_.state() != WslForeground::State::Ready) fail("the ready line did not make the helper ready");
            record("takeready", 0, 0);
            break;
        case 4: {
            const std::string line = h_.ask("fg", std::to_string(nextAsk_), now_);
            if (line != "fg " + std::to_string(nextAsk_) + "\n") fail("ask gave " + line);
            asked_ = nextAsk_++;
            in_.push_back(asked_);
            record("ask", 0, 0);
            break;
        }
        case 5:
            out_.push_back(in_.front());
            in_.pop_front();
            record("serve", 0, 0);
            break;
        case 6: {
            const int id = out_.front();
            out_.pop_front();
            const std::string body = "answer " + std::to_string(id);
            h_.received(std::to_string(body.size()) + "\n" + body);
            std::string bytes;
            if (h_.take(&bytes) != WslForeground::Answer::Value || bytes.compare(0, 7, "answer ") != 0) {
                fail("take did not give the answer");
            }
            const int wanted = asked_;
            asked_ = 0;
            record("take", std::atoi(bytes.c_str() + 7), wanted);
            break;
        }
        case 7:
            now_ += h_.state() == WslForeground::State::Starting ? WslForeground::kStartSeconds + 1
                                                                 : WslForeground::kReplySeconds + 0.01;
            if (!h_.overdue(now_)) fail("past its deadline, the helper is not overdue");
            h_.ended(now_);
            asked_ = 0;
            if (faulty_ && (!in_.empty() || !out_.empty())) {
                faultFired_ = true;     // the pipes are kept: what the old helper had to say stays
            } else {
                in_.clear();
                out_.clear();
            }
            record("overdue", 0, 0);
            break;
        case 8:
            now_ += WslForeground::kRetrySeconds;
            record("tick", 0, 0);
            break;
        }
        return true;
    }

    bool faultFired() const { return faultFired_; }

    void write(const char* path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE WslForegroundTraceData ----\n"
            << "\\* Written by tests/model/wsl_foreground_walk.cpp, seed " << seed << (faulty_ ? ", --faulty-keep" : "")
            << ".\nEXTENDS Naturals, Sequences\nTraceMaxAsks == " << kMaxAsks << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
    }

private:
    static std::string seq(const std::deque<int>& q) {
        std::ostringstream s;
        s << "<<";
        for (std::size_t i = 0; i < q.size(); ++i) s << (i ? ", " : "") << q[i];
        s << ">>";
        return s.str();
    }

    void record(const char* op, int got, int wanted) {
        const char* state = h_.state() == WslForeground::State::Off ? "off"
            : h_.state() == WslForeground::State::Starting          ? "starting"
                                                                     : "ready";
        std::ostringstream st;
        st << "[op |-> \"" << op << "\", state |-> \"" << state << "\", retry |-> "
           << (h_.shouldLaunch(now_) ? "TRUE" : "FALSE") << ", said |-> " << (said_ ? "TRUE" : "FALSE")
           << ", asking |-> " << (h_.asking() ? asked_ : 0) << ", inQ |-> " << seq(in_) << ", outQ |-> " << seq(out_)
           << ", got |-> " << got << ", wanted |-> " << wanted << "]";
        trace_.push_back(st.str());
    }

    [[noreturn]] void fail(const std::string& why) const {
        std::fprintf(stderr, "wsl_foreground_walk: %s\n", why.c_str());
        std::exit(1);
    }

    std::mt19937_64 rng_;
    bool faulty_;
    bool faultFired_ = false;
    WslForeground h_;
    double now_ = 0;
    bool said_ = false;
    int asked_ = 0;             // the id of the request asked, the walk's ghost of the code's asking()
    int nextAsk_ = 1;
    std::deque<int> in_;        // the helper's input: request ids
    std::deque<int> out_;       // its output: 0 for "ready", else the id of the request answered
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-keep") == 0;
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: wsl_foreground_walk <seed> <steps> <out.tla> [--faulty-keep]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    Walk walk(seed, faulty);
    for (std::size_t i = 0; i < steps && walk.step(); ++i) {
    }
    if (faulty && !walk.faultFired()) {
        std::fprintf(stderr, "wsl_foreground_walk: the fault never fired in %zu steps\n", steps);
        return 1;
    }
    walk.write(argv[3], seed);
    return 0;
}
