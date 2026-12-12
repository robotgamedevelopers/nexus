#pragma once

#include "args.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::nova {

using OutputSink = std::function<void(std::string_view)>;

bool readsRecord(const Command& cmd);
bool fleetServer(const std::vector<std::string>& context, std::string& server, std::string& ai);
bool withRegistry(const std::string& server, const std::string& ai, const std::string& self, const std::string& fleet,
                  const std::vector<std::string>& args, const std::vector<std::string>& env, std::string& outPath,
                  std::vector<std::string>& outArgs, std::vector<std::string>& outEnv, std::string& errOut);

class StartedFilter {
public:
    explicit StartedFilter(OutputSink to) : to_(std::move(to)) {}
    void write(std::string_view p);
    void flush();

private:
    OutputSink to_;
    std::string head_;
    bool decided_ = false;
};

class HintFilter {
public:
    explicit HintFilter(OutputSink to) : to_(std::move(to)) {}
    void write(std::string_view p);
    void flush();

private:
    OutputSink to_;
    std::string line_;
};

}  // namespace nexus::nova
