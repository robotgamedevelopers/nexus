// Functional test for standalone C++17 tools/sprint (port of tools/sprint/functional_test.go).
// Runs a scratch sprint (its own PostgreSQL, Redis, bare git origin, and `nova-sprint run`,
// never the fleet's) and verifies:
//   1. An AI hooks in, takes a dealt card, sees a refusal after bus hook restart without
//      auto-hooking (SprintHook.tla), hooks in again itself, pushes work, and finishes through nexus-sprint.
//   2. `rehook_sprint` restores each AI's own hook in its own role across a bus hook restart
//      while leaving unhooked AIs unhooked.
// Requires nova-sprint, nova-bus, initdb, pg_ctl, psql, redis-server, and git on PATH (or pg bin).
#include "json.hpp"
#include "sprint.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <netinet/in.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace nexus::sprint_tool;
namespace fs = std::filesystem;

[[noreturn]] void fail(const std::string& msg) {
    std::cerr << "FAIL: " << msg << "\n";
    throw std::runtime_error(msg);
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

bool starts_with(const std::string& s, const std::string& pfx) {
    return s.size() >= pfx.size() && s.compare(0, pfx.size(), pfx) == 0;
}

std::string trim(const std::string& s) {
    std::size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    std::size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

int free_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) fail(std::string("socket: ") + std::strerror(errno));
    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        fail(std::string("bind: ") + std::strerror(errno));
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        fail(std::string("getsockname: ") + std::strerror(errno));
    }
    const int port = ::ntohs(addr.sin_port);
    ::close(fd);
    return port;
}

bool tcp_connect_ready(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(static_cast<uint16_t>(port));
    const int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    ::close(fd);
    return rc == 0;
}

std::string find_tool(const std::string& name) {
    if (const char* path_env = std::getenv("PATH")) {
        std::string p(path_env);
        std::size_t pos = 0;
        while (pos <= p.size()) {
            const std::size_t colon = p.find(':', pos);
            const std::string dir = (colon == std::string::npos) ? p.substr(pos) : p.substr(pos, colon - pos);
            if (!dir.empty()) {
                const fs::path cand = fs::path(dir) / name;
                if (::access(cand.c_str(), X_OK) == 0) return cand.string();
            }
            if (colon == std::string::npos) break;
            pos = colon + 1;
        }
    }
    const fs::path pg_root("/usr/lib/postgresql");
    std::error_code ec;
    if (fs::is_directory(pg_root, ec)) {
        std::vector<std::string> matches;
        for (const auto& entry : fs::directory_iterator(pg_root, ec)) {
            const fs::path cand = entry.path() / "bin" / name;
            if (::access(cand.c_str(), X_OK) == 0) matches.push_back(cand.string());
        }
        std::sort(matches.begin(), matches.end());
        if (!matches.empty()) return matches.back();
    }
    fail(name + " is needed and is not on the PATH (a fleet bench has it)");
}

pid_t spawn_bg(const std::vector<std::string>& argv, const std::vector<std::string>& env,
               const std::string& dir, const std::string& log_file = "") {
    const std::vector<std::string> env_clean = dedup_env(env);
    std::vector<char*> c_argv;
    c_argv.reserve(argv.size() + 1);
    for (const auto& a : argv) c_argv.push_back(const_cast<char*>(a.c_str()));
    c_argv.push_back(nullptr);

    std::vector<char*> c_env;
    c_env.reserve(env_clean.size() + 1);
    for (const auto& e : env_clean) c_env.push_back(const_cast<char*>(e.c_str()));
    c_env.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) fail(std::string("fork: ") + std::strerror(errno));
    if (pid == 0) {
        ::signal(SIGPIPE, SIG_DFL);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) ::close(devnull);
        }
        const int outfd = log_file.empty() ? ::open("/dev/null", O_WRONLY)
                                           : ::open(log_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (outfd >= 0) {
            ::dup2(outfd, STDOUT_FILENO);
            ::dup2(outfd, STDERR_FILENO);
            if (outfd > STDERR_FILENO) ::close(outfd);
        }
        if (!dir.empty() && ::chdir(dir.c_str()) != 0) ::_exit(127);
        ::execve(c_argv[0], c_argv.data(), c_env.data());
        ::_exit(127);
    }
    return pid;
}

void write_file(const fs::path& p, const std::string& content) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) fail("write_file failed: " + p.string());
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!f) fail("write_file flush failed: " + p.string());
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string find_schema_sql() {
    for (const auto& cand : std::vector<fs::path>{
             fs::path("../config/schema.sql"),
             fs::path("tools/config/schema.sql"),
         }) {
        std::error_code ec;
        if (fs::is_regular_file(cand, ec)) return fs::absolute(cand, ec).string();
    }
    fail("could not locate tools/config/schema.sql from working directory " + fs::current_path().string());
}

struct Scratch {
    std::string dir;
    std::vector<std::string> env;
    std::map<std::string, std::string> tools;
    Launcher launcher;
    std::string origin;
    std::vector<std::function<void()>> cleanups;

    ~Scratch() {
        for (auto it = cleanups.rbegin(); it != cleanups.rend(); ++it) {
            try {
                (*it)();
            } catch (...) {
            }
        }
        if (!dir.empty()) {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }

    std::string sh(const std::string& tool_name, const std::vector<std::string>& args) {
        RunSpec spec;
        spec.argv.push_back(tools.at(tool_name));
        spec.argv.insert(spec.argv.end(), args.begin(), args.end());
        spec.env = env;
        spec.dir = dir;
        spec.deadline_sec = 120;
        Result r;
        std::string err;
        if (!exec_run(spec, r, err) || r.code != 0) {
            std::ostringstream msg;
            msg << tool_name;
            for (const auto& a : args) msg << " " << a;
            msg << ": exit=" << r.code << " err=" << err << "\n" << r.output;
            fail(msg.str());
        }
        return trim(r.output);
    }

    Result sprint(const std::vector<std::string>& extra_env, const std::vector<std::string>& args) {
        RunSpec spec;
        spec.argv.push_back(tools.at("nova-sprint"));
        spec.argv.insert(spec.argv.end(), args.begin(), args.end());
        spec.env = env;
        spec.env.insert(spec.env.end(), extra_env.begin(), extra_env.end());
        spec.dir = dir;
        spec.deadline_sec = 120;
        Result r;
        std::string err;
        if (!exec_run(spec, r, err)) fail("nova-sprint failed to run: " + err);
        return r;
    }

    std::string must(const std::vector<std::string>& args) {
        Result r = sprint({}, args);
        if (r.code != 0) {
            std::ostringstream msg;
            msg << "nova-sprint";
            for (const auto& a : args) msg << " " << a;
            msg << ": exit " << r.code << "\n" << r.output;
            fail(msg.str());
        }
        return r.output;
    }

    Result mcp(const std::string& ai, const std::string& action, const std::vector<std::string>& args = {}) {
        std::ostringstream body;
        body << "{\"action\":" << json_quote(action);
        if (!args.empty()) {
            body << ",\"args\":[";
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (i > 0) body << ",";
                body << json_quote(args[i]);
            }
            body << "]";
        }
        body << "}";
        Result r;
        std::string err;
        auto runner = [](const RunSpec& spec, Result& res, std::string& rerr) {
            return exec_run(spec, res, rerr);
        };
        if (!call_sprint(Caller{ai, dir, false}, body.str(), launcher, runner, r, err)) {
            fail("the tool call " + body.str() + ": " + err);
        }
        return r;
    }

    std::function<void()> bus_hook(const std::string& name) {
        const pid_t pid = spawn_bg(
            {tools.at("nova-bus"), "hook", "--as", name, "--exec", "cat >/dev/null"},
            env, dir);
        auto stopped = std::make_shared<bool>(false);
        auto stop = [pid, stopped]() {
            if (!*stopped) {
                *stopped = true;
                ::kill(pid, SIGINT);
                int st = 0;
                const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (::waitpid(pid, &st, WNOHANG) == 0) {
                    if (std::chrono::steady_clock::now() >= dl) {
                        ::kill(pid, SIGKILL);
                        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
        };
        cleanups.push_back(stop);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (std::chrono::steady_clock::now() < deadline) {
            if (contains(sh("nova-bus", {"who"}), name + "\t")) return stop;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        fail(name + " never showed in nova-bus who");
    }

    void setup(const std::string& tag) {
        const fs::path base = fs::temp_directory_path() /
                              ("nexus-sprint-func-" + tag + "-" + std::to_string(::getpid()));
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::create_directories(base);
        dir = base.string();

        for (const auto& name : std::vector<std::string>{
                 "nova-sprint", "nova-bus", "initdb", "pg_ctl", "psql", "redis-server", "git"}) {
            tools[name] = find_tool(name);
        }
        const fs::path home = base / "home";
        fs::create_directories(home);

        const int pg = free_port();
        const int redis = free_port();
        const std::string admin = "postgres://nova_admin@127.0.0.1:" + std::to_string(pg) + "/postgres?sslmode=disable";
        const char* path_env = std::getenv("PATH");
        std::string full_path = path_env ? path_env : "/usr/bin:/bin";
        const std::string pg_bin = fs::path(tools.at("initdb")).parent_path().string();
        if (!pg_bin.empty() && full_path.find(pg_bin) == std::string::npos) {
            full_path = pg_bin + ":" + full_path;
        }
        env = {
            "HOME=" + home.string(),
            "PATH=" + full_path,
            "LC_ALL=C",
            "XDG_STATE_HOME=" + (base / "state").string(),
            "XDG_CONFIG_HOME=" + (base / "config").string(),
            "NOVA_BUS_REDIS=127.0.0.1:" + std::to_string(redis),
            "NOVA_PG_DSN=" + admin,
            "NOVA_SPRINT_PG_PASSWORD=scratch-sprint",
            "NOVA_SPRINT_BACKUP_DIR=" + (base / "backups").string(),
            "GIT_CONFIG_NOSYSTEM=1",
            "GIT_TERMINAL_PROMPT=0",
            "GIT_AUTHOR_NAME=scratch",
            "GIT_AUTHOR_EMAIL=scratch@sprint.test",
            "GIT_COMMITTER_NAME=scratch",
            "GIT_COMMITTER_EMAIL=scratch@sprint.test",
        };

        const std::string pg_data = (base / "pg").string();
        sh("initdb", {"-D", pg_data, "-U", "nova_admin", "--auth=trust", "-E", "UTF8", "--no-locale"});
        const std::string pg_ctl = tools.at("pg_ctl");
        cleanups.push_back([pg_ctl, pg_data, env_copy = env, dir_copy = dir]() {
            RunSpec spec;
            spec.argv = {pg_ctl, "-D", pg_data, "-m", "immediate", "-w", "stop"};
            spec.env = env_copy;
            spec.dir = dir_copy;
            spec.deadline_sec = 30;
            Result ignored;
            std::string ierr;
            (void)exec_run(spec, ignored, ierr);
        });
        sh("pg_ctl", {"-D", pg_data, "-w", "-l", (base / "pg.log").string(), "-o",
                      "-p " + std::to_string(pg) + " -k " + dir + " -c listen_addresses=127.0.0.1 -c fsync=off",
                      "start"});

        const pid_t redis_pid = spawn_bg(
            {tools.at("redis-server"), "--bind", "127.0.0.1", "--port", std::to_string(redis),
             "--save", "", "--appendonly", "no", "--dir", dir},
            env, dir);
        cleanups.push_back([redis_pid]() {
            ::kill(redis_pid, SIGKILL);
            int st = 0;
            while (::waitpid(redis_pid, &st, 0) < 0 && errno == EINTR) {}
        });
        const auto rdl = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!tcp_connect_ready(redis)) {
            if (std::chrono::steady_clock::now() >= rdl) fail("redis never listened");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        Result r_role = sprint({"NOVA_PG_ADMIN_PASSWORD=scratch-admin"}, {"--internal-setup-role-fresh"});
        if (r_role.code != 0) fail("the sprint role: exit " + std::to_string(r_role.code) + "\n" + r_role.output);
        Result r_store = sprint({}, {"--internal-store-setup"});
        if (r_store.code != 0 || !contains(r_store.output, "\"ready\":true")) {
            fail("the sprint store: exit " + std::to_string(r_store.code) + "\n" + r_store.output);
        }

        const std::string schema = find_schema_sql();
        sh("psql", {admin, "-v", "ON_ERROR_STOP=1", "-q", "-f", schema});
        sh("psql", {admin, "-v", "ON_ERROR_STOP=1", "-q", "-c",
                    "GRANT USAGE ON SCHEMA config TO nova_sprint; "
                    "GRANT SELECT ON ALL TABLES IN SCHEMA config TO nova_sprint; "
                    "INSERT INTO config.machines (name, \"user\", roles, cores, os, arch) "
                    "VALUES ('scratch', 'scratch', 'bench', 1, 'linux', 'amd64'); "
                    "INSERT INTO config.friends (name, harness, model, width, tiers, enabled) "
                    "VALUES ('stella', 'claude', 'm-stella', 1, 'flash,frontier,heavy,pro', true)"});

        launcher.sprint = tools.at("nova-sprint");
        launcher.env = env;
        launcher.dir = dir;
    }

    std::string origin0() {
        origin = (fs::path(dir) / "origin.git").string();
        sh("git", {"init", "-q", "--bare", "-b", "main", origin});
        const std::string seed = (fs::path(dir) / "seed").string();
        sh("git", {"clone", "-q", origin, seed});
        write_file(fs::path(seed) / "README", "scratch\n");
        sh("git", {"-C", seed, "add", "README"});
        sh("git", {"-C", seed, "commit", "-q", "-m", "base"});
        sh("git", {"-C", seed, "push", "-q", "origin", "HEAD:main"});
        return origin;
    }

    void coordinator() {
        (void)bus_hook("carol");
        must({"hook", "--as", "carol", "--role", "coordinator"});
        must({"start", "--reason", "scratch", "--as", "carol"});
        must({"identity", "--name", "scratch", "--email", "scratch@sprint.test", "--reason", "scratch", "--as", "carol"});
        std::string body = must({"policy", "show", "default", "--as", "carol"});
        const std::string needle = "return {\"bench\": {}";
        const std::size_t pos = body.find(needle);
        if (pos != std::string::npos) {
            body.replace(pos, needle.size(),
                         "return {\"bench\": {\"flash\": \"m/m\", \"pro\": \"m/m\", \"heavy\": \"m/m\", \"frontier\": \"m/m\"}");
        }
        const fs::path pfile = fs::path(dir) / "policy.star";
        write_file(pfile, body);
        must({"policy", "set", pfile.string(), "--reason", "scratch", "--as", "carol"});
        must({"stream", "add", "s", "--repo", origin0(), "--forge", "none", "--as", "carol"});
        const fs::path brief = fs::path(dir) / "c1.md";
        write_file(brief, "tier: pro\nPATHS: done.txt\nTEST: test -f done.txt\nDONE-WHEN: test -f done.txt\n\nWrite done.txt containing the word done.\n");
        must({"add", "--stream", "s", "--brief-file", brief.string(), "--as", "carol"});
    }

    void run_chooser() {
        std::vector<std::string> run_env = env;
        run_env.push_back("NOVA_SPRINT_MACHINE=scratch");
        const pid_t pid = spawn_bg(
            {tools.at("nova-sprint"), "run", "--listen", "127.0.0.1:" + std::to_string(free_port())},
            run_env, dir, (fs::path(dir) / "run.log").string());
        cleanups.push_back([pid]() {
            ::kill(pid, SIGINT);
            int st = 0;
            const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (::waitpid(pid, &st, WNOHANG) == 0) {
                if (std::chrono::steady_clock::now() >= dl) {
                    ::kill(pid, SIGKILL);
                    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
    }

    std::string run_log() const {
        std::string b = read_file(fs::path(dir) / "run.log");
        if (b.size() > 8000) b = b.substr(b.size() - 8000);
        return b;
    }

    bool hooked_now(const std::string& ai) {
        Result r = mcp(ai, "take", {"nothing@1"});
        if (r.code == 0) fail("a take of no card as " + ai + " succeeded:\n" + r.output);
        return !contains(r.output, "hook in first") && !contains(r.output, "not hooked in");
    }

    Result rehook_now(const std::string& ai) {
        Result r;
        std::string err;
        auto runner = [](const RunSpec& spec, Result& res, std::string& rerr) {
            return exec_run(spec, res, rerr);
        };
        if (!rehook_sprint(ai, launcher, runner, r, err)) fail("rehook " + ai + ": " + err);
        return r;
    }
};

void test_functional_an_ai_takes_and_finishes_through_the_tool() {
    Scratch s;
    s.setup("take-finish");
    s.coordinator();
    s.run_chooser();

    auto stop = s.bus_hook("stella");
    if (Result r = s.mcp("stella", "hook", {"--role", "worker"});
        r.code != 0 || !contains(r.output, "HOOKED stella role=worker")) {
        fail("hook through the tool: exit " + std::to_string(r.code) + "\n" + r.output);
    }

    if (Result r = s.mcp("stella", "take", {"nothing@1"});
        r.code != 1 || !contains(r.output, "SPRINT REFUSED take")) {
        fail("a take of no card: exit " + std::to_string(r.code) + "\n" + r.output);
    }

    // Wait for the deal via next --json
    std::string ref;
    const auto deal_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (ref.empty()) {
        if (std::chrono::steady_clock::now() >= deal_deadline) {
            Result nxt = s.mcp("stella", "next");
            fail("no card was dealt to stella; next says:\n" + nxt.output + "\nrun's log:\n" + s.run_log());
        }
        Result r = s.mcp("stella", "next", {"--json"});
        JsonValue v;
        std::string jerr;
        if (r.code == 0 && parse_json(r.output, v, jerr) && v.is_object()) {
            for (const char* key : {"ready", "working"}) {
                const JsonValue* arr = json_find_ci(v, key);
                if (!arr || !arr->is_array()) continue;
                for (const auto& elem : arr->arr) {
                    if (!elem.is_object()) continue;
                    const JsonValue* kind = json_find_ci(elem, "kind");
                    const JsonValue* id = json_find_ci(elem, "id");
                    const JsonValue* gen = json_find_ci(elem, "gen");
                    if (kind && kind->is_string() && kind->s == "work" &&
                        id && id->is_string() && gen && gen->is_number()) {
                        ref = id->s + "@" + std::to_string(static_cast<long long>(gen->is_int() ? gen->i : static_cast<std::int64_t>(gen->d)));
                        break;
                    }
                }
                if (!ref.empty()) break;
            }
        }
        if (ref.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    // Restart bus hook: take is refused with hook fix, no auto-hook; AI hooks in itself, then take works.
    stop();
    (void)s.bus_hook("stella");
    {
        Result r = s.mcp("stella", "take", {ref, "--json"});
        if (r.code != 1 || !contains(r.output, "hook in first") ||
            !contains(r.output, "nexus_sprint {\"action\":\"hook\",\"args\":[\"--role\",\"worker\"]}")) {
            fail("take after bus hook restart: exit " + std::to_string(r.code) + "\n" + r.output);
        }
    }
    {
        Result r = s.mcp("stella", "hook", {"--role", "worker"});
        if (r.code != 0 || !contains(r.output, "HOOKED stella role=worker")) {
            fail("hook again through tool: exit " + std::to_string(r.code) + "\n" + r.output);
        }
    }
    Result took = s.mcp("stella", "take", {ref, "--json"});
    if (took.code != 0) fail("take after hooking in again: exit " + std::to_string(took.code) + "\n" + took.output);

    const std::size_t brace = took.output.find('{');
    if (brace == std::string::npos) fail("take receipt has no json:\n" + took.output);
    JsonValue receipt;
    std::string jerr;
    if (!parse_json(took.output.substr(brace), receipt, jerr) || !receipt.is_object()) {
        fail("take receipt json does not parse: " + jerr + "\n" + took.output);
    }
    const JsonValue* br_v = json_find_ci(receipt, "branch");
    const JsonValue* base_v = json_find_ci(receipt, "base_sha");
    const JsonValue* ep_v = json_find_ci(receipt, "epoch");
    if (!br_v || !br_v->is_string() || br_v->s.empty() ||
        !base_v || !base_v->is_string() || base_v->s.empty() ||
        !ep_v || !ep_v->is_number()) {
        fail("take receipt missing fields:\n" + took.output);
    }
    const std::string branch = br_v->s;
    const std::string base_sha = base_v->s;
    const long long epoch = static_cast<long long>(ep_v->is_int() ? ep_v->i : static_cast<std::int64_t>(ep_v->d));

    const std::string clone = (fs::path(s.dir) / "stella").string();
    s.sh("git", {"clone", "-q", s.origin, clone});
    s.sh("git", {"-C", clone, "checkout", "-q", "-b", branch, base_sha});
    write_file(fs::path(clone) / "done.txt", "done\n");
    s.sh("git", {"-C", clone, "add", "done.txt"});
    s.sh("git", {"-C", clone, "commit", "-q", "-m", "write done.txt"});
    s.sh("git", {"-C", clone, "push", "-q", "origin", branch});
    const std::string head = s.sh("git", {"-C", clone, "rev-parse", "HEAD"});
    const std::string id = ref.substr(0, ref.find('@'));

    Result fin = s.mcp("stella", "finish", {ref, "--head", head, "--epoch", std::to_string(epoch)});
    if (fin.code != 0 || !contains(fin.output, "FINISHED " + id)) {
        fail("finish through tool: exit " + std::to_string(fin.code) + "\n" + fin.output);
    }
    const std::string show = s.must({"show", id, "--as", "carol"});
    if (!contains(show, head)) fail("card does not hold finished head " + head + ":\n" + show);
}

void test_functional_rehook_keeps_each_ais_own_hook() {
    Scratch s;
    s.setup("rehook");
    for (const auto& kv : s.env) {
        if (starts_with(kv, "NOVA_PG_DSN=")) {
            const std::string dsn = kv.substr(12);
            s.sh("psql", {dsn, "-v", "ON_ERROR_STOP=1", "-q", "-c",
                          "INSERT INTO config.friends (name, harness, model, width, tiers, enabled) "
                          "VALUES ('dave', 'claude', 'm-dave', 1, 'flash,frontier,heavy,pro', true)"});
        }
    }
    std::map<std::string, std::function<void()>> stops;
    stops["carol"] = s.bus_hook("carol");
    s.must({"hook", "--as", "carol", "--role", "coordinator"});
    s.must({"start", "--reason", "scratch", "--as", "carol"});
    s.must({"identity", "--name", "scratch", "--email", "scratch@sprint.test", "--reason", "scratch", "--as", "carol"});

    for (const char* ai_c : {"stella", "dave"}) {
        const std::string ai(ai_c);
        stops[ai] = s.bus_hook(ai);
        Result r = s.mcp(ai, "hook", {"--role", "worker"});
        if (r.code != 0 || !contains(r.output, "HOOKED " + ai + " role=worker")) {
            fail("hook " + ai + " through tool: exit " + std::to_string(r.code) + "\n" + r.output);
        }
    }
    if (Result r = s.mcp("dave", "unhook"); r.code != 0) {
        fail("unhook dave: exit " + std::to_string(r.code) + "\n" + r.output);
    }
    const bool st_h = s.hooked_now("stella");
    const bool dv_h = s.hooked_now("dave");
    if (!st_h || dv_h) {
        fail("before new bus hooks: stella=" + std::string(st_h ? "true" : "false") +
             " dave=" + std::string(dv_h ? "true" : "false") +
             "\nstella take: " + s.mcp("stella", "take", {"nothing@1"}).output +
             "\ndave take: " + s.mcp("dave", "take", {"nothing@1"}).output);
    }

    for (const char* ai_c : {"carol", "stella", "dave"}) {
        const std::string ai(ai_c);
        stops[ai]();
        stops[ai] = s.bus_hook(ai);
    }
    if (s.hooked_now("stella")) {
        fail("stella's sprint hook outlived her bus hook with no rehook");
    }

    for (const auto& [ai, want] : std::vector<std::pair<std::string, std::string>>{
             {"stella", "REHOOKED stella role=worker"},
             {"carol", "REHOOKED carol role=coordinator"},
             {"dave", "REHOOK NONE dave: "},
         }) {
        Result r = s.rehook_now(ai);
        if (r.code != 0 || !starts_with(r.output, want)) {
            fail("rehook " + ai + ": exit " + std::to_string(r.code) + "\n" + r.output);
        }
    }
    if (!s.hooked_now("stella") || s.hooked_now("dave")) {
        fail("after rehook: stella should be hooked in again and dave still not");
    }
    for (const auto& [ai, role] : std::vector<std::pair<std::string, std::string>>{
             {"stella", "worker"}, {"carol", "coordinator"}}) {
        const std::string show = s.must({"show", ai, "--as", "carol"});
        if (!contains(show, "\"role\": \"" + role + "\"")) {
            fail(ai + "'s row does not hold role " + role + ":\n" + show);
        }
    }
    Result again = s.rehook_now("stella");
    if (!starts_with(again.output, "REHOOK") || !s.hooked_now("stella")) {
        fail("rehook on current hook: exit " + std::to_string(again.code) + "\n" + again.output);
    }
}

}  // namespace

int main() {
    ::signal(SIGPIPE, SIG_IGN);
    try {
        test_functional_an_ai_takes_and_finishes_through_the_tool();
        std::cout << "PASS: test_functional_an_ai_takes_and_finishes_through_the_tool\n";
        test_functional_rehook_keeps_each_ais_own_hook();
        std::cout << "PASS: test_functional_rehook_keeps_each_ais_own_hook\n";
    } catch (const std::exception& e) {
        std::cerr << "nexus_sprint_functional_test failed: " << e.what() << "\n";
        return 1;
    }
    std::cout << "nexus_sprint_functional_test: 2 passed, 0 failed\n";
    return 0;
}
