#pragma once

// Row 1.19, part 1 of "remote jobs settled when an AI returns and their output bounded": nexus_ssh's run as a job on
// the fleet machine, ported from v1.0.80 (drivers/rpc/nexus_rpc/broker_tools.py:1227-1491: JOB_SCRIPT_TEMPLATE,
// job_script, OUT_CAP, DRAIN_SECONDS, new_job, JOB, job_call, job_command, job_reply, timed_out_words), with the out
// file cap of v1 605aae250. Model: app/models/SshJob.tla, bound to this code by app/tests/ssh_job_walk.cpp.
//
// A run on a fleet machine is a job there: the command runs detached from the ssh connection, under nohup in a session
// of its own (setsid, or perl's on a Mac), its output and then its exit code written into ~/.nexus-jobs/<job>/ on the
// machine. So a call that ends, whatever ends it (its own timeoutSeconds, a dropped connection, the server stopping),
// never ends the command. The same script waits for the exit file up to the call's seconds and prints one line saying
// what it found, then the end of the output: `nexus-job-exit <job> <code> <bytes>[ capped]`, `nexus-job-running <job>
// <bytes>[ capped]`, `nexus-job-unknown <job>` or `nexus-job-refused <job> <why>`. An exit once reported marks the job
// collected; a job collected more than a day before goes at the next run. A run claims its job id with a file the
// shell makes with O_EXCL (set -C), so one run of an id starts it however many arrive at once.
//
// A job's out file holds at most kOutCap bytes (v1 re-23a887a4, 2026-12-18: three jobs that tailed every
// ~/.nexus-jobs/*/out, their own among them, fed their output back into itself until they filled a 3.6T disk). The
// command writes into a pipe; a capper keeps the first kOutCap bytes (64 KiB more at most: it copies a read at a
// time), marks the job capped and reads the rest away, so the command never meets a closed pipe. The command's exit is
// written when the command ends, not when the pipe closes; a call that finds the exit waits up to kDrainSeconds for the
// capper's out.done.
//
// Nothing here runs a program: these build the remote command line and read what it printed. nexus_ssh's run and wait
// (ssh_github.cpp plan_ssh, finish_ssh) use them.
//
// v1's private-process job (a `secret` handed to the remote command) is not ported: v2's nexus_ssh takes no secret.

#include "app/broker/json.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::broker::ssh_job {

// The most bytes a job's out file keeps (v1 OUT_CAP).
inline constexpr std::uint64_t kOutCap = std::uint64_t{1} << 30;
// How long a call that found the exit waits for the capper to finish writing (v1 DRAIN_SECONDS).
inline constexpr int kDrainSeconds = 5;
// The end of the output a call brings home (the script's `tail -c`; v1 LIMIT).
inline constexpr std::size_t kTailBytes = 131072;
// A run's or wait's seconds when the AI names none (v1 tools.json nexus_ssh timeoutArg default) and how much longer
// the call's ssh may take than they (v1 JOB_SLACK: connecting, and the script's own last look).
inline constexpr std::int64_t kDefaultSeconds = 150;
inline constexpr std::int64_t kSlackSeconds = 60;
// A wait past what sh's arithmetic counts is the same as none (v1 served.FOREVER).
inline constexpr std::int64_t kForever = 2147483647;

// The remote script, with its out file cap (bytes) and its drain wait (seconds) (v1 job_script).
std::string job_script(std::uint64_t cap = kOutCap, int drain_seconds = kDrainSeconds);

// A job id: 16 lower-case hex digits (v1 JOB).
bool valid_job_id(std::string_view id);
// The job id of 8 bytes the caller drew from a secure source (v1 new_job: secrets.token_hex(8)).
std::string job_id_from_bytes(const std::array<std::uint8_t, 8>& bytes);

// One word for the login shell ssh starts, as Python's shlex.quote gives it.
std::string shell_quote(std::string_view word);

// A run's or wait's arguments, checked before anything runs (v1 job_call). `run_job` is the id the call drew for a
// run; a wait names its own job.
struct JobCall {
    std::string verb;  // "run" or "wait"
    std::string job;
    std::int64_t seconds = kDefaultSeconds;
    std::string command;  // a run's
};
bool parse_job_call(const JsonValue& arguments, std::string_view run_job, JobCall& out, std::string& why);

// The remote command line for a job's run or wait (v1 job_command): the script with its arguments, each quoted, for
// the login shell ssh starts. `script` is job_script()'s unless a test gives its own. With `local_base`, the jobs'
// directory is that one, not ~/.nexus-jobs (v1's local_base: the walk and the functional test run it in their own
// directory).
std::string job_command(std::string_view verb, std::string_view job, std::int64_t seconds, std::string_view command,
                        const std::string& script, std::optional<std::string> local_base = std::nullopt);
std::string job_command(std::string_view verb, std::string_view job, std::int64_t seconds,
                        std::string_view command = {});

// What a job's run or wait tells the AI (v1 job_reply), from what the remote script printed and ssh's exit code
// (nothing: the call's own deadline cut it). `said` is the audit word: "running", "timeout", "refused",
// "exit <code>" or "exit killed".
struct JobReply {
    std::string text;
    bool is_error = false;
    std::string said;
    bool completed = false;  // the machine said nexus-job-exit (ssh's own failure says "exit <code>" too, and is not)
};
JobReply job_reply(std::string_view host, std::string_view job, std::int64_t seconds, std::optional<int> code,
                   std::string_view output, bool truncated = false);

// "Wait for it with nexus_ssh action wait, host <host>, job <job> (...). Nothing was stopped." (v1 job_reply).
std::string wait_again_words(std::string_view host, std::string_view job);
// The script said it started `job`, whatever came before (a noisy login shell) or after: it says so before the command runs.
bool said_started(std::string_view output, std::string_view job);
// ssh's own words for a connection that was never logged in, so that nothing was asked of the machine. Only the sure
// ones: "Connection closed by <address>", say, comes before the login and after it.
bool never_logged_in(std::string_view output);

// The line that tells the AI a call ran out of the time it had, and how to ask for more (v1 timed_out_words).
std::string timed_out_words(std::string_view what, std::int64_t seconds);

// The owned-work ledger's words for a job (v1 _ssh_job_what): "nexus_ssh job <job> on <host>: <the command, one
// printable line>", at most 180 characters and bytes.
std::string job_what(std::string_view host, std::string_view job, std::string_view command);

// Bytes as text, each ill-formed UTF-8 sequence one U+FFFD (Python's decode(errors="replace")).
std::string utf8_replace(std::string_view bytes);

}  // namespace nexus::app::broker::ssh_job
