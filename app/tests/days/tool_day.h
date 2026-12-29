#pragma once
#include "app/engine/engine.h"
#include "app/broker/traits.h"
#include "nexus/vault/vault.h"
#include <future>

inline bool control_words = false;
inline std::string day_words() {
    if (control_words)
        return R"day(We ran routine checks today. Source: "if (ready) report(42);" Done.)day";
    return R"day(We ran basic checks today. Source: "if (ready) report(42);" Done.)day";
}
struct ToolRegistry final : nexus::app::broker::ProcessRunner {
    nexus::app::broker::CommandOutput run(const nexus::app::broker::CommandSpec& spec, int, std::string_view) override {
        nexus::app::broker::CommandOutput out;
        out.exit_code = 0;
        if (spec.program == "/usr/bin/ssh")
            out.stdout_text = "ssh-ed25519\n";
        else
            out.stdout_text = R"({"items":[{"fields":{"name":"fixture","address":"192.0.2.9","os":"linux"}}]})";
        return out;
    }
};
struct ToolDayRunner final : nexus::app::engine::WalledProcessBackend {
    nexus::core::platform::Status execute(const nexus::app::engine::WalledPreparedSpawn&,
          const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&, std::uint64_t,
          const std::atomic<bool>&, const nexus::app::engine::WalledBackendCallbacks& callbacks,
          nexus::app::engine::WalledBackendOutcome& out) override {
        if (callbacks.on_spawned) callbacks.on_spawned();
        if (callbacks.on_raw_chunk)
            callbacks.on_raw_chunk(nexus::app::engine::WalledStreamKind::Stdout, day_words() + "\n");
        out.launched = true;
        out.exit_code = 0;
        return {};
    }
};
