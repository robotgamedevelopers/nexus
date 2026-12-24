// The admin AI's two shell guards, judged off the engine's loop (swap row t-sp-admin-guards, part 2).
//
// Each PreToolUse call the admin's Claude asks (app/drivers/hook_calls.h) becomes one job of the async job
// coordinator (async_jobs.h): the job reads what the guards need (the process table, natively; the allow list file;
// where a key path lands) and judges the call (app/guards/judge.h) on a worker thread. Its answer comes back on the
// loop, where the words are made (scripts/policy/admin_guards.star) and the driver is answered
// (DriverSessionManager::answer_hook_call). Nothing here runs a program, waits or sleeps on the loop.
//
// A call that cannot be judged is refused, never let through, as v1's hook refused it: no coordinator, a refused
// submit, a stopped AI, a cancelled job, a worker's failure, or a judgement past its deadline. The deadline is the
// hook's answer arriving inside the time Claude waits on a hook (kGuardHookTimeoutSeconds), as v1's ps had its 5 s.
#pragma once

#include "app/drivers/hook_calls.h"
#include "app/engine/async_jobs.h"
#include "app/guards/judge.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

// The coordinator's connection the guards' jobs run on: their own, never a client's, so no client's going drops one.
inline constexpr std::uint64_t kAdminGuardConnection = 0xA6A6'0000'0000'0001ULL;
// The words' module in the engine's live Starlark tree.
inline constexpr const char* kAdminGuardWordsModule = "scripts/policy/admin_guards.star";
// How long a judgement may take before the call is refused as unchecked.
inline constexpr std::uint64_t kAdminGuardDeadlineMs = 20'000;
static_assert(kAdminGuardDeadlineMs < drivers::kGuardHookTimeoutSeconds * 1000ULL,
              "nexus refuses an unjudged call itself before Claude's hook timeout blocks it");

struct AdminGuardEnv {
    std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs;
    std::function<std::uint64_t()> now_ms;
    std::uint64_t deadline_ms = kAdminGuardDeadlineMs;

    // What the judgement reads, called on the worker.
    std::string home;
    std::int64_t server_pid = 0;
    std::function<bool(std::vector<guards::ProcRow>&, std::string&)> table;
    std::function<bool(std::optional<std::string>&, std::string&)> allow_text;
    guards::RealPath realpath;
    std::string allow_file_shown;  // the allow list's file as the words name it

    // On the loop: a function of scripts/policy/admin_guards.star with its JSON arguments, answering its JSON result
    // (nothing when Starlark could not answer), and the answer to the driver.
    std::function<std::optional<std::string>(const std::string& fn, const std::string& args_json)> words;
    std::function<void(const drivers::GuardCall&, const std::optional<std::string>& deny_reason)> answer;
};

// The judge the driver manager hands each new call to (DriverSessionManager::set_guard_judge).
drivers::GuardJudge make_admin_guard_judge(AdminGuardEnv env);

// The deny reason for a judgement, in its words; nothing for a call that goes. When Starlark cannot answer, the
// reason is the judgement's kind alone (never the processes it read), so the call is still refused.
std::optional<std::string> admin_guard_deny_reason(const guards::Judgement& j, const AdminGuardEnv& env);

// The real reads: the allow list file (nothing when there is none), and where a path lands on disk.
bool read_allow_text(const std::string& path, std::optional<std::string>& out, std::string& why);
guards::RealPath os_realpath();

// The env of a running server: its state directory holds the allow list (ssh-identities.json, as v1's
// ~/.nexus/server holds it); home is the person's (the admin runs as them).
AdminGuardEnv server_admin_guard_env(const std::string& state_dir,
                                     std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs,
                                     std::function<std::uint64_t()> now_ms,
                                     std::function<std::optional<std::string>(const std::string&, const std::string&)> words,
                                     std::function<void(const drivers::GuardCall&, const std::optional<std::string>&)> answer);

}  // namespace nexus::app::engine
