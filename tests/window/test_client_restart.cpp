// Unit tests of /restart's rules (src/client_restart.h): restart.txt's text, the drafts a restart carries and gives
// back once, the new window's arguments and descriptor, and the handshake's decisions over fake ports. Logic only: no
// process, socket, lock, file or clock; time is an argument.

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "client_restart.h"
#include "model.h"
#include "tab_order.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void stateFile() {
    RestartState state;
    state.overlayVisible = true;
    state.drafts = {{"alex", "two\nlines\n"}, {"emma", ""}, {"f1", "draft 3 with spaces"}};
    RestartState back;
    std::string why;
    CHECK(parseRestartState(formatRestartState(state), &back, &why) && back == state);

    state.overlayVisible = false;
    state.havePosition = true;
    state.display = 42;
    state.x = 120.5f;
    state.y = -30;
    state.width = 1000;
    state.height = 780;
    CHECK(parseRestartState(formatRestartState(state), &back, &why) && back == state);

    // Text that is no restart file is refused, saying why, and leaves the state as it was.
    const RestartState before = back;
    for (const char* bad : {"", "nexus restart 2\noverlay hidden\n", "nexus restart 1\noverlay maybe\n",
                            "nexus restart 1\noverlay hidden\ndraft alex 10\nshort\n",
                            "nexus restart 1\noverlay hidden\ndraft alex x\n\n",
                            "nexus restart 1\noverlay hidden\nwindow 1 a b 3 4\n",
                            "nexus restart 1\noverlay hidden\nsurprise\n",
                            "nexus restart 1\noverlay hidden"}) {
        why.clear();
        CHECK(!parseRestartState(bad, &back, &why) && !why.empty() && back == before);
    }
    // A draft's size as large as a size can be (or one short of it) is refused, never wrapped round to a small one:
    // SIZE_MAX + 1 is 0, which read the byte before the draft and took the rest of the file as its text.
    for (std::size_t huge : {SIZE_MAX, SIZE_MAX - 1}) {
        const std::string bad =
            "nexus restart 1\noverlay hidden\ndraft alex " + std::to_string(huge) + "\ndraft bob 1\ny\n";
        why.clear();
        CHECK(!parseRestartState(bad, &back, &why) && !why.empty() && back == before);
    }
    // Out-of-float-range and non-finite coordinates must be refused cleanly without float-cast-overflow UB.
    for (const char* bad_coord : {"1e40", "-1e40", "1e400", "nan", "inf", "-inf"}) {
        const std::string bad_x = std::string("nexus restart 1\noverlay hidden\nwindow 0 ") + bad_coord + " 0 800 600\n";
        const std::string bad_y = std::string("nexus restart 1\noverlay hidden\nwindow 0 0 ") + bad_coord + " 800 600\n";
        why.clear();
        CHECK(!parseRestartState(bad_x, &back, &why) && !why.empty() && back == before);
        why.clear();
        CHECK(!parseRestartState(bad_y, &back, &why) && !why.empty() && back == before);
    }
}

void drafts() {
    Model model({AIInfo{"alex", "m"}, AIInfo{"emma", "m"}, AIInfo{"f1", "m"}}, {"board"});   // a dashboard tab first
    model.add_terminal();
    model.set_draft(1, "unsent to alex");
    model.set_draft(3, "held part");
    CHECK(model.hold_draft(3));
    model.set_draft(3, "and the draft");
    const auto carried = restartDrafts(model);
    // Only the AI tabs with text, in tab order; a held message and a draft are joined, held first.
    CHECK(carried.size() == 2);
    CHECK(carried[0] == std::make_pair(std::string("alex"), std::string("unsent to alex")));
    CHECK(carried[1] == std::make_pair(std::string("f1"), std::string("held part") + std::string(kKeptJoin) + "and the draft"));

    // The new window gives each back once: the kept file's when it holds one for the AI, else the carried one.
    std::map<std::string, std::string> kept{{"alex", "unsent to alex"}, {"zoe", "kept before"}};
    carryRestartDrafts(&kept, carried);
    CHECK(kept.size() == 3 && kept["alex"] == "unsent to alex" && kept["zoe"] == "kept before");
    CHECK(kept["f1"] == carried[1].second);
    std::map<std::string, std::string> unreadable;
    carryRestartDrafts(&unreadable, carried);
    CHECK(unreadable.size() == 2 && unreadable["alex"] == "unsent to alex");
}

void arguments() {
    using Args = std::vector<std::string>;
    CHECK(restartArguments({}) == Args{});
    CHECK(restartArguments({"--server", "studio", "--windowed"}) == (Args{"--server", "studio", "--windowed"}));
    // --tab N would open the tab it names rather than the one the person had selected.
    CHECK(restartArguments({"--tab", "3", "--server", "studio"}) == (Args{"--server", "studio"}));
    CHECK(restartArguments({"--server-command", "fake --tab 2"}) == (Args{"--server-command", "fake --tab 2"}));
    CHECK(restartArguments({"--server", "--tab"}) == (Args{"--server", "--tab"}));

    CHECK(!restartFd(nullptr) && !restartFd("") && !restartFd("2") && !restartFd("-3") && !restartFd("3x") &&
          !restartFd("1024"));
    CHECK(restartFd("3") == 3 && restartFd("1023") == 1023);

    // Windows: the pipe's write end and the old window's process, as "<pipe>,<process>". Plant: accept a missing half,
    // and a stray "5" makes a launch wait for a lock no old window lets go.
    const RestartHandles handed{1234, 5678};
    CHECK(formatRestartHandles(handed) == "1234,5678");
    CHECK(restartHandles("1234,5678") == handed);
    CHECK(restartHandles(formatRestartHandles(RestartHandles{4294967295ull, 4}).c_str()) == (RestartHandles{4294967295ull, 4}));
    CHECK(!restartHandles(nullptr) && !restartHandles("") && !restartHandles("5") && !restartHandles("5,") &&
          !restartHandles(",5") && !restartHandles("0,5") && !restartHandles("5,0") && !restartHandles("5,5") &&
          !restartHandles("-1,5") && !restartHandles("5,6x") && !restartHandles("4294967296,5") &&
          !restartHandles("5,6,7"));
}

// The ports as calls in order, with what each answers set by the test.
struct Fake {
    std::vector<std::string> calls;
    bool saves = true, spawns = true, reclaims = true;
    RestartSignal signal = RestartSignal::None;
    bool ended = false;
    std::string why;

    RestartPorts ports() {
        RestartPorts p;
        p.save = [this](std::string* w) { calls.push_back("save"); if (!saves) *w = "disk full"; return saves; };
        p.spawn = [this](std::string* w) { calls.push_back("spawn"); if (!spawns) *w = "no such file"; return spawns; };
        p.release = [this] { calls.push_back("release"); };
        p.poll = [this] { calls.push_back("poll"); return signal; };
        p.stop = [this](bool force) { calls.push_back(force ? "kill" : "stop"); };
        p.ended = [this] { calls.push_back("ended"); return ended; };
        p.reclaim = [this](std::string* w) { calls.push_back("reclaim"); if (!reclaims) *w = "taken"; return reclaims; };
        p.exit = [this] { calls.push_back("exit"); };
        p.failed = [this](const std::string& w) { calls.push_back("failed"); why = w; };
        return p;
    }
    int count(const std::string& name) const {
        int n = 0;
        for (const auto& c : calls) n += c == name;
        return n;
    }
    bool before(const std::string& a, const std::string& b) const {
        std::size_t i = 0, j = 0;
        for (; i < calls.size() && calls[i] != a; ++i) {}
        for (; j < calls.size() && calls[j] != b; ++j) {}
        return i < calls.size() && j < calls.size() && i < j;
    }
};

using Calls = std::vector<std::string>;

void handshakeUp() {
    Fake f;
    ClientRestart r(f.ports());
    CHECK(r.begin(100));
    CHECK((f.calls == Calls{"save", "spawn", "release"}) && r.phase() == RestartPhase::Waiting && r.busy());
    CHECK(!r.begin(100));   // one restart at a time
    r.tick(101);
    r.tick(110);
    CHECK(f.count("exit") == 0 && r.phase() == RestartPhase::Waiting);
    f.signal = RestartSignal::Ready;
    r.tick(111);
    CHECK(f.calls.back() == "exit" && r.phase() == RestartPhase::Exiting && !r.busy());
    CHECK(f.count("exit") == 1 && f.count("failed") == 0 && f.count("stop") == 0 && f.count("reclaim") == 0);
    r.tick(112);
    CHECK(f.count("exit") == 1);
}

void handshakeSaveFails() {
    Fake f;
    f.saves = false;
    ClientRestart r(f.ports());
    CHECK(!r.begin(0));
    CHECK((f.calls == Calls{"save", "failed"}) && r.phase() == RestartPhase::Idle);
    CHECK(f.why.find("disk full") != std::string::npos);
}

void handshakeSpawnFails() {
    // Nothing started: the lock was never let go; what was saved is taken back, and the window says why.
    Fake f;
    f.spawns = false;
    ClientRestart r(f.ports());
    CHECK(!r.begin(0));
    CHECK((f.calls == Calls{"save", "spawn", "reclaim", "failed"}) && r.phase() == RestartPhase::Idle);
    CHECK(f.why.find("could not be started") != std::string::npos && f.why.find("no such file") != std::string::npos);
    // And a later /restart may try again.
    f.spawns = true;
    CHECK(r.begin(5) && r.phase() == RestartPhase::Waiting);
}

void handshakeChildEnds() {
    Fake f;
    ClientRestart r(f.ports());
    CHECK(r.begin(0));
    f.signal = RestartSignal::Gone;
    r.tick(1);
    CHECK(r.phase() == RestartPhase::Stopping && f.count("stop") == 1 && f.count("exit") == 0);
    // The lock is not taken back while the new window may still hold it.
    r.tick(1.5);
    CHECK(f.count("reclaim") == 0 && r.phase() == RestartPhase::Stopping);
    f.ended = true;
    r.tick(1.6);
    CHECK(f.before("ended", "reclaim") && f.calls.back() == "failed" && r.phase() == RestartPhase::Idle);
    CHECK(f.why.find("ended before it was up") != std::string::npos);
    CHECK(f.count("exit") == 0);
}

void handshakeDeadline() {
    Fake f;
    ClientRestart r(f.ports());
    CHECK(r.begin(10));
    r.tick(10 + kRestartReadySeconds - 0.01);
    CHECK(r.phase() == RestartPhase::Waiting && f.count("stop") == 0);
    r.tick(10 + kRestartReadySeconds);
    CHECK(r.phase() == RestartPhase::Stopping && f.count("stop") == 1);
    // A new window that will not stop is killed after kRestartStopSeconds, once.
    const double stopped = 10 + kRestartReadySeconds;
    r.tick(stopped + kRestartStopSeconds - 0.01);
    CHECK(f.count("kill") == 0);
    r.tick(stopped + kRestartStopSeconds);
    r.tick(stopped + kRestartStopSeconds + 1);
    CHECK(f.count("kill") == 1 && f.count("reclaim") == 0);
    f.ended = true;
    r.tick(stopped + kRestartStopSeconds + 2);
    CHECK(r.phase() == RestartPhase::Idle && f.count("reclaim") == 1 && f.count("exit") == 0);
    CHECK(f.why.find("not up within") != std::string::npos);
}

void handshakeReclaimRefused() {
    // Another window took the home meanwhile: the old window stays, and says it saves nothing more.
    Fake f;
    f.reclaims = false;
    ClientRestart r(f.ports());
    CHECK(r.begin(0));
    f.signal = RestartSignal::Gone;
    f.ended = true;
    r.tick(1);
    r.tick(2);
    CHECK(r.phase() == RestartPhase::Idle && f.count("exit") == 0 && f.why.find("taken") != std::string::npos);
}

} // namespace

int main() {
    stateFile();
    drafts();
    arguments();
    handshakeUp();
    handshakeSaveFails();
    handshakeSpawnFails();
    handshakeChildEnds();
    handshakeDeadline();
    handshakeReclaimRefused();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("client restart tests passed\n");
    return 0;
}
