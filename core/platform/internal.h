// nexus core, layer 1: what the platform's tests and model walks reach that core's other layers do not.
#pragma once

#include "platform.h"

namespace nexus::core::platform::internal {

// durable_replace's steps, in order (models/CoreDurable.tla names the same ones). On Windows sync_dir flushes the
// directory as on POSIX (FlushFileBuffers on it, opened with backup semantics).
enum Step { open_temp = 1, write_temp = 2, sync_temp = 3, close_temp = 4, rename_temp = 5, sync_dir = 6 };

// Told each step as the code completes it.
using StepSeen = void (*)(int step, void* context);

// durable_replace, stopped right after step `stop_after` as a process that died there would stop: nothing cleaned
// up. 0 runs it whole. A stopped run returns Code::os with "stopped after step N" in `what`. `seen`, when given, is
// called with each step the code completes, in the order it completes them: what the model walk records, so a step
// the code skipped is a step missing from the trace.
Status durable_replace_until(const std::string& path, const void* data, std::size_t size, int stop_after,
                             StepSeen seen = nullptr, void* context = nullptr, bool executable = false);

// The name of the temporary file durable_replace writes for `path`.
std::string temp_path(const std::string& path);
Status open_spare_handle(Handle& out);
Status preallocate_file_until(const std::string& path, std::uint64_t bytes, std::uint64_t fail_after_chunks);

#if !defined(_WIN32)
// A forked child's process group (Process::spawn's fork path), set as v1 sets it (src/server/service_process.cpp):
// the parent alone puts the child in a group of its own while the child waits before exec, then opens the gate. On
// Darwin, a setpgid from each side at once can answer EPERM even when both ask for the same group (measured on
// macOS 27.3 under load: the parent's 1 in 1,400 to 1 in 2,900 spawns, the child's 1 in 4,300; never with one side).
using SetGroup = int (*)(int pid, int pgid);
// The parent's half: 0 once set_group put pid in its own group and the gate has its byte, else the errno that says
// why not, with the gate left shut (so the child ends before exec). The caller has SIGPIPE blocked; an EPIPE (the child
// already gone) leaves no SIGPIPE pending that the write raised.
int group_then_open_gate(int pid, SetGroup set_group, int gate_fd);
// The child's half (async-signal-safe): true once the gate opens, false when it is shut (the parent refused, or is
// gone).
bool wait_for_gate(int gate_fd);
#endif

#if defined(_WIN32)
// The handle handoff (handoff.h, win32.cpp send_handle): how long a staged handle waits for the receiver's ACK before
// the sender withdraws it (60 s unless set), and how many handles this process has staged and not yet closed.
void set_staged_deadline_for_test(int ms);
std::size_t staged_count_for_test();
#endif

}  // namespace nexus::core::platform::internal
