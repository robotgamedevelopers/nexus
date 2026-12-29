// A terminal's label in ssh (remote_label.h) and what it reads of the foreground process (foreground.h): v1.0.80's
// tests/window/test_remote.cpp and test_foreground.cpp, carried: an ssh command line's destination, its match to a fleet
// machine, the label across sessions, a /proc stat line and a cmdline. No process, no clock, no file.
#include "foreground.h"
#include "remote_label.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::terminals;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "terminal_label_test.cpp:%d: CHECK failed: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

using Argv = std::vector<std::string>;

const std::vector<Machine> kFleet = {{"host-a", "100.64.0.2"}, {"space", "space.local"}, {"captain", ""}};

void findsTheDestination() {
    CHECK(ssh_destination(Argv{"ssh", "host-a"}) == "host-a");
    CHECK(ssh_destination(Argv{"ssh", "space"}) == "space");
    CHECK(ssh_destination(Argv{"/usr/bin/ssh", "-p", "22", "nova@host-a.example.ts.net"}) ==
        "nova@host-a.example.ts.net");
    // -J's value is the jump host; the destination follows it.
    CHECK(ssh_destination(Argv{"ssh", "-J", "a", "b"}) == "b");
    // Options with values, apart and attached, and flags grouped before a value.
    CHECK(ssh_destination(Argv{"ssh", "-o", "StrictHostKeyChecking=no", "-i", "/k/id", "-l", "nova", "space"}) ==
        "space");
    CHECK(ssh_destination(Argv{"ssh", "-p2222", "-oBatchMode=yes", "space"}) == "space");
    CHECK(ssh_destination(Argv{"ssh", "-tt", "-4vp", "22", "space", "ls", "-l"}) == "space");
    CHECK(ssh_destination(Argv{"ssh", "-L", "8080:localhost:80", "-N", "space"}) == "space");
    CHECK(ssh_destination(Argv{"ssh", "--", "space"}) == "space");
    // No host: no destination.
    CHECK(ssh_destination(Argv{"ssh"}).empty());
    CHECK(ssh_destination(Argv{"ssh", "-p", "22"}).empty());
    CHECK(ssh_destination(Argv{"ssh", "--"}).empty());
    // Options that only print.
    CHECK(ssh_destination(Argv{"ssh", "-G", "space"}).empty());
    CHECK(ssh_destination(Argv{"ssh", "-V"}).empty());
    CHECK(ssh_destination(Argv{"ssh", "-Q", "cipher"}).empty());
    // Not ssh.
    CHECK(ssh_destination(Argv{"-zsh"}).empty());
    CHECK(ssh_destination(Argv{"vim", "space"}).empty());
    CHECK(ssh_destination(Argv{"sshd", "space"}).empty());
    CHECK(ssh_destination(Argv{}).empty());
}

void findsTheHost() {
    CHECK(ssh_host("space") == "space");
    CHECK(ssh_host("nova@space") == "space");
    CHECK(ssh_host("a@b@space") == "space");
    CHECK(ssh_host("ssh://nova@space:2222") == "space");
    CHECK(ssh_host("ssh://[fe80::1]:22") == "fe80::1");
    CHECK(ssh_host("fe80::1") == "fe80::1");
    CHECK(ssh_host("").empty());
}

void matchesAFleetMachine() {
    CHECK(remote_label("host-a", kFleet) == "host-a");
    CHECK(remote_label("nova@host-a.example.ts.net", kFleet) == "host-a");
    CHECK(remote_label("HOST-A.example.ts.net.", kFleet) == "host-a");
    CHECK(remote_label("100.64.0.2", kFleet) == "host-a");
    CHECK(remote_label("person@space.local", kFleet) == "space");
    CHECK(remote_label("ssh://nova@space:22", kFleet) == "space");
    CHECK(remote_label("captain", kFleet) == "captain");
    // An unknown host is shown as given, without its user.
    CHECK(remote_label("person@example.com", kFleet) == "example.com");
    CHECK(remote_label("hetzner3", kFleet) == "hetzner3");
    // Not a machine's tailnet name: two labels between, or none.
    CHECK(remote_label("host-a.a.b.ts.net", kFleet) == "host-a.a.b.ts.net");
    CHECK(remote_label("host-a..ts.net", kFleet) == "host-a..ts.net");
    CHECK(remote_label("host-a.ts.net", kFleet) == "host-a.ts.net");
    // A machine with no address matches no empty host.
    CHECK(remote_label("", kFleet).empty());
    CHECK(remote_label("nova@", kFleet).empty());
    // The whole chain, as the terminal runs it.
    CHECK(remote_label(ssh_destination(Argv{"ssh", "space"}), kFleet) == "space");
    CHECK(remote_label(ssh_destination(Argv{"ssh", "-p", "22", "nova@host-a.example.ts.net"}), kFleet) ==
        "host-a");
    CHECK(remote_label(ssh_destination(Argv{"-zsh"}), kFleet).empty());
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

using Strings = std::vector<std::string>;

// The eighth field, after the command name, however strange the name.
void statLineGivesTheTerminalGroup() {
    CHECK(terminal_group_of_stat("2077584 (bash) S 2077580 2077584 2077584 34816 2077592 4194560 1 0") == 2077592);
    CHECK(terminal_group_of_stat("17 (a b) c) d) S 1 17 17 34817 99 0") == 99);
    CHECK(terminal_group_of_stat("17 ((x)) R 1 17 17 34817 4321") == 4321);
    // No terminal: tpgid is -1.
    CHECK(terminal_group_of_stat("2077580 (script) S 1 2077578 2077578 0 -1 4194304 182") == -1);
    // Not a stat line.
    CHECK(terminal_group_of_stat("") == -1);
    CHECK(terminal_group_of_stat("17 bash S 1 17 17 0 5") == -1);
    CHECK(terminal_group_of_stat("17 (bash) S 1 17 17 0") == -1);
    CHECK(terminal_group_of_stat("17 (bash) S 1 17 17 0 x5") == -1);
    CHECK(terminal_group_of_stat("17 (bash) S 1 17 17 0 99999999999") == -1);
    CHECK(terminal_group_of_stat("17 (bash) S 1 17 17 0 0") == -1);
}

void cmdlineGivesTheArguments() {
    CHECK(arguments_of_cmdline(std::string("ssh\0-p\0" "2222\0studio\0", 19)) == (Strings{"ssh", "-p", "2222", "studio"}));
    CHECK(arguments_of_cmdline(std::string("ssh\0studio", 10)) == (Strings{"ssh", "studio"}));
    CHECK(arguments_of_cmdline(std::string("a\0\0b\0", 5)) == (Strings{"a", "", "b"}));
    CHECK(arguments_of_cmdline("").empty());
}

// v1.0.80's tests/window/test_terminal_watch.cpp, what is left of it on one thread.
void argumentsAreReadUntilSettled() {
    CHECK(foreground_unsettled(10, 11, 10, ""));        // another group
    CHECK(foreground_unsettled(11, 11, 10, ""));        // the same, whose leader may only now run ssh
    CHECK(!foreground_unsettled(11, 11, 10, "space"));  // ssh found
    CHECK(!foreground_unsettled(10, 10, 10, ""));       // the shell at its prompt
    CHECK(!foreground_unsettled(-1, -1, 10, ""));       // none
    CHECK(foreground_unsettled(11, 12, 10, "space"));   // one ssh after another
}

void aDirectoryIsReadOfItsUrl() {
    CHECK(path_of_url("file:///work/a%20b", "here") == "/work/a b");
    CHECK(path_of_url("file://here/work", "here") == "/work" && path_of_url("file://localhost/", "here") == "/");
    CHECK(path_of_url("file://beyond/work", "here").empty());
    CHECK(path_of_url("/work", "here").empty() && path_of_url("file://here", "here").empty());
    CHECK(path_of_url("file:///a%2", "").empty() && path_of_url("file:///a%zz", "").empty() &&
          path_of_url("file:///a%00b", "").empty());
}

void aHostIsShownPlain() {
    CHECK(remote_label("nova@a\033]0;b\007\n", {}) == "a]0;b");
    CHECK(remote_label(std::string(4000, 'x'), {}).size() == 255);
}

}  // namespace

int main() {
    findsTheDestination();
    findsTheHost();
    matchesAFleetMachine();
    theLabelFollowsTheSession();
    aSessionThatLeavesTheTitleAloneChangesNothing();
    aSecondSessionKeepsTheFirstLabel();
    aTitleSetBeforeTheSessionIsSeenIsNotTheTabs();
    statLineGivesTheTerminalGroup();
    cmdlineGivesTheArguments();
    argumentsAreReadUntilSettled();
    aHostIsShownPlain();
    aDirectoryIsReadOfItsUrl();
    if (failures != 0) return 1;
    std::printf("app_terminal_label_test: ok\n");
    return 0;
}
