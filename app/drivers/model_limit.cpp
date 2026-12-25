#include "model_limit.h"

#include "sessions.h"

#include <algorithm>
#include <optional>

namespace nexus::app::drivers {

bool fable_only_limit(const std::vector<MeterQuota>& quota, std::string_view model) {
    std::string lower(model);
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (!lower.empty() && lower.find("fable") == std::string::npos) return false;
    const auto used = [&](unsigned minutes, std::string_view name) -> std::optional<double> {
        for (const auto& q : quota) {
            if (q.minutes == minutes && q.model == name) return q.used_percent;
        }
        return std::nullopt;
    };
    const auto fable = used(10080, "Fable"), week = used(10080, ""), hours = used(300, "");
    return fable && *fable >= 100 && week && *week < 100 && (!hours || *hours < 100);
}

void note_model_limit(SessionSnapshot& snap) {
    if (snap.config.account.empty()) return;    // v1 holds nothing for a session with no account
    auto& limit = snap.model_limit;
    limit.request = snap.next_turn;
    limit.account = snap.config.account;
    limit.model = snap.config.model;
    auto& spent = limit.spent_accounts;
    if (std::find(spent.begin(), spent.end(), limit.account) == spent.end()) spent.push_back(limit.account);
}

bool awaits_choice(const SessionSnapshot& snap) {
    const auto& limit = snap.model_limit;
    return limit.request != 0 && limit.request == snap.next_turn && snap.open_turn == 0 && !snap.stopped_by_person &&
           limit.account == snap.config.account && limit.model == snap.config.model;
}

} // namespace nexus::app::drivers
