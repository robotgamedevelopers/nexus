#include <fcntl.h>
#include "app/sync/prompt_outbox.h"
#include "app/window_prax/prax_painter.h"
#include "app/tests/desktop_test_harness.h"
#include "app/drivers/json.h"
#include "app/drivers/session_record.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <random>
#include <algorithm>
#include <csignal>
#include <thread>
#include <poll.h>
#include <unistd.h>

#include "day_protocol.h"
#if __has_include("app/engine/import_hold.h")
#include "app/engine/import_hold.h"
#endif
#include "app/sync/session_info.h"
#include "day_config.h"
#include "day_children.h"
#include "day_actions.h"
#include "day_window.h"

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
using S = std::string;
using Lines = std::vector<S>;
#if __has_include("app/engine/prompt_file.h")
const std::vector<std::uint8_t> kRed = {137, 80,  78,  71,  13,  10, 26,  10,  0,   0,   0,  13,  73, 72,  68,  82, 0,  0,  0,
                                        8,   0,   0,   0,   8,   8,  2,   0,   0,   0,   75, 109, 41, 220, 0,   0,  0,  18, 73,
                                        68,  65,  84,  120, 156, 99, 248, 207, 192, 128, 21, 97,  23, 29,  180, 18, 0,  40, 255,
                                        63,  193, 110, 236, 223, 97, 0,   0,   0,   0,   73, 69,  78, 68,  174, 66, 96, 130};
#endif
static S binary;
static fs::path state;
static const Lines seats{"claude", "codex", "antigravity", "grok", "muse"};
static fs::path flag(const S &seat, const S &cmd) { return state / (seat + "." + cmd); }
static S contents(const fs::path &f) {
    std::ifstream in(f);
    std::ostringstream buf;
    buf << in.rdbuf();
    return buf.str();
}
static void touch(const S &seat, const S &cmd) { std::ofstream out(flag(seat, cmd)); }
static void emit(const Lines &lines) {
    for (auto &l : lines)
        std::cout << l << '\n';
    std::cout.flush();
}
static int driver(const S &seat) {
    DayMock mock;
    mock.seat = seat;
    mock.turns = fs::exists(flag(seat, "io")) ? static_cast<unsigned>(getpid()) : 0U;
    S carry;
    std::ofstream log(flag(seat, "io"), std::ios::app);
    log << "SPAWN " << getpid() << std::endl;
    // Hold only the replacement's first line until the update has asked.
    for (unsigned n = 0; n < 5000 && fs::exists(flag(seat, "booting")); ++n)
        usleep(1000);
    for (;;) {
        if (fs::remove(flag(seat, "kill"))) {
            log << "KILLED " << getpid() << std::endl;
            std::raise(SIGKILL);
        }
        if (fs::remove(flag(seat, "startchild")))
            emit(day_child(seat, false));
        if (fs::remove(flag(seat, "endchild")))
            emit(day_child(seat, true));
        if (fs::remove(flag(seat, "finish"))) {
            mock.hold = false;
            emit(mock.finish());
        }
        pollfd p{STDIN_FILENO, POLLIN, 0};
        if (::poll(&p, 1, 5) <= 0)
            continue;
        char buf[8192];
        const auto n = ::read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0)
            break;
        carry.append(buf, static_cast<size_t>(n));
        for (;;) {
            auto pos = carry.find('\n');
            if (pos == S::npos)
                break;
            auto line = carry.substr(0, pos);
            carry.erase(0, pos + 1);
            mock.hold = fs::exists(flag(seat, "hold"));
            mock.login_needed = fs::exists(flag(seat, "signin"));
            auto replies = mock.write(line);
            if (seat == "grok" && replies.size() == 4 && line.find("_x.ai/interject") != S::npos)
                touch(seat, "late");
            log << "TURN " << mock.turns << " STEER " << mock.steers << " RESP " << replies.size() << " " << line << std::endl;
            emit(replies);
        }
    }
    return 0;
}
// The same Busy result that a full transport queue reports to ServerSync.
struct DayLink final : sync::ChannelTransport {
    sync::ChannelTransport &next;
    explicit DayLink(sync::ChannelTransport &transport) : next(transport) {}
    bool full = false;
    unsigned refused = 0;
    sync::Status send(const S &c, const void *p, size_t n) override {
        if (full) {
            ++refused;
            return sync::Status::make(sync::Code::Busy, "tx queue full");
        }
        return next.send(c, p, n);
    }
    sync::Status receive(const S &c, void *p, size_t n, size_t &got) override { return next.receive(c, p, n, got); }
    std::uint64_t connection_id() const override { return next.connection_id(); }
    void drop_link(const S &why) override { next.drop_link(why); }
};
struct Host final : drivers::ProcessHost {
    std::unique_ptr<drivers::ProcessHost> os = drivers::make_os_process_host();
    drivers::Status spawn(const drivers::HarnessLaunchSpec &spec, const std::vector<int> &,
                          std::unique_ptr<drivers::ProcessHandle> &out) override {
        S name = day_seat(spec);
        require(std::find(seats.begin(), seats.end(), name) != seats.end(), "unknown mock seat");
        drivers::HarnessLaunchSpec stub;
        stub.argv = {binary, "--mock", state.string(), name};
        stub.cwd = state.string();
        auto r = os->spawn(stub, {}, out);
        std::cerr << "spawn " << name << " pid " << (out ? out->pid() : 0) << std::endl;
        return r;
    }
    void reap_at_close() override { os->reap_at_close(); }
};
static size_t copies(const S &hay, const S &val) {
    size_t n = 0;
    for (size_t i = 0; (i = hay.find(val, i)) != S::npos; i += val.size())
        ++n;
    return n;
}
static int simulate(const S &repo, unsigned seed, bool after) {
    if (after) {
        for (const auto &seat : seats)
            fs::remove(flag(seat, "hold"));
    }
    Host host;
    bus::ManualClock clock;
    auto base = 1700000000000ULL;
    clock.set(base + (after ? 420000ULL : 0ULL));
    engine::EngineConfig cfg;
    cfg.state_dir = state.string();
    cfg.game_dir = repo;
    cfg.composer_checkpoint_path = (state / "composer.bin").string();
    cfg.roster_selection_path = (state / "selection.bin").string();
    cfg.day1_bridge_nova_clis = false;
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7cc";
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.local_roster_window = true;
    day_options(cfg);
    engine::UnifiedServerEngine server(cfg);
    auto status = server.open(after);
    if (!status.ok())
        throw std::runtime_error("open " + status.what);
    auto win = std::make_unique<Desktop>(server, cfg);
    auto reopen = [&]() {
        win.reset();
        win = std::make_unique<Desktop>(server, cfg);
    };
    auto advance = [&](unsigned ms) {
        clock.advance(ms);
        (void)server.tick_bus();
        (void)server.drain_async_completions();
        win->pump(2);
    };
    auto id = [&](const S &seat) { return day_id(*win, seat); };
    auto snap = [&](const S &seat) { return server.drivers().session(std::to_string(id(seat))); };
    auto view = [&](const S &seat) { return day_view(*win, id(seat)); };
    auto io = [&](const S &seat) { return contents(flag(seat, "io")); };
    auto writes = [&](const S &seat, const S &token) {
        std::istringstream stream(io(seat));
        S line;
        size_t count = 0;
        while (std::getline(stream, line))
            if (line.find(token) != S::npos)
                ++count;
        return count;
    };
    auto idle = [&](const S &seat) {
        auto *s = snap(seat);
        return s && !s->open_turn && s->queue.empty();
    };
    auto show = [&](const S &seat) {
        auto *s = snap(seat);
        auto v = view(seat);
        for (char &c : v)
            if (c == '\n' || c == '\r')
                c = '|';
        std::cerr << "STATE " << seat << " sid=" << id(seat) << " alive=" << (s && s->driver_alive)
                  << " open=" << (s ? s->open_turn : 0) << " queue=" << (s ? s->queue.size() : 0)
                  << " child=" << (s ? s->child_count : 0) << " err=" << (s ? s->last_error_message : "")
                  << " view=" << v.substr(v.size() > 420 ? v.size() - 420 : 0) << std::endl;
    };
    unsigned errors = 0;
    auto check = [&](const S &seat, const S &label, auto pred) {
        auto start = std::chrono::steady_clock::now();
        while (!pred() && std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
            (void)server.tick_bus();
            (void)server.drain_async_completions();
            win->pump(1);
            usleep(1000);
        }
        bool ok = pred();
        std::cerr << (ok ? "PASS " : "FAIL ") << label << " " << seat << " t=" << (clock.now_ms() - base) << std::endl;
        if (!ok) {
            ++errors;
            show(seat);
        }
        return ok;
    };
    auto send = [&](const S &seat, const S &text) {
        std::cerr << "SEND " << seat << " " << text << std::endl;
        day_submit(*win, seat, text);
    };
    auto prompt = [&](const S &seat, const S &text) {
        auto prev = copies(view(seat), "REPLY_");
        send(seat, text);
        return check(seat, "prompt_" + text,
                     [&] { return idle(seat) && copies(view(seat), text) == 1 && copies(view(seat), "REPLY_") > prev; });
    };
    auto hold = [&](const S &seat, const S &text) {
        // Antigravity starts its steer-settling interval at the first reply.
        // Observe it before the caller advances the simulated clock. Seeing
        // the input in the mock log alone says nothing about that interval.
        const auto replies = copies(view(seat), "REPLY_");
        touch(seat, "hold");
        send(seat, text);
        return check(seat, "open_" + text, [&] {
            auto s = snap(seat);
            return s && s->open_turn && io(seat).find(text) != S::npos &&
                   (seat != "antigravity" || copies(view(seat), "REPLY_") > replies);
        });
    };
    auto finish = [&](const S &seat) {
        fs::remove(flag(seat, "hold"));
        touch(seat, "finish");
        check(seat, "finish", [&] { return idle(seat); });
    };
    Lines order = seats;
    std::mt19937 rng(seed);
    std::shuffle(order.begin(), order.end(), rng);
    if (seed >= 1 && seed <= 5) {
        order = seats;
        std::rotate(order.begin(), order.begin() + seed - 1, order.end());
    }
    auto a = order[0], b = order[1], c = order[2], d = order[3], e = order[4];
    for (const auto &seat : order)
        std::cerr << "TAB " << seat << " " << id(seat) << std::endl;
    auto start_key = [&](const S &seat) { return "HELLO_" + std::to_string(seed) + "_" + seat + "_END"; };
    const S suffix = "_" + std::to_string(seed) + "_END";
    const S cut = "CUT" + suffix;
    // Roles rotate independently of the protocol used by each seat.
    if (!after) {
        for (auto &seat : order) {
            prompt(seat, start_key(seat));
            advance(10000);
        }
        if (errors) {
            for (const auto &seat : order)
                show(seat);
            return 3;
        }
        hold(a, "COLLAB" + suffix);
        advance(600);
        const auto active = snap(a)->open_turn;
        const S steer = "GUIDE" + suffix;
        day_mail(server, "ai-" + b, "ai-" + a, steer);
        advance(1200);
        check(a, "peer_steer", [&] {
            return writes(a, steer) == 1 && active && snap(a)->open_turn == active && io(a).find("STEER 1 ") != S::npos;
        });
        std::cerr << "STEER " << day_mail_status(server, steer) << std::endl;
        finish(a);
        check(a, "steer_receipt", [&] { return day_mail_status(server, steer).find("DELIVERED") != S::npos; });
        const S hand = "TYPE" + suffix;
        const S now = "NOW" + suffix;
        hold(c, "WORK" + suffix);
        const auto original = snap(c)->open_turn;
        {
            namespace ci = nexus::core::interface;
            auto type = [&](const S &text) {
                ci::Input t;
                t.kind = ci::InputKind::text;
                t.text = text;
                win->window().route_input(t);
            };
            auto enter = [&](bool command) {
                ci::Input key;
                key.kind = ci::InputKind::key_down;
                key.key_sym = 13;
                if (command)
                    key.modifiers = ci::mod::alt;
                win->window().route_input(key);
                require(win->window().flush_composer_checkpoint_for_test().ok(), "flush steer");
                win->pump(2);
            };
            type(hand);
            enter(false);
            check(c, "held", [&] { return win->shell().draft_for_session(id(c)).held_text == hand && !writes(c, hand); });
            type(now);
            enter(true);
            check(c, "person_steer", [&] {
                return writes(c, hand) == 1 && writes(c, now) == 1 &&
                       (c == "claude" ? snap(c)->open_turn == original : snap(c)->open_turn > original) &&
                       io(c).find(hand + "\\n\\n" + now) != S::npos;
            });
        }
        finish(c);
        check(c, "person_visible", [&] { return copies(view(c), hand) == 1 && copies(view(c), now) == 1; });
        advance(20000);
        hold("claude", "DELEGATE" + suffix);
        touch("claude", "startchild");
        check("claude", "child_visible", [&] {
            auto *x = win->shell().agents_for_session(id("claude"));
            return x && x->child_count == 1 && snap("claude")->child_count == 1;
        });
        touch("claude", "endchild");
        check("claude", "child_done", [&] {
            auto *x = win->shell().agents_for_session(id("claude"));
            return !snap("claude")->child_count && (!x || !x->child_count);
        });
        finish("claude");
        advance(65000);
        const S mail = "MAIL" + suffix;
        win->shell().set_hide_mode(false);
        day_mail(server, "ai-" + a, "ai-" + b, mail);
        advance(2000);
        check(b, "mail", [&] { return idle(b) && writes(b, mail) == 1 && view(b).find(mail) != S::npos; });
        std::cerr << "RECEIPT " << day_mail_status(server, mail) << std::endl;
        const S wake = "WAKE" + suffix;
        day_timer(server, id(c), wake);
        advance(500);
        check(c, "timer_not_early", [&] { return !writes(c, wake); });
        advance(1500);
        check(c, "timer", [&] { return idle(c) && writes(c, wake) == 1; });
        advance(30000);
        hold(b, "HALT" + suffix);
        send(b, "/stop");
        advance(1000);
        fs::remove(flag(b, "hold"));
        check(b, "stop", [&] { return idle(b) && win->transcript(id(b)) && win->transcript(id(b))->streaming_text().empty(); });
        advance(12000);
        check(b, "stop_holds", [&] {
            return idle(b) && server.bus().stopped("ai-" + b) &&
                   win->shell().cursor_for_session(id(b)).state().look == sync::CursorLook::Grey;
        });
        const auto later = "WAITING" + suffix;
        day_mail(server, "ai-" + a, "ai-" + b, later);
        advance(2000);
        check(b, "stopped_mail",
              [&] { return writes(b, later) == 0 && day_mail_status(server, later).find("QUEUED") != S::npos; });
        // Keep the reply open while the bus releases the waiting message. Otherwise
        // an instant mock completion races the steer, which the driver can refuse
        // and retry as a prompt. A refused attempt is not a second delivery.
        const S resume = "RESUME" + suffix;
        const auto replies = copies(view(b), "REPLY_");
        hold(b, resume);
        advance(1800);
        check(b, "release_mail",
              [&] { return writes(b, later) == 1 && day_mail_status(server, later).find("DELIVERED") != S::npos; });
        finish(b);
        check(b, "resumed", [&] {
            return idle(b) && copies(view(b), resume) == 1 && copies(view(b), "REPLY_") > replies &&
                   copies(view(b), later) == 1 && writes(b, resume) == 1;
        });
        advance(25000);
        auto prior = server.drivers().driver_pid(std::to_string(id(c)));
        send(c, "/restart");
        advance(1500);
        check(c, "restart", [&] {
            auto pid = server.drivers().driver_pid(std::to_string(id(c)));
            return pid > 0 && pid != prior && idle(c) && snap(c)->await_person &&
                   view(c).find("ready for your next prompt") != S::npos;
        });
        prompt(c, "RESTARTED" + suffix);
        advance(30000);
        auto oldid = id(d);
        send(d, "/clear");
        advance(1000);
        check(d, "clear", [&] { return oldid == id(d) && idle(d) && !copies(view(d), start_key(d)); });
        prompt(d, "CLEARED" + suffix);
        advance(30000);
        const S link = "LINK" + suffix;
        win->select(win->tab("ai-" + e));
        touch(e, "hold");
        const auto before = win->window_sync()->acked_command_watermark();
        require(!win->window_sync()->pending_command_count(), "earlier commands settled");
        day_submit(*win, e, link, false);
        win->render_once();
        // Only pump the server. The window cannot consume the queued ACK.
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            server.pump_sync();
            (void)server.tick_bus();
            (void)server.drain_async_completions();
            if (writes(e, link) == 1 && snap(e)->open_turn)
                break;
            usleep(1000);
        } while (std::chrono::steady_clock::now() < deadline);
        require(writes(e, link) == 1 && snap(e)->open_turn, "original LINK dispatched before disconnect");
        require(win->window_sync()->pending_command_count() == 1 && win->window_sync()->acked_command_watermark() == before,
                "LINK ack still pending");
        std::cerr << "PASS ack_in_flight " << e << " t=" << (clock.now_ms() - base) << std::endl;
        win->link().drop_channel_queues(sync::kChannelCmd);
        win->link().drop_channel_queues(sync::kChannelState);
        server.stop_sync_channel();
        sync::ServerOptions options;
        options.expose_kind = engine::local_window_record_kind;
        require(server.start_sync_channel(win->link().server_side(), std::move(options)).ok(), "server reconnect");
        win->window_sync()->on_link_reconnected();
        check(e, "reconnect", [&] {
            return win->window_sync()->ready() && copies(view(e), link) == 1 && !win->window_sync()->pending_command_count() &&
                   win->window_sync()->acked_command_watermark() == before + 1 &&
                   win->shell().draft_for_session(id(e)).text.empty() && writes(e, link) == 1;
        });
        auto visible = [&]() -> S {
            auto txt = view(e);
            auto at = txt.rfind(link);
            return at == S::npos ? S{} : txt.substr(at + link.size());
        };
        auto streaming = [&] { return snap(e)->open_turn && visible().find("is in progress") != S::npos; };
        check(e, "live_reply", streaming);
        S fragment = visible();
        win.reset();
        clock.advance(2000);
        (void)server.tick_bus();
        (void)server.drain_async_completions();
        win = std::make_unique<Desktop>(server, cfg);
        win->select(win->tab("ai-" + e));
        check(e, "mid_reply_window", [&] { return streaming() && visible() == fragment && writes(e, link) == 1; });
        finish(e);
        reopen();
        check(e, "new_window", [&] { return copies(view(e), link) == 1 && writes(e, link) == 1; });
        advance(40000);
        hold(d, "CRASH" + suffix);
        auto victim = server.drivers().driver_pid(std::to_string(id(d)));
        require(victim > 0, "live driver before kill");
        advance(120);
        fs::remove(flag(d, "hold"));
        touch(d, "kill");
        check(d, "driver_died",
              [&] { return !snap(d)->driver_alive && io(d).find("KILLED " + std::to_string(victim)) != S::npos; });
        advance(8000);
        check(d, "driver_recovered",
              [&] { return snap(d)->driver_alive && idle(d) && server.drivers().driver_pid(std::to_string(id(d))) != victim; });
        prompt(d, "BACK" + suffix);
        advance(30000);
        hold(e, cut);
        check(e, "visible_before_kill", [&] { return copies(view(e), cut) == 1; });
        win->select(win->tab("ai-" + a));
        {
            namespace ci = nexus::core::interface;
            ci::Input t;
            t.kind = ci::InputKind::text;
            t.text = "DRAFT" + suffix;
            win->window().route_input(t);
            require(win->window().flush_composer_checkpoint_for_test().ok(), "checkpoint draft");
        }
        for (auto &seat : order) {
            write_fixture(flag(seat, "sid"), std::to_string(id(seat)));
            show(seat);
        }
        write_fixture(state / "errors", std::to_string(errors));
        write_fixture(state / "seq", std::to_string(server.store().seq()));
        std::cerr << "ROLES " << a << " " << b << " " << c << " " << d << " " << e << std::endl;
        std::cerr << "COLD_KILL " << seed << " " << server.store().seq() << std::endl;
        // Leave the reply blocked until this process is dead.
        std::raise(SIGKILL);
        return 101;
    }
    errors = static_cast<unsigned>(std::stoul(contents(state / "errors")));
    require(server.store().seq() >= std::stoull(contents(state / "seq")), "durable sequence went backwards");
    advance(10000);
    for (const auto &seat : order) {
        check(seat, "cold_session", [&] {
            return std::to_string(id(seat)) == contents(flag(seat, "sid")) &&
                   copies(view(seat), start_key(seat)) == (seat == d ? 0U : 1U);
        });
        show(seat);
    }
    check(a, "draft_recovered",
          [&] { return win->shell().draft_for_session(id(a)).text == "DRAFT" + suffix && !writes(a, "DRAFT" + suffix); });
    win->select(win->tab("ai-" + a));
    if (!win->shell().draft_for_session(id(a)).text.empty()) {
        namespace ci = nexus::core::interface;
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(win->window(), enter);
        check(a, "draft_sent_once",
              [&] { return idle(a) && writes(a, "DRAFT" + suffix) == 1 && copies(view(a), "DRAFT" + suffix) == 1; });
    }
    check(e, "cut_prompt_once", [&] { return copies(view(e), cut) == 1 && writes(e, cut) == 1; });
    check(e, "continued", [&] { return idle(e) && writes(e, "Please continue") == 1; });
    advance(25000);
    for (const auto &seat : order) {
        prompt(seat, "FINAL_" + seat + suffix);
        advance(25000);
    }
    reopen();
    advance(20000);
    for (const auto &seat : order) {
        S last = "FINAL_" + seat + suffix;
        check(seat, "settled", [&] {
            return idle(seat) && copies(view(seat), last) == 1 && writes(seat, last) == 1 && win->transcript(id(seat)) &&
                   win->transcript(id(seat))->streaming_text().empty() &&
                   (!(seat == e) || (writes(e, cut) == 1 && writes(e, "Please continue") == 1));
        });
        win->select(win->tab("ai-" + seat));
        win->verify_render_clean();
    }
    check(a, "final_draft_steer", [&] {
        return writes(a, "GUIDE" + suffix) == 1 && writes(a, "DRAFT" + suffix) == 1 && copies(view(a), "DRAFT" + suffix) == 1;
    });
    check(b, "final_mail", [&] { return writes(b, "MAIL" + suffix) == 1 && writes(b, "WAITING" + suffix) == 1; });
    check(c, "final_person_timer",
          [&] { return writes(c, "WAKE" + suffix) == 1 && writes(c, "TYPE" + suffix) == 1 && writes(c, "NOW" + suffix) == 1; });
    check(d, "final_comeback", [&] { return writes(d, "BACK" + suffix) == 1 && copies(view(d), "BACK" + suffix) == 1; });
    check(e, "final_ack_cut", [&] {
        return writes(e, "Please continue") == 1 && writes(e, "LINK" + suffix) == 1 && copies(view(e), "LINK" + suffix) == 1;
    });
    // Backpressure after a command is accepted, then normal drain without a link drop.
    {
        DayLink slow(win->link().server_side());
        server.stop_sync_channel();
        sync::ServerOptions opt;
        opt.expose_kind = engine::local_window_record_kind;
        require(server.start_sync_channel(slow, std::move(opt)).ok(), "start slow channel");
        win->window_sync()->on_link_reconnected();
        win->pump();
        win->select(win->tab("ai-" + a));
        const auto before = win->window_sync()->acked_command_watermark();
        const S queue = "PRESSURE" + suffix;
        slow.full = true;
        day_submit(*win, a, queue, false);
        check(a, "full_link",
              [&] { return slow.refused > 0 && writes(a, queue) == 1 && win->window_sync()->pending_command_count() == 1; });
        for (int i = 0; i < 5; ++i)
            advance(200);
        slow.full = false;
        check(a, "drained_link", [&] {
            return idle(a) && writes(a, queue) == 1 && copies(view(a), queue) == 1 &&
                   win->window_sync()->acked_command_watermark() == before + 1 && !win->window_sync()->pending_command_count();
        });
        server.stop_sync_channel();
        reopen();
    }
    // A synthetic provider asks to sign in again on /restart.
    touch("grok", "signin");
    send("grok", "/restart");
    advance(500);
    check("grok", "login_held",
          [&] { return snap("grok")->sign_in_held && server.drivers().account_signed_out("grok-fixture"); });
    check("grok", "login_visible", [&] { return view("grok").find("Authentication required") != S::npos; });
    const S delayed = "SIGNEDOUT" + suffix;
    day_mail(server, "ai-claude", "ai-grok", delayed);
    advance(2000);
    check("grok", "login_mail_waits",
          [&] { return !writes("grok", delayed) && day_mail_status(server, delayed).find("QUEUED") != S::npos; });
    fs::remove(flag("grok", "signin"));
    (void)server.drivers().clear_account_sign_in_hold("grok-fixture", clock.now_ms());
    advance(1500);
    check("grok", "signed_in",
          [&] { return !snap("grok")->sign_in_held && !server.drivers().account_signed_out("grok-fixture"); });
    // Count late interjections for this login only. Another turn earlier in
    // the same conversation can already have answered one.
    fs::remove(flag("grok", "late"));
    const auto previous_late = copies(view("grok"), "Late mail answered.");
    if (seed % 2) {
        hold("grok", "RETURN" + suffix);
        check("grok", "return_steer", [&] { return writes("grok", delayed) == 1; });
        finish("grok");
    } else
        prompt("grok", "RETURN" + suffix);
    advance(3000);
    check("grok", "released_mail", [&] {
        return idle("grok") && writes("grok", delayed) == 1 && day_mail_status(server, delayed).find("DELIVERED") != S::npos;
    });
    check("grok", "login_result", [&] {
        const bool late = fs::exists(flag("grok", "late"));
        return copies(view("grok"), "RETURN" + suffix) == 1 &&
               copies(view("grok"), "Late mail answered.") == previous_late + (late ? 1U : 0U);
    });
    std::map<S, size_t> prior;
    for (auto &seat : order)
        prior[seat] = copies(view(seat), "REPLY_");
    auto since = clock.now_ms();
    for (int minute = 0; minute < 120; ++minute) {
        clock.advance(60000);
        (void)server.tick_bus();
        (void)server.drain_async_completions();
        if (minute % 10 == 9)
            win->pump(1);
    }
    win->pump();
    require(clock.now_ms() - since == 7200000, "two hours idle");
    for (auto &seat : order)
        check(seat, "quiet", [&] { return idle(seat) && copies(view(seat), "REPLY_") == prior[seat]; });
    prompt(b, "AWAKE" + suffix);

    // First hour on a rendered desktop, followed by another morning.
    cfg.window_painter = window_prax::make_prax_painter();
    reopen();
    namespace keys = nexus::core::interface;
    auto input = [&](keys::InputKind kind, S text) {
        keys::Input key;
        key.kind = kind;
        key.text = text;
        win->window().route_input(key);
    };
    auto deliver = [&] {
        keys::Input enter;
        enter.kind = keys::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(win->window(), enter);
    };
    auto raw = [&](S seat, S text) {
        win->select(win->tab("ai-" + seat));
        input(keys::InputKind::text, text);
        deliver();
        win->pump(2);
    };
    auto cs = id("claude");
    auto goal = [&] {
        auto g = sync::read_replicated_session_goal(*win->window_sync(), cs);
        return g ? g->goal : S{};
    };
#if __has_include("app/engine/prompt_file.h")
    keys::Input enter;
    enter.kind = keys::InputKind::key_down;
    enter.key_sym = 13;
    win->select(win->tab("ai-codex"));
    require(win->shell().select_tab(win->tab("ai-claude").tab_id, 0).is_ok(), "change to Claude");
    const S early = "EARLY" + suffix;
    input(keys::InputKind::text, early);
    win->window().route_input(enter);
    win->pump();
    check("claude", "early_before_draw",
          [&] { return !writes("claude", early) && win->shell().draft_for_session(cs).text == early; });
    deliver();
    check("claude", "early_sent", [&] { return writes("claude", early) == 1 && idle("claude"); });
    const S png = "screenshot.png", file = "minutes.txt";
    const auto project = fs::path(snap("claude")->config.project_dir);
    auto attachment = [&](bool drop, bool image = false) {
        const S name = image ? "pasted-image.png" : drop ? file : png;
        const S path = (state / name).string();
        const S words = (image ? "CLIP" : drop ? "DROP" : "PASTE") + suffix;
        const S data = drop ? "Notes " + words : S(kRed.begin(), kRed.end());
        write_fixture(path, data);
        keys::Input in;
        in.kind = drop ? keys::InputKind::drop : keys::InputKind::paste;
        if (image) {
            int fd = ::open(path.c_str(), O_RDONLY);
            require(fd >= 0, "read synthetic clipboard");
            in.image_bytes = data.size();
            namespace cp = nexus::core::platform;
            win->window().take_clipboard(in, cp::Handle(static_cast<cp::native_handle>(fd)));
        } else {
            in.files = {path};
            in.text = path;
            win->window().route_input(in);
        }
        win->window().finish_prompt_files({});
        win->pump(2);
        check("claude", "attach_" + name, [&] {
            auto &images = win->shell().draft_for_session(cs).quoted_images;
            return images.size() == 1 && window::ready_image(images[0]);
        });
        input(keys::InputKind::text, words);
        deliver();
        check("claude", "send_" + name, [&] {
            return idle("claude") && writes("claude", words) == 1 && io("claude").find("/" + name) != S::npos &&
                   (drop || io("claude").find("iVBORw0KGgo") != S::npos);
        });
        unsigned found = 0;
        if (fs::is_directory(project / "incoming"))
            for (auto &f : fs::directory_iterator(project / "incoming"))
                if (fs::is_regular_file(f.path() / name) && contents(f.path() / name) == data)
                    ++found;
        check("claude", "bytes_" + name, [&] { return found == 1; });
    };
    attachment(false);
    attachment(true);
    attachment(false, true);
#endif
    hold("claude", "ACTIVE" + suffix);
    auto turn = snap("claude")->open_turn;
    raw("claude", "/model sonnet high");
    check("claude", "model_mid",
          [&] { return turn && snap("claude")->open_turn == turn && snap("claude")->config.model.find("sonnet") != S::npos; });
    raw("claude", "/effort low");
    check("claude", "effort_mid", [&] { return snap("claude")->open_turn == turn && snap("claude")->config.effort == "low"; });
    finish("claude");
    prompt("claude", "CONFIGURED" + suffix);
    const S target = "Finish notes" + suffix;
    raw("claude", "/goal " + target);
    check("claude", "goal_visible",
          [&] { return idle("claude") && goal() == target && writes("claude", "/goal " + target) == 1; });
    raw("claude", "/stop");
    advance(1000);
    check("claude", "goal_stopped", [&] { return idle("claude") && goal().empty() && server.bus().stopped("ai-claude"); });
    prompt("claude", "AFTERGOAL" + suffix);
    const auto old = id("codex");
    const S home = snap("codex")->config.account_home;
    raw("codex", "/account altcodex");
    advance(1000);
    check("codex", "switch_answer", [&] {
        return id("codex") == old &&
               (snap("codex")->config.account == "altcodex" || view("codex").find("altcodex needs one of its own") != S::npos);
    });
    const auto chosen = snap("codex")->config.account;
#ifdef DAY_ACCOUNT_HOMES
    check("codex", "switched_to_altcodex", [&] { return chosen == "altcodex"; });
#else
    // Before account homes, a second Codex login must be refused rather than sharing a home.
    check("codex", "single_codex_login",
          [&] { return chosen == "codex-fixture" && view("codex").find("altcodex needs one of its own") != S::npos; });
#endif
    const auto next = snap("codex")->config.account_home;
    std::cerr << "ACCOUNT home_changed=" << (home != next) << " switched=" << snap("codex")->config.account << std::endl;
    if (win->shell().draft_for_session(old).text.empty())
        prompt("codex", "SECOND" + suffix);
    check("codex", "home_consistent",
          [&] { return !next.empty() && ((home != next) == (chosen == "altcodex")) && writes("codex", "SECOND" + suffix) == 1; });
    reopen();
    advance(1000);
    check("codex", "window_restart", [&] {
        return id("codex") == old && snap("codex")->config.account == chosen && copies(view("codex"), "SECOND" + suffix) == 1;
    });
    raw("claude", "/account altclaude");
    advance(1500);
    check("claude", "switch_claude",
          [&] { return id("claude") == cs && snap("claude")->config.account == "altclaude" && idle("claude"); });
    prompt("claude", "NEWACCT" + suffix);
    const S overdue = "OVERDUE" + suffix;
    day_timer(server, id("claude"), overdue);
    advance(2 * 3600000);
    check("claude", "overdue_once", [&] { return writes("claude", overdue) == 1 && idle("claude"); });
    win->select(win->tab("ai-claude"));
    win->pump();
    input(keys::InputKind::text, "NIGHT" + suffix);
    require(win->window().flush_composer_checkpoint_for_test().ok(), "checkpoint night draft");
    win.reset();
    server.stop();
    clock.advance(8 * 3600000ULL);
    S expectedDraft = "NIGHT" + suffix;
#if __has_include("app/engine/prompt_file.h")
    expectedDraft += " next morning";
    {
        sync::MemoryChannelPair channel;
        engine::UnifiedWindowEngine pre(cfg);
        require(pre.open(&channel.window_side(), false).ok(), "morning window before roster");
        keys::Input text;
        text.kind = keys::InputKind::text;
        text.text = " next morning";
        pre.route_input(text);
        pre.route_input(enter);
        require(pre.flush_composer_checkpoint_for_test().ok(), "save unseen words");
    }
#endif
    require(server.open().ok(), "restart the engine after quit");
#if __has_include("app/engine/prompt_file.h")
    auto fresh = cfg;
    fresh.roster_selection_path = (state / "none-selected.bin").string();
    fresh.composer_checkpoint_path = (state / "fresh.bin").string();
    const S entered = "FIRST" + suffix;
    {
        sync::MemoryChannelPair channel;
        sync::ServerOptions opts;
        opts.expose_kind = engine::local_window_record_kind;
        require(server.start_sync_channel(channel.server_side(), std::move(opts)).ok(), "fresh server channel");
        engine::UnifiedWindowEngine pre(fresh);
        require(pre.open(&channel.window_side(), false).ok(), "first window before roster");
        std::vector<std::uint8_t> surface;
        auto draw = [&](unsigned i) {
            require(pre.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", i, 640, 360, surface,
                                            1.0f, nullptr, true)
                        .ok(),
                    "fresh surface");
        };
        draw(1);
        require(!pre.window_sync()->ready(), "roster delayed");
        keys::Input text;
        text.kind = keys::InputKind::text;
        text.text = entered;
        pre.route_input(text);
        require(pre.flush_composer_checkpoint_for_test().ok(), "flush early text");
        bool present = false;
        for (const auto &d : pre.shell().composer_drafts())
            present |= d.second.text == entered;
        std::cerr << "UNSELECTED before_roster=" << present << std::endl;
        for (unsigned i = 2; i < 12; ++i) {
            server.pump_sync();
            draw(i);
        }
        require(pre.window_sync()->ready(), "fresh sync reached");
        bool kept = false;
        for (const auto &d : pre.shell().composer_drafts())
            kept |= d.second.text == entered;
        if (!kept) {
            ++errors;
            std::cerr << "FAIL early_no_selection: text vanished when the roster arrived" << std::endl;
        }
        require(pre.flush_composer_checkpoint_for_test().ok(), "save the resolved draft");
        server.stop_sync_channel();
    }
    {
        Desktop first(server, fresh);
        first.pump();
        bool found = false;
        for (const auto &d : first.shell().composer_drafts())
            found |= d.second.text == entered;
        if (!found) {
            ++errors;
            std::cerr << "FAIL early_reopen: text absent from saved drafts" << std::endl;
        }
    }
#endif
    win = std::make_unique<Desktop>(server, cfg);
    check("claude", "quit_morning_draft",
          [&] { return win->shell().draft_for_session(cs).text == expectedDraft && !writes("claude", "NIGHT" + suffix); });
    check("codex", "morning_account", [&] {
        return id("codex") == old && snap("codex")->config.account == chosen && snap("codex")->config.account_home == next &&
               copies(view("codex"), "SECOND" + suffix) == 1;
    });
    check("claude", "morning_claude", [&] { return snap("claude")->config.account == "altclaude"; });
    check("claude", "morning_settings",
          [&] { return snap("claude")->config.effort == "low" && snap("claude")->config.model.find("sonnet") != S::npos; });
    win->select(win->tab("ai-claude"));
    deliver();
    check("claude", "morning_send", [&] { return idle("claude") && writes("claude", "NIGHT" + suffix) == 1; });
    check("claude", "no_repeat_after_quit", [&] { return writes("claude", overdue) == 1; });
#if __has_include("app/engine/import_hold.h")
    // Simulate an already released import with its start hold still on disk.
    win.reset();
    require(server.store()
                .transact([](store::Transaction &tx) {
                    return tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{1});
                })
                .is_ok(),
            "mark starts held");
    server.stop();
    require(server.open().ok() && server.import_held(), "held server");
    win = std::make_unique<Desktop>(server, cfg);
    const S gate = "HELD" + suffix;
    raw("claude", gate);
    advance(1000);
    auto queued = [&] {
        unsigned n = 0;
        for (const auto &record : server.store().list(sync::kKindPromptOutbox)) {
            sync::PromptOutboxRecord q;
            if (sync::decode_prompt_outbox_record(record.value, q) && q.prompt == gate && q.session_id == std::to_string(cs) &&
                q.state == sync::PromptOutboxState::Queued)
                ++n;
        }
        return n;
    };
    auto visible_gate = [&] {
        auto bubbles = win->window().sending_bubbles(cs);
        return std::count(bubbles.begin(), bubbles.end(), gate) + copies(view("claude"), gate);
    };
    auto shown = [&] {
        auto held = win->window_sync()->get(sync::kKindSessionPromptQueue, std::to_string(cs));
        std::vector<S> texts;
        if (held)
            require(sync::decode_session_prompt_queue(held->value, texts), "read waiting prompts");
        return visible_gate() + std::count(texts.begin(), texts.end(), gate);
    };
    auto pending = win->window_sync()->pending_command_count();
    std::cerr << "GATE pending=" << pending << " draft=[" << win->shell().draft_for_session(cs).text << "] held=["
              << win->shell().draft_for_session(cs).held_text << "] view=" << copies(view("claude"), gate) << std::endl;
    check("claude", "held_not_written",
          [&] { return !writes("claude", gate) && server.import_held() && !snap("claude")->driver_alive; });
    check("claude", "saved_while_held", [&] { return queued() == 1; });
    check("claude", "held_visible", [&] { return shown() == 1; });
    std::vector<std::uint8_t> hand;
    require(win->window().save_handover(hand).ok() && !hand.empty(), "save the pending window");
    win.reset();
    win = std::make_unique<Desktop>(server, cfg, &hand);
    win->select(win->tab("ai-claude"));
    advance(1000);
    check("claude", "held_after_handover", [&] { return !writes("claude", gate) && queued() == 1 && shown() == 1; });
    reopen();
    advance(1000);
    win->select(win->tab("ai-claude"));
    win->pump();
    check("claude", "still_held", [&] { return !writes("claude", gate) && queued() == 1; });
    check("claude", "held_after_reopen", [&] { return shown() == 1; });
    std::cerr << "GATE reopened_view=" << copies(view("claude"), gate) << std::endl;
    write_fixture(state / engine::kImportGoFile, "");
    advance(1200);
    check("claude", "lift", [&] {
        return !server.import_held() && idle("claude") && writes("claude", gate) == 1 && !queued() &&
               copies(view("claude"), gate) == 1;
    });

#endif
    // Two app updates at the end of the day. The first asks while /restart
    // waits for its new driver. No other seat is working at that point.
    std::map<S, std::uint64_t> ids;
    std::map<S, S> drafts;
    for (const auto &seat : order) {
        ids[seat] = id(seat);
        drafts[seat] = "NOTYET_" + seat + suffix;
    }
    touch(c, "booting");
    send(c, "/restart");
    advance(200);
    std::vector<std::uint8_t> payload;
    const auto why = server.drivers().upgrade_work(std::to_string(id(c)));
    const auto restarting = server.drain_for_upgrade(payload);
    fs::remove(flag(c, "booting"));
    std::cerr << "UPDATING " << c << " work=" << why << " drain=" << restarting.what << std::endl;
    require(why == "a driver restarting" && restarting.code == nexus::core::platform::Code::busy && payload.empty(),
            "upgrade waits for /restart");
    check(c, "restart_before_swap", [&] {
        return snap(c)->await_person && server.drivers().upgrade_work(std::to_string(id(c))).empty();
    });
    const S busy = "STILLWORKING" + suffix;
    hold(a, busy);
    require(server.drain_for_upgrade(payload).code == nexus::core::platform::Code::busy && payload.empty(),
            "upgrade waits for the reply");
    finish(a);
    for (const auto &seat : order) {
        win->select(win->tab("ai-" + seat));
        input(keys::InputKind::text, drafts[seat]);
        require(win->shell().draft_for_session(id(seat)).text == drafts[seat], "different words in each tab");
    }
    for (int update = 1; update <= 2; ++update) {
        std::vector<std::uint8_t> window;
        auto drain = server.drain_for_upgrade(payload);
        for (unsigned n = 0; !drain.ok() && n < 12; ++n) {
            require(drain.code == nexus::core::platform::Code::busy, "unexpected drain error");
            advance(1000);
            usleep(10000);
            drain = server.drain_for_upgrade(payload);
        }
        require(drain.ok() && !payload.empty(), "server ready for update");
        require(win->window().save_handover(window).ok(), "hand over all five drafts");
        win.reset();
        server.close();
        require(server.open(true).ok() && server.restore_handover(payload).ok(), "server accepts the handover");
        cfg.window_painter = window_prax::make_prax_painter();
        win = std::make_unique<Desktop>(server, cfg, &window);
        advance(1000);
        for (const auto &seat : order) {
            check(seat, "update_" + std::to_string(update), [&] {
                return id(seat) == ids[seat] && win->shell().draft_for_session(id(seat)).text == drafts[seat] &&
                       !writes(seat, drafts[seat]) && idle(seat);
            });
        }
        check(c, "restart_waits_for_person", [&] { return snap(c)->await_person; });
        check(a, "active_once", [&] { return writes(a, busy) == 1 && copies(view(a), busy) == 1; });
    }
    for (const auto &seat : order) {
        win->select(win->tab("ai-" + seat));
        deliver();
        check(seat, "after_updates", [&] {
            return idle(seat) && copies(view(seat), drafts[seat]) == 1 && writes(seat, drafts[seat]) == 1;
        });
    }
    reopen();
    advance(5000);
    for (const auto &seat : order)
        check(seat, "still_once", [&] { return writes(seat, drafts[seat]) == 1 &&
            win->shell().draft_for_session(id(seat)).text.empty() && copies(view(seat), drafts[seat]) == 1; });
    std::cerr << "DAY " << seed << " seconds=" << (clock.now_ms() - base) / 1000 << " errors=" << errors << std::endl;
    return errors ? 1 : 0;
}
int main(int argc, char **argv) {
    try {
        require(argc == 5 || argc == 4, "args");
        binary = fs::absolute(argv[0]).string();
        state = argv[2];
        if (S(argv[1]) == "--mock")
            return driver(argv[3]);
        require(argc == 5, "server args");
        unsigned seed = static_cast<unsigned>(std::stoul(argv[3]));
        if (S(argv[4]) == "first")
            day_config(state);
        return simulate(argv[1], seed, S(argv[4]) == "after");
    } catch (const std::exception &ex) {
        std::cerr << "EXCEPTION " << ex.what() << std::endl;
        return 2;
    }
}
