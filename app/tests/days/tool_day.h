#pragma once
#include "app/engine/engine.h"
#include "app/broker/traits.h"
#include <future>

inline std::string day_words() {
    return R"day(We ran basic checks today. Source: "if (ready) report(42);" Done.)day";
}
struct ToolRegistry final : nexus::app::broker::ProcessRunner {
    nexus::app::broker::CommandOutput run(const nexus::app::broker::CommandSpec&, int, std::string_view) override {
        nexus::app::broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = R"({"items":[]})";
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
