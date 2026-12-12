#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::nova {

struct Command {
    std::string program;
    std::vector<std::string> args;
    std::vector<std::string> env;
    std::string dir;
    std::vector<std::string> reads;
    std::vector<std::string> writes;
    bool readOnly = false;
};

bool isWord(std::string_view s);
bool readOnlyFleet(std::string_view verb, const std::vector<std::string>& args);
bool goBuildCache(const std::string& dir, std::string& out, std::string& errOut);
bool buildToolCommand(std::string_view tool, std::string_view raw, Command& out, std::string& errOut);

}  // namespace nexus::nova
