#pragma once

#include "status.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

struct MeterTokens {
    std::uint64_t input = 0;
    std::uint64_t output = 0;
    std::optional<std::uint64_t> cached_read;
    std::optional<std::uint64_t> cached_write;
};

struct MeterQuota {
    unsigned minutes = 0;
    double used_percent = 0.0;
    std::string model;
};

// Telemetry snapshot powering nexus_health's 4th line (Meter:) and zero-quota checks.
struct SessionMeter {
    std::optional<std::uint64_t> context_used;
    std::optional<std::uint64_t> context_window;
    std::optional<MeterTokens> tokens;
    std::optional<double> cost_usd;
    std::vector<MeterQuota> quota;
};

struct HealthBusStatus {
    enum class Kind { Query, Native, Sender, None };
    Kind kind = Kind::None;
    bool error = false;
    std::string text;
};

std::string fmt_tokens(std::uint64_t n);
std::string fmt_cost(double usd);
std::string quota_text(unsigned minutes, std::string_view model, double used_percent);
std::string meter_line(const std::optional<SessionMeter>& meter);
std::string bus_line(const HealthBusStatus& bus);

// Full 4-line nexus_health response: Tools, Bus, Sub-agent slots/capacity, Meter.
std::string health_text(const std::vector<std::pair<std::string, std::string>>& drops, const HealthBusStatus& bus,
                        std::string_view capacity, const std::optional<SessionMeter>& meter);

// /usage: the locked usage card (v1's, meter.cpp): "**Usage**" then "Usage x% used" on every harness, Claude's "Weekly x%
// used" plus a line per model window it supplied; percentages only. Empty when no percentage is known: no notice.
std::string format_usage_report(Harness harness, const std::optional<SessionMeter>& meter);

// True when `harness` is Antigravity (`useG1Credits`) or `account_has_fallback` (e.g., Codex extra credits).
bool account_has_fallback_credits(Harness harness, bool account_has_fallback);

// Non-empty description of a spent (>= 100%) tracked quota window matching `model`, unless fallback credits exist.
std::string zero_quota_window(Harness harness, bool account_has_fallback, const std::vector<MeterQuota>& quota,
                              std::string_view model);

} // namespace nexus::app::drivers
