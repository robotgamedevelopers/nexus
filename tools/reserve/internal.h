#pragma once

#include "reserve.h"

namespace nexus::reserve {

std::string json_quote(std::string_view text);

CallStatus operate(const std::string& dir, const std::string& owner, Request req, std::string* json, Reply* reply,
                   const std::vector<std::string>& principal, const CallOptions* opt);

CallStatus run_project(const std::string& dir, const std::string& owner, const std::string& project, const Request& req,
                       std::string& out, const CallOptions* opt);

int watch_process(int ppid, int pgid, const std::string& scratch = {});

}  // namespace nexus::reserve
