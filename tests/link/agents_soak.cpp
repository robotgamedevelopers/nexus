// The agents soak: the real nexus-server, five AIs on the soak driver (tests/driver/soak_driver.cpp; three that steer
// as the Claude driver does, two that do not, as the rpc driver's), and a headless window over the window's own link
// thread (link/client.h), driven through a long randomized session from one seed. After every step it checks the state
// cursor each AI's tab shows, and its transcript, against the rules AGENTS.md locks:
//
//   grey      the solid grey cell (CursorState::Idle) only while the AI is stopped and waits for input: its driver has
//             no turn open, no sub-agent, nothing busy and no wake owed, and nothing is queued
//   blue      while the AI works, sub-agents included: never grey or red then; and never blue for long once nothing
//             runs (a stuck AI)
//   red       only for a broken session (three recoveries in ten minutes); a crash recovers by itself
//   none      out of credits and at rest: no cursor, the bubble is the status (AGENTS.md, "Out of credits is a status
//             display with no cursor")
//   agents    sub-agents outlive their turn and wake the AI; only a stop (Command-Escape) ends them, never an empty
//             Enter (TakeQueue)
//   chatter   no notice in the transcript but a wake's prompt; nothing about credits, limits or errors
//   credits   one "Out of credits" bubble while out, gone once a turn is answered
//   prompts   each prompt shows once, and none is lost or refused, however many are queued (no queue limit)
//
// The session mixes prompts, queued prompts, empty Enters, Command-Escapes, sub-agents finishing late, driver crashes,
// out of credits and back, server restarts mid-turn (a clean stop and SIGKILL) and the window disconnecting and
// reconnecting. Every violation is printed with the seed and the time into the run, so the run can be repeated:
//
//   agents_soak <nexus-server> <nexus-soak-driver> <dir> <seed> <seconds> [planted]
//
// It exits 0 with no violation, 1 with any, and 2 when it could not run. `planted` is its reversed witness: every
// driver hides its sub-agents (nexus-soak-driver --plant hide-agents), and the run passes only when the soak catches
// the grey cursor shown while they work. It stops the server and removes <dir> at the
// end. Real processes, sockets and time: a functional test of the nightly (tests/tiers.txt), never a unit test.

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "command.h"
#include "cursor.h"
#include "link/bootstrap.h"
#include "link/client.h"
#include "model.h"
#include "sync/client.h"
#include "sync/mirror.h"

extern char** environ;

namespace {

using namespace nexus;
using Clock = std::chrono::steady_clock;
using Ms = std::int64_t;

struct AIConfig {
    const char* name;
    const char* kind;       // the soak driver's --kind
};

const std::vector<AIConfig> kSoakAIs = {
    {"ada", "claude"}, {"bo", "claude"}, {"cy", "claude"}, {"dee", "rpc"}, {"eve", "rpc"}};

constexpr const char* kWakePrompt = "soak: the sub-agents finished";
// What a server that starts again sends an AI that was working when it stopped (server/supervisor.h
// kInterruptedPrompt): a system prompt, counted where it reaches the driver (the soak driver's "resume"), and never
// shown as the person's entry (Glenn, 2026-11-30).
constexpr const char* kInterrupted = "The session was interrupted. Please continue";

// How long a contradiction must hold before it is a violation: the server's state reaches the window in a pass of its
// loop and a mosh frame, well inside these.
constexpr Ms kGreyGraceMs = 2500;
constexpr Ms kRedGraceMs = 3000;
constexpr Ms kStuckMs = 20000;
constexpr Ms kWakeAnswerMs = 15000;
// A recovery owed after a crash shows red through its backoff (server/supervisor.h recoveryBackoff: 5 s, 30 s, 120 s),
// and what it starts shows blue: either is allowed this long after a crash.
constexpr Ms kRecoveryQuietMs = 130000;

Clock::time_point gStart;
std::uint64_t gSeed = 0;
int gViolations = 0;
bool gPlanted = false;          // the reversed witness: drivers that hide their sub-agents
int gGreyWhileWorking = 0;      // grey-while-working violations seen, which the planted run must see

Ms elapsed() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - gStart).count();
}

std::int64_t unixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char* fmt, ...) {
    std::printf("[%7.1f s] ", double(elapsed()) / 1000);
    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
    std::printf("\n");
    std::fflush(stdout);
}

std::set<std::string> gReported;

// A violation, once per key: the rule, the AI, what was seen, and the seed that repeats the run.
void violation(const std::string& key, const std::string& rule, const std::string& ai, const std::string& what) {
    if (!gReported.insert(key).second)
        return;
    if (key.rfind("grey-working-", 0) == 0)
        ++gGreyWhileWorking;
    ++gViolations;
    std::printf("VIOLATION seed=%llu t=%.1fs rule=%s ai=%s: %s\n", static_cast<unsigned long long>(gSeed),
        double(elapsed()) / 1000, rule.c_str(), ai.c_str(), what.c_str());
    std::fflush(stdout);
}

bool writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path);
    out << text;
    return static_cast<bool>(out.flush());
}

const char* cursorName(CursorState s) {
    switch (s) {
    case CursorState::None: return "none";
    case CursorState::Busy: return "busy";
    case CursorState::Working: return "working";
    case CursorState::Idle: return "grey";
    case CursorState::Down: return "red";
    case CursorState::Lost: return "lost";
    case CursorState::CreditsCheck: return "red-pulse";
    }
    return "?";
}

// ---- the server ----

pid_t startServe(const std::string& binary, const std::string& dir) {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    const std::string log = dir + "/server.log";
    posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    std::vector<std::string> args = {binary, "serve", "--dir", dir};
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env = {"HOME=" + dir + "/home"};
    for (char** e = environ; *e != nullptr; ++e) {
        if (std::strncmp(*e, "HOME=", 5) != 0)
            env.emplace_back(*e);
    }
    std::vector<char*> envp;
    for (std::string& e : env)
        envp.push_back(e.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    if (posix_spawn(&pid, binary.c_str(), &files, nullptr, argv.data(), envp.data()) != 0)
        pid = -1;
    posix_spawn_file_actions_destroy(&files);
    return pid;
}

bool answering(const std::string& dir) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = dir + "/server.sock";
    std::memcpy(addr.sun_path, path.c_str(), std::min(path.size() + 1, sizeof addr.sun_path));
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    const bool ok = connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0;
    close(fd);
    return ok;
}

bool waitFor(const std::function<bool()>& done, int seconds) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    while (Clock::now() < deadline) {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

// ---- the truth each AI's driver writes ----

struct Truth {
    int pid = 0;
    std::uint64_t open = 0;
    unsigned agents = 0;
    bool busy = false;
    bool wake = false;
    bool exited = true;     // no driver yet, or the last one said it exited
    Ms since = 0;           // when (elapsed) the truth last changed between working and not
    bool working() const { return !exited && (open != 0 || agents != 0 || busy || wake); }
};

struct TruthEvent {
    Ms at = 0;              // elapsed, when the soak read it
    std::string event;
    std::string detail;
    int pid = 0;
};

class TruthLog {
public:
    explicit TruthLog(std::string path) : path_(std::move(path)) {}
    // New lines since the last read.
    std::vector<TruthEvent> read(Truth* truth) {
        std::vector<TruthEvent> out;
        std::ifstream in(path_);
        if (!in)
            return out;
        in.seekg(std::streamoff(offset_));
        std::string line;
        while (std::getline(in, line)) {
            if (in.eof())
                break;      // a line still being written
            offset_ += line.size() + 1;
            std::istringstream words(line);
            long long ms = 0;
            TruthEvent e;
            words >> ms >> e.pid >> e.event;
            const bool before = truth->working();
            std::string w;
            while (words >> w) {
                if (w.rfind("open=", 0) == 0)
                    truth->open = std::strtoull(w.c_str() + 5, nullptr, 10);
                else if (w.rfind("agents=", 0) == 0)
                    truth->agents = unsigned(std::atoi(w.c_str() + 7));
                else if (w.rfind("busy=", 0) == 0)
                    truth->busy = w[5] == '1';
                else if (w.rfind("wake=", 0) == 0)
                    truth->wake = w[5] == '1';
                else
                    e.detail += (e.detail.empty() ? "" : " ") + w;
            }
            truth->pid = e.pid;
            truth->exited = e.event == "exit";
            if (truth->exited) {
                truth->open = 0;
                truth->agents = 0;
                truth->busy = false;
                truth->wake = false;
            }
            e.at = elapsed();
            if (before != truth->working())
                truth->since = e.at;
            out.push_back(e);
        }
        return out;
    }

private:
    std::string path_;
    std::size_t offset_ = 0;
};

// ---- the soak ----

struct AIState {
    std::string name;
    std::string kind;
    std::size_t tab = 0;
    std::unique_ptr<TruthLog> log;
    Truth truth;
    Ms lastStop = -1'000'000;       // the last Command-Escape the soak sent this AI
    Ms lastTakeQueue = -1'000'000;  // the last empty Enter
    std::vector<Ms> crashes;        // driver crashes, elapsed
    std::optional<Ms> wakeAt;       // a wake written and not yet answered by a send
    bool creditsOut = false;        // the driver's last finished turn was a usage limit
    Ms creditsChanged = 0;
    // How long each contradiction has held, by rule.
    std::map<std::string, Ms> since;
    CursorState shown = CursorState::None;
    Ms nextAction = 0;
    // Server restarts: whether the AI was surely working, or surely idle, when the server stopped (unsure: neither),
    // and the times its driver has been sent "The session was interrupted. Please continue" since.
    std::optional<bool> workingAtStop;
    Ms stoppedAt = 0;
    int interruptedSince = 0;
};

struct Prompt {
    std::string ai;
    std::string text;
    Ms sent = 0;
};

class Soak {
public:
    Soak(std::string binary, std::string driver, std::string dir, std::uint64_t seed, Ms seconds)
        : binary_(std::move(binary)), driver_(std::move(driver)), dir_(std::move(dir)), rng_(seed),
          durationMs_(seconds * 1000) {}

    int run() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        std::filesystem::create_directories(dir_ + "/home", ec);
        // Each AI on an account of its own (its driver line's --account, which the server takes into accounts.json),
        // as every AI is in use: a usage limit then leaves no account to take the work, and the AI is out of credits.
        std::string drivers;
        for (std::size_t i = 0; i < kSoakAIs.size(); ++i) {
            const std::string work = dir_ + "/work/" + kSoakAIs[i].name;
            std::filesystem::create_directories(work, ec);
            drivers += std::string("driver soak-") + kSoakAIs[i].name + " " + driver_ + " --kind " + kSoakAIs[i].kind +
                " --account " + kSoakAIs[i].name + "-main" + (gPlanted ? " --plant hide-agents" : "") + "\n";
            drivers += std::string("ai ") + kSoakAIs[i].name + " soak-" + kSoakAIs[i].name + " " + work + "\n";
            AIState a;
            a.name = kSoakAIs[i].name;
            a.kind = kSoakAIs[i].kind;
            a.tab = i;
            a.log = std::make_unique<TruthLog>(work + "/soak-truth.log");
            ais_.push_back(std::move(a));
        }
        if (!writeFile(dir_ + "/drivers", drivers)) {
            std::fprintf(stderr, "agents_soak: cannot write %s/drivers\n", dir_.c_str());
            return 2;
        }
        if (!startServer())
            return 2;
        openWindow();
        if (!waitFor([&] { pump(); return snap_.phase == sync::LinkPhase::Connected && snap_.stateNum > 0; }, 60)) {
            std::fprintf(stderr, "agents_soak: the window did not connect: %s\n", snap_.problem.c_str());
            stopServer(true);
            return 2;
        }
        say("seed %llu, %lld s, server pid %d", static_cast<unsigned long long>(gSeed),
            static_cast<long long>(durationMs_ / 1000), static_cast<int>(server_));
        nextServerEvent_ = 120'000 + pick(0, 120'000);
        nextWindowEvent_ = 60'000 + pick(0, 90'000);
        nextBurst_ = 200'000 + pick(0, 200'000);
        while (elapsed() < durationMs_) {
            stepOnce();
            if (elapsed() >= nextServerEvent_) {
                restartServer();
                nextServerEvent_ = elapsed() + 150'000 + pick(0, 180'000);
            }
            if (elapsed() >= nextWindowEvent_) {
                reconnectWindow();
                nextWindowEvent_ = elapsed() + 60'000 + pick(0, 120'000);
            }
            if (elapsed() >= nextBurst_) {
                burst();
                nextBurst_ = elapsed() + 300'000 + pick(0, 300'000);
            }
            act();
        }
        // Quiet: nothing more sent; every AI must come to rest, grey or red, and every prompt show.
        say("quiescing");
        const Ms quietStart = elapsed();
        while (elapsed() - quietStart < 240'000) {
            stepOnce();
            bool rest = snap_.acknowledged;
            for (const AIState& a : ais_) {
                const std::size_t id = model_->tab(a.tab).id;
                rest = rest && !a.truth.working() && model_->tab(a.tab).queue.empty() &&
                    (a.shown == CursorState::Idle || a.shown == CursorState::Down) && mirror_->activity(id) != nullptr;
            }
            if (rest)
                break;
        }
        for (int i = 0; i < 40; ++i)
            stepOnce();
        finalChecks();
        window_.reset();
        stopServer(false);
        if (gPlanted) {
            // The reversed witness: drivers that hide their sub-agents must be caught showing grey while they work.
            const bool caught = gGreyWhileWorking > 0;
            std::printf("agents_soak planted seed=%llu: %d prompts, %d grey-while-working caught: %s\n",
                static_cast<unsigned long long>(gSeed), int(prompts_.size()), gGreyWhileWorking,
                caught ? "ok (the soak sees the planted bug)" : "FAILED (the soak missed the planted bug)");
            std::error_code rm;
            std::filesystem::remove_all(dir_, rm);
            return caught ? 0 : 1;
        }
        std::printf("agents_soak seed=%llu: %d prompts, %d violations: %s\n", static_cast<unsigned long long>(gSeed),
            int(prompts_.size()), gViolations, gViolations == 0 ? "ok" : "FAILED");
        if (gViolations == 0) {
            std::error_code rm;
            std::filesystem::remove_all(dir_, rm);
        } else {
            std::printf("the run's directory, with server.log and each AI's soak-truth.log, is kept: %s\n",
                dir_.c_str());
        }
        return gViolations == 0 ? 0 : 1;
    }

private:
    std::string binary_;
    std::string driver_;
    std::string dir_;
    std::mt19937_64 rng_;
    Ms durationMs_;
    pid_t server_ = -1;
    bool serverUp_ = false;
    Ms lastServerChange_ = -1'000'000;
    Ms lastWindowChange_ = 0;
    Ms nextServerEvent_ = 0;
    Ms nextWindowEvent_ = 0;
    Ms nextBurst_ = 0;
    std::vector<AIState> ais_;
    std::unique_ptr<link::ClientLink> window_;
    std::unique_ptr<Model> model_;
    std::unique_ptr<sync::Mirror> mirror_;
    link::ClientLink::Snapshot snap_;
    std::uint64_t nextId_ = 1;
    std::map<std::string, Prompt> prompts_;     // by "soak <n>"
    std::map<std::string, std::uint64_t> shownAt_;  // a prompt's id: the origin of its Person entry
    std::set<std::uint64_t> checkedOrigins_;
    int windowGeneration_ = 0;

    Ms pick(Ms lo, Ms hi) { return std::uniform_int_distribution<Ms>(lo, hi)(rng_); }
    bool chance(double p) { return std::uniform_real_distribution<double>(0, 1)(rng_) < p; }

    bool startServer() {
        server_ = startServe(binary_, dir_);
        if (server_ <= 0 || !waitFor([&] { return answering(dir_); }, 30)) {
            std::fprintf(stderr, "agents_soak: nexus-server did not start in %s\n", dir_.c_str());
            return false;
        }
        serverUp_ = true;
        lastServerChange_ = elapsed();
        return true;
    }

    void stopServer(bool kill) {
        if (server_ <= 0)
            return;
        if (kill) {
            ::kill(server_, SIGKILL);
        } else {
            const CommandResult r = runCommand(Command{binary_, {"stop", "--dir", dir_}, "nexus-server stop"}, 30);
            if (r.end != CommandResult::End::Exited || r.code != 0)
                ::kill(server_, SIGKILL);
        }
        int status = 0;
        ::waitpid(server_, &status, 0);
        server_ = -1;
        serverUp_ = false;
        lastServerChange_ = elapsed();
    }

    void openWindow() {
        model_ = std::make_unique<Model>(std::vector<AIInfo>{{"ada", "m"}, {"bo", "m"}, {"cy", "m"}, {"dee", "m"},
            {"eve", "m"}});
        mirror_ = std::make_unique<sync::Mirror>();
        snap_ = link::ClientLink::Snapshot{};
        link::ClientLink::Options options;
        options.bootstrap.host = "localhost";
        options.bootstrap.local = true;
        options.bootstrap.command = {"/usr/bin/env", "HOME=" + dir_ + "/home", binary_, "new", "--dir", dir_};
        options.ip = "127.0.0.1";
        window_ = std::make_unique<link::ClientLink>(options);
        for (const AIState& a : ais_) {
            sync::Action e;
            e.kind = sync::ActionKind::Ensure;
            e.aiName = a.name;
            window_->send(e);
        }
        ++windowGeneration_;
        lastWindowChange_ = elapsed();
    }

    void pump() {
        if (window_ && window_->poll(&snap_))
            mirror_->apply(*model_, snap_.sessions);
    }

    void restartServer() {
        const bool kill = chance(0.5);
        say("server: %s mid-session, then started again", kill ? "SIGKILL" : "clean stop");
        // Who was working: the AIs at work for a second before the stop must be told to go on once, the AIs idle for a
        // second never (AGENTS.md; models/ResumeInterrupted.tla).
        readTruth();
        for (AIState& a : ais_) {
            const bool settled = elapsed() - a.truth.since >= 1000;
            a.workingAtStop = settled ? std::optional<bool>(a.truth.working()) : std::nullopt;
            a.stoppedAt = elapsed();
            a.interruptedSince = 0;
        }
        stopServer(kill);
        const Ms down = pick(200, 3000);
        const Ms until = elapsed() + down;
        while (elapsed() < until)
            stepOnce();
        if (!startServer()) {
            violation("server-start", "server", "-", "nexus-server did not start again");
            return;
        }
    }

    void reconnectWindow() {
        // Only with everything acknowledged: a window that quits with actions unsent loses them, as a real one does.
        if (!snap_.acknowledged)
            return;
        say("window: disconnect and reconnect");
        window_.reset();
        const Ms until = elapsed() + pick(100, 4000);
        while (elapsed() < until) {
            readTruth();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        openWindow();
    }

    std::string newPrompt(const std::string& ai, const std::string& what) {
        const std::string id = "soak " + std::to_string(nextId_++);
        const std::string text = id + " " + what;
        prompts_[id] = Prompt{ai, text, elapsed()};
        return text;
    }

    std::string randomWork() {
        const double r = std::uniform_real_distribution<double>(0, 1)(rng_);
        if (r < 0.28)
            return "quick";
        if (r < 0.55)
            return "slow " + std::to_string(pick(500, 6000));
        if (r < 0.82)
            return "agents " + std::to_string(pick(1, 4)) + " " + std::to_string(pick(1000, 20000));
        if (r < 0.85)
            return "agents " + std::to_string(pick(1, 4)) + " " + std::to_string(pick(1000, 8000)) + " crash";
        if (r < 0.93)
            return "crash " + std::to_string(pick(100, 2000));
        return "credits";
    }

    void send(AIState& a, sync::ActionKind kind, const std::string& text) {
        const sync::SessionId session = mirror_->session(model_->tab(a.tab).id);
        if (session == 0)
            return;
        sync::Action act;
        act.kind = kind;
        act.session = session;
        act.text = text;
        window_->send(act);
    }

    void act() {
        if (!serverUp_ || snap_.phase != sync::LinkPhase::Connected)
            return;
        for (AIState& a : ais_) {
            if (elapsed() < a.nextAction)
                continue;
            a.nextAction = elapsed() + pick(300, 4000);
            const bool idle = a.shown == CursorState::Idle || a.shown == CursorState::Down;
            const double r = std::uniform_real_distribution<double>(0, 1)(rng_);
            if (idle) {
                if (r < 0.75) {
                    const std::string text = newPrompt(a.name, randomWork());
                    say("%s: send \"%s\"", a.name.c_str(), text.c_str());
                    send(a, sync::ActionKind::Send, text);
                } else if (r < 0.85) {
                    say("%s: empty Enter, idle", a.name.c_str());
                    a.lastTakeQueue = elapsed();
                    send(a, sync::ActionKind::TakeQueue, "");
                }
                continue;
            }
            if (r < 0.40) {
                const std::string text = newPrompt(a.name, randomWork());
                say("%s: queue \"%s\" (%s)", a.name.c_str(), text.c_str(), cursorName(a.shown));
                send(a, sync::ActionKind::Queue, text);
            } else if (r < 0.50) {
                const std::string text = newPrompt(a.name, randomWork());
                say("%s: send while working \"%s\"", a.name.c_str(), text.c_str());
                send(a, sync::ActionKind::Send, text);
            } else if (r < 0.68) {
                say("%s: empty Enter (%s, %zu queued)", a.name.c_str(), cursorName(a.shown),
                    model_->tab(a.tab).queue.size());
                a.lastTakeQueue = elapsed();
                send(a, sync::ActionKind::TakeQueue, "");
            } else if (r < 0.76) {
                say("%s: Command-Escape (%s)", a.name.c_str(), cursorName(a.shown));
                a.lastStop = elapsed();
                send(a, sync::ActionKind::Stop, "");
            }
        }
    }

    void burst() {
        if (!serverUp_ || snap_.phase != sync::LinkPhase::Connected)
            return;
        AIState& a = ais_[std::size_t(pick(0, Ms(ais_.size()) - 1))];
        const int n = int(pick(40, 120));
        say("%s: a burst of %d queued prompts", a.name.c_str(), n);
        for (int i = 0; i < n; ++i)
            send(a, sync::ActionKind::Queue, newPrompt(a.name, "quick"));
    }

    void readTruth() {
        for (AIState& a : ais_) {
            for (const TruthEvent& e : a.log->read(&a.truth)) {
                if (e.event == "exit" && e.detail == "crash")
                    a.crashes.push_back(e.at);
                if (e.event == "wake")
                    a.wakeAt = e.at;
                if (e.event == "resume")
                    ++a.interruptedSince;
                if (e.event == "send" || e.event == "exit")
                    a.wakeAt.reset();
                if (e.event == "kill-agents") {
                    a.wakeAt.reset();
                    // Only a stop ends sub-agents: the person's Command-Escape, or the server stopping.
                    const bool stopped = e.at - a.lastStop < 15000 || e.at - lastServerChange_ < 15000;
                    if (!stopped || a.lastTakeQueue > a.lastStop) {
                        violation("agents-killed-" + a.name + "-" + std::to_string(e.at), "empty-enter-kills-agents",
                            a.name, "sub-agents ended (" + e.detail + ") with no Command-Escape: last stop " +
                            std::to_string((e.at - a.lastStop) / 1000) + " s before, last empty Enter " +
                            std::to_string((e.at - a.lastTakeQueue) / 1000) + " s before");
                    }
                }
                if (e.event == "done" && e.detail == "error") {
                    a.creditsOut = true;
                    a.creditsChanged = e.at;
                } else if (e.event == "done" && e.detail == "ok") {
                    if (a.creditsOut)
                        a.creditsChanged = e.at;
                    a.creditsOut = false;
                }
            }
        }
    }

    int recentCrashes(const AIState& a) const {
        int n = 0;
        for (Ms c : a.crashes)
            n += elapsed() - c < 10 * 60'000 ? 1 : 0;
        return n;
    }

    // Holds `rule` for the AI while `bad`; true once it has held for `grace`.
    bool held(AIState& a, const std::string& rule, bool bad, Ms grace) {
        if (!bad) {
            a.since.erase(rule);
            return false;
        }
        auto [it, fresh] = a.since.emplace(rule, elapsed());
        return elapsed() - it->second >= grace;
    }

    void stepOnce() {
        pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pump();
        readTruth();
        check();
    }

    void check() {
        if (!model_ || !mirror_)
            return;
        // The window's link must be live and fresh, and the server up a while, for what it shows to be judged.
        const bool live = serverUp_ && snap_.phase == sync::LinkPhase::Connected && snap_.heardMsAgo < 1500 &&
            elapsed() - lastServerChange_ > 5000 && elapsed() - lastWindowChange_ > 3000;
        for (AIState& a : ais_) {
            const Tab& tab = model_->tab(a.tab);
            const std::size_t id = tab.id;
            const CursorState cursor = sync::withCredits(sync::cursorOf(snap_.phase, snap_.heardMsAgo, *mirror_, id),
                mirror_->credits(id));
            if (cursor != a.shown && live)
                say("%s: cursor %s (driver: open=%llu agents=%u busy=%d wake=%d%s; %zu queued)", a.name.c_str(),
                    cursorName(cursor), static_cast<unsigned long long>(a.truth.open), a.truth.agents, a.truth.busy,
                    a.truth.wake, a.truth.exited ? ", none" : "", tab.queue.size());
            a.shown = cursor;
            checkTranscript(a, tab);
            if (!live) {
                a.since.clear();
                continue;
            }
            const bool working = a.truth.working();
            const bool queued = !tab.queue.empty();
            const std::string state = std::string("cursor ") + cursorName(cursor) + ", driver open=" +
                std::to_string(a.truth.open) + " agents=" + std::to_string(a.truth.agents) + " busy=" +
                std::to_string(a.truth.busy) + " wake=" + std::to_string(a.truth.wake) + ", " +
                std::to_string(tab.queue.size()) + " queued";
            if (held(a, "grey-while-working", cursor == CursorState::Idle && working, kGreyGraceMs))
                violation("grey-working-" + a.name + "-" + std::to_string(a.since["grey-while-working"]),
                    "grey-means-stopped", a.name, "grey while the AI works: " + state);
            if (held(a, "grey-with-queue", cursor == CursorState::Idle && queued, kGreyGraceMs))
                violation("grey-queue-" + a.name + "-" + std::to_string(a.since["grey-with-queue"]),
                    "grey-means-stopped", a.name, "grey with prompts queued: " + state);
            const bool recovering = !a.crashes.empty() && elapsed() - a.crashes.back() < kRecoveryQuietMs;
            const bool redAllowed = a.creditsOut || recovering || recentCrashes(a) >= 3;
            if (held(a, "red-without-cause", (cursor == CursorState::Down || cursor == CursorState::CreditsCheck) &&
                    !redAllowed, kRedGraceMs))
                violation("red-" + a.name + "-" + std::to_string(a.since["red-without-cause"]), "red-only-broken",
                    a.name, "red with no broken session and credits in: " + state + ", " +
                    std::to_string(recentCrashes(a)) + " crashes in 10 min");
            if (held(a, "red-while-working", cursor == CursorState::Down && working && !a.creditsOut, kRedGraceMs))
                violation("red-working-" + a.name + "-" + std::to_string(a.since["red-while-working"]),
                    "blue-while-working", a.name, "red while the AI works: " + state);
            if (held(a, "stuck-blue", (cursor == CursorState::Busy || cursor == CursorState::Working) && !working &&
                    !queued && !recovering, kStuckMs))
                violation("stuck-" + a.name + "-" + std::to_string(a.since["stuck-blue"]), "stuck-ai", a.name,
                    "blue for " + std::to_string(kStuckMs / 1000) + " s with nothing running: " + state);
            if (held(a, "queue-stuck", queued && !working && !recovering && cursor != CursorState::Down, kStuckMs))
                violation("queue-stuck-" + a.name + "-" + std::to_string(a.since["queue-stuck"]), "stuck-ai", a.name,
                    "prompts queued and nothing running for " + std::to_string(kStuckMs / 1000) + " s: " + state);
            if (a.wakeAt && elapsed() - *a.wakeAt > kWakeAnswerMs && elapsed() - lastServerChange_ > kWakeAnswerMs)
                violation("wake-" + a.name + "-" + std::to_string(*a.wakeAt), "agents-wake-the-ai", a.name,
                    "the sub-agents' wake was not answered by a turn in " + std::to_string(kWakeAnswerMs / 1000) +
                    " s: " + state);
            if (a.workingAtStop && serverUp_ && elapsed() - lastServerChange_ > 30000) {
                bool crashed = false;
                for (Ms c : a.crashes)
                    crashed = crashed || c > a.stoppedAt - 150000;
                if (!crashed && *a.workingAtStop && a.interruptedSince != 1)
                    violation("resume-" + a.name + "-" + std::to_string(a.stoppedAt), "resume-interrupted", a.name,
                        "working when the server stopped, and told to go on " + std::to_string(a.interruptedSince) +
                        " times since (once is the rule)");
                if (!crashed && !*a.workingAtStop && a.interruptedSince != 0)
                    violation("resume-idle-" + a.name + "-" + std::to_string(a.stoppedAt), "resume-interrupted",
                        a.name, "idle when the server stopped, and told to go on " +
                        std::to_string(a.interruptedSince) + " times since (never is the rule)");
                a.workingAtStop.reset();
            }
            const sync::Credits credits = mirror_->credits(id);
            if (held(a, "bubble-stuck", credits.out && !a.creditsOut, kRedGraceMs))
                violation("bubble-stuck-" + a.name + "-" + std::to_string(a.since["bubble-stuck"]),
                    "one-credits-bubble", a.name,
                    "the Out of credits bubble stays after a turn was answered: " + state);
            if (held(a, "bubble-missing", !credits.out && a.creditsOut && elapsed() - a.creditsChanged > 0 &&
                    a.creditsChanged > lastServerChange_, kRedGraceMs))
                violation("bubble-missing-" + a.name + "-" + std::to_string(a.since["bubble-missing"]),
                    "one-credits-bubble", a.name, "out of credits and no bubble: " + state);
        }
    }

    // Each entry once: no notice but a wake's, nothing said of credits or limits, and each prompt at one place only.
    void checkTranscript(AIState& a, const Tab& tab) {
        for (const Entry& e : tab.transcript) {
            if (e.origin == 0 || !checkedOrigins_.insert((std::uint64_t(a.tab) << 48) | e.origin).second)
                continue;
            // "Stopped." answers the person's own stop (Command-Escape, or an empty Enter that stops the open turn).
            const bool answersStop = e.text == "Stopped." &&
                elapsed() - std::max(a.lastStop, a.lastTakeQueue) < 10000;
            if (e.kind == EntryKind::Notice && e.text != kWakePrompt && !answersStop)
                violation("notice-" + a.name + "-" + std::to_string(e.origin), "no-system-chatter", a.name,
                    "a notice: \"" + e.text + "\"");
            if (e.kind == EntryKind::AI) {
                for (const char* word : {"credit", "limit", "rror", "crash", "interrupt"}) {
                    if (e.text.find(word) != std::string::npos)
                        violation("ai-text-" + a.name + "-" + e.text, "no-system-chatter", a.name,
                            "the AI's text says \"" + e.text + "\", which the driver never wrote");
                }
            }
            if (e.kind == EntryKind::Person && e.text == kInterrupted)
                violation("resume-shown-" + a.name + "-" + std::to_string(e.origin), "no-system-chatter", a.name,
                    "the server's prompt to go on shows as the person's entry");
            if (e.kind != EntryKind::Person)
                continue;
            // A person's entry may hold several prompts (a taken queue's, joined by blank lines): each "soak <n>".
            std::size_t at = 0;
            while ((at = e.text.find("soak ", at)) != std::string::npos) {
                std::size_t end = at + 5;
                while (end < e.text.size() && std::isdigit(static_cast<unsigned char>(e.text[end])))
                    ++end;
                const std::string id = e.text.substr(at, end - at);
                at = end;
                if (id.size() <= 5)
                    continue;
                const auto [it, fresh] = shownAt_.emplace(id, e.origin);
                if (!fresh && it->second != e.origin)
                    violation("dup-" + id, "each-prompt-once", a.name, "\"" + id + "\" shows twice, at entries " +
                        std::to_string(it->second) + " and " + std::to_string(e.origin));
                const auto p = prompts_.find(id);
                if (p != prompts_.end() && p->second.ai != a.name)
                    violation("wrong-ai-" + id, "each-prompt-once", a.name, "\"" + id + "\" was sent to " +
                        p->second.ai);
            }
        }
    }

    void finalChecks() {
        for (const AIState& a : ais_) {
            const Tab& tab = model_->tab(a.tab);
            if (a.truth.working())
                violation("final-working-" + a.name, "stuck-ai", a.name, "still working after 4 min of quiet");
            if (!tab.queue.empty())
                violation("final-queue-" + a.name, "stuck-ai", a.name, std::to_string(tab.queue.size()) +
                    " prompts still queued after 4 min of quiet");
            // At rest: grey with credits in, no cursor while out (sync::withCredits, NoCursorWhileOut in
            // models/OutOfCredits.tla), red only for a broken session, out of credits or not (RedWhenBroken).
            const CursorState rest = a.creditsOut ? CursorState::None : CursorState::Idle;
            if (a.shown != rest && !(a.shown == CursorState::Down && recentCrashes(a) >= 3))
                violation("final-cursor-" + a.name, "grey-means-stopped", a.name,
                    std::string("at rest the cursor is ") + cursorName(a.shown) + ", not " + cursorName(rest));
        }
        // Every prompt shows, unless the window's tail no longer holds it (then the server's history has it).
        std::size_t missing = 0;
        for (const auto& [id, p] : prompts_) {
            if (shownAt_.count(id) != 0)
                continue;
            bool queued = false;
            for (const AIState& a : ais_) {
                for (const std::string& q : model_->tab(a.tab).queue)
                    queued = queued || q.rfind(id + " ", 0) == 0;
            }
            if (!queued) {
                ++missing;
                if (missing <= 10)
                    violation("lost-" + id, "each-prompt-once", p.ai, "\"" + p.text + "\", sent at " +
                        std::to_string(p.sent / 1000) + " s, never showed");
            }
        }
        if (missing > 10)
            violation("lost-more", "each-prompt-once", "-", std::to_string(missing) + " prompts never showed in all");
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 6 && !(argc == 7 && std::strcmp(argv[6], "planted") == 0)) {
        std::fprintf(stderr,
            "usage: agents_soak <nexus-server> <nexus-soak-driver> <dir> <seed> <seconds> [planted]\n");
        return 2;
    }
    gPlanted = argc == 7;
    gStart = Clock::now();
    gSeed = std::strtoull(argv[4], nullptr, 10);
    if (gSeed == 0)
        gSeed = std::uint64_t(unixMs());
    const long long seconds = std::atoll(argv[5]);
    if (seconds <= 0) {
        std::fprintf(stderr, "agents_soak: <seconds> must be a whole number from 1\n");
        return 2;
    }
    ::signal(SIGPIPE, SIG_IGN);
    Soak soak(argv[1], argv[2], argv[3], gSeed, seconds);
    return soak.run();
}
