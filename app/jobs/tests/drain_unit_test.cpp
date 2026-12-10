// Unit tests of the job output drain (app/jobs/runner.cpp): which lent channels the engine reads, by name, and the
// drain loop's bounds. No descriptors, no processes, no sockets, no clock: the channels are names and the reads are
// a scripted fake, so each case is the same on every run.
//
// The bug these pin (PR #1270 review): on Linux a walled job lends four handles, stdin, stdout, stderr and the wall
// plan memfd, whose open file description the walled child shares. A drain that picks channels by position read the
// plan (the child then found EOF and exited 126) and logged it; the final-drain probe indexed past its own open[].
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "check.h"
#include "jobs/jobs.h"

using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

// A scripted lent handle: the bytes it still holds, and what it says once they are gone (EOF, or busy for a pipe a
// grandchild keeps open). Every read is recorded, so a case can say which indices were never touched.
struct FakeChannel {
    std::string bytes;
    bool busy_when_empty = false;
};

struct FakeLent {
    std::vector<FakeChannel> channels;
    std::vector<std::size_t> reads;  // the index of every read, in order
    std::map<std::size_t, std::string> sunk;  // stream -> bytes kept

    DrainRead reader() {
        return [this](std::size_t index, char* buf, std::size_t cap, std::size_t& got) -> Status {
            reads.push_back(index);
            got = 0;
            if (index >= channels.size()) return Status{Code::closed, 0, "no such channel"};
            FakeChannel& ch = channels[index];
            if (ch.bytes.empty()) {
                return ch.busy_when_empty ? Status{Code::busy, 0, "nothing ready"} : Status{};
            }
            got = std::min(cap, ch.bytes.size());
            ch.bytes.copy(buf, got);
            ch.bytes.erase(0, got);
            return Status{};
        };
    }
    DrainSink sink() {
        return [this](std::size_t stream, const char* b, std::size_t n) { sunk[stream].append(b, n); };
    }
    bool read_index(std::size_t index) const {
        for (std::size_t r : reads) {
            if (r == index) return true;
        }
        return false;
    }
};

const std::vector<std::string> kLinuxWalled = {"stdin", "stdout", "stderr", "wall-plan"};
const std::string kPlan = "NXWALL1\nR\t/home/emma/project\nF\t8\n";

void outputs_are_chosen_by_name() {
    phase("outputs are chosen by channel name, never by position");
    {
        const auto outs = output_channels(kLinuxWalled);
        CHECK(outs.size() == 2);
        CHECK(outs.size() == 2 && outs[0].index == 1 && outs[0].stream == 1);
        CHECK(outs.size() == 2 && outs[1].index == 2 && outs[1].stream == 2);
    }
    {
        // A plan that is not at index 3 is still never an output.
        const auto outs = output_channels({"stdin", "wall-plan", "stdout", "stderr"});
        CHECK(outs.size() == 2 && outs[0].index == 2 && outs[0].stream == 1 && outs[1].index == 3 &&
              outs[1].stream == 2);
    }
    {
        // A future extra channel (a dial fd) is neither drained nor stops stdout/stderr being drained.
        const auto outs = output_channels({"stdin", "stdout", "stderr", "dial", "wall-plan"});
        CHECK(outs.size() == 2 && outs[0].index == 1 && outs[1].index == 2);
    }
    {
        // An unwalled or macOS job: three channels, both outputs.
        const auto outs = output_channels({"stdin", "stdout", "stderr"});
        CHECK(outs.size() == 2);
    }
    {
        // Names missing (nothing named): nothing is drained rather than guessing by position.
        CHECK(output_channels({"", "", "", ""}).empty());
        CHECK(output_channels({}).empty());
    }
    CHECK(!engine_keeps_channel(kWallPlanChannel));
    CHECK(!engine_keeps_channel("wall-plan"));
    CHECK(engine_keeps_channel(kStdinChannel));
    CHECK(engine_keeps_channel(kStdoutChannel));
    CHECK(engine_keeps_channel(kStderrChannel));
    CHECK(engine_keeps_channel("dial"));
}

void plan_channel_is_never_read() {
    phase("a running drain and a final drain never read the wall plan");
    FakeLent lent;
    lent.channels = {{"", false}, {"out-1\n", false}, {"err-1\n", false}, {kPlan, false}};
    const auto outs = output_channels(kLinuxWalled);
    std::size_t drained = 0;
    DrainBudget running;
    running.max_bytes = 1024;
    running.call_limit = 64;
    CHECK(!drain_outputs(outs, false, running, drained, lent.reader(), lent.sink()));
    DrainBudget final_budget;
    final_budget.max_bytes = 1024;
    final_budget.call_limit = 1024;
    CHECK(!drain_outputs(outs, true, final_budget, drained, lent.reader(), lent.sink()));
    CHECK(!lent.read_index(0));
    CHECK(!lent.read_index(3));
    CHECK(lent.channels[3].bytes == kPlan);  // the child's plan is whole
    CHECK(lent.sunk[1] == "out-1\n");
    CHECK(lent.sunk[2] == "err-1\n");
    CHECK(lent.sunk.count(3) == 0);  // the plan never reaches the log
    CHECK(drained == 12);
}

void final_drain_probe_stays_in_bounds() {
    phase("the final-drain probe visits only the outputs, with four lent handles");
    // stdout stays open with nothing ready (a grandchild holds the pipe), stderr reaches EOF, and the plan holds
    // bytes: the probe must find stdout busy and mark the log truncated, and must not look at index 3.
    FakeLent lent;
    lent.channels = {{"", false}, {"tail", true}, {"", false}, {kPlan, false}};
    const auto outs = output_channels(kLinuxWalled);
    std::size_t drained = 0;
    DrainBudget b;
    b.max_bytes = 1024;
    b.call_limit = 1024;
    CHECK(drain_outputs(outs, true, b, drained, lent.reader(), lent.sink()));
    CHECK(!lent.read_index(3));
    for (std::size_t r : lent.reads) CHECK(r == 1 || r == 2);
    CHECK(lent.channels[3].bytes == kPlan);
    CHECK(lent.sunk[1] == "tail");

    // Every output at EOF: no truncation, and the probe reads nothing at all.
    FakeLent quiet;
    quiet.channels = {{"", false}, {"", false}, {"", false}, {kPlan, false}};
    std::size_t d2 = 0;
    CHECK(!drain_outputs(outs, true, b, d2, quiet.reader(), quiet.sink()));
    CHECK(quiet.reads.size() == 2);
    CHECK(!quiet.read_index(3));

    // A plan at index 4 behind a dial channel is never read either.
    FakeLent dial;
    dial.channels = {{"", false}, {"o", true}, {"e", true}, {"dial-bytes", false}, {kPlan, false}};
    std::size_t d3 = 0;
    CHECK(drain_outputs(output_channels({"stdin", "stdout", "stderr", "dial", "wall-plan"}), true, b, d3,
                        dial.reader(), dial.sink()));
    CHECK(!dial.read_index(3) && !dial.read_index(4));
    CHECK(dial.channels[3].bytes == "dial-bytes" && dial.channels[4].bytes == kPlan);
}

void caps_and_truncation() {
    phase("max_bytes keeps the log bounded and says it was truncated");
    FakeLent lent;
    lent.channels = {{"", false}, {std::string(10000, 'A'), false}, {std::string(10000, 'B'), false}, {kPlan, false}};
    const auto outs = output_channels(kLinuxWalled);
    std::size_t drained = 0;
    DrainBudget b;
    b.max_bytes = 6000;
    b.call_limit = 6000;
    CHECK(drain_outputs(outs, true, b, drained, lent.reader(), lent.sink()));
    CHECK(drained == 6000);
    CHECK(lent.sunk[1].size() + lent.sunk[2].size() == 6000);
    CHECK(!lent.read_index(3));

    // A running drain stops at call_limit and leaves the rest for the next poll, without truncating.
    FakeLent slow;
    slow.channels = {{"", false}, {std::string(9000, 'C'), false}, {"", true}, {kPlan, false}};
    std::size_t d2 = 0;
    DrainBudget r;
    r.max_bytes = 1u << 20;
    r.call_limit = 4096;
    CHECK(!drain_outputs(outs, false, r, d2, slow.reader(), slow.sink()));
    CHECK(d2 == 4096 && slow.channels[1].bytes.size() == 9000 - 4096);
    CHECK(!drain_outputs(outs, false, r, d2, slow.reader(), slow.sink()));
    CHECK(d2 == 8192);
    CHECK(!slow.read_index(3));
}

}  // namespace

int main() {
    outputs_are_chosen_by_name();
    plan_channel_is_never_read();
    final_drain_probe_stays_in_bounds();
    caps_and_truncation();
    return check::finish("app_jobs_drain_unit_test");
}
