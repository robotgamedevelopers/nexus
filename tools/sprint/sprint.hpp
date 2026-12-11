// nexus-sprint core: request validation, path confinement, services.json launcher,
// mcp-call dispatch, rehook, and bounded POSIX process execution.
#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "shape.hpp"

namespace nexus::sprint_tool {

constexpr int kDeadlineSec = 600;
constexpr int kRehookDeadlineSec = 90;
constexpr int kWaitDelayMs = 5000;
constexpr std::size_t kMaxOutput = 64u << 20;
constexpr std::size_t kMaxRequest = 1u << 20;

using SteadyTimePoint = std::chrono::steady_clock::time_point;

extern const char* const kNarrowing;
extern const char* const kStarted;

struct Request {
    std::string verb;
    std::vector<std::string> args;
    std::optional<std::string> stdin_data;
    bool full = false;

    bool check(std::string& err) const;
};

struct Caller {
    std::string name;
    std::string project;
    bool admin = false;
};

struct Launcher {
    std::vector<std::string> prefix;
    std::string sprint;
    std::vector<std::string> env;
    std::string dir;

    std::vector<std::string> argv(const std::string& ai, const std::string& verb,
                                  const std::vector<std::string>& args) const;
    bool without_db_credentials(const std::vector<std::string>& argv, const std::vector<std::string>& env,
                                std::vector<std::string>& argv_out, std::vector<std::string>& env_out,
                                std::string& err) const;
};

struct RunSpec {
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::string dir;
    std::string stdin_data;
    int deadline_sec = kDeadlineSec;
    std::optional<SteadyTimePoint> deadline;
    int wait_delay_ms = kWaitDelayMs;
};

using Runner = std::function<bool(const RunSpec&, Result&, std::string& err)>;
using LogSink = std::function<void(const std::string&)>;
using HostnameFn = std::function<bool(std::string& out)>;
using UserHomeFn = std::function<bool(std::string& out)>;

void set_host_seams_for_test(HostnameFn host_fn, UserHomeFn home_fn);
void reset_host_seams_for_test();

bool is_valid_verb(const std::string& v);
bool is_valid_ai_name(const std::string& name);
bool is_work_board(const std::string& verb);

std::string cap_output(const std::string& out, std::size_t total_bytes = 0);
void without_started(const std::string& out, std::string& rest, std::string& line);
std::string first_line(const std::string& out);
std::vector<std::string> dedup_env(const std::vector<std::string>& env);
std::vector<std::string> acting_env(const Launcher& l, const std::string& ai);

bool parse_context(const std::vector<std::string>& args, Caller& caller_out,
                   std::string& services_out, std::string& err);
bool confine(const Caller& c, const std::string& verb, const std::vector<std::string>& args,
             std::vector<std::string>& out, std::string& err);
bool sprint_launcher(const std::string& data, Launcher& out, std::string& err);

std::string hook_in(const std::string& output, const std::string& ai);
std::string hook_fix(const std::string& verb, const std::string& role);

bool call_sprint(const Caller& c, const std::string& request_json, const Launcher& l,
                 const Runner& run, Result& out, std::string& err);
bool rehook_sprint(const std::string& ai, const Launcher& l, const Runner& run,
                   Result& out, std::string& err);

bool read_services(const std::string& path, std::string& data_out, std::string& err);
bool exec_run(const RunSpec& spec, Result& out, std::string& err, const LogSink& started_log = nullptr);

}  // namespace nexus::sprint_tool
