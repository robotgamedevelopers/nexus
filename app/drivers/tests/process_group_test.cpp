// Both halves of a POSIX driver spawn's process-group handshake (process_group.h): which answers of
// setpgid(pid, pid), from the parent or from the child itself, mean the child leads its own group.
// setpgid and getpgid are stand-ins that play a fixed list of answers, so nothing is forked and nothing waits.
#include "process_group.h"

#include <cstdio>
#include <cstdlib>

#if !defined(_WIN32)
#include <cerrno>
#include <vector>

namespace {

using namespace nexus::app::drivers;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

constexpr pid_t kChild = 4242;
constexpr pid_t kParentGroup = 100;

// The errno each setpgid call answers with, in order (0 is success); the last one repeats.
std::vector<int> g_answers;
std::size_t g_set_calls = 0;
pid_t g_group_of = kParentGroup;
int g_group_of_calls = 0;
int g_yields = 0;

int fake_setpgid(pid_t pid, pid_t pgid) {
    CHECK(pid == kChild && pgid == kChild);
    const int answer = g_answers[g_set_calls < g_answers.size() ? g_set_calls : g_answers.size() - 1];
    ++g_set_calls;
    if (answer == 0) return 0;
    errno = answer;
    return -1;
}

pid_t fake_getpgid(pid_t pid) {
    CHECK(pid == kChild);
    ++g_group_of_calls;
    return g_group_of;
}

void fake_yield() {
    ++g_yields;
}

int run(std::vector<int> answers, pid_t group_of = kParentGroup, BetweenAsksFn between = nullptr) {
    g_answers = std::move(answers);
    g_set_calls = 0;
    g_group_of = group_of;
    g_group_of_calls = 0;
    g_yields = 0;
    return establish_child_group(kChild, fake_setpgid, fake_getpgid, between);
}

void test_parent_sets_the_group() {
    CHECK(run({0}) == 0);
    CHECK(g_set_calls == 1 && g_group_of_calls == 0);
}

void test_interrupted_call_is_asked_again() {
    CHECK(run({EINTR, EINTR, 0}) == 0);
    CHECK(g_set_calls == 3);
}

// The child won the race: it set its own group, then exec'd (EACCES) or also exited (ESRCH).
void test_child_already_grouped_before_exec_or_exit() {
    CHECK(run({EACCES}) == 0);
    CHECK(g_set_calls == 1);
    CHECK(run({ESRCH}) == 0);
    CHECK(g_set_calls == 1);
}

// macOS: EPERM while the other side's setpgid is in the kernel. The flakes in app_engine_bridge_test were
// this answer taken as final: by the parent ("POSIX driver did not establish its process group"), and by the
// child, which exited 126 before exec, so the first prompt met a closed stdin (EPIPE).
void test_passing_eperm_is_asked_again() {
    CHECK(run({EPERM, 0}) == 0);
    CHECK(g_set_calls == 2 && g_group_of_calls == 1);
    CHECK(run({EPERM, EPERM, EACCES}) == 0);
    CHECK(g_set_calls == 3);
}

// EPERM after the child already leads its own group: it is grouped, so nothing is asked again.
void test_eperm_with_child_leading_its_group() {
    CHECK(run({EPERM}, kChild) == 0);
    CHECK(g_set_calls == 1 && g_group_of_calls == 1);
}

// An EPERM that stays while the child is not its group's leader is a real refusal, given after a bounded
// number of asks: the spawn fails and does not spin.
void test_lasting_eperm_is_refused_after_the_bound() {
    CHECK(run({EPERM}) == EPERM);
    CHECK(g_set_calls == static_cast<std::size_t>(kChildGroupEpermAsks));
    CHECK(g_group_of_calls == kChildGroupEpermAsks);
}

// The parent yields between EPERM asks (and only then); the child, passing none, never does.
void test_parent_yields_between_eperm_asks() {
    CHECK(run({EPERM, EPERM, 0}, kParentGroup, fake_yield) == 0);
    CHECK(g_set_calls == 3 && g_yields == 2);
    CHECK(run({EINTR, 0}, kParentGroup, fake_yield) == 0);
    CHECK(g_yields == 0);
    CHECK(run({EPERM}, kParentGroup, fake_yield) == EPERM);
    CHECK(g_yields == kChildGroupEpermAsks - 1);
    CHECK(run({EPERM, 0}) == 0);
    CHECK(g_yields == 0);
}

void test_other_errors_are_refused_at_once() {
    CHECK(run({EINVAL}) == EINVAL);
    CHECK(g_set_calls == 1 && g_group_of_calls == 0);
}

// A driver's exit is collected only after its group was killed. Catches one that exits between the look and the wait
// being collected with no signal sent, so that what it left in its group runs on.
void test_exit_collected_only_after_the_group_is_killed() {
    std::vector<char> did;
    const auto step = [&](ChildLook seen, bool collects) {
        did.clear();
        return collect_exited_leader([&] { did.push_back('l'); return seen; }, [&] { did.push_back('k'); },
                                     [&] { did.push_back('c'); return collects; });
    };
    CHECK(!step(ChildLook::Running, true) && did == std::vector<char>{'l'});  // it could be collected by now: not yet
    CHECK(step(ChildLook::Exited, true) && did == (std::vector<char>{'l', 'k', 'c'}));
    CHECK(!step(ChildLook::Exited, false) && did == (std::vector<char>{'l', 'k', 'c'}));
    CHECK(step(ChildLook::NotOurs, false) && did == std::vector<char>{'l'});  // no signal to a number not held
}

} // namespace

int main() {
    test_exit_collected_only_after_the_group_is_killed();
    test_parent_sets_the_group();
    test_interrupted_call_is_asked_again();
    test_child_already_grouped_before_exec_or_exit();
    test_passing_eperm_is_asked_again();
    test_eperm_with_child_leading_its_group();
    test_lasting_eperm_is_refused_after_the_bound();
    test_parent_yields_between_eperm_asks();
    test_other_errors_are_refused_at_once();
    std::printf("app_drivers_process_group: %d checks passed\n", g_checks);
    return 0;
}
#else
int main() {
    std::printf("app_drivers_process_group: POSIX only\n");
    return 0;
}
#endif
