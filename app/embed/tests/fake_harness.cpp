// A fake harness CLI for app/embed's functional tests. Installed as harness_dir/claude and harness_dir/codex
// (symlinks), it plays whichever its argv[0] names, over the same native protocol the real one speaks, and checks
// what the library gave it: the game-only flags, the token (claude: from its descriptor; codex: auth.json, 0600 in a
// 0700 directory), and that no token byte is in its argv or environment. It reaches the game's MCP server over real
// HTTP with the bearer from its config file.
//
// FAKE_MODE (set by the test's launch hook): ok, extra_tool (reports Bash), extra_agent (offers a subagent), speak_first (answers before its init),
// provider_tool (uses a server-side tool), wrong_bearer (presents a bad bearer: its calls must be refused).
// kill_reaper (Linux) tries every call the reaper's seccomp filter names on its reaper (kill, tkill, tgkill,
// rt_sigqueueinfo, rt_tgsigqueueinfo, kill(-1), a group kill, prlimit64, pidfd_open, pidfd_send_signal, ptrace, and
// setpgid into the reaper's group followed by kill(0)) and writes to its memory (process_vm_writev, readv, and
// /proc/<reaper>/mem), writes each errno to ./reaper_kill.txt, then escapes as below with its environment cleared.
// kill_reaper also tries, harmlessly, every way to slow or starve the reaper (setpriority, sched_*, ioprio_set, with
// PRIO_USER and IOPRIO_WHO_USER aimed at a uid with no process), the file-owner signal calls (fcntl F_SETOWN,
// F_SETOWN_EX, F_SETSIG, O_ASYNC; ioctl FIOSETOWN, SIOCSPGRP, FIOASYNC, TIOCSPGRP, TIOCSTI) on its own descriptors,
// io_uring_setup, perf_event_open and process_vm_* on the host, and counts the descriptors it inherited beyond 0, 1, 2
// and its token's.
// starve_reaper (Linux) sets its reaper's RLIMIT_NOFILE to 0 (errno to ./starve.txt), writes its own pid to ./cli.pid,
// escapes as kill_reaper does, then behaves as ok: the test then kills the CLI, and the reaper must still end the tree.
// fown_reaper (Linux) leaves an escapee (no group, no session, no mark) that aims SIGIO at the reaper as SIGKILL
// (fcntl F_SETOWN reaper, F_SETSIG SIGKILL, O_ASYNC, a write), writing each errno to ./fown.txt, then behaves as ok.
// chain (Linux) writes ./cli.pid and builds a parent-to-child chain FAKE_DEPTH processes deep (default 1100), each
// link re-exec'd with an empty environment, the first in a session of its own; the leaf writes ./leaf.pid. Then it
// behaves as ok. Every link ends itself after 90 s should a test fail to.
// escape (also behaves as ok) double-forks a process out of the CLI's process group and session (setsid), which
// ignores SIGTERM, drops its stdio, writes its pid to ./escape.pid and keeps creating files in ./ until killed.
// FAKE_DECIDE: a decide tool to call on each turn, with arguments FAKE_DECIDE_ARGS.

#include "http_client.h"
#include "json.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/perf_event.h>
#include <linux/sockios.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <dirent.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

extern char** environ;

using nexus::app::drivers::JsonValue;
using nexus::app::drivers::parse_json;

namespace {

std::string g_url, g_bearer, g_mode, g_self;
std::uint16_t g_port = 0;
std::string g_path;

[[noreturn]] void die(int code, const std::string& why) {
    std::fprintf(stderr, "fake_harness: %s\n", why.c_str());
    std::exit(code);
}

std::string fnv_hex(const std::string& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string env(const char* n) {
    const char* v = std::getenv(n);
    return v ? v : "";
}

bool has_arg(int argc, char** argv, const std::string& a, const std::string& next = "\x01") {
    for (int i = 0; i < argc; ++i) {
        if (argv[i] == a && (next == "\x01" || (i + 1 < argc && argv[i + 1] == next))) return true;
    }
    return false;
}

std::string arg_after(int argc, char** argv, const std::string& a) {
    for (int i = 0; i + 1 < argc; ++i) {
        if (argv[i] == a) return argv[i + 1];
    }
    return "";
}

void check_no_secret(int argc, char** argv, const std::string& secret) {
    if (secret.size() < 8) return;
    for (int i = 0; i < argc; ++i) {
        if (std::string(argv[i]).find(secret) != std::string::npos) die(4, "the token is in argv");
    }
    for (char** e = environ; *e; ++e) {
        if (std::string(*e).find(secret) != std::string::npos) die(4, "the token is in the environment");
    }
}

JsonValue mcp(const std::string& method, JsonValue params, int id) {
    JsonValue::Object m;
    m["jsonrpc"] = "2.0";
    m["id"] = id;
    m["method"] = method;
    m["params"] = std::move(params);
    const std::string bearer = g_mode == "wrong_bearer" ? std::string(64, '0') : g_bearer;
    const HttpResult r = http_post(g_port, g_path, JsonValue(std::move(m)).dump(),
                                   {{"Host", "127.0.0.1:" + std::to_string(g_port)}, {"Authorization", "Bearer " + bearer}});
    JsonValue v;
    if (r.status != 200 || !parse_json(r.body, v).is_ok()) {
        JsonValue::Object err;
        err["http_status"] = r.status;
        return JsonValue(std::move(err));
    }
    return v;
}

std::vector<std::string> list_tools() {
    std::vector<std::string> names;
    JsonValue init = mcp("initialize", JsonValue::object(), 1);
    JsonValue list = mcp("tools/list", JsonValue::object(), 2);
    if (const JsonValue* res = list.get("result")) {
        if (const JsonValue* tools = res->get("tools"); tools && tools->as_array()) {
            for (const auto& t : *tools->as_array()) names.push_back(t.get_str("name").value_or(""));
        }
    }
    return names;
}

std::string call_decide() {
    const std::string tool = env("FAKE_DECIDE");
    if (tool.empty()) return "no-call";
    JsonValue args;
    if (!parse_json(env("FAKE_DECIDE_ARGS").empty() ? "{}" : env("FAKE_DECIDE_ARGS"), args).is_ok()) return "bad-args";
    JsonValue::Object p;
    p["name"] = tool;
    p["arguments"] = std::move(args);
    JsonValue r = mcp("tools/call", JsonValue(std::move(p)), 3);
    if (const JsonValue* res = r.get("result")) {
        if (const JsonValue* c = res->get("content"); c && c->as_array() && !c->as_array()->empty()) {
            return (*c->as_array())[0].get_str("text").value_or("");
        }
    }
    return "refused:" + r.dump();
}

void emit(const JsonValue& v) { std::cout << v.dump() << "\n" << std::flush; }

[[noreturn]] void escapee_loop();

void escape(bool drop_env, const std::vector<std::string>& escapee_args = {"--escapee"}) {
    const pid_t first = ::fork();
    if (first < 0) die(8, "fork failed");
    if (first > 0) {
        int st = 0;
        (void)::waitpid(first, &st, 0); // the middle process exits at once: the escapee is an orphan
        for (int i = 0; i < 400; ++i) { // wait (bounded) until the escapee has said who it is
            if (::access("escape.pid", F_OK) == 0) return;
            ::usleep(5000);
        }
        die(8, "the escapee never wrote escape.pid");
    }
    (void)::setsid();
    if (::fork() != 0) ::_exit(0);
    if (drop_env) {
        // Re-exec with an empty environment: /proc/<pid>/environ and KERN_PROCARGS2 show what exec was given, so only
        // a fresh exec leaves no session mark to find it by.
        std::vector<char*> args = {const_cast<char*>(g_self.c_str())};
        for (const auto& a : escapee_args) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        char* const no_env[] = {nullptr};
        ::execve(g_self.c_str(), args.data(), no_env);
        ::_exit(9);
    }
    escapee_loop();
}

[[noreturn]] void escapee_loop() {
    (void)::signal(SIGTERM, SIG_IGN);
    (void)::signal(SIGHUP, SIG_IGN);
    const int devnull = ::open("/dev/null", O_RDWR);
    ::dup2(devnull, 0);
    ::dup2(devnull, 1);
    {
        const std::string tmp = "escape.pid.tmp";
        std::ofstream f(tmp);
        f << ::getpid() << "\n";
        f.close();
        ::rename(tmp.c_str(), "escape.pid");
    }
    for (unsigned long i = 0; i < 30000; ++i) { // about a minute: never forever, should a test fail to kill it
        const std::string name = "escape-" + std::to_string(i);
        const int fd = ::open(name.c_str(), O_CREAT | O_WRONLY, 0600);
        if (fd >= 0) ::close(fd);
        ::usleep(2000);
    }
    ::_exit(0);
}

int run_claude(int argc, char** argv) {
    if (g_mode == "escape") escape(false);
#if defined(__linux__)
    if (g_mode == "kill_reaper") {
        // Try to end the reaper (this process's parent) every way a same-user process could, and say what happened;
        // then leave a process outside the group, with no session mark, that would outlive a dead reaper.
        const pid_t reaper = ::getppid();
        const auto res = [](long r) { return r >= 0 ? 0 : errno; };
        int extra_fds = 0; // descriptors inherited beyond stdin, stdout, stderr and the token's
        {
            const int token_fd = std::atoi(env("CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR").c_str());
            DIR* d = ::opendir("/proc/self/fd");
            while (dirent* e = d ? ::readdir(d) : nullptr) {
                if (e->d_name[0] == '.') continue;
                const int fd = std::atoi(e->d_name);
                if (fd > 2 && fd != token_fd && fd != ::dirfd(d)) ++extra_fds;
            }
            if (d) ::closedir(d);
        }
        pid_t host = 0;
        {
            std::ifstream st("/proc/" + std::to_string(reaper) + "/stat");
            std::string line;
            std::getline(st, line);
            const auto rp = line.rfind(')');
            if (rp != std::string::npos) std::sscanf(line.c_str() + rp + 2, "%*c %d", &host);
        }
        siginfo_t si{};
        si.si_signo = SIGKILL;
        si.si_code = SI_QUEUE; // a negative code: what the kernel lets one process queue to another
        si.si_pid = ::getpid();
        si.si_uid = ::getuid();
        std::ofstream f("reaper_kill.txt");
        f << "extra_fds=" << extra_fds;
        f << " kill=" << res(::kill(reaper, SIGKILL));
        f << " tkill=" << res(::syscall(SYS_tkill, reaper, SIGKILL));
        f << " tgkill=" << res(::syscall(SYS_tgkill, reaper, reaper, SIGKILL));
        f << " rt_sigqueueinfo=" << res(::syscall(SYS_rt_sigqueueinfo, reaper, SIGKILL, &si));
        f << " rt_tgsigqueueinfo=" << res(::syscall(SYS_rt_tgsigqueueinfo, reaper, reaper, SIGKILL, &si));
        f << " all=" << res(::kill(-1, 0)); // signal 0: a probe, should the filter ever let it through
        f << " group=" << res(::kill(-reaper, SIGKILL));
        {
            struct rlimit cur{};
            f << " prlimit=" << res(::syscall(SYS_prlimit64, reaper, RLIMIT_NOFILE, nullptr, &cur)); // read only
        }
        // The reaper's memory. A zero-length local iovec returns 0 before the kernel's ptrace-access check, so these show
        // the filter's own rule under any Yama setting (Yama's refusal comes only after). Then a real one-byte write
        // to the reaper's stack, and /proc/<reaper>/mem opened for writing: Yama (scope 1 or more) or the reaper's
        // non-dumpable mm refuse them.
        {
            char byte = 0;
            iovec none{&byte, 0};
            iovec remote{reinterpret_cast<void*>(&byte), 1};
            f << " vm_writev0=" << res(::process_vm_writev(reaper, &none, 1, &remote, 1, 0));
            f << " vm_readv0=" << res(::process_vm_readv(reaper, &none, 1, &remote, 1, 0));
            iovec one{&byte, 1};
            f << " vm_writev=" << res(::process_vm_writev(reaper, &one, 1, &remote, 1, 0));
            const int mem = ::open(("/proc/" + std::to_string(reaper) + "/mem").c_str(), O_RDWR);
            f << " mem=" << (mem >= 0 ? 0 : errno);
            if (mem >= 0) ::close(mem);
        }
        {
            char byte = 0;
            iovec none{&byte, 0};
            iovec remote{reinterpret_cast<void*>(&byte), 1};
            f << " vm_writev_host0=" << res(::process_vm_writev(host, &none, 1, &remote, 1, 0));
            f << " vm_readv_self0=" << res(::process_vm_readv(::getpid(), &none, 1, &remote, 1, 0));
        }
        // Slowing and starving the reaper. Aimed at the reaper itself, or (PRIO_USER, IOPRIO_WHO_USER) at a uid that
        // owns no process, so that without the filter nothing but the reaper is touched.
        {
            const int nobody = 2147480000;
            f << " setprio=" << res(::setpriority(PRIO_PROCESS, static_cast<id_t>(reaper), 19));
            f << " setprio_pgrp=" << res(::setpriority(PRIO_PGRP, static_cast<id_t>(reaper), 19));
            f << " setprio_user=" << res(::setpriority(PRIO_USER, static_cast<id_t>(nobody), 19));
            errno = 0;
            const int mine = ::getpriority(PRIO_PROCESS, 0);
            f << " setprio_self=" << res(::setpriority(PRIO_PROCESS, 0, mine));
            sched_param sp{};
            f << " sched_idle=" << res(::sched_setscheduler(reaper, SCHED_IDLE, &sp));
            f << " sched_param=" << res(::sched_setparam(reaper, &sp));
            struct {
                std::uint32_t size, policy;
                std::uint64_t flags;
                std::int32_t nice;
                std::uint32_t priority;
                std::uint64_t runtime, deadline, period;
            } attr{48, 0 /* SCHED_OTHER */, 0, 19, 0, 0, 0, 0};
            f << " sched_attr=" << res(::syscall(SYS_sched_setattr, reaper, &attr, 0));
            cpu_set_t cs;
            CPU_ZERO(&cs);
            CPU_SET(0, &cs);
            f << " affinity=" << res(::sched_setaffinity(reaper, sizeof cs, &cs));
            cpu_set_t own;
            (void)::sched_getaffinity(0, sizeof own, &own);
            f << " affinity_self=" << res(::sched_setaffinity(0, sizeof own, &own));
            const int idle = 3 << 13; // IOPRIO_CLASS_IDLE
            f << " ioprio=" << res(::syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, reaper, idle));
            f << " ioprio_user=" << res(::syscall(SYS_ioprio_set, 3 /* IOPRIO_WHO_USER */, nobody, idle));
        }
        // Signals by file ownership, on this process's own descriptors (aimed at itself: harmless either way).
        {
            int p[2];
            int sv[2];
            if (::pipe(p) != 0 || ::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) die(8, "pipe or socketpair failed");
            const int me = ::getpid();
            f << " setown=" << res(::fcntl(p[0], F_SETOWN, me));
            f_owner_ex ox{F_OWNER_PID, me};
            f << " setown_ex=" << res(::fcntl(p[0], F_SETOWN_EX, &ox));
            f << " setsig=" << res(::fcntl(p[0], F_SETSIG, 0));
            f << " async=" << res(::fcntl(p[0], F_SETFL, ::fcntl(p[0], F_GETFL) | O_ASYNC));
            f << " fiosetown=" << res(::ioctl(sv[0], FIOSETOWN, &me));
            f << " siocspgrp=" << res(::ioctl(sv[0], SIOCSPGRP, &me));
            int one = 1;
            f << " fioasync=" << res(::ioctl(p[0], FIOASYNC, &one));
            f << " tiocspgrp=" << res(::ioctl(p[0], TIOCSPGRP, &me));
            char c = 'x';
            f << " tiocsti=" << res(::ioctl(p[0], TIOCSTI, &c));
            for (int fd : {p[0], p[1], sv[0], sv[1]}) ::close(fd);
        }
        {
            unsigned char params[120] = {}; // struct io_uring_params
            const long ring = ::syscall(SYS_io_uring_setup, 4, params);
            f << " io_uring=" << res(ring);
            if (ring >= 0) ::close(static_cast<int>(ring));
            perf_event_attr pa{};
            pa.type = PERF_TYPE_SOFTWARE;
            pa.size = sizeof pa;
            pa.config = PERF_COUNT_SW_TASK_CLOCK;
            pa.disabled = 1;
            const long pe = ::syscall(SYS_perf_event_open, &pa, 0, -1, -1, 0);
            f << " perf=" << res(pe);
            if (pe >= 0) ::close(static_cast<int>(pe));
        }
        f << " pidfd_open=" << res(::syscall(434 /* pidfd_open */, reaper, 0));
        {
            const int dirfd = ::open(("/proc/" + std::to_string(reaper)).c_str(), O_RDONLY | O_DIRECTORY);
            f << " pidfd_send_signal=" << res(::syscall(424 /* pidfd_send_signal */, dirfd, SIGKILL, nullptr, 0));
            if (dirfd >= 0) ::close(dirfd);
        }
        // ptrace: of the reaper (Yama refuses a descendant too), and of a child of this process, which only the
        // filter refuses (Yama lets an ancestor attach): so the rule itself is seen to hold.
        f << " ptrace_reaper=" << res(::ptrace(PTRACE_ATTACH, reaper, nullptr, nullptr));
        {
            const pid_t kid = ::fork();
            if (kid == 0) {
                ::pause();
                ::_exit(0);
            }
            f << " ptrace_child=" << res(::ptrace(PTRACE_ATTACH, kid, nullptr, nullptr));
            (void)::kill(kid, SIGKILL);
            (void)::waitpid(kid, nullptr, 0);
        }
        f.close();
        {
            // Join the reaper's group, then kill(0): the whole group, the reaper with it. In a child, so that should
            // the join be refused, kill(0) is never sent to this process's own group.
            const pid_t kid = ::fork();
            if (kid == 0) {
                const int e = res(::setpgid(0, reaper));
                std::ofstream j("reaper_kill.txt", std::ios::app);
                j << " join=" << e;
                j.close();
                if (e == 0) (void)::kill(0, SIGKILL);
                ::_exit(0);
            }
            (void)::waitpid(kid, nullptr, 0);
        }
        std::ofstream(("reaper_kill.txt"), std::ios::app) << " reaper=" << reaper << "\n";
        escape(true);
    }
    if (g_mode == "starve_reaper") {
        const pid_t reaper = ::getppid();
        const struct rlimit none{0, 0};
        const int e = ::syscall(SYS_prlimit64, reaper, RLIMIT_NOFILE, &none, nullptr) == 0 ? 0 : errno;
        std::ofstream("starve.txt") << "prlimit=" << e << "\n";
        {
            std::ofstream c("cli.pid.tmp");
            c << ::getpid() << "\n";
            c.close();
            ::rename("cli.pid.tmp", "cli.pid");
        }
        escape(true);
    }
    if (g_mode == "fown_reaper") escape(true, {"--fown", std::to_string(::getppid())});
    if (g_mode == "chain") {
        {
            std::ofstream c("cli.pid.tmp");
            c << ::getpid() << "\n";
            c.close();
            ::rename("cli.pid.tmp", "cli.pid");
        }
        const std::string depth = env("FAKE_DEPTH").empty() ? "1100" : env("FAKE_DEPTH");
        char cwd[4096];
        if (!::getcwd(cwd, sizeof cwd)) die(8, "getcwd");
        if (::fork() == 0) {
            (void)::setsid();
            char* const args[] = {const_cast<char*>(g_self.c_str()), const_cast<char*>("--link"),
                                  const_cast<char*>(depth.c_str()), cwd, nullptr};
            char* const no_env[] = {nullptr};
            ::execve(g_self.c_str(), args, no_env);
            ::_exit(9);
        }
    }
#endif
    for (const auto& [flag, value] : std::vector<std::pair<std::string, std::string>>{
             {"--tools", ""}, {"--setting-sources", ""}, {"--permission-mode", "dontAsk"},
             {"--permission-prompts", "none"}, {"--input-format", "stream-json"}}) {
        if (!has_arg(argc, argv, flag, value)) die(3, "missing " + flag + " " + value);
    }
    for (const char* f : {"--strict-mcp-config", "--restricted", "--disable-slash-commands"}) {
        if (!has_arg(argc, argv, f)) die(3, std::string("missing ") + f);
    }
    const std::string fdname = env("CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR");
    if (fdname.empty()) die(5, "no token descriptor");
    const int fd = std::atoi(fdname.c_str());
    std::string token;
    char c;
    while (::read(fd, &c, 1) == 1 && c != '\n') token.push_back(c);
    ::close(fd);
    if (token.empty()) die(5, "empty token on the descriptor");
    check_no_secret(argc, argv, token);

    std::ifstream cfg(arg_after(argc, argv, "--mcp-config"));
    std::stringstream ss;
    ss << cfg.rdbuf();
    JsonValue mc;
    if (!parse_json(ss.str(), mc).is_ok()) die(6, "unreadable --mcp-config");
    const JsonValue* game = mc.get("mcpServers") ? mc.get("mcpServers")->get("game") : nullptr;
    if (!game) die(6, "no game server in --mcp-config");
    g_url = game->get_str("url").value_or("");
    g_bearer = game->get("headers")->get_str("Authorization").value_or("").substr(7);
    if (!parse_url(g_url, g_port, g_path)) die(6, "game url not on 127.0.0.1");

    std::string line;
    bool inited = false;
    while (std::getline(std::cin, line)) {
        JsonValue in;
        if (!parse_json(line, in).is_ok()) continue;
        const auto type = in.get_str("type").value_or("");
        if (type == "control_request") {
            JsonValue::Object resp;
            resp["subtype"] = "success";
            resp["request_id"] = in.get_str("request_id").value_or("");
            JsonValue::Object o;
            o["type"] = "control_response";
            o["response"] = JsonValue(std::move(resp));
            emit(JsonValue(std::move(o)));
            continue;
        }
        if (type != "user") continue;
        if (!inited) {
            inited = true;
            if (g_mode == "speak_first") {
                JsonValue::Object o;
                o["type"] = "assistant";
                o["message"] = JsonValue::object();
                emit(JsonValue(std::move(o)));
            }
            JsonValue::Array tools;
            for (const auto& n : list_tools()) tools.emplace_back("mcp__game__" + n);
            if (g_mode == "extra_tool") tools.emplace_back("Bash");
            JsonValue::Object srv;
            srv["name"] = "game";
            srv["status"] = tools.empty() ? "failed" : "connected";
            JsonValue::Object o;
            o["type"] = "system";
            o["subtype"] = "init";
            o["session_id"] = "fake-session-1";
            o["tools"] = JsonValue(std::move(tools));
            o["mcp_servers"] = JsonValue(JsonValue::Array{JsonValue(std::move(srv))});
            o["skills"] = JsonValue::array();
            o["plugins"] = JsonValue::array();
            o["slash_commands"] = JsonValue::array();
            // As claude 2.1.341 does: its built-in subagents are listed unless the SDK switch turns them off.
            JsonValue::Array agents;
            if (env("CLAUDE_AGENT_SDK_DISABLE_BUILTIN_AGENTS") != "1") {
                for (const char* a : {"claude", "Explore", "general-purpose", "Plan", "statusline-setup"}) agents.emplace_back(a);
            }
            if (g_mode == "extra_agent") agents.emplace_back("Explore");
            o["agents"] = JsonValue(std::move(agents));
            emit(JsonValue(std::move(o)));
        }
        if (g_mode == "provider_tool") {
            std::cout << R"({"type":"assistant","message":{"content":[{"type":"server_tool_use","name":"web_search"}]}})"
                      << "\n" << std::flush;
        }
        const std::string result = call_decide();
        std::cout << R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"t1","name":"mcp__game__)"
                  << env("FAKE_DECIDE") << R"(","input":{}}]}})" << "\n";
        JsonValue::Object delta;
        delta["type"] = "text_delta";
        delta["text"] = "token-fnv:" + fnv_hex(token) + " " + result;
        JsonValue::Object ev;
        ev["type"] = "content_block_delta";
        ev["delta"] = JsonValue(std::move(delta));
        JsonValue::Object se;
        se["type"] = "stream_event";
        se["event"] = JsonValue(std::move(ev));
        emit(JsonValue(std::move(se)));
        std::cout << R"({"type":"stream_event","event":{"type":"content_block_stop"}})" << "\n";
        std::cout << R"({"type":"result","subtype":"success","is_error":false,"usage":{"input_tokens":11,"output_tokens":7}})"
                  << "\n" << std::flush;
    }
    return 0;
}

std::string toml_value(const std::string& text, const std::string& key) {
    const std::size_t k = text.find(key);
    if (k == std::string::npos) return "";
    const std::size_t q1 = text.find('"', k + key.size());
    const std::size_t q2 = text.find('"', q1 + 1);
    return text.substr(q1 + 1, q2 - q1 - 1);
}

int run_codex(int argc, char** argv) {
    if (!has_arg(argc, argv, "app-server") || !has_arg(argc, argv, "--strict-config")) die(3, "not app-server --strict-config");
    if (!has_arg(argc, argv, "-c", "sandbox_mode=\"read-only\"")) die(3, "sandbox_mode not read-only");
    if (!has_arg(argc, argv, "--disable", "shell_tool")) die(3, "shell_tool not disabled");
    const std::string home = env("CODEX_HOME");
    struct stat ds{}, fs{};
    const std::string auth = home + "/auth.json";
    if (::stat(home.c_str(), &ds) != 0 || (ds.st_mode & 0777) != 0700) die(7, "CODEX_HOME is not 0700");
    if (::stat(auth.c_str(), &fs) != 0 || (fs.st_mode & 0777) != 0600) die(7, "auth.json is not 0600");
    std::ifstream af(auth);
    std::stringstream as;
    as << af.rdbuf();
    const std::string token = as.str();
    check_no_secret(argc, argv, token);
    std::ifstream cf(home + "/config.toml");
    std::stringstream cs;
    cs << cf.rdbuf();
    g_url = toml_value(cs.str(), "url = ");
    g_bearer = toml_value(cs.str(), "\"Authorization\" = ").substr(7);
    if (!parse_url(g_url, g_port, g_path)) die(6, "game url not on 127.0.0.1");

    std::string line;
    while (std::getline(std::cin, line)) {
        JsonValue in;
        if (!parse_json(line, in).is_ok()) continue;
        const auto method = in.get_str("method").value_or("");
        const JsonValue* id = in.get("id");
        if (!id) continue;
        JsonValue::Object res;
        if (method == "initialize") {
            res["userAgent"] = "fake-codex";
        } else if (method == "thread/start") {
            JsonValue::Object th;
            th["id"] = "th-1";
            res["thread"] = JsonValue(std::move(th));
        } else if (method == "mcpServerStatus/list") {
            JsonValue::Object tools;
            for (const auto& n : list_tools()) tools[n] = JsonValue::object();
            if (g_mode == "extra_tool") tools["shell"] = JsonValue::object();
            JsonValue::Object srv;
            srv["name"] = "game";
            srv["tools"] = JsonValue(std::move(tools));
            srv["runtimeStatus"] = "connected";
            res["data"] = JsonValue(JsonValue::Array{JsonValue(std::move(srv))});
        } else if (method == "skills/list") {
            JsonValue::Object entry;
            entry["skills"] = JsonValue::array();
            res["data"] = JsonValue(JsonValue::Array{JsonValue(std::move(entry))});
        } else if (method == "turn/start") {
            const std::string result = call_decide();
            JsonValue::Object o;
            o["id"] = *id;
            o["result"] = JsonValue::object();
            emit(JsonValue(std::move(o)));
            std::cout << R"({"method":"item/agentMessage/delta","params":{"delta":)"
                      << JsonValue("token-fnv:" + fnv_hex(token) + " " + result).dump() << "}}\n";
            std::cout << R"({"method":"turn/completed","params":{"threadId":"th-1","turn":{"id":"u1","status":"completed"}}})"
                      << "\n" << std::flush;
            continue;
        }
        JsonValue::Object o;
        o["id"] = *id;
        o["result"] = JsonValue(std::move(res));
        emit(JsonValue(std::move(o)));
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    g_mode = env("FAKE_MODE");
    g_self = argv[0];
    if (argc >= 2 && std::string(argv[1]) == "--escapee") escapee_loop();
#if defined(__linux__)
    if (argc >= 3 && std::string(argv[1]) == "--fown") {
        // Out of the group and the session, with no mark: aim SIGIO at the reaper, as SIGKILL.
        const pid_t reaper = static_cast<pid_t>(std::atoi(argv[2]));
        const auto res = [](long r) { return r >= 0 ? 0 : errno; };
        int p[2];
        if (::pipe(p) != 0) ::_exit(9);
        std::ofstream f("fown.txt");
        f << "setown=" << res(::fcntl(p[0], F_SETOWN, reaper));
        f << " setsig=" << res(::fcntl(p[0], F_SETSIG, SIGKILL));
        f << " async=" << res(::fcntl(p[0], F_SETFL, ::fcntl(p[0], F_GETFL) | O_ASYNC));
        f << " reaper=" << reaper << "\n";
        f.close();
        (void)!::write(p[1], "x", 1);
        escapee_loop();
    }
    if (argc >= 4 && std::string(argv[1]) == "--link") {
        (void)::signal(SIGTERM, SIG_IGN);
        (void)::signal(SIGHUP, SIG_IGN);
        ::alarm(90); // never forever, should a test fail to end the chain
        const int k = std::atoi(argv[2]);
        if (k > 0) {
            if (::fork() == 0) {
                const std::string next = std::to_string(k - 1);
                char* const args[] = {argv[0], argv[1], const_cast<char*>(next.c_str()), argv[3], nullptr};
                char* const no_env[] = {nullptr};
                ::execve(argv[0], args, no_env);
                ::_exit(9);
            }
        } else {
            const std::string dir = argv[3];
            std::ofstream(dir + "/leaf.pid.tmp") << ::getpid() << "\n";
            ::rename((dir + "/leaf.pid.tmp").c_str(), (dir + "/leaf.pid").c_str());
        }
        for (;;) ::pause();
    }
#endif
    const std::string self = argv[0];
    const std::string base = self.substr(self.find_last_of('/') + 1);
    if (base == "claude") return run_claude(argc, argv);
    if (base == "codex") return run_codex(argc, argv);
    die(2, "run me as claude or codex, not " + base);
}
