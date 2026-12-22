// Unit tests of a forked child's process group (core/platform, internal.h): the parent alone sets it while the child
// waits at a gate before exec, as v1 does (src/server/service_process.cpp), because on Darwin a setpgid from each side
// at once can answer EPERM. setpgid is a stand-in that plays a fixed list of answers; the gate is a pipe in this one
// process. Nothing forks and nothing waits. A real child's group: process_test (phase own_group).
#include "check.h"

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#include <vector>

#include "platform/internal.h"

using namespace nexus::core::platform;

namespace {

constexpr int kChild = 4242;

std::vector<int> g_answers;  // the errno each set_group call answers with, in order (0 is success); the last repeats
std::size_t g_calls = 0;

int fake_set_group(int pid, int pgid) {
    CHECK(pid == kChild && pgid == kChild);
    const int answer = g_answers[g_calls < g_answers.size() ? g_calls : g_answers.size() - 1];
    ++g_calls;
    if (answer == 0) return 0;
    errno = answer;
    return -1;
}

struct Gate {
    int fds[2] = {-1, -1};
    Gate() { CHECK(::pipe(fds) == 0); }
    ~Gate() {
        if (fds[0] >= 0) ::close(fds[0]);
        if (fds[1] >= 0) ::close(fds[1]);
    }
    void shut() {
        ::close(fds[1]);
        fds[1] = -1;
    }
};

int run(std::vector<int> answers, Gate& gate) {
    g_answers = std::move(answers);
    g_calls = 0;
    return internal::group_then_open_gate(kChild, fake_set_group, gate.fds[1]);
}

// The group is set: the gate opens, and the child waiting there goes on to exec.
void opens_after_the_group() {
    Gate gate;
    CHECK(run({0}, gate) == 0);
    CHECK(g_calls == 1);
    gate.shut();
    CHECK(internal::wait_for_gate(gate.fds[0]));
}

void interrupted_call_is_asked_again() {
    Gate gate;
    CHECK(run({EINTR, EINTR, 0}, gate) == 0);
    CHECK(g_calls == 3);
    gate.shut();
    CHECK(internal::wait_for_gate(gate.fds[0]));
}

// A refusal is the spawn's answer: the gate stays shut, so the child ends before exec rather than run outside a group
// of its own.
void refusal_keeps_the_gate_shut() {
    for (int err : {EPERM, EACCES, ESRCH, EINVAL}) {
        Gate gate;
        CHECK(run({err}, gate) == err);
        CHECK(g_calls == 1);
        gate.shut();
        CHECK(!internal::wait_for_gate(gate.fds[0]));
    }
}

// The child goes on only for the gate's own byte; a parent gone (the gate shut with nothing in it) ends it.
void child_goes_only_on_the_byte() {
    Gate gone;
    gone.shut();
    CHECK(!internal::wait_for_gate(gone.fds[0]));
    Gate other;
    const char wrong = 'X';
    CHECK(::write(other.fds[1], &wrong, 1) == 1);
    other.shut();
    CHECK(!internal::wait_for_gate(other.fds[0]));
}

bool sigpipe_pending() {
    sigset_t pending;
    sigemptyset(&pending);
    CHECK(::sigpending(&pending) == 0);
    return sigismember(&pending, SIGPIPE) == 1;
}

// The child was killed before it read: the gate has no reader. The write's EPIPE is the answer, and the SIGPIPE it
// raised (SIGPIPE is blocked, as in spawn) is not left pending to kill the process when the mask is put back. A
// SIGPIPE that was already pending before is not this write's, and stays.
void a_gone_child_leaves_no_sigpipe() {
    sigset_t pipe_only, before;
    sigemptyset(&pipe_only);
    sigaddset(&pipe_only, SIGPIPE);
    CHECK(::pthread_sigmask(SIG_BLOCK, &pipe_only, &before) == 0);
    CHECK(!sigpipe_pending());
    {
        Gate gate;
        ::close(gate.fds[0]);
        gate.fds[0] = -1;
        CHECK(run({0}, gate) == EPIPE);
        CHECK(!sigpipe_pending());
    }
    {
        CHECK(::pthread_kill(::pthread_self(), SIGPIPE) == 0);
        CHECK(sigpipe_pending());
        Gate gate;
        ::close(gate.fds[0]);
        gate.fds[0] = -1;
        CHECK(run({0}, gate) == EPIPE);
        CHECK(sigpipe_pending());  // the earlier one is still there; take it before the mask goes back
        int taken = 0;
        CHECK(::sigwait(&pipe_only, &taken) == 0 && taken == SIGPIPE);
        CHECK(!sigpipe_pending());
    }
    CHECK(::pthread_sigmask(SIG_SETMASK, &before, nullptr) == 0);
}

}  // namespace

int main() {
    opens_after_the_group();
    interrupted_call_is_asked_again();
    refusal_keeps_the_gate_shut();
    child_goes_only_on_the_byte();
    a_gone_child_leaves_no_sigpipe();
    return check::finish("core_process_group_test");
}
#else
int main() {
    CHECK(true);  // Windows starts a child in a job object, not a process group.
    return check::finish("core_process_group_test");
}
#endif
