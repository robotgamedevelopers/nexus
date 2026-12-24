#include "app/engine/limit_offer.h"

#include "app/starlark/json_lite.h"

#include <algorithm>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;

constexpr std::size_t kMaxSetting = 64;    // v1 Limits::setting, as scripts/policy/session_settings.star

std::string list_json(const std::vector<std::string>& names) {
    std::string out = "[";
    for (const auto& name : names) {
        if (out.size() > 1) out += ',';
        out += jl::json_escape(name);
    }
    return out + "]";
}

bool fit_model(const std::string& model) {
    return !model.empty() && model.size() <= kMaxSetting &&
           std::all_of(model.begin(), model.end(), [](char c) { return c >= ' ' && c <= '~'; });
}

}  // namespace

std::optional<sync::SessionLimitRecord> LimitOffers::offer(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                                           const LimitOfferInputs& in, std::uint64_t scripts,
                                                           const Ask& ask) {
    if (!drivers::awaits_choice(snap)) {
        asked_.erase(sid);
        return std::nullopt;
    }
    const auto& cfg = snap.config;
    const auto& spent = snap.model_limit.spent_accounts;
    sync::SessionLimitRecord rec;
    rec.session_id = sid;
    rec.request = snap.model_limit.request;
    rec.owner = cfg.account;
    if (cfg.harness != drivers::Harness::Claude) return rec;    // v1: the pause is shown, with nothing to choose

    std::vector<std::string> eligible;
    for (const auto& name : in.usable) {
        if (name != cfg.account && std::find(spent.begin(), spent.end(), name) == spent.end()) eligible.push_back(name);
    }
    const std::string account_args = "[{\"current\":" + jl::json_escape(cfg.account) + ",\"linked\":" + list_json(in.linked) +
                                     ",\"eligible\":" + list_json(eligible) + "}]";
    const std::string model_args = "[{\"ai\":" + jl::json_escape(cfg.ai_name) + ",\"account\":" +
                                   jl::json_escape(cfg.account) + ",\"model\":" + jl::json_escape(cfg.model) + "}]";
    std::string key = std::to_string(scripts) + " " + std::to_string(rec.request) + " " +
                      (in.current_usable ? "1 " : "0 ") + account_args + model_args;
    auto& held = asked_[sid];
    if (held.key != key) held = {std::move(key), {}, 0};
    else if (held.failures == 0 || held.failures == kTries) return held.record;

    bool failed = false;
    if (auto account = ask("account_after_limit", account_args)) {
        if (std::find(eligible.begin(), eligible.end(), *account) != eligible.end()) rec.account = std::move(*account);
    } else {
        failed = true;
    }
    if (in.current_usable) {
        auto model = ask("model_after_limit", model_args);
        failed = failed || !model;
        if (model && fit_model(*model) && *model != cfg.model) rec.model = std::move(*model);
    }
    held.record = rec;
    held.failures = failed ? held.failures + 1 : 0;
    return rec;
}

}  // namespace nexus::app::engine
