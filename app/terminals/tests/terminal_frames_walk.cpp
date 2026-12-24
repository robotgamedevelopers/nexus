// Drives the real two ends of the terminals' link (terminal_link.h) with a seeded random walk, a tick at a time and any
// part of what is on the way read by it, and writes AppTerminalFramesTraceData.tla for
// models/AppTerminalFramesTrace.tla. A version of the screens is a history of as many lines as its state has frames,
// each line too long for two to go in one; its title is its number.
//
//   app_terminal_frames_walk SEED STEPS OUT.tla [--faulty-ack]
//
// It fails by itself when, everything read, the window does not hold the newest version. --faulty-ack lets the server
// read one message more than is recorded, wherever one waits: the trace check must refuse it.
#include "terminal_link.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::terminals;
namespace sync_ns = nexus::app::sync;

constexpr int kMost = 7;                // frames of the largest state: more than kFramesAhead, less than twice
constexpr std::size_t kLine = 40000;
constexpr std::uint8_t kStateAck = 7;   // terminal_link.cpp's
constexpr std::size_t kTypeAt = 10;

using Message = std::vector<std::uint8_t>;

// One end of a link whose messages are told apart: it reads `allowed` of them at most.
class End final : public sync_ns::ChannelTransport {
public:
    End(std::deque<Message>& in, std::deque<Message>& out) : in_(in), out_(out) {}
    sync_ns::Status send(const std::string&, const void* data, std::size_t size) override {
        const auto* p = static_cast<const std::uint8_t*>(data);
        out_.emplace_back(p, p + size);
        return {};
    }
    sync_ns::Status receive(const std::string&, void* data, std::size_t capacity, std::size_t& out_got) override {
        out_got = 0;
        if (allowed == 0 || in_.empty()) return {};
        Message& m = in_.front();
        out_got = std::min(capacity, m.size() - at_);
        std::memcpy(data, m.data() + at_, out_got);
        at_ += out_got;
        if (at_ == m.size()) {
            in_.pop_front();
            at_ = 0;
            --allowed;
        }
        return {};
    }
    void drop_link(const std::string&) override {}
    std::size_t allowed = 0;

private:
    std::deque<Message>& in_;
    std::deque<Message>& out_;
    std::size_t at_ = 0;
};

struct Screens {
    TerminalRef view;
    bool changed = false;
};

class Host final : public TerminalHost {
public:
    explicit Host(Screens& s) : s_(s) {}
    void post(TerminalEffect e) override {
        if (e.kind != TerminalEffect::Kind::Spawn) return;
        auto v = std::make_shared<TerminalView>();
        v->id = e.id;
        v->opener = e.opener;
        v->columns = 10;
        v->rows = 2;
        v->lines.assign(2, std::make_shared<const std::string>("row"));
        s_.view = v;
        s_.changed = true;
    }
    bool pull(TerminalReport& out) override {
        if (!s_.changed) return false;
        s_.changed = false;
        out.views.push_back(s_.view);
        return true;
    }

private:
    Screens& s_;
};

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-ack") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !faulty)) {
        std::fprintf(stderr, "usage: app_terminal_frames_walk SEED STEPS OUT.tla [--faulty-ack]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const auto below = [&](std::size_t n) { return static_cast<std::size_t>(rng() % n); };
    const auto steps = static_cast<std::size_t>(std::strtoul(argv[2], nullptr, 10));

    std::deque<Message> s2w, w2s;
    End server_end(w2s, s2w), window_end(s2w, w2s);
    Screens screens;
    TerminalCentre centre(1, [&] { return std::make_unique<Host>(screens); }, [] { return std::uint64_t{0}; });
    auto server = std::make_unique<TerminalServerLink>(centre, server_end, true);
    TerminalWindowLink window(window_end, "w");
    std::size_t waiting = 0;            // messages of the window's the server has not read
    Message word;                       // what the window says to an end that has not heard it: a word of an old state

    const auto server_tick = [&](std::size_t k) {
        server_end.allowed = w2s.size();
        server->tick(k);
        waiting -= k;
    };
    const auto window_tick = [&](std::size_t k) {
        const std::size_t before = w2s.size();
        window_end.allowed = k;
        window.tick();
        window_end.allowed = 0;
        waiting += w2s.size() - before;
        if (!w2s.empty() && w2s.back()[kTypeAt] == kStateAck) word = w2s.back();
    };
    const auto settle = [&] {
        for (int i = 0; i < 40; ++i) {
            window_tick(s2w.size());
            server_tick(waiting);
        }
    };
    int version = -1;
    const auto change = [&] {
        ++version;
        auto v = std::make_shared<TerminalView>(*screens.view);
        v->title = "v" + std::to_string(version);
        v->history_first = v->history_end();
        auto lines = std::make_shared<std::vector<LineRef>>();
        for (int i = 0; i <= 2 * version % kMost; ++i) {
            lines->push_back(std::make_shared<const std::string>(v->title + std::string(kLine, 'c')));
        }
        v->history = lines;
        screens.view = v;
        screens.changed = true;
    };
    const auto held = [&] {
        return window.terminals().empty() ? -1 : std::atoi(window.terminals()[0]->title.c_str() + 1);
    };

    window.create("o", "", 10, 2);
    settle();
    if (window.terminals().size() != 1) return 1;
    change();
    settle();
    if (held() != 0 || word.empty()) return 1;

    std::vector<std::string> trace;
    int most_ahead = 0;
    const auto record = [&](const char* op, std::size_t k) {
        const auto f = server->flow();
        const auto flag = [](bool b) { return b ? "TRUE" : "FALSE"; };
        most_ahead = std::max(most_ahead, static_cast<int>(f.sent - f.taken));
        trace.push_back(std::string("[op |-> \"") + op + "\", k |-> " + std::to_string(k) + ", ver |-> " +
                        std::to_string(version) + ", heard |-> " + flag(f.heard) + ", going |-> " + flag(f.going) +
                        ", num |-> " + std::to_string(f.number) + ", sent |-> " + std::to_string(f.sent) +
                        ", taken |-> " + std::to_string(f.taken) + ", linked |-> " + flag(window.linked()) +
                        ", current |-> " + flag(window.current()) + ", held |-> " + std::to_string(held()) +
                        ", s2w |-> " + std::to_string(s2w.size()) + ", w2s |-> " + std::to_string(waiting) + "]");
    };
    record("init", 0);
    while (trace.size() < steps) {
        switch (below(16)) {
            case 0: case 1: case 2: case 3: case 4: case 5: {
                const std::size_t k = below(waiting + 1);
                server_tick(k);
                if (faulty && waiting != 0) server_tick(1);
                record("server", k);
                break;
            }
            case 6: case 7: case 8: case 9: case 10: case 11: {
                const std::size_t k = below(s2w.size() + 1);
                window_tick(k);
                record("window", k);
                break;
            }
            case 12: case 13:
                if (version >= 300) break;
                change();
                record("change", 0);
                break;
            case 14:
                if (!window.linked() || server->flow().heard) break;
                w2s.push_back(word);
                ++waiting;
                record("word", 0);
                break;
            default: {
                if (below(4) != 0) break;
                const bool known = below(2) == 0;
                if (!known && !window.linked()) break;
                server = std::make_unique<TerminalServerLink>(centre, server_end, true);
                w2s.clear();
                waiting = 0;
                if (known) {
                    s2w.clear();
                    window.link_up();
                }
                record(known ? "relink" : "swap", 0);
            }
        }
    }
    // Everything read, and a word to an end that heard no hello: the window holds the newest.
    if (!faulty) {
        settle();
        if (!server->flow().heard) {
            w2s.push_back(word);
            ++waiting;
            settle();
        }
        if (held() != version || window.terminals()[0]->history_end() != screens.view->history_end()) {
            std::fprintf(stderr, "app_terminal_frames_walk: the window holds version %d of %d\n", held(), version);
            return 1;
        }
        if (most_ahead != static_cast<int>(TerminalServerLink::kFramesAhead)) return 1;
    }
    std::ofstream out(argv[3]);
    out << "---------------------- MODULE AppTerminalFramesTraceData ----------------------\n"
        << "\\* Written by app_terminal_frames_walk; do not edit.\nEXTENDS Integers, Sequences\n\nTraceCredit == "
        << TerminalServerLink::kFramesAhead << "\nTraceMost == " << kMost << "\n\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n=============================================================================\n";
    if (!out) return 1;
    std::printf("app_terminal_frames_walk: records %zu\n", trace.size());
    return 0;
}
