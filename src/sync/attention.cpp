#include "sync/attention.h"

#include <algorithm>

namespace nexus::sync {

namespace {

bool blank(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    return s;
}

// The last line of `text` with anything but blanks on it.
std::string_view lastLine(std::string_view text) {
    text = trimmed(text);
    const auto newline = text.find_last_of('\n');
    return trimmed(newline == std::string_view::npos ? text : text.substr(newline + 1));
}

bool endsWith(std::string_view s, std::string_view tail) {
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

// At most `bytes` of `s`, never ending inside a UTF-8 character.
std::string cut(std::string_view s, std::size_t bytes) {
    if (s.size() <= bytes) return std::string(s);
    std::size_t end = bytes;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end;
    return std::string(s.substr(0, end));
}

} // namespace

AttentionLevel levelOf(AttentionReason reason) {
    switch (reason) {
        case AttentionReason::None: return AttentionLevel::None;
        case AttentionReason::Posted: return AttentionLevel::Unread;
        case AttentionReason::Question:
        case AttentionReason::Finished:
        case AttentionReason::Failed: return AttentionLevel::NeedsYou;
    }
    return AttentionLevel::None;
}

bool asksQuestion(std::string_view reply) {
    std::string_view line = lastLine(reply);
    // Closing Markdown emphasis, code spans, quotes and brackets after the question mark: "**Shall I?**", "(ok?)".
    static constexpr std::string_view closers[] = {"**", "__", "*", "_", "`", "\"", "'", ")", "]",
                                                   "\xE2\x80\x9D" /* ” */, "\xE2\x80\x99" /* ’ */};
    for (bool again = true; again && !line.empty();) {
        again = false;
        for (const std::string_view c : closers) {
            if (endsWith(line, c)) {
                line.remove_suffix(c.size());
                line = trimmed(line);
                again = true;
                break;
            }
        }
    }
    return endsWith(line, "?") || endsWith(line, "\xEF\xBC\x9F" /* ？ */);
}

AttentionReason turnEnded(std::string_view lastReply, std::uint64_t turnMs, std::uint64_t longTurnMs) {
    if (asksQuestion(lastReply)) return AttentionReason::Question;
    if (longTurnMs != 0 && turnMs >= longTurnMs) return AttentionReason::Finished;
    return AttentionReason::Posted;
}

std::string excerpt(std::string_view text) {
    return cut(lastLine(text), kAttentionTextBytes);
}

std::vector<SessionId> AttentionDesk::view(const std::string& client, SessionId session) {
    std::vector<SessionId> cleared;
    if (session == 0) {
        viewers_.erase(client);
        return cleared;
    }
    viewers_[client] = session;
    if (marks_.erase(session) != 0) cleared.push_back(session);
    return cleared;
}

void AttentionDesk::gone(const std::string& client) {
    viewers_.erase(client);
}

SessionId AttentionDesk::viewing(const std::string& client) const {
    const auto it = viewers_.find(client);
    return it == viewers_.end() ? 0 : it->second;
}

bool AttentionDesk::viewed(SessionId session) const {
    return std::any_of(viewers_.begin(), viewers_.end(), [&](const auto& v) { return v.second == session; });
}

bool AttentionDesk::event(SessionId session, AttentionReason reason, std::string_view text) {
    const AttentionLevel level = levelOf(reason);
    if (session == 0 || level == AttentionLevel::None || viewed(session)) return false;
    auto it = marks_.find(session);
    if (it != marks_.end() && it->second.level > level) return false;   // a NeedsYou is never lowered to Unread
    AttentionMark& m = marks_[session];
    m.level = level;
    m.reason = reason;
    m.seq = ++seq_;
    m.text = excerpt(text);
    return true;
}

AttentionMark AttentionDesk::mark(SessionId session) const {
    const auto it = marks_.find(session);
    return it == marks_.end() ? AttentionMark{} : it->second;
}

std::optional<SessionId> AttentionReporter::step(SessionId desired, SessionId believed, std::uint64_t nextAction,
                                                 bool connected) {
    if (!connected) {
        // A link lost: the next link may mend once more (the server forgets a window whose link ends).
        mendedFrom_.reset();
        return std::nullopt;
    }
    if (!lastSent_ || *lastSent_ != desired) {
        // What the window views changed (or it never said): say so, unless the server already holds it so.
        if (!lastSent_ && desired == believed) {
            lastSent_ = desired;
            return std::nullopt;
        }
        mendedFrom_.reset();
        return desired;
    }
    // The last View is applied (a server from before views reports nothing: nextAction 0, and nothing is mended), and
    // the server believes something else: it forgot this window (a restart, or a new link). Once per belief.
    const bool applied = nextAction != 0 && nextAction > lastNum_;
    if (applied && believed != desired && mendedFrom_ != believed) {
        mendedFrom_ = believed;
        return desired;
    }
    if (believed == desired) mendedFrom_.reset();
    return std::nullopt;
}

void AttentionReporter::sent(SessionId session, std::uint64_t num) {
    lastSent_ = session;
    lastNum_ = num;
}

NotifyStep AttentionNotifier::step(const std::vector<NotifySession>& sessions, SessionId attended, std::uint64_t now,
                                   const NotifyRules& rules) {
    NotifyStep out;
    std::set<SessionId> marked;
    for (const NotifySession& s : sessions) {
        if (s.mark.level != AttentionLevel::None) marked.insert(s.id);
        if (s.mark.level != AttentionLevel::NeedsYou) continue;
        auto& seen = seen_[s.id];
        if (s.mark.seq <= seen) continue;
        seen = s.mark.seq;
        if (!primed_ || s.id == attended || !rules.enabled || rules.quiet.contains(s.ai)) continue;
        const auto last = lastAt_.find(s.ai);
        if (last != lastAt_.end() && now < last->second + rules.minIntervalMs) continue;
        lastAt_[s.ai] = now;
        posted_.insert(s.id);
        out.post.push_back({s.id, s.ai, s.mark.reason, s.mark.text, s.mark.seq});
    }
    for (auto it = posted_.begin(); it != posted_.end();) {
        if (!marked.contains(*it)) {
            out.withdraw.push_back(*it);
            it = posted_.erase(it);
        } else {
            ++it;
        }
    }
    primed_ = true;
    return out;
}

} // namespace nexus::sync
