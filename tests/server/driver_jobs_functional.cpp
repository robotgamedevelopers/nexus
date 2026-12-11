// Driver jobs with real processes (Linux; src/server/driver_jobs.h, Drivers::endTree; docs/continuity.md): a driver
// that starts two background jobs in sessions of their own (as Claude Code starts its shells, each leading its own
// group), one of them ignoring SIGTERM, then quits when its input closes, which orphans both to init. The server's stop
// (Drivers::shutdown, served as Server::endDrivers serves it) ends both: SIGTERM, then SIGKILL after the grace. Before
// the fix only the driver's own group was signalled, and both ran on ("marked stopped", and still running).
//
// Each job starts in the driver's group and leaves it (setsid) only after a look has seen it there, as a look every
// kJobRefreshMs can when a loaded machine is slow to start a shell: such a job was no job for good, and ran on after the
// driver (CI, 2026-12-03: "CHECK failed: ended(j)", on Linux). The look is made by moving the time served on, and each
// job goes on when the test writes to go.fifo: no wait on time.
//
// Real processes and real time, so a functional test; the store is in memory. Run in its working directory: the jobs'
// pids are written to early.pids as they start and to jobs.pids once each leads its own session, and go.fifo is there.

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <algorithm>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/driver_jobs.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

Millis nowMs() {
    return static_cast<Millis>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Ended: no such process, or a zombie no one has reaped yet (init reaps it; a container's may not).
bool ended(pid_t pid) {
    if (::kill(pid, 0) != 0) return errno == ESRCH;
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(stat, line)) return true;
    const auto close = line.rfind(')');
    return close != std::string::npos && line.size() > close + 2 && line[close + 2] == 'Z';
}

std::vector<pid_t> readPids(const char* file = "jobs.pids") {
    std::vector<pid_t> pids;
    std::ifstream in(file);
    for (long p; in >> p;) pids.push_back(static_cast<pid_t>(p));
    return pids;
}

}  // namespace

int main() {
    ::unlink("jobs.pids");
    ::unlink("early.pids");
    ::unlink("go.fifo");
    if (::mkfifo("go.fifo", 0600) != 0) {
        std::perror("driver_jobs_functional: mkfifo go.fifo");
        return 1;
    }
    const std::string hello = driver::encode(driver::Hello{driver::kProtocolVersion, "claude", {}}).line;
    std::string helloLine = hello;
    while (!helloLine.empty() && helloLine.back() == '\n') helloLine.pop_back();
    // The driver: two jobs, each started in the driver's group and then in a session of its own (setsid, which keeps
    // the pid), the second ignoring SIGTERM; its hello; then it reads its input to the end and exits, leaving the jobs
    // to init.
    const std::string script =
        "sh -c 'echo $$ >> early.pids; read go < go.fifo; exec setsid sh -c \"echo \\$\\$ >> jobs.pids; exec sleep 3000\"' &\n"
        "sh -c 'echo $$ >> early.pids; read go < go.fifo; "
        "exec setsid sh -c \"trap \\\"\\\" TERM; echo \\$\\$ >> jobs.pids; exec sleep 3001\"' &\n"
        "printf '%s\\n' '" + helloLine + "'\n"
        "cat > /dev/null\n";

    store::MemFs fs;
    DurableStore store;
    std::string why;
    CHECK(store.open(fs, "/store", &why));
    std::vector<std::string> logged;
    Drivers::Options o;
    o.table = "/drivers";
    o.home = "/home";
    // The look made by moving the time served on passes no other deadline: the driver's hello lists no "limit", and a
    // limited AI's driver would be ended past limitRefusalGrace.
    o.timing = Timing{10'000, 10'000, 500, 500, 60'000};
    o.clock = [] { return nowMs(); };
    o.machine = "box";
    char here[4096] = {};
    CHECK(::getcwd(here, sizeof here) != nullptr);
    {
        std::ofstream file("jobs-driver.sh");
        file << script;
    }
    o.readTable = [&](std::string* text, std::string*) {
        *text = "driver claude /bin/sh " + std::string(here) + "/jobs-driver.sh\nai ada claude " + here + "\n";
        return true;
    };
    o.quiet = true;
    o.logged = [&](const std::string& line) { logged.push_back(line); };
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    accounts::Registry reg;
    reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
    hub.useAccounts(reg, nullptr);
    CHECK(drivers.start(nowMs()));
    bool changed = false;
    sync::Action ensure;
    ensure.num = 1;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(hub.apply(ensure, &why, "window"));
    CHECK(drivers.serve(nowMs(), &changed));
    const std::vector<sync::SessionId> ids = store.ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return 1;
    sync::Action send;
    send.num = 2;
    send.kind = sync::ActionKind::Send;
    send.session = ids[0];
    send.text = "start the jobs";
    CHECK(hub.apply(send, &why, "window"));
    CHECK(drivers.serve(nowMs(), &changed));
    const pid_t driverPid = drivers.pid(ids[0]);
    CHECK(driverPid > 0);
    // Both jobs started, still in the driver's group: a look sees them there (the time served moved on to it).
    const Millis until = nowMs() + 10'000;
    while (readPids("early.pids").size() < 2 && nowMs() < until) {
        CHECK(drivers.serve(nowMs(), &changed));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const std::vector<pid_t> early = readPids("early.pids");
    CHECK(early.size() == 2);
    CHECK(drivers.serve(nowMs() + kJobRefreshMs, &changed));
    // Then each leaves it (setsid), and both run, each leading a session of its own. The fifo stays open for writing
    // until both have read their line.
    const int go = ::open("go.fifo", O_RDWR);
    CHECK(go >= 0 && ::write(go, "go\ngo\n", 6) == 6);
    while (readPids().size() < 2 && nowMs() < until) {
        CHECK(drivers.serve(nowMs(), &changed));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (go >= 0) ::close(go);
    const std::vector<pid_t> jobs = readPids();
    CHECK(jobs.size() == 2 && early.size() == 2 && std::is_permutation(jobs.begin(), jobs.end(), early.begin()));
    for (pid_t j : jobs) CHECK(!ended(j));
    // The server stops, as Server::endDrivers runs it.
    CHECK(drivers.shutdown(nowMs()));
    const Millis stopBy = nowMs() + 20'000;
    while (drivers.alive() && nowMs() < stopBy) {
        std::vector<pollfd> fds = drivers.fds();
        (void)::poll(fds.data(), static_cast<nfds_t>(fds.size()), drivers.waitMs(nowMs()));
        CHECK(drivers.serve(nowMs(), &changed));
    }
    CHECK(!drivers.alive());
    // Give init a moment to reap what SIGKILL ended.
    for (int i = 0; i < 50; ++i) {
        bool all = true;
        for (pid_t j : jobs) all = all && ended(j);
        if (all) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    for (pid_t j : jobs) CHECK(ended(j));
    bool saidOnce = false;
    for (const std::string& l : logged)
        saidOnce = saidOnce || l.find("driver " + std::to_string(driverPid) + " ended: ") != std::string::npos;
    CHECK(saidOnce);
    for (pid_t j : jobs)
        if (!ended(j)) ::kill(j, SIGKILL);   // never leave one behind, even failing
    if (failures != 0) {
        for (const std::string& l : logged) std::fprintf(stderr, "log: %s\n", l.c_str());
        std::fprintf(stderr, "driver_jobs_functional: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_jobs_functional: both background jobs of an ended driver ended with it\n");
    return 0;
}
