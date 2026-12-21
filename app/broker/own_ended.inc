// Included by ssh_github.cpp inside nexus::app::broker.
namespace {

std::vector<std::string> ended_lines(std::vector<std::string> lines,
                                     const std::vector<std::string>& later) {
    for (const auto& update : later) {
        const auto end = update.find("): ");
        const auto key = std::string_view(update).substr(0, end == std::string::npos ? 0 : end + 3);
        auto match = key.empty() ? lines.end() : std::find_if(lines.begin(), lines.end(),
            [&](const std::string& line) { return line.compare(0, key.size(), key) == 0; });
        auto marked = update + " (an update: newer evidence than an earlier notice gave)";
        if (match == lines.end()) lines.push_back(std::move(marked));
        else *match = std::move(marked);
    }
    return lines;
}

// v1 stores conversation IDs as integers. Keep decimal IDs in that order.
template<class Notices>
std::vector<std::string> ended_sessions(const Notices& notices) {
    std::vector<std::string> ids;
    for (const auto& entry : notices) ids.push_back(entry.first);
    std::sort(ids.begin(), ids.end(), [](const auto& a, const auto& b) {
        return a.size() == b.size() ? a < b : a.size() < b.size();
    });
    return ids;
}

} // namespace

bool OwnedWorkLedger::set_ended(const std::string& ai, const std::string& session, std::uint64_t notice,
                                const std::vector<std::string>& lines, const std::vector<std::string>& later,
                                std::uint64_t next_turn) {
    std::lock_guard<std::mutex> lock(mu_);
    if (ai.empty() || session.empty()) return false;
    house::Fields fields{{"op", "notice"}, {"ai", ai}, {"session", session}, {"id", std::to_string(notice)},
                         {"next", std::to_string(next_turn)}, {"lines", std::to_string(lines.size())},
                         {"later", std::to_string(later.size())}};
    std::size_t index = 0;
    for (const auto* group : {&lines, &later})
        for (const auto& line : *group) fields.emplace_back("line" + std::to_string(index++), line);
    std::string why;
    if (!record(fields, why)) return false;
    apply_notice(ended_, ai, session, Ended{notice, lines, later, next_turn});
    return true;
}

void OwnedWorkLedger::apply_notice(Notices& notices, const std::string& ai, const std::string& session, Ended item) {
    if (!item.lines.empty() || !item.later.empty()) {
        notices[ai][session] = std::move(item);
    } else if (auto owner = notices.find(ai); owner != notices.end()) {
        owner->second.erase(session);
        if (owner->second.empty()) notices.erase(owner);
    }
}

std::string OwnedWorkLedger::ended_list(const std::string& ai) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto owner = ended_.find(ai);
    if (owner == ended_.end()) return {};
    std::string out = "What became of your previous drivers' background work, not yet confirmed received:";
    for (const auto& session : ended_sessions(owner->second)) {
        const auto& item = owner->second.at(session);
        out += "\n- notice ended-work-" + std::to_string(item.notice) + ", conversation " + session + ":";
        for (const auto& line : ended_lines(item.lines, item.later)) out += "\n  - " + line;
    }
    return out;
}

std::string OwnedWorkLedger::release_ended(const std::string& ai, const std::string& id) {
    std::lock_guard<std::mutex> lock(mu_);
    // All conversations matching this notice are acknowledged by one durable record.
    Notices pending;
    if (auto owner = ended_.find(ai); owner != ended_.end()) pending.emplace(*owner);
    auto reply = apply_release(pending, ai, id);
    if (reply.empty()) return "No notice " + id + " of yours waits. nexus_own list shows what does.";
    std::string why;
    if (!record({{"op", "ack"}, {"ai", ai}, {"id", id}}, why)) return why;
    ended_.erase(ai);
    ended_.merge(pending);
    return reply;
}

std::string OwnedWorkLedger::apply_release(Notices& notices, const std::string& ai, const std::string& id) {
    auto owner = notices.find(ai);
    std::string reply;
    constexpr std::string_view prefix = "ended-work-";
    if (owner != notices.end() && id.compare(0, prefix.size(), prefix) == 0 && id.size() <= prefix.size() + 19) {
        for (const auto& session : ended_sessions(owner->second)) {
            auto& item = owner->second.at(session);
            if (!item.notice || item.lines.empty() || id != "ended-work-" + std::to_string(item.notice)) continue;
            if (!reply.empty()) reply += "\n";
            reply += "Released " + id + ", conversation " + session + ". What it said, now off your ledger:";
            for (const auto& line : item.lines) reply += "\n- " + line;

            // Release acknowledges only the original notice. Evidence received
            // while it was in flight belongs to a separate, bounded notice.
            if (item.later.empty()) {
                owner->second.erase(session);
                continue;
            }
            auto fresh = ended_lines({}, item.later);
            constexpr std::size_t limit = 16;
            if (fresh.size() > limit) {
                const auto dropped = fresh.size() - (limit - 1);
                fresh.erase(fresh.begin(), fresh.end() - (limit - 1));
                fresh.insert(fresh.begin(), std::to_string(dropped) + " more, earlier: in nexus-server's log");
            }
            item = Ended{item.next_turn, std::move(fresh), {}, item.next_turn};
        }
        if (owner->second.empty()) notices.erase(owner);
    }
    return reply;
}
