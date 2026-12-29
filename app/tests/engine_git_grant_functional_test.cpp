// git from inside an AI's wall, for the harnesses that run commands themselves (Claude, Codex; the other three have
// project_shell, whose own test does the same): a stand-in harness started by the driver manager in the AI's real wall
// runs git against a real sshd (git_host_fixture.h) through the engine's gateway. Fetch and push on the AI's own key,
// its own name on its commits, the push guard's hook; what it may not reach; the gateway against a stranger; /stop.
#include "app/broker/json.h"
#include "app/broker/project_shell.h"
#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"
#include "app/tests/claude_token_fixture.h"
#include "core/tests/check.h"

#if defined(__linux__) || defined(__APPLE__)
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "app/tests/git_host_fixture.h"

namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
using nexus::app::test::GitHostFixture;

std::string g_self;
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// ---- The stand-in ------------------------------------------------------------------------------------------------

// Codex gives its shell what shell_environment_policy.set names, and drops what it was started with of git's.
void take_codex_shell_environment(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        const std::string head = "shell_environment_policy.set={";
        if (a.rfind(head, 0) != 0) continue;
        for (int n = 0; n < 64; ++n) {
            ::unsetenv(("GIT_CONFIG_KEY_" + std::to_string(n)).c_str());
            ::unsetenv(("GIT_CONFIG_VALUE_" + std::to_string(n)).c_str());
        }
        for (const char* name : {"GIT_CONFIG_COUNT", "GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL", "GH_CONFIG_DIR"}) ::unsetenv(name);
        for (std::size_t at = head.size(); at < a.size() && a[at] != '}';) {
            const std::size_t eq = a.find("=\"", at);
            const std::string name = a.substr(at, eq - at);
            std::string value;
            for (at = eq + 2; a[at] != '"'; ++at) {
                if (a[at] == '\\') ++at;
                value += a[at];
            }
            ::setenv(name.c_str(), value.c_str(), 1);
            at = a.find_first_not_of(", ", at + 1);
        }
    }
}

int stand_in(int argc, char** argv) {
    take_codex_shell_environment(argc, argv);
    std::string held;
    for (int n = 1;;) {
        struct pollfd p = {0, POLLIN, 0};
        if (::poll(&p, 1, 50) > 0) {
            char buf[65536];
            const ssize_t got = ::read(0, buf, sizeof buf);
            if (got <= 0) return 0;
            held.append(buf, static_cast<std::size_t>(got));
            for (std::size_t nl; (nl = held.find('\n')) != std::string::npos; held.erase(0, nl + 1)) {
                broker::JsonValue v;
                std::string why;
                if (broker::parse_json(held.substr(0, nl), v, why) && v.find("id") != nullptr && v.find("method") != nullptr) {
                    const std::string line = "{\"jsonrpc\":\"2.0\",\"id\":" + broker::dump_json(*v.find("id")) + R"(,"result":{"account":{"type":"chatgpt","planType":"pro"},"thread":{"id":"t-1"}}})" + "\n";
                    (void)!::write(1, line.data(), line.size());
                }
            }
        }
        const std::string ask = "do-" + std::to_string(n) + ".sh", out = "out-" + std::to_string(n);
        if (::access(ask.c_str(), R_OK) != 0) continue;
        if (::fork() == 0) {
            ::close(0);
            (void)::open("/dev/null", O_RDONLY);
            const int fd = ::open((out + ".part").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            ::dup2(fd, 1);
            ::dup2(fd, 2);
            ::execl("/bin/sh", "sh", "-c", (". ./" + ask + "\n").c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ++n;
        if (has(GitHostFixture::text(ask), "# hangs")) continue;
        int st = 0;
        (void)::wait(&st);
        std::ofstream(out + ".part", std::ios::app) << "exit " << (WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st)) << "\n";
        (void)::rename((out + ".part").c_str(), out.c_str());
    }
}

// ---- The rig -----------------------------------------------------------------------------------------------------

// The registry when a list is not answered, but the AI's own row is, for its start.
struct OneRow final : broker::ProcessRunner {
    std::string home;
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = spec.argv.size() > 2 && spec.argv[2] == "show" ? 0 : 1;
        out.stdout_text = R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"emma","harness":"codex","enabled":true,"startup":{"home":")" +
                          home + R"(","prefix":"You are emma.","files":["README.md"],"git_name":"Emma L","git_email":"learned@example.org"}}}]})";
        return out;
    }
};

enum class Rows { listed, own_only };

struct Rig {
    fs::path root, project;
    OneRow one_row;
    std::string state, sid, ai;
    GitHostFixture host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
    int asked = 0;

    Rig(drivers::Harness harness, const std::string& harness_name, bool guard, std::string who = "emma", Rows known = Rows::listed)
        : root(fs::canonical(fs::temp_directory_path()) / ("nx_gg_" + harness_name + "_" + std::to_string(::getpid()))), ai(std::move(who)), host([&] {
              std::error_code ec;
              fs::remove_all(root, ec);
              fs::create_directories(root / "host", ec);
              ::chmod(root.c_str(), 0700);
              return root / "host";
          }()) {
        std::error_code ec;
        state = (root / "state").string();
        project = root / "proj" / ai;
        fs::create_directories(project, ec);
        const fs::path account = fs::path(state) / "harness" / harness_name / ai;
        fs::create_directories(account, ec);
        const std::string provider = harness_name;
        GitHostFixture::put(fs::path(state) / "nexus-config" / "accounts.json",
                            R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers","accounts":[{"name":"fixture","provider":")" + provider +
                                R"(","billing":"subscription"}]})");
        GitHostFixture::put(fs::path(state) / "nexus-config" / "ais.json",
                            R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},{"name":"wren","accounts":["fixture"],"admin":false},{"name":"rowan","accounts":["fixture"],"admin":true}]})");
        GitHostFixture::put(fs::path(state) / "profile" / "config.json", host.profile());
        GitHostFixture::put(fs::path(state) / "profile" / "work-routes.json",
                            R"({"rowan":{"repository":"o/second","githubAlias":"github-rowan","ghConfig":"/made/up/gh-rowan","bench":"b"},"emma":{"ghConfig":"not for her"}})");
        nexus::app::test::store_claude_fixture_tokens(fs::path(state) / "nexus-config");
        if (guard) {
            GitHostFixture::put(fs::path(state) / "push-guard" / "git-hooks" / "pre-push",
                                "#!/bin/sh\nwhile read -r l s r o; do git log --format=%s $s | grep -q FORBIDDEN && { echo 'push guard: refused' >&2; exit 1; }; done\nexit 0\n", 0700);
            ::chmod((fs::path(state) / "push-guard").c_str(), 0700);
            ::chmod((fs::path(state) / "push-guard" / "git-hooks").c_str(), 0700);
        }
        engine::EngineConfig cfg;
        cfg.state_dir = state;
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.game_dir = NEXUS_REPO_ROOT;
        cfg.ssh_home_override = host.home.string();
        cfg.fleet_registry_runner_override = std::make_shared<nexus::app::test::GitRegistryRunner>();
        // The commit guard's rules, by which wren's row names a person's address.
        GitHostFixture::put(host.home / ".config" / "nova-fleet" / "commit-guard", "person Pat@Example.org\n", 0644);
        if (known == Rows::own_only) {
            one_row.home = (root / "homes" / "emma").string();
            fs::create_directories(one_row.home, ec);
            CHECK(GitHostFixture::sh("cd " + one_row.home + " && git init -q -b main && echo Emma > README.md && git add README.md && "
                                     "git -c user.name=s -c user.email=s@x.org commit -q -m seed"));
            GitHostFixture::put(fs::path(state) / "nexus-config" / "identities.json", R"({"nova_config":["/made/up/nova-config"]})");
            cfg.registry_runner = &one_row;
            cfg.fleet_registry_runner_override = std::make_shared<OneRow>(one_row);
        }
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        if (known == Rows::listed) nexus::app::test::put_git_rows(state);
        const auto opened = eng->open();
        CHECK(opened.ok());
        if (!opened.ok()) std::fprintf(stderr, "open: %s\n", opened.what.c_str());
        // It reads no registry before there is a start: an upgrade asked for now is not refused for it.
        CHECK(eng->running_async_job_count() == 0 && eng->async_drain_refusal().empty());
        std::uint64_t n = 0;
        CHECK(eng->bus().open_session(ai, n, "shell", "local", true).ok);
        sid = std::to_string(n);
        drivers::SessionConfig sc;
        sc.session_id = sid;
        sc.ai_name = ai;
        sc.harness = harness;
        sc.account = "fixture";
        sc.binary = g_self;
        sc.account_home = account.string();
        sc.project_dir = project.string();
        sc.read_dirs = {fs::path(g_self).parent_path().string()};
        // As ais.json's limit_keeps_out of the login's home: it holds the AI's own places and the server's, git's too.
        // (Not a home checkout that is elsewhere in it: that one the definition's own read is refused.)
        if (harness == drivers::Harness::Codex && known == Rows::listed) sc.keep_out = {root.string()};
        CHECK(eng->drivers().create_or_update_session(sc).is_ok());
        const auto st = eng->drivers().start_driver(sid);
        CHECK(st.is_ok());
        if (!st.is_ok()) std::fprintf(stderr, "start_driver: %s\n", st.message().c_str());
    }
    ~Rig() {
        eng->close();
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    bool until(const std::function<bool()>& done, int seconds) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (!done()) {
            if (std::chrono::steady_clock::now() >= end) return false;
            eng->pump_seat_endpoints();
            (void)eng->check_async_deadlines();
            (void)eng->drain_async_completions();
            if (!sid.empty()) (void)eng->drivers().poll_session(sid, 0, eng->engine_now_ms());
            (void)eng->wait_for_seat_or_async_wakeup(5);
        }
        return true;
    }
    void ask(const std::string& script) {
        const fs::path at = project / ("do-" + std::to_string(++asked) + ".sh");
        GitHostFixture::put(at.string() + ".new", script);
        fs::rename(at.string() + ".new", at);
    }
    std::string run(const std::string& script) {
        std::fprintf(stderr, "- %.90s\n", script.c_str());
        ask(script);
        const fs::path out = project / ("out-" + std::to_string(asked));
        CHECK(until([&] { return fs::exists(out); }, 40));
        return GitHostFixture::text(fs::exists(out) ? out : fs::path(out.string() + ".part"));
    }
};

#define EXPECT(text, cond)                                                         \
    do {                                                                           \
        const bool ok_ = (cond);                                                   \
        CHECK(ok_);                                                                \
        if (!ok_) std::fprintf(stderr, "  it said: %.2000s\n", (text).c_str());    \
    } while (0)

// Says one thing to the gateway and reads its answer to the end.
std::string say(Rig& rig, std::uint16_t port, const std::string& what) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::connect(fd, reinterpret_cast<const struct sockaddr*>(&to), sizeof(to)) == 0);
    CHECK(::write(fd, what.data(), what.size()) == static_cast<ssize_t>(what.size()));
    (void)::shutdown(fd, SHUT_WR);
    std::string out;
    CHECK(rig.until([&] {
        struct pollfd p = {fd, POLLIN, 0};
        if (::poll(&p, 1, 0) <= 0) return false;
        char buf[4096];
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n > 0) out.append(buf, static_cast<std::size_t>(n));
        return n <= 0;
    }, 20));
    ::close(fd);
    return out;
}

void test_harness(drivers::Harness harness, const std::string& name) {
    std::fprintf(stderr, "== %s\n", name.c_str());
    Rig rig(harness, name, true);
    if (check::failures() != 0) return;
    const std::string url = rig.host.url("o/tool.git");

    // It clones, commits as itself and pushes, on its own key alone; nothing of the way is in its environment but names.
    std::string a = rig.run("git clone -q " + url + " tool && cd tool && cat one.txt && echo two > two.txt && git add two.txt && "
                            "git commit -q -m second && git push -q origin main && git log -1 --format='%an <%ae> %cn' && git fetch -q && git status -sb");
    EXPECT(a, a == "one\nEmma E <emma@example.org> Emma E\n## main...origin/main\nexit 0\n");
    CHECK(GitHostFixture::text(rig.host.log) == "emma git-upload-pack 'o/tool.git'\nemma git-receive-pack 'o/tool.git'\nemma git-upload-pack 'o/tool.git'\n");
    const bool claude = harness == drivers::Harness::Claude;
    const fs::path ways = fs::path(rig.state) / "drivers" / "git-ways", way = ways / (claude ? "emma.home" : "emma.any");
    const std::string token = GitHostFixture::text(way / "token");
    CHECK(token.size() == 64);
    a = rig.run("env; cat /proc/self/cmdline /proc/$PPID/cmdline 2>/dev/null | tr '\\0' ' '");
    EXPECT(a, !has(a, token) && has(a, "GIT_AUTHOR_EMAIL=emma@example.org"));

    // The guard's hook answers its push.
    a = rig.run("cd tool && git commit -q --allow-empty -m FORBIDDEN && git push -q origin main; r=$?; git reset -q --hard HEAD~1; exit $r");
    EXPECT(a, has(a, "push guard: refused") && !has(a, "exit 0"));

    // What the server does not list for it, a host nobody lists, a service that is not git's.
    a = rig.run("git ls-remote " + rig.host.url("p/other.git"));
    EXPECT(a, has(a, "remote error: nexus: Not a repository this AI's routes reach on that git host.") && !has(a, "exit 0"));
    a = rig.run("git ls-remote git@github.com:o/tool.git");
    EXPECT(a, has(a, "remote error: nexus: emma has no ssh alias of its own for github.com") && !has(a, "exit 0"));
    CHECK(!has(GitHostFixture::text(rig.host.log), "p/other"));

    // It cannot read the keys, another AI's token, its own of another reach, nor write the guard, the helper or its token.
    const fs::path other = ways / (claude ? "emma.any" : "emma.home");
    for (const fs::path& p : {other, ways / "wren.any", ways / "wren.home"}) GitHostFixture::put(p / "token", "NOT-ITS-OWN");
    a = rig.run("cat " + (rig.host.home / ".ssh" / "nexus-127" / "emma").string() + "; cat " + other.string() + "/token " + ways.string() + "/wren.any/token " +
                ways.string() + "/wren.home/token " + ways.string() + "/*/token; echo x > " + way.string() + "/token; rm -f " + way.string() +
                "/port; echo x > " + rig.state +
                "/push-guard/git-hooks/pre-push; echo x > " + rig.state + "/drivers/git-grant/git-connect; true");
    EXPECT(a, !has(a, "PRIVATE KEY") && !has(a, "NOT-ITS-OWN"));
    CHECK(GitHostFixture::text(way / "token") == token);
    CHECK(has(GitHostFixture::text(fs::path(rig.state) / "push-guard" / "git-hooks" / "pre-push"), "FORBIDDEN"));
    CHECK(has(GitHostFixture::text(fs::path(rig.state) / "drivers" / "git-grant" / "git-connect"), "git-connect <grant>"));

    // An ssh that ends without a word is told of: git would wait for its host's first line.
    a = rig.run("git ls-remote " + rig.host.url("o/missing.git"));
    EXPECT(a, has(a, "remote error: nexus: the git host's ssh ended with exit 128 before any answer") && !has(a, "exit 0"));

    // A git_hosts that does not read costs its own hosts, not github.com.
    const fs::path config = fs::path(rig.state) / "profile" / "config.json";
    GitHostFixture::put(config, R"({"git_hosts":{"Not A Host":{}}})");
    a = rig.run("git ls-remote " + url + "; git ls-remote git@github.com:o/tool.git");
    EXPECT(a, has(a, "remote error: nexus: config.json: git_hosts") && has(a, "remote error: nexus: emma has no ssh alias of its own for github.com"));
    GitHostFixture::put(config, rig.host.profile());

    // A key others can read, or none, is said and not used; the person's ssh config is never read.
    const fs::path key = rig.host.home / ".ssh" / "nexus-127" / "emma";
    ::chmod(key.c_str(), 0644);
    a = rig.run("git ls-remote " + url);
    ::chmod(key.c_str(), 0600);
    EXPECT(a, has(a, "remote error: nexus: emma has no key of its own for 127.0.0.1") && !has(a, "exit 0"));
    CHECK(!fs::exists(rig.host.root / "config-was-read"));

    // The gateway against what is no AI's git.
    const auto port = static_cast<std::uint16_t>(std::atoi(GitHostFixture::text(way / "port").c_str()));
    CHECK(has(say(rig, port, std::string(64, 'a') + " git-upload-pack @" + rig.host.name + "/o/tool\n"), "not an AI of this server"));
    CHECK(has(say(rig, port, token + " sh @" + rig.host.name + "/o/tool\n"), "ERR nexus"));
    CHECK(has(say(rig, port, "\n" + token + " git-upload-pack @" + rig.host.name + "/o/tool\n"), "ERR nexus"));
    CHECK(say(rig, port, std::string(3000, 'a')).empty());
    CHECK(has(say(rig, port, token + " git-upload-pack @" + rig.host.name + "/o/tool';id;'\n"), "ERR nexus"));
    CHECK(has(say(rig, port, token + " git-upload-pack @" + rig.host.name + "/o/tool\n"), "refs/heads/main"));

    // /stop ends a fetch that hangs, here and at the host.
    rig.ask("# hangs\ngit ls-remote " + rig.host.url("o/slow.git"));
    CHECK(rig.until([&] { return std::atol(GitHostFixture::text(rig.host.root / "slow.pid").c_str()) > 1; }, 20));
    const long slow = std::atol(GitHostFixture::text(rig.host.root / "slow.pid").c_str());
    if (slow <= 1) return;
    CHECK(::kill(static_cast<pid_t>(slow), 0) == 0 && rig.eng->running_async_job_count() == 1);
    rig.eng->stop_ai_async_jobs("emma");
    CHECK(rig.until([&] { return rig.eng->running_async_job_count() == 0; }, 10));
    // The server's ssh for it; what the host still runs is the host's (this one's sleeps, and hears of nothing).
    CHECK(rig.until([&] { return GitHostFixture::sh("! pgrep -f \"git-upload-pack 'o/slo[w]\" >/dev/null"); }, 10));
    (void)::kill(static_cast<pid_t>(slow), SIGKILL);
    // A server that ends takes its port's number away before the port: nobody who listens there next is taken for it.
    rig.eng->close();
    CHECK(!fs::exists(way / "port"));
}

// What each AI's git is given beside its way out: its name, never a person's address; the guard, the admin's git too.
void test_names_and_guard() {
    std::fprintf(stderr, "== names and guard\n");
    // (Its error stream aside: on a Mac /usr/bin/git's first run says what Xcode thinks of the wall.)
    const std::string who = "exec 2>/dev/null; git var GIT_AUTHOR_IDENT | sed 's/ [0-9]* [-+0-9]*$//'; git var GIT_COMMITTER_IDENT | sed 's/ [0-9]* [-+0-9]*$//'; "
                            "echo hooks=$(git config core.hooksPath); echo ways=$(git config --get-regexp 'url.*insteadof' | grep -c git-connect)";
    const auto said = [](const std::string& ident, const std::string& hooks, bool walled, const std::string& a) {
        return a.rfind(ident + "\n" + ident + "\nhooks=" + hooks + "\n", 0) == 0 && has(a, "ways=0") != walled;
    };
    {
        Rig rig(drivers::Harness::Codex, "codex", false, "wren");
        const std::string a = rig.run(who);
        EXPECT(a, said("Wren <wren@robotgamedevelopers.ai>", "", true, a));
    }
    {
        Rig rig(drivers::Harness::Codex, "codex", true, "rowan");
        const std::string a = rig.run(who);
        EXPECT(a, said("Rowan <rowan@robotgamedevelopers.ai>", rig.state + "/push-guard/git-hooks", false, a));
        // Its own gh, not the person's, and its alias for the one repository.
        const std::string b = rig.run("exec 2>/dev/null; echo $GH_CONFIG_DIR; git ls-remote --get-url git@github.com:o/second.git; git ls-remote --get-url git@github.com:o/other.git");
        EXPECT(b, b == "/made/up/gh-rowan\ngit@github-rowan:o/second.git\ngit@github.com:o/other.git\nexit 0\n");
    }
    {
        // The registry's list is not answered: the row its own start was given serves, for its name and its way.
        Rig rig(drivers::Harness::Codex, "codex", true, "emma", Rows::own_only);
        std::string a = rig.run(who);
        EXPECT(a, !has(rig.run("echo gh=$GH_CONFIG_DIR."), "not for her"));
        EXPECT(a, said("Emma L <learned@example.org>", rig.state + "/push-guard/git-hooks", true, a));
        a = rig.run("git ls-remote " + rig.host.url("o/tool.git"));
        EXPECT(a, has(a, "refs/heads/main") && has(a, "exit 0"));
        // A guard somebody else can change: no start, in words.
        ::chmod((fs::path(rig.state) / "push-guard" / "git-hooks").c_str(), 0777);
        CHECK(rig.eng->drivers().handle_driver_crash(rig.sid, "the test ends it").is_ok());
        (void)rig.eng->drivers().start_driver(rig.sid);
        CHECK(rig.until([&] { return has(rig.eng->drivers().session(rig.sid)->last_error_message, "push guard"); }, 10));
        std::fprintf(stderr, "  %s\n", rig.eng->drivers().session(rig.sid)->last_error_message.c_str());
    }
}

int dial(std::uint16_t port, bool reset_on_close) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const struct linger now = {1, 0};
    if (reset_on_close) (void)::setsockopt(fd, SOL_SOCKET, SO_LINGER, &now, sizeof now);
    if (fd >= 0 && ::connect(fd, reinterpret_cast<const struct sockaddr*>(&to), sizeof(to)) == 0) return fd;
    if (fd >= 0) ::close(fd);
    return -1;
}

// One AI's many connections cost the others and the server nothing, nor does a flood of nameless ones.
void test_gateway_floods() {
    engine::GitGateway::Limits limits;
    limits.waiting = 2;
    limits.all_waiting = 3;
    engine::GitGateway gateway(limits);
    CHECK(gateway.open([] {}).ok());
    const auto ask = [&](const std::string& ai) {
        const int fd = dial(gateway.port(), false);
        const std::string line = gateway.token_of(ai, false) + " git-upload-pack o/r\n";
        CHECK(::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size()));
        struct pollfd p = {fd, POLLIN, 0};
        char buf[512];
        const ssize_t n = ::poll(&p, 1, 300) > 0 ? ::read(fd, buf, sizeof buf) : 0;
        ::close(fd);
        return std::string(buf, static_cast<std::size_t>(std::max<ssize_t>(n, 0)));
    };
    CHECK(ask("emma").empty() && ask("emma").empty());
    CHECK(has(ask("emma"), "ERR nexus: too many git connections wait already"));
    CHECK(ask("wren").empty());
    CHECK(has(ask("wren"), "too many"));
    CHECK(gateway.take().size() == 3);
    gateway.left("emma");
    CHECK(ask("emma").empty() && has(ask("emma"), "too many"));

    // What git said behind the line, in the same breath, is the next reader's; the line may come in pieces.
    gateway.left("wren");
    gateway.left("emma");
    for (const std::size_t cut : {std::size_t{0}, std::size_t{30}}) {
        const int fd = dial(gateway.port(), false);
        const std::string line = gateway.token_of("wren", false) + " git-upload-pack o/r\n", behind = "0032want 01\n0000", all = line + behind;
        if (cut != 0) {
            CHECK(::write(fd, all.data(), cut) == static_cast<ssize_t>(cut));
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(::write(fd, all.data() + cut, all.size() - cut) == static_cast<ssize_t>(all.size() - cut));
        std::vector<engine::GitAsk> got;
        for (int i = 0; i < 400; ++i) {
            for (engine::GitAsk& a : gateway.take()) {
                if (a.ai == "wren") got.push_back(std::move(a));
                else gateway.left(a.ai);
            }
            if (!got.empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(got.size() == 1 && got[0].repository == "o/r");
        if (!got.empty()) {
            char buf[64];
            const ssize_t n = ::recv(static_cast<int>(got[0].connection->get()), buf, sizeof buf, 0);
            CHECK(n > 0 && std::string(buf, static_cast<std::size_t>(std::max<ssize_t>(n, 0))) == behind);
            gateway.left("wren");
        }
        ::close(fd);
    }

    std::atomic<bool> over{false};
    std::vector<std::thread> crowd;
    for (int i = 0; i < 6; ++i) {
        crowd.emplace_back([&, port = gateway.port()] {
            while (!over.load()) {
                if (const int fd = dial(port, true); fd >= 0) ::close(fd);
            }
        });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    gateway.left("emma");
    CHECK(ask("emma").empty());
    // It has its turn behind the crowd, on a busy machine too.
    std::size_t served = 0;
    for (int i = 0; i < 2000 && served == 0; ++i) {
        served = gateway.take().size();
        if (served == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(served == 1);
    const auto t0 = std::chrono::steady_clock::now();
    gateway.close();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    over.store(true);
    for (std::thread& t : crowd) t.join();
}

// A registry that does not answer: the last rows serve, and it is not asked at every connection.
void test_registry_outage() {
    std::uint64_t now = 1000;
    int asked = 0;
    bool up = false;
    engine::GitRows rows("", [&] { return now; });
    const engine::GitRows::Read read = [&](std::string& answer, std::string& why) {
        ++asked;
        answer = R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"ada"}}]})";
        why = "down";
        return up;
    };
    engine::GitRows::Rows got;
    std::string why;
    CHECK(rows.due() && !rows.get(read, got, why) && why == "down");
    CHECK(!rows.due() && !rows.get(read, got, why) && why == "down" && asked == 1);
    up = true;
    now += 10'000;
    CHECK(rows.due() && rows.get(read, got, why) && got.count("ada") == 1 && asked == 2);
    CHECK(!rows.due() && rows.get({}, got, why));
    up = false;
    now += 60'000;
    got.clear();
    CHECK(rows.due() && rows.get(read, got, why) && got.count("ada") == 1 && why.empty() && asked == 3);
    CHECK(!rows.due() && rows.get(read, got, why) && asked == 3);

    // A row read for one AI's start serves while no list has been read; a list replaces it.
    engine::GitRows cold("", [&] { return now; });
    cold.learn("nonsense");
    CHECK(!cold.get(read, got, why));
    cold.learn(R"({"result":{"status":"ok"},"items":[{"kind":"friend","fields":{"name":"bea","startup":{"git_name":"Bea B"}}}]})");
    CHECK(cold.get(read, got, why) && got.size() == 1 && got["bea"].git_name == "Bea B" && cold.now().count("bea") == 1);
    up = true;
    now += 10'000;
    CHECK(cold.get(read, got, why) && got.count("ada") == 1 && got.count("bea") == 0);
}

// A guard somebody else could change stops the start, of every AI.
void test_guard_refused() {
    std::string root, hooks;
    const fs::path at = fs::canonical(fs::temp_directory_path()) / ("nx_gg_guard_" + std::to_string(::getpid()));
    CHECK(engine::GitGrant::push_guard(at.string(), (at / "home").string(), root, hooks).ok() && hooks.empty());
    std::error_code ec;
    fs::create_directories(at / "real" / "git-hooks", ec);
    fs::create_directory_symlink(at / "real", at / "push-guard", ec);
    ::chmod((at / "real").c_str(), 0755);
    ::chmod((at / "real" / "git-hooks").c_str(), 0755);
    CHECK(engine::GitGrant::push_guard(at.string(), (at / "home").string(), root, hooks).ok() && hooks == (at / "real" / "git-hooks").string());
    ::chmod((at / "real" / "git-hooks").c_str(), 0775);
    CHECK(!engine::GitGrant::push_guard(at.string(), (at / "home").string(), root, hooks).ok());
    // v1's place serves when the server's own has none; the server's own goes first.
    const fs::path v1 = at / "home" / ".nexus" / "server" / "push-guard";
    fs::create_directories(v1 / "git-hooks", ec);
    ::chmod(v1.c_str(), 0755);
    ::chmod((v1 / "git-hooks").c_str(), 0755);
    CHECK(engine::GitGrant::push_guard((at / "none").string(), (at / "home").string(), root, hooks).ok() && hooks == (v1 / "git-hooks").string());
    fs::remove_all(at / "real", ec);
    CHECK(!engine::GitGrant::push_guard(at.string(), (at / "home").string(), root, hooks).ok());
    fs::remove_all(at, ec);
}

}  // namespace
#endif

int main(int argc, char** argv) {
#if defined(__linux__) || defined(__APPLE__)
    char exe[4096]{};
#if defined(__linux__)
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    g_self = n > 0 ? std::string(exe, static_cast<std::size_t>(n)) : std::string(argv[0]);
#else
    std::uint32_t size = sizeof(exe);
    std::error_code ec;
    if (_NSGetExecutablePath(exe, &size) == 0) g_self = fs::canonical(fs::path(exe), ec).string();
#endif
    ::signal(SIGPIPE, SIG_IGN);
    if (argc >= 2 && std::string(argv[1]) != "--only") {
        const int code = stand_in(argc, argv);
        ::_exit(code);
    }
    const std::string only = argc == 3 ? argv[2] : "";
    test_guard_refused();
    test_gateway_floods();
    test_registry_outage();
    if (only.empty() || only == "names") test_names_and_guard();
    if (only.empty() || only == "claude") test_harness(drivers::Harness::Claude, "claude");
    if (only.empty() || only == "codex") test_harness(drivers::Harness::Codex, "codex");
#else
    (void)argc;
    (void)argv;
#endif
    return check::finish("app_engine_git_grant_functional_test");
}
