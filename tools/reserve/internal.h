#pragma once

#include "reserve.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::reserve {

std::string json_quote(std::string_view text);

// Fd-relative directory tree removal that refuses to follow symlinks (including at the root).
void remove_tree(const std::string& path);

CallStatus operate(const std::string& dir, const std::string& owner, Request req, std::string* json, Reply* reply,
                   const std::vector<std::string>& principal, const CallOptions* opt);

struct JobLoopHooks {
    std::function<std::int64_t()> now_ms;
    std::function<void(int ms)> sleep_ms;
    std::function<CallStatus(Request req, Reply* reply)> operate;
    std::function<bool()> stop_requested;
    std::function<CallStatus()> spawn;
    std::function<void(bool& eof)> drain_output;
    std::function<void(int& status, bool& reaped, std::string& err_msg)> wait_child_nohang;
    std::function<void()> kill_child;
    std::function<void()> wait_child_blocking;
    std::function<int(int wait_ms, short& revents)> poll_output;
    std::function<void()> cleanup;
    std::function<bool()> helper_crashed;
    std::function<void()> on_enter_drain;
    std::function<void(const std::string& reason)> on_abort;
    bool faulty_unbounded_drain = false;
};

struct JobLoopResult {
    CallStatus status;
    int exit_code = -1;
    bool finished = false;
};

JobLoopResult run_project_loop(const Request& req, int seconds, int wait, const JobLoopHooks& hooks);

CallStatus run_project(const std::string& dir, const std::string& owner, const std::string& project, const Request& req,
                       std::string& out, const CallOptions* opt);

int watch_process(int ppid, int pgid, const std::string& scratch = {});

}  // namespace nexus::reserve
