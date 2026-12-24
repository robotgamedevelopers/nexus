// Nightly, functional (a real sshd, real ssh and scp in the broker's real wall, this machine only, an ordinary login):
// the rehearsal of nexus_ssh (row 1.12) through the engine's own tool path. A real OpenSSH server on 127.0.0.1, on a
// free port, with a host key and login keys made here, stands in for a fleet machine; the registry's answer is the one
// fake. An sshd that is not root logs in only the login it runs as, so its machine's logins (ada, and the deploy login
// site-deploy) are that login by another name, given to this sshd alone (ssh_rehearsal_logins.c); bo has a key the machine
// does not know. The machine's home is a directory of this test's.
//
// Shown: run (its output and exit code), run and wait past the call's time, copy_to into a missing folder and copy_from
// (bytes and mode), a connection cut in the middle, a server that dies in the middle and the sweep after it, a changed
// and an unknown host key refused, an AI without a login refused by the machine, a machine the policy keeps from a
// non-admin, a deploy login and what its gate is sent, a machine with no post-quantum key exchange
// refused, and no machine at all; and what each leaves on the caller's ledger. Every wait has a bound.
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace cp = nexus::core::platform;

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}
void write_file(const fs::path& p, const std::string& text, mode_t mode = 0600) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    require(::chmod(p.c_str(), mode) == 0, "chmod " + p.string());
}
bool until(const std::function<bool()>& pred, int seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return true;
}

pid_t start(const std::vector<std::string>& argv, const fs::path& log,
            const std::vector<std::pair<std::string, std::string>>& env = {}) {
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    std::FILE* out = std::fopen(log.c_str(), "ab");
    require(out != nullptr, "open " + log.string());
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(::fileno(out), 1);
        ::dup2(::fileno(out), 2);
        for (const auto& [k, v] : env) ::setenv(k.c_str(), v.c_str(), 1);
        ::execv(args[0], args.data());
        ::_exit(127);
    }
    std::fclose(out);
    require(pid > 0, "fork");
    return pid;
}
std::string output_of(const std::vector<std::string>& argv, const fs::path& log) {
    std::error_code ec;
    fs::remove(log, ec);
    const pid_t pid = start(argv, log);
    int status = 0;
    require(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            argv[0] + " failed: " + read_file(log));
    return read_file(log);
}

// The machine: a real sshd of this test's.
class Machine {
public:
    explicit Machine(const fs::path& dir) : dir_(dir), home_(dir / "machine-home") {
        for (const char* s : {"/opt/nova/openssh-10.6p2", ""}) {
            const std::string at(s);
            if (::access((at.empty() ? "/usr/sbin/sshd" : at + "/sbin/sshd").c_str(), X_OK) == 0) {
                sshd_ = at.empty() ? "/usr/sbin/sshd" : at + "/sbin/sshd";
                keygen_ = at.empty() ? "/usr/bin/ssh-keygen" : at + "/bin/ssh-keygen";
                break;
            }
        }
        require(!sshd_.empty(), "no sshd on this machine: the rehearsal needs OpenSSH's server");
        fs::create_directories(home_);
        // The key type nexus asks for first that both ends have.
        const bool client = has(output_of({"/usr/bin/ssh", "-Q", "HostKeyAlgorithms"}, dir / "q"), "ssh-mldsa44-ed25519");
        const bool server = has(output_of({sshd_.substr(0, sshd_.rfind("/sbin")) + "/bin/ssh", "-Q", "HostKeyAlgorithms"}, dir / "q"),
                                "ssh-mldsa44-ed25519");
        key_type_ = client && server ? "ssh-mldsa44-ed25519" : "ed25519";
        make_key(dir_ / "host_key");
        make_key(dir_ / "other_host_key");
    }
    ~Machine() { stop(); }
    void make_key(const fs::path& p) {
        fs::create_directories(p.parent_path());
        (void)output_of({keygen_, "-q", "-t", key_type_, "-N", "", "-C", "made-up", "-f", p.string()}, dir_ / "keygen.log");
    }
    void start_with(const std::string& kex) {
        for (int attempt = 0; attempt < 5; ++attempt) {
            port_ = port_ != 0 && attempt == 0 ? port_ : free_port();
            write_file(dir_ / "sshd_config",
                       "Port " + std::to_string(port_) + "\nListenAddress 127.0.0.1\nHostKey " + (dir_ / "host_key").string() +
                           "\nAuthorizedKeysFile " + (dir_ / "logins").string() + "/%u" +
                           "\nStrictModes no\nUsePAM no\nPidFile none\nPasswordAuthentication no\n"
                           "KbdInteractiveAuthentication no\nLogLevel VERBOSE\nSubsystem sftp internal-sftp\n"
                           "KexAlgorithms " + kex + "\n");
            pid_ = ::start({sshd_, "-D", "-e", "-f", (dir_ / "sshd_config").string()}, dir_ / "sshd.log",
                           {{"LD_PRELOAD", NEXUS_REHEARSAL_LOGINS}, {"REHEARSAL_LOGINS", "ada,site-deploy"},
                            {"REHEARSAL_HOME", home_.string()}});
            if (until([&] { return listens() || ended(); }, 10) && !ended()) return;
            stop();
            port_ = 0;
        }
        throw std::runtime_error("sshd did not start: " + log());
    }
    void stop() {
        if (pid_ <= 0) return;
        cut();
        ::kill(pid_, SIGKILL);
        int status = 0;
        ::waitpid(pid_, &status, 0);
        pid_ = -1;
    }
    // Ends the connections: sshd's own children, one a connection. What they started runs on.
    int cut() const {
        int n = 0;
        for (const auto& e : fs::directory_iterator("/proc")) {
            const std::string name = e.path().filename().string();
            if (name.find_first_not_of("0123456789") != std::string::npos) continue;
            const std::string stat = read_file(e.path() / "stat");
            const std::size_t close = stat.rfind(')');
            if (close == std::string::npos) continue;
            std::istringstream rest(stat.substr(close + 1));
            std::string state;
            long parent = 0;
            if (rest >> state >> parent && parent == pid_ && state != "Z" && ::kill(std::atoi(name.c_str()), SIGKILL) == 0) ++n;
        }
        return n;
    }
    std::string log() const { return read_file(dir_ / "sshd.log"); }
    std::string known_hosts(const char* key) const {
        std::istringstream pub(read_file(dir_ / (std::string(key) + ".pub")));
        std::string type, blob;
        pub >> type >> blob;
        return "[127.0.0.1]:" + std::to_string(port_) + " " + type + " " + blob + "\n";
    }
    std::set<std::string> jobs() const {
        std::set<std::string> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(home_ / ".nexus-jobs", ec)) {
            if (e.is_directory() && fs::exists(e.path() / "pid")) out.insert(e.path().filename().string());
        }
        return out;
    }
    fs::path home() const { return home_; }
    const std::string& key_type() const { return key_type_; }
    int port() const { return port_; }

private:
    static int free_port() {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t n = sizeof a;
        const bool ok = fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&a), n) == 0 &&
                        ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n) == 0;
        if (fd >= 0) ::close(fd);
        require(ok, "no free port");
        return ntohs(a.sin_port);
    }
    bool listens() const {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(static_cast<std::uint16_t>(port_));
        const bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        ::close(fd);
        return ok;
    }
    bool ended() const {
        siginfo_t info{};
        return ::waitid(P_PID, static_cast<id_t>(pid_), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid_;
    }

    fs::path dir_, home_;
    std::string sshd_, keygen_, key_type_;
    int port_ = 0;
    pid_t pid_ = -1;
};

// The registry's program answers with the machine; ssh -Q is the real one's word.
class Registry final : public broker::ProcessRunner {
public:
    broker::CommandOutput run(const broker::CommandSpec& spec, int seconds, std::string_view input) override {
        if (spec.program == "/usr/bin/ssh") return real_.run(spec, seconds, input);
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = R"({"items":[{"fields":{"name":"bench1","address":"127.0.0.1","os":"linux"}},)"
                          R"({"fields":{"name":"mac1","address":"127.0.0.1","os":"darwin"}}]})";
        return out;
    }

private:
    broker::HostProcessRunner real_;
};

struct Rehearsal {
    fs::path base, state;
    std::string me;
    Machine machine;
    engine::EngineConfig config;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    int id = 0;
    std::uint64_t next_conn = 100;

    Rehearsal(const fs::path& b, const std::string& login) : base(b), state(b / "state"), me(login), machine(b) {
        require(cp::durable_make_directory(state.string()).ok() && ::chmod(state.c_str(), 0700) == 0, "state directory");
        write_file(state / "nexus-config" / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
        write_file(state / "nexus-config" / "ais.json", R"({"version":2,"ais":[{"name":")" + me +
                                                            R"(","accounts":["fixture"],"admin":false},)"
                                                            R"({"name":"bo-rehearses","accounts":["fixture"],"admin":false},)"
                                                            R"({"name":"ada-rehearses","accounts":["fixture"],"admin":true}]})");
        const fs::path keys = base / "home" / ".ssh";
        machine.make_key(keys / "nexus-ai-login" / (me + "-pq"));
        machine.make_key(keys / "nexus-ai-login" / "bo-rehearses-pq");
        machine.make_key(keys / "nexus-git-mas" / me);
        write_file(base / "logins" / me, read_file(keys / "nexus-ai-login" / (me + "-pq.pub")));
        // The deploy gate: one command, whatever is asked, that says what it was sent.
        write_file(base / "logins" / "site-deploy",
                   "restrict,command=\"echo gate: $SSH_ORIGINAL_COMMAND; cat\" " + read_file(keys / "nexus-git-mas" / (me + ".pub")));
        fs::create_directories(state / "work" / me);
        config.state_dir = state.string();
        config.repo_root = NEXUS_REPO_ROOT;
        config.nova_bin_dir = "/made-up/nova/bin";
        config.ssh_home_override = (base / "home").string();
        config.fleet_registry_runner_override = std::make_shared<Registry>();
    }
    void trust(const char* key) { write_file(base / "home" / ".ssh" / "nova-fleet.known_hosts", key ? machine.known_hosts(key) : ""); }
    void open() {
        config.fleet_ssh_port_for_test = machine.port();
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto st = server->open();
        require(st.ok(), "engine open: " + st.what);
    }
    bool pump(const std::function<bool()>& pred, int seconds) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        for (;;) {
            (void)server->check_async_deadlines();
            (void)server->drain_async_completions();
            if (pred()) return true;
            if (std::chrono::steady_clock::now() >= end) return false;
            server->wait_for_async_wakeup(15);
        }
    }
    // The call is made; `reply` is filled when it ends.
    std::shared_ptr<std::optional<std::string>> ask(const std::string& ai, const std::string& tool, const std::string& args) {
        auto reply = std::make_shared<std::optional<std::string>>();
        const std::string now = server->handle_rpc_async(
            ai,
            R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) + R"(,"method":"tools/call","params":{"name":")" + tool +
                R"(","arguments":)" + args + "}}",
            server->open_async_connection(next_conn++), [reply](std::string r) { *reply = std::move(r); });
        if (!now.empty()) *reply = now;
        return reply;
    }
    std::string call(const std::string& ai, const std::string& args, int seconds = 60) {
        const auto reply = ask(ai, "nexus_ssh", args);
        require(pump([&] { return reply->has_value(); }, seconds), "no answer within its bound: " + args);
        return **reply;
    }
    std::string owned(const std::string& ai) {
        const auto reply = ask(ai, "nexus_own", R"({"action":"list"})");
        require(reply->has_value(), "nexus_own answers at once");
        return **reply;
    }
    std::string new_job(const std::set<std::string>& before) {
        std::string job;
        require(pump([&] {
                    for (const std::string& j : machine.jobs()) {
                        if (before.count(j) == 0) job = j;
                    }
                    return !job.empty();
                }, 30),
                "the job began on the machine: " + machine.log());
        return job;
    }
};

std::string run_args(const std::string& command, int seconds) {
    return R"({"action":"run","host":"bench1","command":")" + command + R"(","timeoutSeconds":)" + std::to_string(seconds) + "}";
}
std::string wait_args(const std::string& job, int seconds) {
    return R"({"action":"wait","host":"bench1","job":")" + job + R"(","timeoutSeconds":)" + std::to_string(seconds) + "}";
}
void expect(const std::string& text, const std::vector<std::string>& parts, const std::string& what) {
    for (const std::string& p : parts) require(has(text, p), what + ": no \"" + p + "\" in: " + text);
}

void rehearse(const fs::path& base, const std::string& me) {
    Rehearsal r(base, me);
    const std::string pq = "mlkem768x25519-sha256";
    r.machine.start_with(pq);
    r.trust("host_key");
    r.open();
    const auto passed = [](const char* what) { std::printf("rehearsal: %s\n", what); };
    std::printf("rehearsal: keys %s, key exchange %s\n", r.machine.key_type().c_str(), pq.c_str());

    expect(r.call(me, run_args("echo hello; exit 3", 30)), {"Exit 3", "hello", "\"isError\":true"}, "run");
    expect(r.owned(me), {"Nothing"}, "nothing left after a run that ended");
    passed("run gives its output and exit code");

    std::set<std::string> before = r.machine.jobs();
    const std::string going = r.call(me, run_args("echo begun; sleep 3; echo done", 0));
    const std::string first = r.new_job(before);
    expect(going, {"Still running on bench1 as job " + first}, "a run past its call");
    expect(r.owned(me), {first}, "and it is on the ledger");
    require(!has(r.owned("bo-rehearses"), first), "another AI does not see it");
    expect(r.call(me, wait_args(first, 30)), {"Exit 0", "begun", "done"}, "wait");
    require(!has(r.owned(me), first), "a job that ended is off the ledger");
    passed("run and wait");

    std::string bytes;
    for (int i = 0; i < 300000; ++i) bytes.push_back(static_cast<char>((i * 7 + i / 251) & 0xff));
    const fs::path work = r.state / "work" / me, far = r.machine.home() / "new" / "folder";
    write_file(work / "out.bin", bytes, 0640);
    expect(r.call(me, R"({"action":"copy_to","host":"bench1","path":")" + (work / "out.bin").string() + R"(","remote":")" +
                          (far / "in.bin").string() + "\"}"),
           {"Exit 0"}, "copy_to");
    require(read_file(far / "in.bin") == bytes, "copy_to: the same bytes, in a folder that was not there");
    struct stat st {};
    require(::stat((far / "in.bin").c_str(), &st) == 0 && (st.st_mode & 0777) == (0640 & ~::umask(022)), "copy_to: the mode");
    expect(r.call(me, R"({"action":"copy_from","host":"bench1","path":")" + (work / "back.bin").string() + R"(","remote":")" +
                          (far / "in.bin").string() + "\"}"),
           {"Exit 0"}, "copy_from");
    require(read_file(work / "back.bin") == bytes, "copy_from: the same bytes");
    passed("copy_to and copy_from");

    before = r.machine.jobs();
    auto cut = r.ask(me, "nexus_ssh", run_args("sleep 3; echo survived", 60));
    const std::string second = r.new_job(before);
    require(r.machine.cut() >= 1, "a connection to cut");
    require(r.pump([&] { return cut->has_value(); }, 30), "a cut call ends");
    expect(**cut, {"The connection was cut", second, "\"isError\":true"}, "a cut connection");
    expect(r.owned(me), {second}, "the job of a cut call stays on the ledger");
    expect(r.call(me, wait_args(second, 30)), {"Exit 0", "survived"}, "the job ran on");
    passed("a connection cut in the middle");

    before = r.machine.jobs();
    auto lost = r.ask(me, "nexus_ssh", run_args("sleep 5; echo kept", 60));
    const std::string third = r.new_job(before);
    r.server.reset();
    require(!lost->has_value(), "the server died before any reply");
    r.open();
    expect(r.owned(me), {third}, "a restarted server has the job");
    const auto sweep = [&] {
        r.server->job_sweeps()->turn_edge(me);
        r.server->job_sweeps()->tick();
        require(r.pump([&] { return r.server->async_drain_refusal().empty(); }, 60), "a sweep ends");
    };
    sweep();
    expect(r.owned(me), {third}, "a sweep holds a job that runs");
    require(until([&] { return fs::exists(r.machine.home() / ".nexus-jobs" / third / "exit"); }, 30), "the job ends");
    sweep();
    require(!has(r.owned(me), third), "a sweep settles a job that ended");
    passed("a server restart in the middle, and the sweep");

    before = r.machine.jobs();
    for (const char* key : {"other_host_key", static_cast<const char*>(nullptr)}) {
        r.trust(key);
        expect(r.call(me, run_args("echo never", 30)), {"Host key verification failed", "\"isError\":true"}, "a wrong host key");
        require(r.machine.jobs() == before && !has(r.owned(me), "nexus_ssh job"), "nothing ran and nothing is left");
    }
    r.trust("host_key");
    passed("a changed and an unknown host key refused");

    expect(r.call("bo-rehearses", run_args("echo never", 30)), {"Permission denied"}, "an AI with no login there");
    expect(r.call("bo-rehearses", wait_args(third, 0)), {"Permission denied"}, "and it cannot look at another's job");
    require(r.machine.jobs() == before && !has(r.owned("bo-rehearses"), "nexus_ssh job"), "nothing ran and nothing is left");
    const std::string seen = r.machine.log();
    const std::string mac = r.call(me, R"({"action":"run","host":"mac1","command":"echo never"})");
    require(has(mac, "\"isError\":true") && r.machine.log() == seen, "a non-admin has no login on a Mac: " + mac);
    passed("who may not is refused");

    write_file(r.base / "home" / ".ssh" / "known_hosts",
               "[site.made-up.test]:" + std::to_string(r.machine.port()) + r.machine.known_hosts("host_key").substr(
                   r.machine.known_hosts("host_key").find(' ')) +
                   "site.made-up.test" + r.machine.known_hosts("host_key").substr(r.machine.known_hosts("host_key").find(' ')));
    write_file(r.state / "profile" / "config.json",
               R"({"ssh_logins":{"site":{"host":"127.0.0.1","host_key":"site.made-up.test","user":"site-deploy","port":)" +
                   std::to_string(r.machine.port()) + R"(,"ais":[")" + me + R"("],"enabled":true}}})");
    write_file(work / "note.txt", "what the gate is given");
    const std::string login = r.call(me, R"({"action":"login","host":"site","login":"site-deploy","command":"sites","path":")" + (work / "note.txt").string() + R"(","timeoutSeconds":30})");
    expect(login, {"Exit 0", "gate: sites", "what the gate is given"}, "a deploy login");
    require(has(r.machine.log(), "Accepted publickey for site-deploy"), "the machine saw the deploy login's own key");
    require(has(r.call("bo-rehearses", R"({"action":"login","host":"site","login":"site-deploy","command":"sites"})"), "\"isError\":true"),
            "another AI has no such login");
    passed("a deploy login is made with its own key and name");

    r.server.reset();
    r.machine.stop();
    r.machine.start_with("curve25519-sha256");
    r.trust("host_key");
    r.open();
    expect(r.call(me, run_args("echo never", 30)), {"no matching key exchange"}, "no post-quantum key exchange");
    r.machine.stop();
    expect(r.call(me, run_args("echo never", 30)), {"Connection refused"}, "no machine");
    require(!has(r.owned(me), "nexus_ssh job"), "nothing is left");
    passed("no post-quantum exchange, and no machine");
    r.server.reset();
}

}  // namespace

int main() {
    const passwd* pw = ::getpwuid(::getuid());
    if (pw == nullptr || ::getuid() == 0) {
        std::fprintf(stderr, "the rehearsal runs as an ordinary login, never root\n");
        return 1;
    }
    const fs::path base = fs::current_path() / ("rehearsal_" + std::to_string(::getpid()));
    int result = 0;
    try {
        fs::create_directories(base);
        rehearse(base, "ada");
        std::printf("nexus_ssh rehearsal: passed\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n--- sshd ---\n%s\n", e.what(), read_file(base / "sshd.log").c_str());
        result = 1;
    }
    (void)cp::remove_tree(base.string());
    return result;
}
