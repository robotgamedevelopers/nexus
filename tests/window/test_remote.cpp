// Unit tests of a terminal tab's label in ssh (src/remote.h): an ssh command line's destination, its match to a fleet
// machine, the machine list's parsing and loading through a fake command runner, and the label across sessions, with
// the title waiting for the foreground poll (src/terminal_watch.h waitTitle). Pure logic: no OS, no clock, no process,
// no network, no threads: the 250 ms poll is a call the test makes.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "remote.h"
#include "terminal_watch.h"

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

using Argv = std::vector<std::string>;

const std::vector<Machine> kFleet = {{"host-a", "100.64.0.2"}, {"space", "space.local"}, {"captain", ""}};

void findsTheDestination() {
    CHECK(sshDestination(Argv{"ssh", "host-a"}) == "host-a");
    CHECK(sshDestination(Argv{"ssh", "space"}) == "space");
    CHECK(sshDestination(Argv{"/usr/bin/ssh", "-p", "22", "nova@host-a.example.ts.net"}) ==
        "nova@host-a.example.ts.net");
    // -J's value is the jump host; the destination follows it.
    CHECK(sshDestination(Argv{"ssh", "-J", "a", "b"}) == "b");
    // Options with values, apart and attached, and flags grouped before a value.
    CHECK(sshDestination(Argv{"ssh", "-o", "StrictHostKeyChecking=no", "-i", "/k/id", "-l", "nova", "space"}) ==
        "space");
    CHECK(sshDestination(Argv{"ssh", "-p2222", "-oBatchMode=yes", "space"}) == "space");
    CHECK(sshDestination(Argv{"ssh", "-tt", "-4vp", "22", "space", "ls", "-l"}) == "space");
    CHECK(sshDestination(Argv{"ssh", "-L", "8080:localhost:80", "-N", "space"}) == "space");
    CHECK(sshDestination(Argv{"ssh", "--", "space"}) == "space");
    // No host: no destination.
    CHECK(sshDestination(Argv{"ssh"}).empty());
    CHECK(sshDestination(Argv{"ssh", "-p", "22"}).empty());
    CHECK(sshDestination(Argv{"ssh", "--"}).empty());
    // Options that only print.
    CHECK(sshDestination(Argv{"ssh", "-G", "space"}).empty());
    CHECK(sshDestination(Argv{"ssh", "-V"}).empty());
    CHECK(sshDestination(Argv{"ssh", "-Q", "cipher"}).empty());
    // Not ssh.
    CHECK(sshDestination(Argv{"-zsh"}).empty());
    CHECK(sshDestination(Argv{"vim", "space"}).empty());
    CHECK(sshDestination(Argv{"sshd", "space"}).empty());
    CHECK(sshDestination(Argv{}).empty());
}

void findsTheHost() {
    CHECK(sshHost("space") == "space");
    CHECK(sshHost("nova@space") == "space");
    CHECK(sshHost("a@b@space") == "space");
    CHECK(sshHost("ssh://nova@space:2222") == "space");
    CHECK(sshHost("ssh://[fe80::1]:22") == "fe80::1");
    CHECK(sshHost("fe80::1") == "fe80::1");
    CHECK(sshHost("").empty());
}

void matchesAFleetMachine() {
    CHECK(remoteLabel("host-a", kFleet) == "host-a");
    CHECK(remoteLabel("nova@host-a.example.ts.net", kFleet) == "host-a");
    CHECK(remoteLabel("HOST-A.example.ts.net.", kFleet) == "host-a");
    CHECK(remoteLabel("100.64.0.2", kFleet) == "host-a");
    CHECK(remoteLabel("glenn@space.local", kFleet) == "space");
    CHECK(remoteLabel("ssh://nova@space:22", kFleet) == "space");
    CHECK(remoteLabel("captain", kFleet) == "captain");
    // An unknown host is shown as given, without its user.
    CHECK(remoteLabel("glenn@example.com", kFleet) == "example.com");
    CHECK(remoteLabel("hetzner3", kFleet) == "hetzner3");
    // Not a machine's tailnet name: two labels between, or none.
    CHECK(remoteLabel("host-a.a.b.ts.net", kFleet) == "host-a.a.b.ts.net");
    CHECK(remoteLabel("host-a..ts.net", kFleet) == "host-a..ts.net");
    CHECK(remoteLabel("host-a.ts.net", kFleet) == "host-a.ts.net");
    // A machine with no address matches no empty host.
    CHECK(remoteLabel("", kFleet).empty());
    CHECK(remoteLabel("nova@", kFleet).empty());
    // The whole chain, as the terminal runs it.
    CHECK(remoteLabel(sshDestination(Argv{"ssh", "space"}), kFleet) == "space");
    CHECK(remoteLabel(sshDestination(Argv{"ssh", "-p", "22", "nova@host-a.example.ts.net"}), kFleet) ==
        "host-a");
    CHECK(remoteLabel(sshDestination(Argv{"-zsh"}), kFleet).empty());
}

void parsesTheMachineList() {
    MachineList list = parseMachineList(R"({"result":{"verb":"machine list","status":"ok","exit":0},
        "facts":{"kind":"machine","rows":3},"items":[
        {"kind":"machine","fields":{"name":"space","address":"100.64.0.9","user":"nova","cores":8}},
        {"kind":"machine","fields":{"name":"","address":"x"}},
        {"kind":"machine","fields":{"name":"bare"}}]})");
    CHECK(list.error.empty());
    CHECK(list.machines.size() == 2);
    CHECK(list.machines.size() == 2 && list.machines[0].name == "space" && list.machines[0].address == "100.64.0.9");
    CHECK(list.machines.size() == 2 && list.machines[1].name == "bare" && list.machines[1].address.empty());
    CHECK(!parseMachineList("not json").error.empty());
    CHECK(!parseMachineList(R"({"result":{"status":"refused"},"items":[]})").error.empty());
    CHECK(!parseMachineList(R"({"result":{"status":"ok"}})").error.empty());
    CHECK(parseMachineList(R"({"result":{"status":"ok"},"items":[]})").error.empty());
}

void loadsTheMachineList() {
    const Command command = machineListCommand("/opt/nova-config", nullptr);
    CHECK(command.program == "/opt/nova-config");
    CHECK((command.arguments == std::vector<std::string>{"machine", "list", "--json"}));
    int timeout = 0;
    MachineList ok = loadMachines(command, [&](const Command&, int seconds) {
        timeout = seconds;
        CommandResult r;
        r.end = CommandResult::End::Exited;
        r.out = R"({"result":{"status":"ok"},"items":[{"fields":{"name":"space","address":""}}]})";
        return r;
    });
    CHECK(timeout == kMachineListTimeoutSeconds);
    CHECK(ok.error.empty() && ok.machines.size() == 1);
    MachineList failed = loadMachines(command, [](const Command&, int) {
        CommandResult r;
        r.end = CommandResult::End::Exited;
        r.code = 2;
        r.err = "no store: set NOVA_PG_DSN\n";
        return r;
    });
    CHECK(failed.machines.empty());
    CHECK(failed.error.find("machine list --json") != std::string::npos);
    CHECK(failed.error.find("no store: set NOVA_PG_DSN") != std::string::npos);
    CHECK(failed.error.find("host as typed") != std::string::npos);
    CHECK(failed.calm.empty());

    // No nova-config configured and none installed: calm, an empty list, no error.
    const Command bare = machineListCommand(nullptr, "/bin/sh");
    for (CommandResult::End end : {CommandResult::End::NotFound, CommandResult::End::Exited}) {
        MachineList missing = loadMachines(bare, [&](const Command&, int) {
            CommandResult r;
            r.end = end;
            r.code = end == CommandResult::End::Exited ? 127 : 0;
            return r;
        }, false);
        CHECK(missing.machines.empty());
        CHECK(missing.error.empty());
        CHECK(missing.calm == "no fleet machine list (nova-config not installed)");
    }
    // A configured path that is not found stays loud, and so does any other failure with none configured.
    MachineList loud = loadMachines(command, [](const Command&, int) {
        CommandResult r;
        r.end = CommandResult::End::Exited;
        r.code = 127;
        return r;
    }, true);
    CHECK(!loud.error.empty() && loud.calm.empty());
    MachineList other = loadMachines(bare, [](const Command&, int) {
        CommandResult r;
        r.end = CommandResult::End::Exited;
        r.code = 2;
        r.err = "boom";
        return r;
    }, false);
    CHECK(!other.error.empty() && other.calm.empty());
    MachineList timedOut = loadMachines(bare, [](const Command&, int) {
        CommandResult r;
        r.end = CommandResult::End::TimedOut;
        return r;
    }, false);
    CHECK(!timedOut.error.empty() && timedOut.calm.empty());
}

// Observations a frame apart (1/60 s), from a clock that starts at 1000.
struct Frames {
    TabLabel l;
    double time = 1000;
    void observe(const std::string& remote, const std::string& title) {
        l.observe(remote, title, time);
        time += 1.0 / 60;
    }
    void wait(double seconds) { time += seconds; }
};

// The owner's case: a new terminal, `ssh space`, the tab reads "space" while the session runs whatever the remote side
// sets as the title, and its usual label after exit.
void theLabelFollowsTheSession() {
    Frames f;
    f.observe("", "sh");
    CHECK(f.l.label("sh") == "sh");
    f.observe("space", "sh");
    CHECK(f.l.label("sh") == "space");
    // The remote shell, vim or htop set titles: the tab still names the machine.
    CHECK(f.l.label("nova@space: ~") == "space");
    f.observe("space", "vim notes.txt");
    CHECK(f.l.label("htop") == "space");
    // The session ends with the remote side's title still set: the tab shows its label from before.
    f.observe("", "nova@space: ~");
    CHECK(f.l.label("nova@space: ~") == "sh");
    // In the session's tail, a last title from the remote side arrives: still the label from before, whatever it is.
    CHECK(f.l.label("nova@space: bye") == "sh");
    f.observe("", "nova@space: bye");
    CHECK(f.l.label("nova@space: bye") == "sh");
    f.wait(kSessionTailSeconds);
    f.observe("", "nova@space: bye");
    CHECK(f.l.label("nova@space: bye") == "sh");
    CHECK(f.l.masking() && !f.l.tail());
    // A new title, set after the tail, is the tab's again.
    f.observe("", "make");
    CHECK(f.l.label("make") == "make");
    CHECK(!f.l.masking());
    f.observe("", "make");
    CHECK(f.l.before() == "make");
}

void aSessionThatLeavesTheTitleAloneChangesNothing() {
    Frames f;
    f.observe("", "zsh");
    f.observe("host-a", "zsh");
    f.observe("", "zsh");
    CHECK(f.l.label("zsh") == "zsh");
    f.wait(kSessionTailSeconds);
    f.observe("", "zsh");
    CHECK(f.l.label("zsh") == "zsh");
    f.observe("", "other");
    CHECK(f.l.label("other") == "other");
    CHECK(!f.l.masking());
}

void aSecondSessionKeepsTheFirstLabel() {
    Frames f;
    f.observe("", "sh");
    f.observe("space", "sh");
    f.observe("", "nova@space: ~");
    f.wait(kSessionTailSeconds);
    f.observe("", "nova@space: ~");
    // Back in, before anything set a title: the label to return to is still "sh", not the remote's.
    f.observe("host-a", "nova@space: ~");
    CHECK(f.l.label("x") == "host-a");
    f.observe("", "root@host-a");
    CHECK(f.l.label("root@host-a") == "sh");
    // Straight back in, within the first session's tail.
    f.observe("space", "root@host-a");
    // One session straight into another, between two observations: the label is the new one.
    f.observe("captain", "root@host-a");
    CHECK(f.l.label("y") == "captain");
    f.observe("", "y");
    CHECK(f.l.label("y") == "sh");
}

// ssh set its title before the first frame that saw it run: the label to return to is the one from before.
void aTitleSetBeforeTheSessionIsSeenIsNotTheTabs() {
    Frames f;
    f.observe("", "sh");
    f.observe("space", "nova@remote: ~");
    CHECK(f.l.label("nova@remote: ~") == "space");
    f.observe("", "nova@remote: left");
    CHECK(f.l.label("nova@remote: left") == "sh");
    // A session seen at the very first observation has no label of the tab's to return to.
    Frames first;
    first.observe("space", "nova@remote: ~");
    first.observe("", "nova@remote: left");
    CHECK(first.l.label("nova@remote: left").empty());
}

// One terminal tab as PraxTerminals runs it (terminals.cpp observe and run), with the threads and the 250 ms poll made
// calls the test makes and a made-up clock: the program in the foreground and its title are the test's, a poll round
// is begun, reads the foreground and commits when the test says, and each frame does what observe does. The helpers
// are the real ones (waitTitle, titleRoundDone, commitPollForeground, TabLabel); the observe/take/run glue around
// them is re-implemented here, not run (window_terminal runs it).
constexpr int kShell = 100;
constexpr int kSshGroup = 200;

struct Tab {
    // The terminal: its foreground process group, the remote label of its arguments, and the title it set.
    int group = kShell;
    std::string remote;
    std::string title;
    // The poll thread's, under the lock.
    ForegroundSeen shared;
    std::uint64_t watchAsked = 0, watchDone = 0;
    bool recheck = false;
    // The frame thread's.
    ForegroundSeen seen;
    TitleWait wait;
    std::uint64_t asked = 0, done = 0;
    TabLabel label;
    double time = 1000;

    struct Round {
        ForegroundSeen snap;
        std::uint64_t covers = 0;
        int group = -1;
        std::string remote;
    };
    Round begin() {
        recheck = false;
        return Round{shared, watchAsked, -1, {}};
    }
    void read(Round& r) const {
        r.group = group;
        r.remote = pollNeedsArguments(r.snap, group, kShell) ? remote : r.snap.remote;
    }
    void commit(Round& r) {
        const PollCommit c = commitPollForeground(shared, r.snap, r.group, r.remote);
        recheck = recheck || c.recheck;
        titleRoundDone(watchDone, r.covers, c.recheck);
    }
    void poll() {
        Round r = begin();
        read(r);
        commit(r);
    }
    void frame() {
        takeForegroundWatch(shared, seen);      // take(), under the lock
        done = watchDone;
        if (waitTitle(wait, title, done, asked)) {
            watchAsked = asked;
            recheck = true;
        }
        label.observe(seen.remote, wait.taken, time);
        time += 1.0 / 60;
    }
    std::string shown() const { return label.label(title); }
    void ssh(const std::string& to, const std::string& remoteTitle) {
        group = kSshGroup;
        remote = to;
        title = remoteTitle;
    }
    void exitSsh(const std::string& lastTitle) {
        title = lastTitle;
        group = kShell;
        remote.clear();
    }
};

// window_terminal on Linux (2026-12-12): ssh set its title in the frames before the 250 ms poll saw ssh, and the label
// took that title as the tab's own, so after `exit` the tab kept the remote's title. The title waits for a round.
void aTitleBeforeThePollSeesSshIsNotTheTabs() {
    Tab t;
    t.title = "sh";
    t.poll();
    t.frame();
    t.poll();
    t.frame();
    CHECK(t.shown() == "sh" && t.label.before() == "sh");
    // ssh starts and its remote side sets the title; frames come before any poll reads the foreground.
    t.ssh("space", "nova@remote: ~");
    t.frame();
    CHECK(t.recheck);                           // the poll thread is asked for a round at once
    t.frame();
    t.frame();
    CHECK(t.label.before() == "sh");            // the remote's title is not the tab's own
    // The round: ssh in the foreground, and the title is taken with it.
    t.poll();
    t.frame();
    CHECK(t.shown() == "space");
    t.title = "vim notes.txt";
    t.frame();
    t.poll();
    t.frame();
    CHECK(t.shown() == "space");
    // exit: the remote side's last title is left set, and the tab has its own label back.
    t.exitSsh("nova@remote: left behind");
    t.frame();
    t.frame();
    t.poll();
    t.frame();
    CHECK(t.shown() == "sh");
    t.time += kSessionTailSeconds;
    t.frame();
    t.poll();
    t.frame();
    CHECK(t.shown() == "sh");
    // The shell's next title is the tab's again.
    t.title = "make";
    t.frame();
    t.poll();
    t.frame();
    CHECK(t.shown() == "make" && t.label.before() == "make");
}

// A round that began before the title was seen does not take it: its foreground may be from before ssh started.
void aRoundBegunBeforeTheTitleDoesNotTakeIt() {
    Tab t;
    t.title = "sh";
    t.poll();
    t.frame();
    t.poll();
    t.frame();
    Tab::Round early = t.begin();
    t.read(early);                               // reads the shell
    t.ssh("space", "nova@remote: ~");
    t.frame();                                   // asks for a round
    t.commit(early);
    t.frame();
    CHECK(t.wait.taken == "sh" && t.label.before() == "sh");
    t.poll();
    t.frame();
    CHECK(t.wait.taken == "nova@remote: ~" && t.shown() == "space" && t.label.before() == "sh");
}

// A title that changes while one waits waits for the next round: each is taken in turn, none starves.
void aTitleThatChangesWhileOneWaitsIsTakenNext() {
    Tab t;
    t.title = "sh";
    t.poll();
    t.frame();
    t.poll();
    t.frame();
    t.title = "a";
    t.frame();
    t.title = "b";
    t.frame();
    CHECK(t.wait.waiting == "a" && t.wait.taken == "sh");
    t.poll();
    t.frame();                                   // takes "a", then asks for "b"
    CHECK(t.wait.taken == "a" && t.wait.waiting == "b" && t.recheck);
    t.poll();
    t.frame();
    CHECK(t.wait.taken == "b" && t.wait.round == 0 && t.label.before() == "b");
    // A poll that must run again (a recheck) does not count as done.
    std::uint64_t done = 3;
    CHECK(!titleRoundDone(done, 5, true) && done == 3);
    CHECK(titleRoundDone(done, 5, false) && done == 5);
    CHECK(!titleRoundDone(done, 4, false) && done == 5);
}

} // namespace

int main() {
    findsTheDestination();
    findsTheHost();
    matchesAFleetMachine();
    parsesTheMachineList();
    loadsTheMachineList();
    theLabelFollowsTheSession();
    aSessionThatLeavesTheTitleAloneChangesNothing();
    aSecondSessionKeepsTheFirstLabel();
    aTitleSetBeforeTheSessionIsSeenIsNotTheTabs();
    aTitleBeforeThePollSeesSshIsNotTheTabs();
    aRoundBegunBeforeTheTitleDoesNotTakeIt();
    aTitleThatChangesWhileOneWaitsIsTakenNext();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("remote label unit tests passed\n");
    return 0;
}
