// The end of every capability refusal nexus gives an AI (roadmap fa-refusal-path; Aurora, 2026-12-01: refusals were
// dead ends): who grants it, how, and how to ask. `how` is the change that grants it ("adding ... to ... in ais.json and
// running nexus-server config reload"), `what` is what the AI names when it asks. The words are defined once, in
// tests/policy/refusal_cases.json, and said the same by tools/capabilities (WayOut) and credentials.star (_way_out).
#pragma once

#include <string>
#include <string_view>

namespace nexus::accounts {

inline std::string wayOut(std::string_view how, std::string_view what) {
    return "the person, or the AI marked admin in ais.json, grants it by " + std::string(how) +
           "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming " +
           std::string(what) + " and what you need it for";
}

}  // namespace nexus::accounts
