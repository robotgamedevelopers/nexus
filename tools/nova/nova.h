#pragma once

#include "args.h"
#include "record.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::nova {

using RunnerFn = std::function<int(const std::string& path, const std::string& dir, const std::vector<std::string>& args,
                                   const std::vector<std::string>& env, const OutputSink& out, std::string& errOut)>;

std::vector<std::string> commandEnv(const std::vector<std::string>& from, const std::vector<std::string>& extra);
std::vector<std::string> sandboxEnv(const std::vector<std::string>& env);
bool resolveProgram(const std::string& program, const std::string& self, const std::vector<std::string>& env,
                    std::string& outPath, std::string& errOut);
bool fleetAllowed(const Command& cmd, const std::vector<std::string>& context, std::string& errOut);

int execRunner(const std::string& path, const std::string& dir, const std::vector<std::string>& args,
               const std::vector<std::string>& env, const OutputSink& out, std::string& errOut);

int mcpCall(std::string_view tool, const std::vector<std::string>& context, std::string_view raw,
            const std::string& self, const std::vector<std::string>& env, const RunnerFn& run, const OutputSink& out);

}  // namespace nexus::nova
