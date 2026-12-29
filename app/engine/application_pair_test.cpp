// The program with the window and its two children, as real processes: this test is that program, with no display, and
// runs itself again as the server and as the window, each the engine's own side over its connection (roadmap rows 4.9 and
// 4.17; application_pair.h).
//
//   1. both come up, sync, and a frame is shown;
//   2. "/restart window", typed: another window process shows, what was typed is there, and the server never noticed;
//   3. a restart whose new window does not start leaves the old one as it was;
//   4. a window that is killed, and then a server that is killed, come back by themselves, and the rescue view goes;
//   5. "/quit", typed: no window, the server still there; opened again, what was typed is there;
//   0. (hurt, on its own) a window that hangs, one that sends what nobody can read, and one that floods a server that is busy: each
//      costs the window alone. The server is the same process, and its AI's turn goes on through all of it;
//   6. nexus quits: the window first, and the server ends by itself with its store closed.
#include "app/engine/application_pair.h"
#include "app/engine/composer_checkpoint.h"
#include "app/engine/engine.h"
#include "app/tests/desktop_test_harness.h"
#include "core/window/internal.h"

#include <csignal>
#include <cstdint>
#include <functional>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

namespace ae = nexus::app::engine;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace cw = nexus::core::window;
using nexus::app::test::require;
using nexus::app::test::Scratch;
using Child = ae::AppKeeper::Child;
using Life = ae::AppKeeper::Life;

void must(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

// One reading of how many words the AI had said, at a time in nanoseconds. The origin of the time does not matter.
struct WordAt {
    int words;
    std::int64_t at_ns;
};

struct PaceVerdict {
    bool kept = false;
    int pace_words = 0;   // measured just before the hang
    int hang_words = 0;   // said while the window hung
    int slice_words = 0;  // the two seconds that fell short, when it did not keep up
};

// The pace is the words just before the hang, on this machine. Two adjacent seconds of the hang are compared with
// that pace, not the five seconds as one sum: a server that stands still for two of them is short even when the
// other seconds run hot enough that the total still matches.
PaceVerdict words_kept_pace(int pace_words, std::int64_t pace_ns, const WordAt* samples, int n) {
    PaceVerdict v;
    v.pace_words = pace_words;
    v.hang_words = n >= 2 ? samples[n - 1].words - samples[0].words : 0;
    if (pace_words < 1 || pace_ns < 1 || n < 2) return v;
    const std::int64_t t0 = samples[0].at_ns;
    const std::int64_t end = samples[n - 1].at_ns;
    const auto count_at = [&](std::int64_t t) {
        int words = samples[0].words;
        for (int i = 0; i < n; ++i) {
            if (samples[i].at_ns > t) break;
            words = samples[i].words;
        }
        return words;
    };
    constexpr std::int64_t kSliceNs = 1000000000LL;
    // Under half the pace across `span_ns`. Zero words across two seconds is under it; one quiet second beside a
    // second at the pace is not.
    const auto under_half = [&](std::int64_t got, std::int64_t span_ns) {
        return got * 2 * pace_ns < static_cast<std::int64_t>(pace_words) * span_ns;
    };
    if (end - t0 < kSliceNs * 2) {
        v.kept = end > t0 && !under_half(samples[n - 1].words - samples[0].words, end - t0);
        v.slice_words = v.hang_words;
        return v;
    }
    const int slices = static_cast<int>((end - t0) / kSliceNs);
    for (int i = 0; i + 1 < slices; ++i) {
        const std::int64_t a = t0 + static_cast<std::int64_t>(i) * kSliceNs;
        const std::int64_t b = a + 2 * kSliceNs;
        const int got = count_at(b) - count_at(a);
        if (under_half(got, b - a)) {
            v.slice_words = got;
            return v;
        }
    }
    v.kept = true;
    return v;
}

std::string pace_failure(const PaceVerdict& v) {
    return "the AI spoke all the while: " + std::to_string(v.hang_words) +
           " words while the window hung, against " + std::to_string(v.pace_words) +
           " in the pace before it (" + std::to_string(v.slice_words) + " of them across two seconds)";
}

// The counts are arguments. A trace where the server says nothing for two of the five seconds is red, including when
// the other seconds are fast enough that the total still matches the pace.
void show_a_wait_is_red() {
    const WordAt waited[] = {
        {0, 0}, {20, 1000000000LL}, {20, 2000000000LL}, {20, 3000000000LL}, {40, 4000000000LL}, {50, 5000000000LL},
    };
    const PaceVerdict stalled = words_kept_pace(10, 1000000000LL, waited, 6);
    must(!stalled.kept, "a server that waits on the window for two seconds is red");
    const std::string said = pace_failure(stalled);
    must(said.find("50 words while the window hung") != std::string::npos &&
             said.find("against 10 in the pace") != std::string::npos,
         "both counts are named: " + said);

    const WordAt steady[] = {
        {0, 0}, {10, 1000000000LL}, {20, 2000000000LL}, {30, 3000000000LL}, {40, 4000000000LL}, {50, 5000000000LL},
    };
    must(words_kept_pace(10, 1000000000LL, steady, 6).kept, "the pace kept through the hang");

    const WordAt dip[] = {
        {0, 0}, {10, 1000000000LL}, {10, 2000000000LL}, {20, 3000000000LL}, {30, 4000000000LL}, {40, 5000000000LL},
    };
    must(words_kept_pace(10, 1000000000LL, dip, 6).kept, "one second still is not two");

    const WordAt slow[] = {
        {0, 0}, {4, 1000000000LL}, {8, 2000000000LL}, {12, 3000000000LL}, {16, 4000000000LL}, {20, 5000000000LL},
    };
    must(words_kept_pace(4, 1000000000LL, slow, 6).kept, "a slow pace, kept on that machine");
}

// The AI of a server child: a turn that says a word every 20 ms until it is told to end, and leaves each in a file, so
// that the program can see that the same turn goes on.
class SlowTurn final : public nexus::app::drivers::ProcessHost {
public:
    explicit SlowTurn(std::filesystem::path dir) : dir_(std::move(dir)) {}
    nexus::app::drivers::Status spawn(const nexus::app::drivers::HarnessLaunchSpec&, const std::vector<int>&,
                                      std::unique_ptr<nexus::app::drivers::ProcessHandle>& out) override {
        out = std::make_unique<Handle>(dir_);
        return nexus::app::drivers::Status::ok();
    }
    nexus::app::drivers::Status adopt(const nexus::app::drivers::HandoverProcessState&,
                                      std::unique_ptr<nexus::app::drivers::ProcessHandle>&) override {
        return nexus::app::drivers::Status::refused("no adoption here");
    }

private:
    class Handle final : public nexus::app::drivers::ProcessHandle {
    public:
        explicit Handle(std::filesystem::path dir) : dir_(std::move(dir)) {}
        nexus::app::drivers::Status write_line(std::string_view line) override {
            if (line.find("\"type\":\"user\"") != std::string_view::npos) turning_ = true;
            return nexus::app::drivers::Status::ok();
        }
        nexus::app::drivers::Status close_stdin() override { return nexus::app::drivers::Status::ok(); }
        nexus::app::drivers::Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
            out.clear();
            eof = false;
            const auto now = std::chrono::steady_clock::now();
            if (!turning_ || now - last_ < std::chrono::milliseconds(20)) return nexus::app::drivers::Status::ok();
            last_ = now;
            out.push_back(nexus::app::test::make_text_delta("word " + std::to_string(++words_) + " "));
            // Replaced whole, so a reader never sees the file emptied between the old count and the new one.
            const auto next = dir_ / "words.next";
            {
                std::ofstream file(next, std::ios::trunc);
                file << words_;
            }
            std::filesystem::rename(next, dir_ / "words");
            return nexus::app::drivers::Status::ok();
        }
        nexus::app::drivers::ProcessExit poll_exit() override { return {}; }
        nexus::app::drivers::Status terminate(bool) override { return nexus::app::drivers::Status::ok(); }
        std::int64_t pid() const override { return 7001; }
        nexus::app::drivers::Status detach_for_handover(nexus::app::drivers::HandoverProcessState&) override {
            return nexus::app::drivers::Status::refused("no handover here");
        }

    private:
        std::filesystem::path dir_;
        bool turning_ = false;
        int words_ = 0;
        std::chrono::steady_clock::time_point last_{};
    };
    std::filesystem::path dir_;
};

// A window child that goes wrong when the program leaves a file for it: "garble" writes bytes no message has into its
// connection.
void misbehave(const std::string& state) {
    std::thread([dir = std::filesystem::path(state)] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::error_code gone;
            if (std::filesystem::remove(dir / "garble", gone)) {
                const std::vector<char> junk(5000, static_cast<char>(0xA5));
                (void)!::write(0, junk.data(), junk.size());
            }
        }
    }).detach();
}

int child(ci::Side side, const std::string& state, const std::string& root, bool handover) {
    ae::EngineConfig config;
    config.state_dir = state;
    config.repo_root = root;
    config.login_home = state + "/home";
    config.day1_bridge_nova_clis = false;
    SlowTurn ai(state);
    if (side == ci::Side::server) config.driver_process_host_override = &ai;
    else misbehave(state);
    NexusAppRunOptions options{};
    options.struct_size = sizeof(options);
    options.abi_version = NEXUS_APP_ABI_VERSION;
    options.connection_handle = 0;
    if (handover) options.flags |= NEXUS_APP_FLAG_EXPECT_HANDOVER;
    const int code = ae::run_unified_l6_side(side, &options, config);
    if (code != 0) std::cerr << (side == ci::Side::server ? "server: " : "window: ") << options.error_buf << '\n';
    return code == 0 ? 0 : 1;
}

class Program {
public:
    Program(std::string self, std::string root) : self_(std::move(self)), root_(std::move(root)) {
        nexus::app::test::write_roster_fixtures(state_.path,
            R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
        std::filesystem::create_directory(state_.path / "home");
        cw::WindowOptions window;
        window.initial = {640, 400, 1.0f, {}, true};
        require(display_.open(window, 3, cw::make_backend_host()).ok(), "open the window");
        ae::ApplicationPair::Options options;
#if !defined(__APPLE__)
        options.surface = ci::SurfaceKind::shm;
#endif
        options.command = [this](ci::Side side, bool handover) {
            if (handover && side == ci::Side::window && break_next_)
                return std::vector<std::string>{self_, "--broken"};
            std::vector<std::string> argv{self_, side == ci::Side::server ? "--server" : "--window", state_.path.string(), root_};
            if (handover) argv.push_back(ae::kHandoverArgument);
            return argv;
        };
        pair_ = std::make_unique<ae::ApplicationPair>(std::move(options), display_);
        pair_->native_window = [this](bool there) { there_ = there; };
        pair_->begin();
    }

    // `between`: what happens after the children were heard and before the person's input is read.
    void turn(const std::function<void()>& between = {}) {
        pair_->display_ticked(0);
        require(pair_->receive().ok(), "the window goes on");
        if (between) between();
        ci::FrameTick tick;
        require(presenter().tick_frame(tick).ok(), "a tick");
        require(pair_->step(tick).ok(), "the window goes on");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    template <typename Done>
    void until(Done done, const std::string& what, int seconds = 25) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (!done()) {
            must(std::chrono::steady_clock::now() < end, what + " (last failure: " + pair_->last_failure() + ")");
            turn();
        }
    }
    // The window there is shows a frame of its own, and both sides are up.
    void settled(const std::string& what) {
        until([&] {
            const auto shown = presenter().snapshot();
            return life(Child::window) == Life::up && life(Child::server) == Life::up && pair_->exchanged_sync() &&
                   shown.presented_owner == pair_->window_owner() && !shown.rescue_active;
        }, what);
    }

    void key(std::uint32_t sym, std::uint32_t modifiers = 0) {
        cw::WindowEvent e;
        e.kind = ci::InputKind::key_down;
        e.key_sym = sym;
        e.modifiers = modifiers;
        require(presenter().inject_event(e).ok(), "press a key");
        turn();
    }
    void type(const std::string& text) {
        put(text);
        turn();
    }
    void put(const std::string& text) {
        cw::WindowEvent e;
        e.kind = ci::InputKind::text;
        e.paste_text = text;
        require(presenter().inject_event(e).ok(), "type");
    }
    void move(float x, float y) {
        cw::WindowEvent e;
        e.kind = ci::InputKind::pointer_move;
        e.x = x;
        e.y = y;
        require(presenter().inject_event(e).ok(), "move the pointer");
        turn();
    }
    void click(float x, float y) {
        for (const auto kind : {ci::InputKind::pointer_down, ci::InputKind::pointer_up}) {
            cw::WindowEvent e;
            e.kind = kind;
            e.x = x;
            e.y = y;
            e.clicks = 1;
            require(presenter().inject_event(e).ok(), "click");
        }
        turn();
    }
    std::vector<std::uint8_t> pixels() {
        std::uint32_t w = 0, h = 0;
        std::vector<std::uint8_t> out;
        require(presenter().readback_presented(w, h, out).ok(), "read the frame that shows");
        return out;
    }
    // What the window keeps of the prompts, on the disk.
    std::string draft() {
        ae::ComposerCheckpoint file((state_.path / "l6-composers.bin").string());
        ae::ComposerCheckpoint::Snapshot saved;
        if (!file.load(saved).ok()) return {};
        for (const auto& [session, draft] : saved.drafts) if (!draft.text.empty()) return draft.text;
        return {};
    }
    void drafts(const std::string& want, const std::string& what) {
        try {
            until([&] { return draft() == want; }, what, 10);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string(e.what()) + ": the draft is '" + draft() + "', not '" + want + "'");
        }
    }

    std::int64_t pid(Child which) {
        const auto* p = pair_->process_for_test(which);
        return p != nullptr ? p->pid() : 0;
    }
    Life life(Child which) const { return pair_->keeper().life(which); }
    cw::Presenter& presenter() { return display_.presenter(); }
    ae::ApplicationPair& pair() { return *pair_; }
    const std::filesystem::path& state() const { return state_.path; }
    bool there() const { return there_; }
    void break_next(bool broken) { break_next_ = broken; }

private:
    std::string self_, root_;
    Scratch state_{"nexus-application-pair"};
    nexus::core::rescue::DisplayRuntime display_;
    std::unique_ptr<ae::ApplicationPair> pair_;
    bool break_next_ = false, there_ = true;
};

constexpr std::uint32_t kEnter = 13, kBackspace = 8;

// A window may lose itself and nothing else (Glenn, 2026-12-24: "a client may only lose its own connection").
void hurt(const std::string& self, const std::string& root) {
    Program nexus(self, root);
    // The native window has the keyboard from the start, and says so only as that changes. Each window that comes is told, and
    // so looks at the AI's conversation: it takes away what may stand of it.
    std::vector<std::uint64_t> looked_at;
    nexus.pair().notice = [&](const ae::notice_channel::Notice& n) { if (n.withdraw) looked_at.push_back(n.session); };
    nexus.settled("the two come up");
    nexus.until([&] { return !looked_at.empty(); }, "the window knows that it has the keyboard");
    looked_at.clear();
    const auto first = nexus.pid(Child::window);
    nexus.pair().restart_window();
    nexus.until([&] { return nexus.pid(Child::window) != first; }, "another window");
    nexus.settled("it shows");
    nexus.until([&] { return !looked_at.empty(); }, "and knows it too");
    {
        // A notification goes to the program that posts it, which here is a stand-in: nothing is posted anywhere.
        namespace nc = ae::notice_channel;
        std::vector<nc::Notice> asked;
        nexus.pair().notice = [&](const nc::Notice& n) { if (!n.withdraw) asked.push_back(n); };
        ci::Message m;
        m.kind = ci::MessageKind::channel;
        m.channel = nc::encode({7, false, "Ada finished", "All done.", true, false});
        nexus.pair().from_window_for_test(std::move(m));
        must(asked.size() == 1 && asked[0].session == 7 && asked[0].title == "Ada finished" && asked[0].body == "All done." &&
                 asked[0].sound && !asked[0].when_active && !asked[0].withdraw, "the window's notification reaches the app");
        const auto window = nexus.pid(Child::window);
        nexus.pair().notice_clicked(7);     // a session it does not have: nothing to show, and nothing lost
        for (int i = 0; i < 20; ++i) nexus.turn();
        must(nexus.pid(Child::window) == window, "a click leaves the window well");
        nexus.pair().notice = {};
    }
    const auto server = nexus.pid(Child::server);
    const auto words = [&] {
        int n = 0;
        std::ifstream(nexus.state() / "words") >> n;
        return n;
    };
    // The AI's turn, asked for in the window.
    float x = 40;
    nexus.until([&] {
        nexus.click(x += 20, 16);
        for (int i = 0; i < 50; ++i) nexus.turn();
        nexus.type("go");
        nexus.key(kEnter);
        nexus.key(kEnter);      // the first may hold what was typed, and the second sends it
        for (int i = 0; i < 150 && words() == 0; ++i) nexus.turn();
        return words() > 0;
    }, "the AI's turn begins");

    const auto goes_on = [&](const std::string& what) {
        nexus.settled(what + ": a window shows again");
        must(nexus.pid(Child::server) == server, what + ": the server is the same process");
        const int said = words();
        nexus.until([&] { return words() > said + 5; }, what + ": the AI's turn goes on");
    };

    const int pace_from = words();
    int pace_high = pace_from;
    const auto pace_began = std::chrono::steady_clock::now();
    // Long enough that a short lucky burst is not the pace the hang is judged against.
    nexus.until([&] {
        const int n = words();
        if (n > pace_high) pace_high = n;
        return pace_high >= pace_from + 8 &&
               std::chrono::steady_clock::now() - pace_began >= std::chrono::seconds(2);
    }, "the AI's pace before a window hangs");
    const int pace_words = pace_high - pace_from;
    const auto pace_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - pace_began)
                             .count();

    auto window = nexus.pid(Child::window);
    require(::kill(static_cast<pid_t>(window), SIGSTOP) == 0, "the window hangs");
    const auto hang_began = std::chrono::steady_clock::now();
    std::vector<WordAt> said;
    const auto mark = [&] {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - hang_began)
                            .count();
        int n = words();
        if (!said.empty() && n < said.back().words) n = said.back().words;
        said.push_back(WordAt{n, ns});
    };
    mark();
    // Much is said to it meanwhile, and nobody waits for it to read that.
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 256; ++i) {
        ci::Message piece;
        piece.kind = ci::MessageKind::channel;
        piece.channel = {ci::ChannelOp::data, 258, "app.pair.sync.blob", {}, std::vector<std::uint8_t>(64u * 1024u, 0)};
        nexus.pair().from_server_for_test(std::move(piece));
    }
    const auto post_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - began)
                             .count();
    // The posts do not wait on the window (write_some_now returns at once). A busy machine still takes longer to
    // run the loop than a quiet one. A post that waited would sit for the write timeout, and 256 of those would
    // not finish inside this bound.
    must(post_ms < 5000, "what a window does not read holds nobody up: " + std::to_string(post_ms) + " ms");
    mark();
    nexus.until([&] {
        mark();
        return nexus.pid(Child::window) != window;
    }, "a window that hangs is given up", 12);
    const PaceVerdict pace = words_kept_pace(pace_words, pace_ns, said.data(), static_cast<int>(said.size()));
    must(pace.kept, pace_failure(pace));
    must(nexus.pair().last_failure().find("window") != std::string::npos, "it is the window that failed: " + nexus.pair().last_failure());
    goes_on("after a window that hung");

    window = nexus.pid(Child::window);
    std::ofstream(nexus.state() / "garble") << "now";
    nexus.until([&] { return nexus.pid(Child::window) != window; }, "a window that cannot be read is given up", 12);
    goes_on("after a window that could not be read");

    // The server is busy for longer than a write may take, and its window is still sending: a paste of files, say.
    require(::kill(static_cast<pid_t>(server), SIGSTOP) == 0, "the server is busy");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < until) {
        ci::Message piece;
        piece.kind = ci::MessageKind::channel;
        piece.channel = {ci::ChannelOp::data, 257, "app.pair.sync.cmd", {}, std::vector<std::uint8_t>(64u * 1024u, 0)};
        nexus.pair().from_window_for_test(std::move(piece));
        nexus.turn();
    }
    require(nexus.pid(Child::server) == server, "a busy server is not given up for what its window sends");
    require(::kill(static_cast<pid_t>(server), SIGCONT) == 0, "and it goes on");
    goes_on("after a flood beside a busy server");

    // Messages that say nothing cost the program room all the same.
    window = nexus.pid(Child::window);
    require(::kill(static_cast<pid_t>(server), SIGSTOP) == 0, "the server is busy again");
    int empty = 0;
    for (; empty < 1000000 && nexus.pid(Child::window) == window; ++empty) {
        ci::Message nothing;
        nothing.kind = ci::MessageKind::channel;
        nothing.channel = {ci::ChannelOp::data, 257, "app.pair.sync.cmd", {}, {0}};
        nexus.pair().from_window_for_test(std::move(nothing));
    }
    require(::kill(static_cast<pid_t>(server), SIGCONT) == 0, "and goes on");
    require(empty < 200000, "a window that sends them without end is given up in time");
    goes_on("after a flood of nothing");

    // It breaks its link and is gone at once: the next window is not made to wait for that link's rest.
    window = nexus.pid(Child::window);
    ci::Message junk;
    junk.kind = ci::MessageKind::channel;
    junk.channel = {ci::ChannelOp::data, 256, "app.pair.sync.state", {}, std::vector<std::uint8_t>(3000, 0xA5)};
    nexus.pair().from_window_for_test(std::move(junk));
    for (int i = 0; i < 20; ++i) nexus.turn();
    require(nexus.pid(Child::window) == window && ::kill(static_cast<pid_t>(window), SIGKILL) == 0, "the window ends");
    nexus.until([&] { return nexus.pid(Child::window) != window; }, "it is missed");
    goes_on("after a window that broke its link and ended");
    nexus.pair().quit_and_wait();
}

void run(const std::string& self, const std::string& root) {
    Program nexus(self, root);
    nexus.settled("the two come up");
    const auto server = nexus.pid(Child::server);
    auto window = nexus.pid(Child::window);

    // The AI's tab, once the window has it: what is typed before goes nowhere.
    float x = 40;
    nexus.until([&] {
        nexus.click(x += 20, 16);       // along the strip, from its first tab to the AI's
        for (int i = 0; i < 50; ++i) nexus.turn();      // a prompt takes text once its tab has been drawn
        nexus.type("a");
        for (int i = 0; i < 100 && nexus.draft().empty(); ++i) nexus.turn();
        return !nexus.draft().empty();
    }, "an AI's prompt takes what is typed");
    while (nexus.draft().size() > 1) nexus.key(kBackspace);
    const auto clear = [&] {
        for (int i = 0; i < 24; ++i) nexus.key(kBackspace);
    };
    const auto command = [&](const std::string& text) {
        clear();
        nexus.type(text);
        nexus.key(kEnter);
    };

    // 2. The restart is asked for in words, and what is typed right after it, while one window follows another, is kept.
    command("/restart window");
    nexus.type("kept ");
    nexus.until([&] { return nexus.pid(Child::window) != window && nexus.pid(Child::window) != 0; }, "another window");
    nexus.type("words");
    nexus.settled("the new window shows");
    nexus.drafts("kept words", "after the restart");
    // What shows is the new window's own: it changes as it is typed in.
    const auto before = nexus.pixels();
    nexus.type("~");
    nexus.until([&] { return nexus.pixels() != before; }, "the new window's frames show");
    nexus.key(kBackspace);
    nexus.drafts("kept words", "after a key and its undoing");
    nexus.until([&] { return nexus.life(Child::old) == Life::none; }, "the old window ends");
    require(nexus.pid(Child::server) == server, "the server is the same");
    must(nexus.pair().last_failure().empty(), "nothing failed on the way: " + nexus.pair().last_failure());
    window = nexus.pid(Child::window);

    // A restart asked for just before the pointer goes wild and nexus is told to quit the window keeps every key.
    nexus.pair().restart_window();
    nexus.until([&] { return nexus.pid(Child::window) != window; }, "a third window");
    nexus.type(" more");
    for (int i = 0; i < 400; ++i) nexus.move(static_cast<float>(i % 300), 200);
    nexus.pair().quit_window();
    nexus.pair().open_window();     // taken back, and asked again
    for (int i = 0; i < 20; ++i) nexus.turn();
    require(nexus.pair().keeper().goal() == ae::AppKeeper::Goal::run, "a quit that was taken back does not come");
    nexus.pair().quit_window();
    nexus.until([&] { return nexus.life(Child::window) == Life::none && nexus.life(Child::old) == Life::none; }, "the window ends");
    require(nexus.draft() == "kept words more", "typed between two windows, and kept");
    nexus.pair().open_window();
    nexus.settled("opened again");
    for (int i = 0; i < 5; ++i) nexus.key(kBackspace);
    nexus.drafts("kept words", "after five more keys");
    require(nexus.pid(Child::server) == server, "the server is still the same");
    window = nexus.pid(Child::window);

    // The program says nothing for longer than a message may take (a menu held open): the window is there after it.
    std::this_thread::sleep_for(std::chrono::milliseconds(6000));
    for (int i = 0; i < 50; ++i) nexus.turn();
    require(nexus.pid(Child::window) == window && nexus.life(Child::window) == Life::up, "a silence ends no window");

    // 3.
    nexus.break_next(true);
    nexus.pair().restart_window();
    require(nexus.life(Child::next) == Life::starting, "a restart begins");
    nexus.until([&] { return nexus.life(Child::next) == Life::none; }, "the broken window is given up");
    require(nexus.pid(Child::window) == window && nexus.life(Child::window) == Life::up, "the old window stays");
    require(!nexus.presenter().snapshot().rescue_active, "and shows");
    nexus.type("!");
    nexus.drafts("kept words!", "after a refused restart");
    nexus.break_next(false);

    // 4.
    require(::kill(static_cast<pid_t>(window), SIGKILL) == 0, "end the window");
    nexus.until([&] { return nexus.presenter().snapshot().rescue_active; }, "the rescue view shows");
    nexus.settled("the window comes back");
    require(nexus.pid(Child::window) != window && nexus.pid(Child::server) == server, "a new window, the same server");
    nexus.type("?");
    nexus.drafts("kept words!?", "after a lost window");

    // One that is lost with a secret's card open: what was typed for the card, read already or not, is in nobody's prompt.
    clear();
    nexus.drafts("", "the prompt is empty");    // or keys the window has not read yet would be lost with it
    window = nexus.pid(Child::window);
    nexus.turn([&] {
        nexus.pair().secret_input_for_test();
        require(::kill(static_cast<pid_t>(window), SIGKILL) == 0, "end the window under its card");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        for (const char* part : {"fake", "Half", "Value"}) nexus.put(part);
    });
    require(nexus.life(Child::window) != Life::up, "its loss is seen as it is given the first of them");
    nexus.type("fakeRest");
    nexus.settled("another window comes after the card's");
    require(nexus.pid(Child::window) != window, "another one");
    nexus.type("z");
    nexus.drafts("z", "nothing of the secret is in the prompt");
    nexus.key(kBackspace);
    nexus.type("kept words!?");
    nexus.drafts("kept words!?", "the words are typed again");

    window = nexus.pid(Child::window);
    require(::kill(static_cast<pid_t>(server), SIGKILL) == 0, "end the server");
    nexus.until([&] { return nexus.pid(Child::server) != server; }, "the lost server is seen");
    {
        // Another process has the store: the servers that follow cannot open it, and the person reads why. Once it is let
        // go the next one opens it.
        namespace store = nexus::app::store;
        const auto files = store::make_os_fs();
        std::unique_ptr<store::Store> held;
        nexus.until([&] {
            return store::Store::open(*files, (nexus.state() / "store").string(), store::OpenOptions{}, held).is_ok();
        }, "the store is taken before the next server has it");
        nexus.until([&] { return nexus.pair().last_failure().find("The server cannot open: ") == 0 &&
                                       nexus.pair().last_failure().find("locked by another writer") != std::string::npos; },
                    "the person is told why there is no server");
        require(nexus.presenter().snapshot().rescue_active, "in the rescue view");
        // Whatever windows come and go meanwhile, none has a server, and none puts its empty prompt over what is kept.
        must(nexus.draft() == "kept words!?", "the words are kept while there is no server: '" + nexus.draft() + "'");
        require(held->close().is_ok(), "the store is let go");
    }
    nexus.settled("both come back");
    must(nexus.draft() == "kept words!?", "and after it: '" + nexus.draft() + "'");
    require(nexus.pid(Child::server) != server && nexus.pid(Child::window) != window, "two new processes");
    const auto second = nexus.pid(Child::server);

    // 5. Both are new: a frame shows before the server has said which AIs there are, and until the AI's tab is there again
    // what is typed goes nowhere.
    nexus.until([&] {
        nexus.type("-");
        const auto taken = [&] { return nexus.draft().rfind("kept words!?-", 0) == 0; };
        for (int i = 0; i < 100 && !taken(); ++i) nexus.turn();
        return taken();
    }, "the AI's prompt takes what is typed again");
    command("/quit");
    // The window has only just come: an Enter before its composer is there is not pressed for him, so he presses it again.
    nexus.until([&, turns = 0]() mutable {
        if (nexus.life(Child::window) == Life::up && ++turns % 100 == 0) nexus.key(kEnter);
        return nexus.life(Child::window) == Life::none && nexus.life(Child::next) == Life::none; }, "the window ends");
    require(!nexus.there(), "the native window goes with it");
    require(!nexus.pair().window_ready(), "there is no window to show");
    for (int i = 0; i < 100; ++i) nexus.turn();
    require(nexus.life(Child::window) == Life::none, "no other window comes by itself");
    require(nexus.pid(Child::server) == second && nexus.life(Child::server) == Life::up, "the server goes on");
    require(nexus.draft().empty(), "the command is no draft");
    nexus.pair().open_window();
    require(nexus.there(), "the native window is back");
    nexus.settled("opened again");
    require(nexus.pair().window_ready(), "there is one again");
    nexus.type("last");
    nexus.drafts("last", "after opening again");

    // 6. The last keys are typed as nexus quits.
    nexus.type(" keys");
    const auto began = std::chrono::steady_clock::now();
    nexus.pair().quit_and_wait();
    const auto took = std::chrono::steady_clock::now() - began;
    require(nexus.pair().done(), "nexus has quit");
    require(took < std::chrono::seconds(9), "neither child had to be ended");
    must(nexus.draft() == "last keys", "the last keys are saved: '" + nexus.draft() + "'");
    // The store's one owner has let it go: another takes it at once.
    namespace store = nexus::app::store;
    const auto files = store::make_os_fs();
    std::unique_ptr<store::Store> again;
    const auto opened = store::Store::open(*files, (nexus.state() / "store").string(), store::OpenOptions{}, again);
    must(opened.is_ok(), "the store was left closed: " + opened.message());
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "--broken") return 3;
    if (mode == "--server" || mode == "--window") {
        if (argc < 4) return 2;
        const bool handover = argc > 4 && std::string(argv[4]) == ae::kHandoverArgument;
        return child(mode == "--server" ? ci::Side::server : ci::Side::window, argv[2], argv[3], handover);
    }
    try {
        require(argc == 2, "expected the source root");
        std::string self;
        require(cp::self_path(self).ok(), "find this program");
        const std::string root = std::filesystem::absolute(argv[1]).lexically_normal().string();
        show_a_wait_is_red();
        run(self, root);
        hurt(self, root);
        std::cout << "application pair passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
