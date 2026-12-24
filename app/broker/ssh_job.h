// nexus_ssh run and wait as jobs on the fleet machine (row 1.12 part 6, t-sp-ssh-github), as v1.0.80 does them
// (drivers/rpc/nexus_rpc/broker_tools.py JOB_SCRIPT_TEMPLATE, job_call, job_command, job_reply, _ssh_job_what; the
// remote script's states are v1's models/SshJob.tla). A run starts its command detached on the machine, under nohup in
// a session of its own, its output and exit written into ~/.nexus-jobs/<job>/ there, so a call that ends never ends
// the command; run and wait then wait up to the call's seconds and say what they found. Nothing here runs a program.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace nexus::app::broker {

// v1 JOB_SCRIPT: JOB_SCRIPT_TEMPLATE with OUT_CAP 1 GiB and DRAIN_SECONDS 5, byte for byte.
extern const char* const kSshJobScript;

// Python shlex.quote: the word as one word for a POSIX shell.
std::string shell_quote(std::string_view word);

// v1 new_job: 16 hex digits from the system's random source.
std::string new_ssh_job_id();
// v1 JOB: [0-9a-f]{16}.
bool valid_ssh_job_id(std::string_view job);

// v1 job_command (no private process): `sh -c JOB_SCRIPT nexus-job <verb> <job> <seconds> [command]`, each word
// shell-quoted, for the login shell ssh starts. `seconds` past FOREVER is FOREVER.
std::string ssh_job_command(std::string_view verb, std::string_view job, std::int64_t seconds,
                            std::string_view command = {});

// What a job's run or wait tells the AI (v1 job_reply), from what the remote script printed and ssh's exit
// (`cut`: the call's own deadline ended ssh). `state` is v1's log word's first part: exit, running, unknown, refused,
// timeout or ssh (ssh's own failure, before the script ran).
struct SshJobReply {
    bool is_error = false;
    std::string text;
    std::string state;
    bool completed = false;  // the machine said nexus-job-exit
};
SshJobReply ssh_job_reply(std::string_view host, std::string_view job, std::int64_t seconds, bool cut, int code,
                          std::string_view output);

// v1 _ssh_job_what: "nexus_ssh job <job> on <host>: <the command, one printable line>", at most 180 characters.
std::string ssh_job_what(std::string_view host, std::string_view job, std::string_view command);

// The phrase a reply holds while the job may still run (v1 _record_ssh_ledger declares on it).
std::string ssh_job_wait_again(std::string_view host, std::string_view job);

}  // namespace nexus::app::broker
