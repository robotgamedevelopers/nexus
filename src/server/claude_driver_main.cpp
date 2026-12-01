// TRACER BULLET, NOT THE PRODUCT (src/driver/claude_stream.h): `nexus server claude-driver`, the Claude driver as a
// verb of the one program, with no Node and no Agent SDK. The server starts it as any driver (a drivers file line
// `driver claude <nexus> server claude-driver`), and it starts the claude CLI over stream-json, as the SDK did:
//
//   nexus server claude-driver --cwd <dir> [--resume <id>] [--model <m>] [--effort <e>] [--policy <bundle>]
//                              [--claude <program>]
//
// How Claude is started and what it is told first is the server policy's decide("claude_harness")
// (policy/rules/server/claude.star); --policy names the applied bundle (absent: the packaged rules), and --claude
// replaces the table's program (the tests' fake Claude). Its own wiring: one poll loop over the server's lines on
// standard input and Claude's on its standard output, Claude's standard error passed through to the server's log.
//
// What the tracer leaves out, each a layer of the plan: the wall (sandbox settings, deny rules, the PreToolUse hook,
// the token on a descriptor, the scrubbed environment), the served tools, settings, steering, secrets, wakes and
// child agents, --check, --limit, and non-blocking writes with backpressure.

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "driver/claude_stream.h"
#include "policy/host.h"
#include "pr/json.h"

extern char** environ;

namespace nexus::server {

namespace {

using driver::claude::Output;
using driver::claude::Stream;
using driver::claude::Table;

PrStringView pr(std::string_view s) { return PrStringView{s.data(), s.size()}; }

// Claude's lines can be far longer than the driver protocol's (a tool's whole result): a judgement, not measured.
constexpr std::size_t kMaxClaudeLine = 64u << 20;

bool writeAll(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        bytes.remove_prefix(std::size_t(n));
    }
    return true;
}

void toServer(const driver::DriverMessage& m) {
    const driver::Encoded e = driver::encode(m);
    if (e.error.empty()) writeAll(STDOUT_FILENO, e.line);
    else std::fprintf(stderr, "nexus claude-driver: could not write a message: %s\n", e.error.c_str());
}

int fail(const std::string& cause, const std::string& fix) {
    toServer(driver::Hello{driver::kProtocolVersion, "claude", {}});
    toServer(driver::Error{cause, fix, std::nullopt, driver::ErrorCode::Other});
    return 1;
}

struct Harness {
    std::string program;
    std::vector<std::string> args;
    Table table;
};

// The server policy's claude_harness answer, or why it cannot be had.
bool harnessOf(const std::string& policy, const std::string& context, Harness& h, std::string& why) {
    policy::Host host("server");
    const std::string answer = host.decide(policy, "claude_harness", context, why);
    if (!why.empty()) return false;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    PrJson* d = doc.get();
    if (!prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        why = "claude_harness must return {program, args, initialize, summary_keys}";
        return false;
    }
    auto strings = [&](const char* key, std::vector<std::string>& out) {
        const PrJsonValueIndex list = prJsonMember(d, 0, pr(key));
        if (list == kPrJsonMissing || prJsonKind(d, list) != PrJsonKind_Array) return false;
        for (std::uint32_t i = 0; i < prJsonCount(d, list); ++i) {
            const PrJsonValueIndex item = prJsonElement(d, list, i);
            if (prJsonKind(d, item) != PrJsonKind_String) return false;
            const PrStringView s = prJsonString(d, item);
            out.emplace_back(s.data, s.size);
        }
        return true;
    };
    const PrJsonValueIndex program = prJsonMember(d, 0, pr("program"));
    const PrJsonValueIndex init = prJsonMember(d, 0, pr("initialize"));
    if (program == kPrJsonMissing || prJsonKind(d, program) != PrJsonKind_String || !strings("args", h.args) ||
        !strings("summary_keys", h.table.summaryKeys) || init == kPrJsonMissing ||
        prJsonKind(d, init) != PrJsonKind_Object) {
        why = "claude_harness must return {program: string, args: [string], initialize: {...}, summary_keys: [string]}";
        return false;
    }
    const PrStringView p = prJsonString(d, program);
    h.program.assign(p.data, p.size);
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterValue(w.get(), d, init);
    const PrStringView t = prJsonWriterText(w.get());
    h.table.initialize.assign(t.data, t.size);
    return true;
}

std::string contextOf(const std::string& cwd, const std::string& resume, const std::string& model,
    const std::string& effort) {
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> w(prJsonWriterCreate(), prJsonWriterDestroy);
    prJsonWriterBeginObject(w.get());
    const std::pair<const char*, const std::string*> fields[] = {{"cwd", &cwd}, {"resume", &resume},
        {"model", &model}, {"effort", &effort}};
    for (const auto& [k, v] : fields) {
        prJsonWriterKey(w.get(), pr(k));
        prJsonWriterString(w.get(), pr(*v));
    }
    prJsonWriterEndObject(w.get());
    const PrStringView t = prJsonWriterText(w.get());
    return std::string(t.data, t.size);
}

} // namespace

int claudeDriverMain(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    std::string cwd, resume, model, effort, policyPath, claude;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        std::string* into = a == "--cwd" ? &cwd : a == "--resume" ? &resume : a == "--model" ? &model
            : a == "--effort" ? &effort : a == "--policy" ? &policyPath : a == "--claude" ? &claude : nullptr;
        if (into == nullptr || i + 1 >= argc)
            return fail("the Claude driver does not take the argument " + a + (into ? " without a value" : ""),
                "Correct the claude line in the server's drivers file.");
        *into = argv[++i];
    }
    if (cwd.empty()) return fail("the Claude driver was started without --cwd", "Correct the claude line.");

    Harness h;
    std::string why;
    if (!harnessOf(policyPath, contextOf(cwd, resume, model, effort), h, why))
        return fail("the server policy's claude_harness failed: " + why, "Fix policy/rules/server/claude.star.");
    if (!claude.empty()) h.program = claude;

    Stream stream(std::move(h.table));
    Output out;
    stream.start(out);
    for (const auto& m : out.toServer) toServer(m);

    int in[2], outp[2];
    if (::pipe(in) != 0 || ::pipe(outp) != 0)
        return fail(std::string("no pipe for Claude: ") + std::strerror(errno), "Free file descriptors.");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, outp[1], STDOUT_FILENO);
    for (int fd : {in[0], in[1], outp[0], outp[1]}) posix_spawn_file_actions_addclose(&actions, fd);
    posix_spawn_file_actions_addchdir_np(&actions, cwd.c_str());
    std::vector<char*> args{h.program.data()};
    for (auto& a : h.args) args.push_back(a.data());
    args.push_back(nullptr);
    pid_t pid = 0;
    const int spawned = posix_spawnp(&pid, h.program.c_str(), &actions, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(in[0]);
    ::close(outp[1]);
    if (spawned != 0) {
        toServer(driver::Error{"Claude " + h.program + " could not be started: " + std::strerror(spawned),
            "Install Claude Code, or name it in config.json claude_program.", std::nullopt, driver::ErrorCode::Harness});
        return 1;
    }
    int toClaude = in[1];
    const int fromClaude = outp[0];

    auto apply = [&](Output& o) {
        for (const auto& line : o.toClaude)
            if (toClaude >= 0 && !writeAll(toClaude, line + "\n")) {
                ::close(toClaude);
                toClaude = -1;
            }
        for (const auto& m : o.toServer) toServer(m);
        if (o.closeClaude && toClaude >= 0) {
            ::close(toClaude);
            toClaude = -1;
        }
    };
    apply(out);

    driver::LineReader serverReader;
    std::string claudeLine;
    bool serverOpen = true, claudeOpen = true, exiting = false;
    int status = 0;
    char buf[64 * 1024];
    while (claudeOpen) {
        pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0}, {fromClaude, POLLIN, 0}};
        const int n = ::poll(serverOpen && !exiting ? fds : fds + 1, serverOpen && !exiting ? 2 : 1,
            exiting ? 5000 : -1);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;      // exiting, and Claude did not end its output within the grace: it is ended below
        if (serverOpen && !exiting && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t got = ::read(STDIN_FILENO, buf, sizeof buf);
            std::vector<driver::LineReader::Line> items;
            if (got > 0) serverReader.feed(std::string_view(buf, std::size_t(got)), items);
            else if (got == 0 || errno != EINTR) {
                serverOpen = false;
                serverReader.finish(items);
            }
            for (const auto& item : items) {
                Output o;
                driver::Decoded<driver::ServerMessage> decoded;
                if (item.error.empty()) decoded = driver::decodeServerMessage(item.text);
                else decoded.error = item.error;
                stream.fromServer(decoded, o, item.text);
                apply(o);
                if (o.exit) { exiting = true; status = o.status; break; }
            }
            if (!serverOpen && !exiting) {
                Output o;
                stream.serverEnded(o);
                apply(o);
                exiting = true;
                status = o.status;
            }
        }
        const pollfd& c = fds[1];   // Claude's output, polled alone (from fds + 1) once the server's is not
        if (c.revents & (POLLIN | POLLHUP | POLLERR)) {
            const ssize_t got = ::read(fromClaude, buf, sizeof buf);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) {
                claudeOpen = false;
                if (!exiting) {
                    Output o;
                    stream.claudeEnded(o);
                    apply(o);
                    status = o.status;
                }
                break;
            }
            claudeLine.append(buf, std::size_t(got));
            std::size_t at;
            while ((at = claudeLine.find('\n')) != std::string::npos) {
                Output o;
                stream.fromClaude(std::string_view(claudeLine).substr(0, at), o);
                claudeLine.erase(0, at + 1);
                apply(o);
                if (o.exit && !exiting) { exiting = true; status = o.status; }
            }
            if (claudeLine.size() > kMaxClaudeLine) claudeLine.clear();
        }
    }
    if (toClaude >= 0) ::close(toClaude);
    ::close(fromClaude);
    int wstatus = 0;
    if (::waitpid(pid, &wstatus, WNOHANG) == 0) {
        ::kill(pid, SIGTERM);
        ::waitpid(pid, &wstatus, 0);
    }
    return status;
}

} // namespace nexus::server
