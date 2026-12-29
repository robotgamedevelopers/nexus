// How a subscription usage lookup ended (Server::refreshSubscriptionUsage), and its one line in the server log. Never
// silent (Glenn, 2026-12-05: one account's /usage said "Unavailable" while another's worked, and the server log had no
// line about the lookup): every lookup's end is logged, and the next /usage says it (sync::LookupEnd, worded by the
// server policy's conversation.star).
//
// The log line names the account and how the lookup ended, and nothing private: no token, no email, nothing of the
// account directory's files. nexus-claude-auth exits with a code and says nothing; nexus_rpc.usage says its cause in
// one line on stderr ("nexus_rpc.usage antigravity: the provider refused the login (HTTP 401)"); the first stderr
// line is kept, cut short, with every word that could carry a credential or an address replaced.
//
// No OS, no time, no process: the command's result is an argument.

#pragma once

#include "command.h"
#include "sync/credit_checks.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace nexus {

// nexus-claude-auth's exit for a stored access token past its end (`usage` as `access`): nothing was asked of the
// provider.
inline constexpr int kLoginTokenEnded = 14;

// The lookups that found their login's access token ended (an account no driver has used for longer than the token
// lives: Glenn, 2026-12-28, of /usage in an idle session: "i have to actually talk with the AI then it might do
// something"). Each waits, still in flight for the hub, while the server's one renewer (Server::renewLogins; never the
// lookup) renews the login, and is then run once more, once only. A renewal that does not leave a live token ends it.
// No process and no time: the server says what ended.
class UsageRenewals {
public:
    enum class Next { None, Wait, Again, Failed };

    // The lookup of `account` ended as `r`. True: it is not over, and waits for the login's renewal. False: its end
    // stands, the second lookup's whatever it says.
    bool waits(const std::string& account, const std::string& provider, const CommandResult& r) {
        if (at_.erase(account) != 0) return false;
        if (provider != "claude" || r.end != CommandResult::End::Exited || r.code != kLoginTokenEnded) return false;
        at_[account] = Next::Wait;
        return true;
    }
    // Whether the renewer is to renew `account` for a lookup, now.
    bool wanted(const std::string& account) const { return next(account) == Next::Wait; }
    // A renewal of `account` ended with `outcome` (renewed, not-due, or anything else: no live token). One that ran
    // already when the lookup ended answers it as well.
    void renewed(const std::string& account, const std::string& outcome) {
        if (const auto it = at_.find(account); it != at_.end() && it->second == Next::Wait)
            it->second = outcome == "renewed" || outcome == "not-due" ? Next::Again : Next::Failed;
    }
    // What the lookup of `account` does next: None for one that waits for no renewal.
    Next next(const std::string& account) const {
        const auto it = at_.find(account);
        return it == at_.end() ? Next::None : it->second;
    }
    // The lookup of `account` is over without a second one.
    void over(const std::string& account) { at_.erase(account); }

private:
    std::map<std::string, Next> at_;    // Again stays until the second lookup ends (waits)
};

struct UsageLookupOutcome {
    std::optional<sync::UsageReading> reading;
    sync::UsageLookupEnd end;
};

// How a lookup's run ended: a reading (or one with no window in it), a cut at the time limit, a non-zero exit, a run
// that never ran or was killed, or output that is not the helpers' one line.
inline UsageLookupOutcome usageLookupOutcome(const CommandResult& r) {
    using sync::LookupEnd;
    switch (r.end) {
    case CommandResult::End::TimedOut: return {std::nullopt, {LookupEnd::TimedOut, 0, {}}};
    case CommandResult::End::NotFound: return {std::nullopt, {LookupEnd::CouldNotRun, 0, "not_found"}};
    case CommandResult::End::NotStarted: return {std::nullopt, {LookupEnd::CouldNotRun, 0, "not_started"}};
    case CommandResult::End::Signaled: return {std::nullopt, {LookupEnd::CouldNotRun, r.code, "signal"}};
    case CommandResult::End::Exited: break;
    }
    if (r.code != 0) return {std::nullopt, {LookupEnd::Failed, r.code, {}}};
    auto reading = sync::readUsage(r.out);
    if (!reading) return {std::nullopt, {LookupEnd::Unreadable, 0, {}}};
    const bool nothing = reading->weekly < 0 && reading->fable < 0 && reading->shortWindow < 0 && reading->buckets.empty();
    return {reading, {nothing ? LookupEnd::ReadNothing : LookupEnd::Read, 0, {}}};
}

// The first line of `err`, at most 160 bytes, with each word that could be private replaced: one with an '@' (an
// address) by "[email]", and one of 16 or more letters, digits or token marks (a token, a key, a hash) by
// "[redacted]". Control bytes are dropped. Empty when there is nothing.
inline std::string redactedFirstLine(std::string_view err) {
    const auto start = err.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return {};
    err.remove_prefix(start);
    err = err.substr(0, err.find_first_of("\r\n"));
    const auto tokenish = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '+' || c == '/' || c == '=' || c == '~';
    };
    std::string out;
    std::size_t i = 0;
    while (i < err.size()) {
        const unsigned char c = static_cast<unsigned char>(err[i]);
        if (c == ' ' || c == '\t') {
            out += ' ';
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < err.size() && err[j] != ' ' && err[j] != '\t') ++j;
        const std::string_view word = err.substr(i, j - i);
        std::size_t run = 0, longest = 0;
        for (char w : word) {
            run = tokenish(w) ? run + 1 : 0;
            if (run > longest) longest = run;
        }
        if (word.find('@') != std::string_view::npos) {
            out += "[email]";
        } else if (longest >= 16) {
            out += "[redacted]";
        } else {
            for (char w : word)
                if (static_cast<unsigned char>(w) >= 0x20 && w != 0x7f) out += w;
        }
        i = j;
    }
    if (out.size() > 160) out = out.substr(0, 160) + "...";
    return out;
}

// The server log's line for a lookup of `account` that ended as `outcome` (its run `r`, none for a lookup that never
// started): "account <name>: usage lookup <how>".
inline std::string usageLookupLogLine(const std::string& account, const UsageLookupOutcome& outcome,
                                      const CommandResult* r) {
    using sync::LookupEnd;
    std::string how;
    const auto& end = outcome.end;
    switch (end.how) {
    case LookupEnd::None: how = "ended"; break;
    case LookupEnd::Read: {
        const auto& u = *outcome.reading;
        const auto pct = [](int v) { return v < 0 ? std::string("-") : std::to_string(v) + "%"; };
        if (u.weekly < 0 && u.fable < 0 && u.shortWindow < 0 && !u.buckets.empty()) {
            how = "read: " + std::to_string(u.buckets.size()) + " model quota bucket(s)" +
                (u.beyond ? ", extra usage on" : "");
        } else {
            how = "read: weekly " + pct(u.weekly) + " used, Fable " + pct(u.fable) + ", short window " +
                pct(u.shortWindow) + (u.beyond ? ", extra usage on" : "");
        }
        break;
    }
    case LookupEnd::ReadNothing: how = "answered with no usage window"; break;
    case LookupEnd::TimedOut: how = "timed out at " + std::to_string(sync::kUsageLookupSeconds) + " s"; break;
    case LookupEnd::Failed:
        how = "failed: exited with code " + std::to_string(end.code) +
            (end.code == kLoginTokenEnded ? " (the login's access token has ended)" : "");
        break;
    case LookupEnd::CouldNotRun:
        how = end.why == "signal" ? "could not run: killed by signal " + std::to_string(end.code)
                                  : "could not run: " + std::string(end.why == "not_found" ? "program not found"
                                                                                           : "did not start");
        break;
    case LookupEnd::Unreadable:
        how = "output unreadable (" + std::to_string(r ? r->out.size() : 0) + " bytes)";
        break;
    case LookupEnd::NoLookup: how = "not run: " + end.why; break;
    }
    if (r && end.how != LookupEnd::Read && end.how != LookupEnd::NoLookup) {
        if (const auto first = redactedFirstLine(r->err); !first.empty()) how += "; stderr: " + first;
    }
    return "account " + account + ": usage lookup " + how;
}

} // namespace nexus
