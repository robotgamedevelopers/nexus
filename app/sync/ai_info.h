// What the server knows of each AI (PORT.md piece D2, row 4.4): v1.0.80's ServerAI and AccountChoice
// (src/sync/sessions.h). One record per AI, under its name: its place in ais.json, the accounts linked to it in link
// order, whether it may pick its account by itself, and whether it can run. Facts only: why an AI cannot run is a
// code and what it is about, and scripts/views/ai_readiness.star gives v1's sentences. Written by the server
// (app/engine/ai_facts.h) when it changes; erased when ais.json no longer names the AI.
#pragma once

#include "store.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::sync {

class WindowSync;

inline constexpr const char* kKindAiInfo = "ai_info";

// Whether an AI can run, as the server's health check last found it (v1 Readiness): Unknown before its first check, or
// when the check cannot tell; Checking while a check it must wait for runs; Ready; NotReady with its cause.
enum class AiReadiness : std::uint8_t { Unknown = 0, Checking = 1, Ready = 2, NotReady = 3 };

[[nodiscard]] const char* ai_readiness_name(AiReadiness r) noexcept;

struct LinkedAccount {
    std::string name;
    std::string label;
    std::string email;             // the configured sign-in address; empty when none is
    std::string provider;
    bool needs_sign_in = false;    // its provider refused its login and it has not signed in since
    bool operator==(const LinkedAccount& o) const noexcept {
        return name == o.name && label == o.label && email == o.email && provider == o.provider &&
               needs_sign_in == o.needs_sign_in;
    }
};

// What stops an AI, as facts: `check` names what failed (v1 Verdict::check), the rest what it is about.
struct AiReadyCause {
    // "machine", "driver", "account", "harness", "home_path", "cwd", "network", "sign_in", or, with Unknown,
    // "unproven": nothing local stops it and it has not answered a turn since.
    std::string check;
    std::string harness;
    std::string account;
    std::string path;            // the directory or program looked at
    std::string error;           // the system's name for why (ENOENT, EACCES, EPERM...)
    std::string place;           // where the path is, to macOS privacy: "", "other", "network", "protected"
    bool opened = true;          // false: macOS privacy has no grant for it, so it was not opened
    std::string machine;         // the machine its instance is on
    std::string default_home;    // the directory nexus makes for an AI added with none of its own
    bool operator==(const AiReadyCause& o) const noexcept {
        return check == o.check && harness == o.harness && account == o.account && path == o.path && error == o.error &&
               place == o.place && opened == o.opened && machine == o.machine && default_home == o.default_home;
    }
    bool operator!=(const AiReadyCause& o) const noexcept { return !(*this == o); }
};

struct AiInfoRecord {
    std::string ai;
    std::uint32_t order = 0;     // its place in ais.json, from 0
    bool can_auto_account = false;
    std::vector<LinkedAccount> accounts;
    AiReadiness readiness = AiReadiness::Unknown;
    AiReadyCause cause;          // empty with Checking and Ready
    bool operator==(const AiInfoRecord& o) const noexcept {
        return ai == o.ai && order == o.order && can_auto_account == o.can_auto_account && accounts == o.accounts &&
               readiness == o.readiness && cause == o.cause;
    }
};

[[nodiscard]] store::Bytes encode_ai_info_record(const AiInfoRecord& rec);
[[nodiscard]] bool decode_ai_info_record(store::ByteSpan data, AiInfoRecord& out);
// The AIs this window's sync holds, in ais.json's order.
[[nodiscard]] std::vector<AiInfoRecord> read_replicated_ai_infos(const WindowSync& win);

}  // namespace nexus::app::sync
