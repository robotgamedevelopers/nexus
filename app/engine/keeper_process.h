// The process that keeps the application's server (server_keeper.h has its rules): `Nexus.app --app-keeper`. It is nobody's
// child: the program with the window has it started by a process that ends at once (let_go_keeper), so no end of that
// program's reaches it. There is one for each state directory, whose socket and lock it holds, and the program finds it
// there. It ends by SIGTERM, which asks the server to end first, or when its state directory is gone.
#pragma once

#include "core/platform/platform.h"

#include <functional>
#include <string>
#include <vector>

namespace nexus::app::engine {

// Where the keeper of this state directory listens. The lock beside it, `<this>.lock`, names the process that holds it.
std::string keeper_socket(const std::string& state_dir);
std::string keeper_log(const std::string& state_dir);

struct KeeperOptions {
    std::string state_dir;
    // How the server is started, as ApplicationPair::Options::command.
    std::function<std::vector<std::string>(bool handover)> command;
};

// The keeper's whole life. 0 when it ended as asked, or when another keeps the server of this directory already.
int run_keeper(const KeeperOptions& options);

// Starts `argv` as a keeper, with the log of `state_dir` as its output, and does not wait for it. The caller has to end at
// once, without its destructors: only then is the keeper on its own.
core::platform::Status let_go_keeper(const std::vector<std::string>& argv, const std::string& state_dir);

// Sends the keeper of this state directory a signal; not_found when none runs.
core::platform::Status signal_keeper(const std::string& state_dir, int signal);

}  // namespace nexus::app::engine
