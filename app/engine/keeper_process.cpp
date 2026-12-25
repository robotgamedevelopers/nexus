#include "app/engine/keeper_process.h"

#include "app/engine/awake_clock.h"
#include "app/engine/client_channel.h"
#include "app/engine/server_keeper.h"
#include "core/interface/interface.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace nexus::app::engine {

namespace ci = core::interface;
namespace cp = core::platform;
namespace cc = client_channel;

namespace {

using Act = ServerKeeper::Act;

constexpr int kGreetingMs = 2000;
// As ApplicationPair's: what waits for a server that reads slowly stays with the app, which bounds it; and an app that
// leaves this much unread is let go.
constexpr std::size_t kServerUnread = 64u * 1024u, kMostUnread = 64u * 1024u * 1024u;
constexpr double kServerBudget = 30, kServerBeatEvery = 1, kReadSeconds = 0.005, kLookEvery = 5;
constexpr off_t kLargestLog = 8 * 1024 * 1024;

int wake_pipe = -1;
void on_terminate(int) {
    const int before = errno;
    const char byte = 0;
    (void)!::write(wake_pipe, &byte, 1);
    errno = before;
}

ci::Limits limits() {
    ci::Limits l;
    l.io_timeout_ms = kGreetingMs;
    return l;
}

// The sync between the server and a window (application_pair.cpp lets a window send nothing else of app.pair.*).
bool of_a_window(const ci::Message& m) {
    return m.kind == ci::MessageKind::channel && m.channel.name.rfind("app.pair.sync.", 0) == 0;
}

class Keeper {
public:
    Keeper(const KeeperOptions& options, cp::Listener listener, int wake)
        : options_(options), listener_(std::move(listener)), wake_(wake) {}

    int run() {
        rules_.begin(AwakeClock::seconds());
        carry_out();
        while (!rules_.done()) {
            wait();
            char bytes[16];
            if (::read(wake_, bytes, sizeof bytes) > 0) stop("it was asked to");
            look_for_directory();
            // Before a new app is taken: the one before it may just have ended.
            if (app_) hear_app();
            carry_out();
            take_app();
            if (server_) hear_server();
            carry_out();
            if (server_ && rules_.server() == ServerKeeper::Server::up) beat();
            poll_exit();
            carry_out();
        }
        std::fprintf(stderr, "nexus keeper: ended\n");
        return 0;
    }

private:
    struct Server {
        ci::Session session{ci::Role::core, limits()};
        cp::Handle connection;
        bool greeted = false, handover = false;
        cp::Process process;    // destroyed first: it ends the child, whatever it still does
    };
    struct App {
        ci::Session session{ci::Role::application, limits()};
        cp::Handle connection;
    };

    static double now() { return AwakeClock::seconds(); }

    void stop(const char* why) {
        if (rules_.stopping()) return;
        std::fprintf(stderr, "nexus keeper: ends, for %s\n", why);
        rules_.stop(now());
        carry_out();
    }

    bool reads_app() const { return app_ && rules_.talks() && rules_.takes() && server_->session.unsent() <= kServerUnread; }

    void wait() {
        pollfd fds[4];
        nfds_t n = 0;
        fds[n++] = {wake_, POLLIN, 0};
        fds[n++] = {static_cast<int>(listener_.get()), POLLIN, 0};
        if (server_ && server_->connection.valid())
            fds[n++] = {static_cast<int>(server_->connection.get()),
                        static_cast<short>(POLLIN | (server_->session.unsent() != 0 ? POLLOUT : 0)), 0};
        if (app_) {
            const short events = static_cast<short>((reads_app() ? POLLIN : 0) | (app_->session.unsent() != 0 ? POLLOUT : 0));
            fds[n++] = {static_cast<int>(app_->connection.get()), events, 0};
        }
        // A server whose connection is closed is asked after until it has ended.
        const bool ending = server_ && !server_->connection.valid();
        // An app that hung up shows at once, though it is not read just now: not to turn round and round for it.
        const int ready = ::poll(fds, n, more_ ? 0 : ending ? 10 : 250);
        if (ready > 0 && app_ && !reads_app() && (fds[n - 1].revents & (POLLHUP | POLLERR)) != 0) lose_app("it is gone");
        more_ = false;
    }

    // Its server has nowhere to keep anything: a directory that was removed (a test's, or a person's) takes nexus with it.
    void look_for_directory() {
        if (now() < next_look_) return;
        next_look_ = now() + kLookEvery;
        if (!cp::directory_exists(options_.state_dir)) stop("its state directory is gone");
    }

    void take_app() {
        for (;;) {
            cp::Handle came;
            bool got = false;
            if (!listener_.accept_ready(came, got).ok() || !got) return;
            // Its connection closes as `came` goes, which is the refusal.
            if (!rules_.app_comes()) {
                std::fprintf(stderr, "nexus keeper: another nexus is connected, so one is refused\n");
                continue;
            }
            app_ = std::make_unique<App>();
            app_->connection = std::move(came);
            carry_out();
        }
    }

    void lose_app(const std::string& why) {
        if (!app_) return;
        std::fprintf(stderr, "nexus keeper: the window's program: %s; the server goes on\n", why.c_str());
        app_.reset();
        rules_.app_gone();
    }
    void lose_server(const std::string& why) {
        if (rules_.server() != ServerKeeper::Server::leaving) std::fprintf(stderr, "nexus keeper: the server: %s\n", why.c_str());
        server_.reset();
        rules_.lost(now());
    }

    void to_app(ci::Message m) {
        if (!app_) return;
        auto st = app_->session.post(app_->connection, std::move(m));
        if (st.ok() && app_->session.unsent() > kMostUnread) st = {cp::Code::busy, 0, "it does not read what it is sent"};
        if (!st.ok()) lose_app(st.what);
    }
    void to_server(ci::Message m) {
        if (!server_ || !server_->connection.valid()) return;
        // One that has no form is its sender's fault and is dropped: only a connection that failed is the server's end.
        if (const auto st = server_->session.post(server_->connection, std::move(m));
            !st.ok() && st.code != cp::Code::invalid && st.code != cp::Code::too_long) lose_server(st.what);
    }

    void start(bool handover) {
        server_ = std::make_unique<Server>();
        server_->handover = handover;
        beat_ = 0;
        next_beat_ = 0;
        cp::SpawnOptions spawn;
        spawn.argv = options_.command(handover);
        cp::Handle end;
        auto st = cp::local_pair(server_->connection, end);
        if (st.ok()) {
            spawn.handles = {{0, end.get()}};
            if (const auto err = cp::standard_handle(2); err != cp::invalid_handle) spawn.handles.push_back({2, err});
            st = cp::Process::spawn(spawn, server_->process);
        }
        if (!st.ok()) lose_server("it could not be started: " + st.what);
    }

    void carry_out() {
        for (;;) {
            for (Act act{}; rules_.take(act);) {
                switch (act) {
                    case Act::start: start(false); break;
                    case Act::recover: start(true); break;
                    case Act::greet:
                        if (!app_ || !server_) break;
                        // What the server said of itself: the app holds its version against its own, as it would the server's.
                        if (const auto st = app_->session.client_handshake(app_->connection, server_->session.peer_hello()); !st.ok())
                            lose_app(st.what);
                        break;
                    case Act::say_ready: {
                        if (!server_) break;
                        ci::Message m;
                        m.kind = ci::MessageKind::ready;
                        m.ready = {ci::Side::server, std::to_string(server_->process.pid())};
                        to_app(std::move(m));
                        break;
                    }
                    case Act::end_link: {
                        ci::Message m;
                        m.kind = ci::MessageKind::channel;
                        m.channel = cc::link_ended();
                        to_server(std::move(m));
                        break;
                    }
                    case Act::let_go: if (server_) server_->connection.reset(); break;
                    case Act::kill:
                        std::fprintf(stderr, "nexus keeper: the server did not answer in time, so it is ended\n");
                        server_.reset();
                        break;
                    case Act::drop_app: app_.reset(); break;
                }
            }
            if (rules_.turn(now()) == ServerKeeper::Turn::nothing) return;
        }
    }

    void hear_app() {
        if (const auto st = app_->session.flush(app_->connection); !st.ok()) return lose_app(st.what);
        const double began = now();
        while (reads_app()) {
            if (now() - began > kReadSeconds) { more_ = true; return; }
            ci::Message m;
            bool got = false;
            if (const auto st = app_->session.poll_recv(app_->connection, m, got); !st.ok()) return lose_app(st.what);
            if (!got) return;
            if (m.kind == ci::MessageKind::heartbeat) {
                to_app(std::move(m));      // it asks after the one it is connected to; the server is asked by beat()
            } else if (m.kind == ci::MessageKind::channel) {
                if (cc::is_link(m.channel, ci::ChannelOp::close)) rules_.link_ended();
                else if (of_a_window(m)) rules_.window_spoke();
                to_server(std::move(m));
            }
        }
    }

    ci::Status greet_server() {
        ci::Hello hello;
        if (auto st = server_->session.accept_hello(server_->connection, hello); !st.ok()) return st;
        if (hello.side != ci::Side::server) return {cp::Code::invalid, 0, "hello named the other side"};
        server_->greeted = true;
        if (server_->handover) {
            // Nothing to give a server that follows one that was lost: it reads its store, and what was open there.
            ci::Message m;
            m.kind = ci::MessageKind::handover;
            m.handover = {ci::Side::server, 1, {}};
            if (auto st = server_->session.post(server_->connection, std::move(m)); !st.ok()) return st;
        }
        rules_.hello();
        return {};
    }

    void hear_server() {
        if (!server_->connection.valid()) return;
        if (const auto st = server_->session.flush(server_->connection); !st.ok()) return lose_server(st.what);
        if (!server_->greeted) {
            pollfd look{static_cast<int>(server_->connection.get()), POLLIN, 0};
            if (::poll(&look, 1, 0) <= 0) return;
            if (const auto st = greet_server(); !st.ok()) return lose_server(st.what);
        }
        const double began = now();
        while (server_ && server_->connection.valid()) {
            if (now() - began > kReadSeconds) { more_ = true; return; }
            ci::Message m;
            bool got = false;
            if (auto st = server_->session.poll_recv(server_->connection, m, got); !st.ok()) return lose_server(st.what);
            if (!got) return;
            if (m.kind == ci::MessageKind::ready) {
                if (m.ready.side != ci::Side::server) return lose_server("ready named the other side");
                rules_.ready(now());
                carry_out();
            } else if (m.kind == ci::MessageKind::heartbeat) {
                if (m.heartbeat.round == beat_) beat_ = 0;
            } else if (m.kind == ci::MessageKind::channel) {
                const bool passes = cc::is_link(m.channel, ci::ChannelOp::open) ? rules_.answered() : rules_.passes();
                if (passes) to_app(std::move(m));
            }
        }
    }

    void beat() {
        if (beat_ != 0) {
            if (now() >= beat_deadline_) rules_.give_up(now());
            return;
        }
        if (now() < next_beat_) return;
        ci::Message m;
        m.kind = ci::MessageKind::heartbeat;
        m.heartbeat = {ci::Side::server, ++round_};
        beat_ = round_;
        beat_deadline_ = now() + kServerBudget;
        next_beat_ = now() + kServerBeatEvery;
        to_server(std::move(m));
    }

    void poll_exit() {
        // One with a connection still open is read to its end first: that is where its end shows.
        if (!server_ || server_->connection.valid()) return;
        bool ended = false;
        cp::ExitStatus status{};
        if (server_->process.poll(ended, status).ok() && !ended) return;
        if (ended && (status.signaled || status.code != 0))
            std::fprintf(stderr, "nexus keeper: the server ended with %d as nexus quit\n", status.code);
        lose_server("it ended");
    }

    const KeeperOptions& options_;
    cp::Listener listener_;
    int wake_;
    ServerKeeper rules_;
    std::unique_ptr<Server> server_;
    std::unique_ptr<App> app_;
    std::uint64_t beat_ = 0, round_ = 0;    // the heartbeat not answered yet; 0 for none
    double beat_deadline_ = 0, next_beat_ = 0, next_look_ = 0;
    bool more_ = false;     // a side had more to say than its share of a turn
};

}  // namespace

std::string keeper_socket(const std::string& state_dir) { return state_dir + "/keeper.sock"; }
std::string keeper_log(const std::string& state_dir) { return state_dir + "/keeper.log"; }

int run_keeper(const KeeperOptions& options) {
    // What reaches a program's children from its terminal is not for this one, and a log that is gone ends nothing.
    std::signal(SIGHUP, SIG_IGN);
    std::signal(SIGINT, SIG_IGN);
    std::signal(SIGPIPE, SIG_IGN);
    int wake[2];
    if (::pipe(wake) != 0) return 1;
    for (const int fd : wake) {
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        (void)::fcntl(fd, F_SETFL, O_NONBLOCK);
    }
    wake_pipe = wake[1];
    struct sigaction act{};
    act.sa_handler = on_terminate;
    ::sigemptyset(&act.sa_mask);
    act.sa_flags = SA_RESTART;
    // Before the lock, which is how others find this process to end it.
    if (::sigaction(SIGTERM, &act, nullptr) != 0) return 1;

    cp::Listener listener;
    if (const auto st = cp::Listener::listen(keeper_socket(options.state_dir), listener); !st.ok()) {
        std::fprintf(stderr, "nexus keeper: %s\n", st.what.c_str());
        return st.code == cp::Code::busy ? 0 : 1;
    }
    std::fprintf(stderr, "nexus keeper: process %lld keeps the server of %s\n",
                 static_cast<long long>(cp::current_process_id()), options.state_dir.c_str());
    return Keeper(options, std::move(listener), wake[0]).run();
}

cp::Status let_go_keeper(const std::vector<std::string>& argv, const std::string& state_dir) {
    const std::string path = keeper_log(state_dir);
    struct stat there{};
    if (::stat(path.c_str(), &there) == 0 && there.st_size > kLargestLog) (void)::rename(path.c_str(), (path + ".1").c_str());
    cp::Handle log(::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600));
    if (!log.valid()) return {cp::Code::os, errno, "open " + path};
    cp::Handle nothing(::open("/dev/null", O_RDONLY | O_CLOEXEC));
    cp::SpawnOptions spawn;
    spawn.argv = argv;
    spawn.handles = {{0, nothing.get()}, {1, log.get()}, {2, log.get()}};
    // Its Process is left as it is: destroying it would end the keeper.
    static cp::Process* keeper = new cp::Process;
    return cp::Process::spawn(spawn, *keeper);
}

cp::Status signal_keeper(const std::string& state_dir, int signal) {
    bool held = false;
    std::int64_t pid = 0;
    if (auto st = cp::read_lock_holder_pid(keeper_socket(state_dir) + ".lock", held, pid); !st.ok()) return st;
    if (!held || pid <= 1) return {cp::Code::not_found, 0, "no process keeps the server"};
    if (::kill(static_cast<pid_t>(pid), signal) != 0) return {cp::Code::os, errno, "signal the server's keeper"};
    return {};
}

}  // namespace nexus::app::engine
