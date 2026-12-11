#pragma once

// The objects behind nexus_host.h's opaque handles. Internal: the C ABI in api.cpp is the only way in.

#include "nexus_host.h"

#include "mcp_core.h"
#include "mcp_listener.h"
#include "outbox.h"
#include "proc_tree.h"
#include "secret.h"

#include "adapters.h"
#include "game_launch.h"
#include "process.h"

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::embed {

inline constexpr std::size_t kMaxEventsPerSession = 1024;

struct Grant {
    SecretBytes secret;
    nxe_grant_info info{};
};

// The C++ form of the launch hook, so tests can wrap without the C structs. Given the unwrapped spec, it replaces
// argv, env and cwd with the walled spawn, or refuses.
using LaunchWrap = std::function<nxe_status(const app::drivers::HarnessLaunchSpec& in, const nxe_launch& c_in,
                                            app::drivers::HarnessLaunchSpec& out)>;

} // namespace nexus::embed

struct nxe_runtime {
    nxe_role role = NXE_ROLE_SERVER;
    std::string state_dir;
    std::string harness_dir;
    nxe_log_fn log_fn = nullptr;
    void* log_user = nullptr;
    nxe_launch_wrap_fn wrap = nullptr;
    void* wrap_user = nullptr;
    std::uint32_t flags = 0;

    std::mutex mu;
    std::map<std::pair<int, std::string>, nexus::embed::Grant> grants;
    std::set<std::string> bearers;
    nexus::embed::Redactor redactor;
    std::string last_error;
    std::set<nxe_session*> sessions;

    void rebuild_redactor(); // under mu
    void log(nxe_log_level level, const std::string& text);
    std::string redact(const std::string& text);
};

struct nxe_session {
    enum class State { Created, Started, Stopped };

    nxe_runtime* rt = nullptr;
    std::string name;
    nxe_harness harness = NXE_HARNESS_NONE;
    std::string account, model, effort, system_prompt, opening_prompt;
    std::uint32_t start_timeout_ms = 60000;
    std::vector<nexus::embed::ToolEntry> tools;

    std::unique_ptr<nexus::embed::Outbox> outbox;
    std::unique_ptr<nexus::embed::McpCore> core;
    nexus::embed::McpListener listener;
    std::string bearer;
    std::string dir;
    State state = State::Created;

    std::mutex ev_mu;
    std::deque<nxe_event> events;
    std::uint64_t events_dropped = 0;

    std::mutex send_mu;
    std::deque<std::string> sends;

    std::mutex err_mu;
    std::string last_error;

    std::unique_ptr<nexus::app::drivers::ProcessHost> host;
    nexus::embed::TreeProcessHost* tree = nullptr; // host, as the tree that finds every process of the session
    std::unique_ptr<nexus::app::drivers::ProcessHandle> proc;
    std::unique_ptr<nexus::app::drivers::HarnessAdapter> adapter;
    std::vector<std::string> pending_lines;
    std::thread cli;
    std::atomic<bool> stop_flag{false};
    std::uint64_t next_req = 10;
    std::uint64_t turn = 0;
    bool turn_open = false;

    // Test seam: when set, replaces the runtime's C hook (tests/embed_functional.cpp).
    nexus::embed::LaunchWrap test_wrap;

    void push_event(nxe_event_kind kind, nxe_status status, const std::string& text, std::uint64_t in_tok = 0,
                    std::uint64_t out_tok = 0);
    nxe_status fail(nxe_status st, const std::string& why); // records last_error, logs, returns st
};

namespace nexus::embed {

nxe_status session_start(nxe_session* s);
nxe_status session_stop(nxe_session* s);
const char* harness_binary_name(nxe_harness h);

} // namespace nexus::embed
