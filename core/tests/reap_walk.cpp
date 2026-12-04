// Process's walk for CoreReapTrace.tla: copies of this program in three slots (each reads its input until it closes,
// then exits with 10 + its slot), spawned, their input closed, polled, waited on, their groups killed, a kill asked
// for after the reap (refused), and dropped, in a seeded walk. --faulty-killreaped records a kill after the reap as
// done (an implementation that does not refuse it), which the check must reject.
#include "children.h"
#include "walk.h"

using namespace nexus::core::platform;

namespace {

struct Slot {
    Process process;
    Handle input;
    std::string state = "none";
    bool ended = false;
    bool killed = false;
    int lives = 0;
};

}  // namespace

int main(int argc, char** argv) {
    int child = children::run(argc, argv);
    if (child >= 0) return child;
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool faulty = args.faulty == "killreaped";
    if (!args.faulty.empty() && !faulty) return 2;
    std::string self;
    if (!self_path(self).ok()) return 1;

    walk::Random random(args.seed);
    Slot slots[3];
    std::vector<std::string> records;
    auto emit = [&](const std::string& op, int c, const std::string& status = "none") {
        records.push_back("[op |-> \"" + op + "\", c |-> " + std::to_string(c) + ", status |-> \"" + status +
                          "\", state |-> <<\"" + slots[0].state + "\", \"" + slots[1].state + "\", \"" +
                          slots[2].state + "\">>]");
    };
    auto fail = [](const char* what, const Status& s) {
        std::fprintf(stderr, "%s: %s\n", what, s.what.c_str());
        return 1;
    };
    emit("start", 0);
    int max_lives = 0;
    bool faulted = false;
    while (static_cast<int>(records.size()) - 1 < args.steps || (faulty && !faulted)) {
        int c = static_cast<int>(random.below(3));
        Slot& s = slots[c];
        unsigned choice = random.below(6);
        if (s.state != "running") {
            if (choice < 3 || s.state == "dropped" || s.state == "none") {
                Handle in_child;
                Status st = local_pair(s.input, in_child);
                if (!st.ok()) return fail("local_pair", st);
                SpawnOptions options;
                options.argv = {self, "child", "wait-exit", std::to_string(10 + c)};
                options.handles = {{0, in_child.get()}};
                st = Process::spawn(options, s.process);
                if (!st.ok()) return fail("spawn", st);
                s.state = "running";
                s.ended = s.killed = false;
                max_lives = std::max(max_lives, ++s.lives);
                emit("spawn", c + 1);
            } else if (choice < 5) {
                Status st = s.process.kill_group();
                if (st.code != Code::closed) return fail("kill after the reap was not refused", st);
                emit(faulty ? "kill" : "refused", c + 1);
                faulted = faulted || faulty;
            } else {
                s.process = Process();
                s.input.reset();
                s.state = "dropped";
                emit("drop", c + 1);
            }
            continue;
        }
        ExitStatus status;
        if (choice == 0 && !s.ended) {
            s.input.reset();
            s.ended = true;
            emit("end", c + 1);
        } else if (choice == 1) {
            Status st = s.process.kill_group();
            if (!st.ok()) return fail("kill_group", st);
            s.killed = true;
            emit("kill", c + 1);
        } else if (choice == 2) {
            bool ended = false;
            Status st = s.process.poll(ended, status);
            if (!st.ok()) return fail("poll", st);
            if (!ended) {
                emit("running", c + 1);
            } else {
                s.state = "reaped";
                emit("reap", c + 1, status.signaled ? "killed" : "exit");
            }
        } else if (choice == 3 && (s.ended || s.killed)) {
            Status st = s.process.wait(status);
            if (!st.ok()) return fail("wait", st);
            if (!status.signaled && status.code != 10 + c) return fail("exit code", Status{Code::os, 0, "wrong exit code"});
            s.state = "reaped";
            emit("reap", c + 1, status.signaled ? "killed" : "exit");
        } else if (choice == 4) {
            s.process = Process();
            s.input.reset();
            s.state = "dropped";
            emit("drop", c + 1);
        }
    }
    for (Slot& s : slots) {
        s.input.reset();
        s.process = Process();
    }
    return walk::write(args.out, "CoreReapTraceData", records, "TraceMaxLives == " + std::to_string(max_lives + 1) + "\n")
               ? 0
               : 1;
}
