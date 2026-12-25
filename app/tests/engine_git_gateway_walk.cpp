// A seeded walk over the real GitGateway and GitGrant, with the real AsyncJobCoordinator, its threads and
// WalledProcessRunner beneath them, and real connections, each watched from its far end. ssh and the ssh config's
// reading are stand-ins that wait to be told; TLC checks what every step left against
// app/engine/models/EngineGitGateway.tla. git itself and a real sshd are engine_git_grant_functional_test.cpp's.
#include "app/engine/git_grant.h"
#include "core/tests/walk.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace cp = nexus::core::platform;

namespace {

[[noreturn]] void fail(const std::string& what) {
    std::fprintf(stderr, "engine_git_gateway_walk: %s\n", what.c_str());
    std::_Exit(1);
}

constexpr int kConns = 24;
constexpr std::size_t kWidth = 4;  // git_runs_at_once(256)

// Where the workers wait for the walk.
struct Stage {
    std::mutex mu;
    std::condition_variable cv;
    int deciding = 0;                 // how many have come to be decided, ever
    std::map<int, bool> verdict;      // by the order they came: whether it has a key
    std::set<int> finish;             // connections whose program is to end
    std::set<int> wall_refuses;
    bool over = false;

    template <typename Ready>
    void wait(std::unique_lock<std::mutex>& lock, const std::atomic<bool>* cancel, Ready ready) {
        while (!ready() && !over && (cancel == nullptr || !cancel->load())) cv.wait_for(lock, std::chrono::milliseconds(2));
    }
    void tell(const std::function<void()>& what) {
        std::lock_guard<std::mutex> lock(mu);
        what();
        cv.notify_all();
    }
};

struct SshConfig final : broker::ProcessRunner {
    Stage& stage;
    std::string home;
    SshConfig(Stage& s, std::string h) : stage(s), home(std::move(h)) {}
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = 0;
        const std::string name = spec.argv.back();
        out.stdout_text = "identityfile " + home + "/.ssh/person\n";
        if (name.rfind("at-", 0) != 0) return out;
        std::unique_lock<std::mutex> lock(stage.mu);
        const int me = ++stage.deciding;
        stage.wait(lock, nullptr, [&] { return stage.verdict.count(me) != 0; });
        if (stage.verdict.count(me) != 0 && stage.verdict[me]) out.stdout_text = "identityfile " + home + "/.ssh/" + name.substr(3) + "\n";
        return out;
    }
};

int conn_of(const std::vector<std::string>& argv) {
    for (const std::string& a : argv) {
        if (const std::size_t at = a.find("'o/r"); at != std::string::npos) return std::atoi(a.c_str() + at + 4);
    }
    fail("a program that names no repository");
}

struct Wall final : engine::SeatWallBuilder {
    Stage& stage;
    explicit Wall(Stage& s) : stage(s) {}
    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&, std::vector<int>&) const override {
        fail("the AI's own wall for the server's ssh");
    }
    cp::Status wrap_broker_argv(const engine::BrokerWallRequest& req, std::vector<std::string>& argv, std::vector<std::string>&,
                                std::vector<int>&) const override {
        if (req.net_tcp != std::vector<std::string>{"2222"}) fail("more than the git host's port");
        std::lock_guard<std::mutex> lock(stage.mu);
        if (stage.wall_refuses.count(conn_of(argv)) != 0) return cp::Status{cp::Code::invalid, 0, "the wall is not there"};
        return {};
    }
};

struct Ssh final : engine::WalledProcessBackend {
    Stage& stage;
    explicit Ssh(Stage& s) : stage(s) {}
    cp::Status execute(const engine::WalledPreparedSpawn& prepared, const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&,
                       std::uint64_t, const std::atomic<bool>& cancel, const engine::WalledBackendCallbacks&,
                       engine::WalledBackendOutcome& out) override {
        if (prepared.stdio_fd < 0) fail("a program with no connection");
        if (cancel.load()) {
            out.cancelled = true;
            return {};
        }
        out.launched = true;
        if (::write(prepared.stdio_fd, "P", 1) != 1) fail("the program's word was not taken");
        const int c = conn_of(prepared.argv);
        std::unique_lock<std::mutex> lock(stage.mu);
        stage.wait(lock, &cancel, [&] { return stage.finish.count(c) != 0; });
        out.cancelled = cancel.load();
        out.exit_code = static_cast<int>(c % 2);  // badly or well: nothing of it is said on the connection
        return {};
    }
};

struct Conn {
    int fd = -1;
    bool open = false;
    std::string heard;
    // What the walk supposes, only to choose steps and to know what to wait for: a wrong supposition fails the trace.
    std::string state = "unnamed", ai, word;
    int order = 0;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "said" && args.faulty != "step") fail("unknown fault " + args.faulty);
    (void)std::signal(SIGPIPE, SIG_IGN);
    walk::Random random(args.seed);
    if (engine::git_runs_at_once(256) != kWidth) fail("the width is another");

    const fs::path base = fs::canonical(fs::temp_directory_path()) / ("nx_gg_walk_" + std::to_string(cp::current_process_id()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const auto put = [&](const fs::path& p, const std::string& text) {
        fs::create_directories(p.parent_path(), ec);
        std::ofstream(p) << text;
        (void)::chmod(p.c_str(), 0600);
    };
    for (const char* key : {"ada", "bob", "person"}) put(base / "home" / ".ssh" / key, "a key\n");
    put(base / "state" / "broker" / "x", "");
    put(base / "state" / "profile" / "config.json",
        R"({"git_hosts":{"git.test":{"user":"git","port":2222,"host_key":"git-test","aliases":{"ada":"at-ada","bob":"at-bob"},"repos":{"ada":["o/*"],"bob":["o/*"]}}}})");
    (void)::chmod((base / "state" / "broker").c_str(), 0700);

    Stage stage;
    std::vector<Conn> conns(1);  // from 1
    std::vector<std::string> records;
    {
        engine::AsyncJobCoordinator jobs;
        if (!jobs.open_wakeup().ok()) fail("no wakeup");
        const engine::AsyncConnectionTag own = jobs.open_connection(0);
        Wall wall(stage);
        engine::WalledRunnerConfig rc;
        rc.state_dir = (base / "state").string();
        rc.broker_root = rc.state_dir + "/broker";
        rc.wall_builder = &wall;
        rc.backend = std::make_shared<Ssh>(stage);
        rc.seat_lookup = [](std::string_view ai, engine::AsyncConnectionTag) {
            engine::WalledSeatConfig seat;
            seat.seat_name = std::string(ai);
            return std::optional<engine::WalledSeatConfig>(seat);
        };
        engine::WalledProcessRunner runner(jobs, rc);
        engine::GitGrant::Config gc;
        gc.state_dir = rc.state_dir;
        gc.login_home = (base / "home").string();
        gc.connect_program = "/none";
        gc.descriptor_limit = 256;
        gc.connection = [own] { return own; };
        gc.now_ms = [] { return std::uint64_t{1000}; };
        gc.runner = std::make_shared<SshConfig>(stage, gc.login_home);
        gc.registry = [](std::string&) -> engine::GitRows::Read {
            return [](std::string& answer, std::string&) {
                answer = R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"ada"}},{"kind":"friend","fields":{"name":"bob"}}]})";
                return true;
            };
        };
        engine::GitGrant grant(runner, jobs, gc);
        if (const auto st = grant.open(); !st.ok()) fail(st.what);

        const std::array<std::string, 2> ais = {"ada", "bob"};
        std::map<std::string, std::string> tokens;
        std::set<std::string> stopped;
        std::map<std::string, std::deque<int>> lane;
        const auto hear = [&](Conn& c) {
            for (pollfd p{c.fd, POLLIN, 0}; c.open && ::poll(&p, 1, 0) > 0;) {
                char buf[4096];
                const ssize_t n = ::read(c.fd, buf, sizeof buf);
                if (n <= 0) c.open = false;
                else c.heard.append(buf, static_cast<std::size_t>(n));
            }
        };
        const auto words = [](const Conn& c) {
            std::string out;
            if (!c.heard.empty() && c.heard[0] == 'P') out = "\"program\"";
            if (c.heard.find("ERR nexus: ") != std::string::npos) out += (out.empty() ? "" : ", ") + std::string("\"refusal\"");
            return out;
        };
        const auto until = [&](const std::function<bool()>& done) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (!done()) {
                if (std::chrono::steady_clock::now() > end) return;  // what there is then is the trace's to judge
                grant.look();
                (void)jobs.drain_completions();
                for (Conn& c : conns) hear(c);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        };
        until([&] { return jobs.running_job_count() == 0; });
        for (const std::string& ai : ais) {
            nexus::app::drivers::GitSettings given;
            if (const auto st = grant.settings(ai, false, false, given); !st.ok()) fail(st.what);
            std::ostringstream text;
            text << std::ifstream(base / "state" / "drivers" / "git-ways" / (ai + ".any") / "token").rdbuf();
            tokens[ai] = text.str();
        }
        const auto busy = [&](const std::string& ai) {
            std::size_t n = 0;
            for (const Conn& c : conns) n += c.ai == ai && (c.state == "deciding" || c.state == "running") ? 1 : 0;
            return n;
        };
        const auto settled = [&] {
            if (grant.running() != busy("ada") + busy("bob")) return false;
            int deciding = 0;
            for (std::size_t i = 1; i < conns.size(); ++i) {
                const Conn& c = conns[i];
                if (c.open != (c.state != "over")) return false;
                if (c.state == "running" && c.heard != "P") return false;
                deciding = std::max(deciding, c.order);
            }
            std::lock_guard<std::mutex> lock(stage.mu);
            return stage.deciding == deciding;
        };
        bool corrupted = false;
        const auto emit = [&](const std::string& op, int conn, const std::string& ai, bool seen) {
            std::string open, said;
            if (seen) until(settled);
            for (std::size_t i = 1; seen && i < conns.size(); ++i) {
                const std::string sep = i > 1 ? ", " : "";
                std::string w = words(conns[i]);
                if (args.faulty == "said" && !corrupted && w == "\"program\"" && !conns[i].open) {
                    w += ", \"refusal\"";
                    corrupted = true;
                }
                open += sep + walk::boolean(conns[i].open);
                said += sep + "{" + w + "}";
            }
            records.push_back("[op |-> \"" + op + "\", conn |-> " + std::to_string(conn) + ", ai |-> \"" + ai + "\", seen |-> " +
                              walk::boolean(seen) + ", busy |-> " + std::to_string(seen ? grant.running() : 0) + ", open |-> <<" + open +
                              ">>, said |-> <<" + said + ">>]");
        };
        int came = 0;
        // The server starts what may start by itself; each is a step of the model's.
        const auto starts = [&](const std::string& ai) {
            std::vector<int> now;
            while (!lane[ai].empty() && (stopped.count(ai) != 0 || busy(ai) < kWidth)) {
                Conn& c = conns[static_cast<std::size_t>(lane[ai].front())];
                now.push_back(lane[ai].front());
                lane[ai].pop_front();
                c.state = stopped.count(ai) != 0 ? "over" : "deciding";
                if (c.state == "deciding") c.order = ++came;
            }
            return now;
        };
        const auto step = [&](const std::string& op, int conn, const std::string& ai) {
            const std::vector<int> now = ai.empty() ? std::vector<int>{} : starts(ai);
            emit(op, conn, ai, now.empty());
            for (std::size_t i = 0; i < now.size(); ++i) emit("start", now[i], ai, i + 1 == now.size());
        };
        const auto pick = [&](const std::string& state) {
            std::vector<int> which;
            for (std::size_t i = 1; i < conns.size(); ++i) {
                if (conns[i].state == state) which.push_back(static_cast<int>(i));
            }
            return which.empty() ? 0 : which[random.below(static_cast<unsigned>(which.size()))];
        };
        const auto say = [&](int i, const std::string& text) {
            if (::write(conns[static_cast<std::size_t>(i)].fd, text.data(), text.size()) < 0) fail("the gateway took no line");
        };
        records.push_back("[op |-> \"init\", conn |-> 0, ai |-> \"\", seen |-> TRUE, busy |-> 0, open |-> <<>>, said |-> <<>>]");
        for (int turn = 0; static_cast<int>(records.size()) <= args.steps && turn < args.steps * 20; ++turn) {
            const unsigned what = random.below(20);
            if (what < 7) {
                if (conns.size() > kConns) continue;
                Conn c;
                c.fd = ::socket(AF_INET, SOCK_STREAM, 0);
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_port = htons(grant.port());
                to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                if (::connect(c.fd, reinterpret_cast<const sockaddr*>(&to), sizeof to) != 0) fail("cannot reach the gateway");
                c.open = true;
                conns.push_back(c);
                step("come", static_cast<int>(conns.size()) - 1, "");
            } else if (what < 13) {
                const int i = pick("unnamed");
                if (i == 0) continue;
                Conn& c = conns[static_cast<std::size_t>(i)];
                const std::string asks = " git-upload-pack @git.test/o/r" + std::to_string(i) + "\n";
                const unsigned who = random.below(12);
                if (who == 0) {
                    c.state = "over";
                    say(i, std::string(64, 'f') + asks);
                    step("stranger", i, "");
                } else if (who == 1) {
                    c.state = "over";
                    say(i, std::string(2000, 'x'));
                    step("junk", i, "");
                } else {
                    c.ai = ais[random.below(4) == 0 ? 1 : 0];
                    c.state = "waiting";
                    lane[c.ai].push_back(i);
                    say(i, tokens[c.ai] + asks);
                    step("name", i, c.ai);
                }
            } else if (what < 16) {
                const int i = pick("deciding");
                if (i == 0) continue;
                Conn& c = conns[static_cast<std::size_t>(i)];
                const unsigned how = random.below(5);
                c.state = how < 2 ? "over" : "running";
                stage.tell([&] {
                    if (how == 1) stage.wall_refuses.insert(i);
                    stage.verdict[c.order] = how != 0;
                });
                step(how < 2 ? "refuse" : "run", i, how < 2 ? c.ai : "");
            } else if (what < 18) {
                const int i = pick("running");
                if (i == 0) continue;
                conns[static_cast<std::size_t>(i)].state = "over";
                stage.tell([&] { stage.finish.insert(i); });
                step("end", i, conns[static_cast<std::size_t>(i)].ai);
            } else {
                const std::string ai = ais[random.below(2)];
                if (stopped.erase(ai) != 0) {
                    jobs.on_ai_resumed(ai);
                    step("resume", 0, ai);
                } else if (random.below(3) == 0) {
                    stopped.insert(ai);
                    jobs.on_ai_stopped(ai);
                    for (Conn& c : conns) {
                        if (c.ai != ai || (c.state != "deciding" && c.state != "running")) continue;
                        if (c.state == "deciding") stage.tell([&] { stage.verdict[c.order] = true; });
                        c.state = "over";
                    }
                    step("stop", 0, ai);
                }
            }
        }
        if (args.faulty == "step") {
            records.push_back(records.back());
            corrupted = true;
        }
        if (!args.faulty.empty() && !corrupted) fail("nothing to falsify");
        stage.tell([&] { stage.over = true; });
        jobs.shutdown();
    }
    for (Conn& c : conns) {
        if (c.fd >= 0) ::close(c.fd);
    }
    fs::remove_all(base, ec);
    return walk::write(args.out, "EngineGitGatewayTraceData", records, "TraceConns == 1.." + std::to_string(kConns)) ? 0 : 1;
}
