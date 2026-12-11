// Rewriting nova-* hints and UNSEEN lines for an AI inside Nexus
// (exact C++17 port of tools/capabilities/hints.go + tools/sprint/unseen.go).
#pragma once

#include <string>

namespace nexus::sprint_tool {

extern const char* const kUnseenUpstreamFix;
extern const char* const kUnseenNexusFix;

bool hint_call(const std::string& family, const std::string& rest, std::string& out);
std::string nexus_hints(const std::string& text);
std::string in_nexus(const std::string& out);

}  // namespace nexus::sprint_tool
