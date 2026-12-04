// The accounts out of credits with a reset time ahead, kept across a server's start (Studio, 2026-12-03: emma's
// Antigravity account ran out at 09:43 UTC with "Resets in 116h20m48s"; the machine restarted at 15:23, the server
// started knowing nothing of it (server/credits.h kept it in memory only), started emma's driver at once for the work
// owed, and that start, with the network not yet up, ended in the harness's "Authentication required", so the account
// read as signed out, in the window and in `check-ais`, for the rest of the run).
//
// One line per account, `<account>\t<reset time, Unix seconds>`, in the server's directory (credits). Written by the
// drivers as a session's credits run out with a reset time and as they come back (Drivers::keepBook); read at the
// server's start, when each session's supervisor takes its account's entry as out (Config::outAtStart:
// models/OutOfCredits.tla Held holds from the start), and by the health check, which says out of credits until then
// (ai_health.cpp before). An entry whose reset time has come is dropped. Holding is the safe direction (the owner,
// 2026-11-30: "without attempting to circumvent any limits"): a stale entry holds only what the person did not ask for,
// and only until the reset time the harness itself gave.
//
// No OS but the file, no clock: the time now is an argument.

#pragma once

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>

namespace nexus::server {

class CreditsBook {
public:
    // The latest reset time read as one (as Credits::kMaxResetAt).
    static constexpr std::uint64_t kMaxResetAt = std::uint64_t{1} << 53;

    // The book's text, each entry whose reset time is after `nowS` kept; a line that does not read is skipped.
    static CreditsBook parse(std::string_view text, std::uint64_t nowS) {
        CreditsBook book;
        while (!text.empty()) {
            const auto eol = text.find('\n');
            const std::string_view line = text.substr(0, eol);
            text = eol == text.npos ? std::string_view() : text.substr(eol + 1);
            const auto tab = line.find('\t');
            if (tab == line.npos || !name(line.substr(0, tab))) continue;
            const std::string_view digits = line.substr(tab + 1);
            if (digits.empty() || digits.size() > 16 || digits.find_first_not_of("0123456789") != digits.npos) continue;
            const std::uint64_t at = std::stoull(std::string(digits));
            if (at > nowS && at <= kMaxResetAt) book.out_[std::string(line.substr(0, tab))] = at;
        }
        return book;
    }

    std::string text() const {
        std::string out;
        for (const auto& [account, at] : out_) out += account + "\t" + std::to_string(at) + "\n";
        return out;
    }

    // `account` is out of credits until `resetAt` (Unix seconds). True when the book changed.
    bool out(const std::string& account, std::uint64_t resetAt) {
        if (!name(account) || resetAt == 0 || resetAt > kMaxResetAt) return false;
        auto [it, made] = out_.try_emplace(account, resetAt);
        if (made) return true;
        if (it->second == resetAt) return false;
        it->second = resetAt;
        return true;
    }

    // `account`'s credits came back (or it is out with no reset time, which holds nothing). True when it changed.
    bool back(const std::string& account) { return out_.erase(account) != 0; }

    // Each entry whose reset time has come by `nowS` dropped. True when the book changed.
    bool expire(std::uint64_t nowS) {
        return std::erase_if(out_, [nowS](const auto& entry) { return entry.second <= nowS; }) != 0;
    }

    // `account`'s reset time when it is after `nowS`, else 0.
    std::uint64_t until(const std::string& account, std::uint64_t nowS) const {
        const auto it = out_.find(account);
        return it == out_.end() || it->second <= nowS ? 0 : it->second;
    }

    const std::map<std::string, std::uint64_t>& entries() const { return out_; }

private:
    static bool name(std::string_view s) {
        return !s.empty() && s.size() <= 128 &&
               s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._@+-") == s.npos;
    }

    std::map<std::string, std::uint64_t> out_;
};

// The book at `path`, as of `nowS`: empty when the file is not there or does not read.
inline CreditsBook loadCreditsBook(const std::string& path, std::uint64_t nowS) {
    std::ifstream in(path);
    if (!in) return {};
    std::ostringstream text;
    text << in.rdbuf();
    return CreditsBook::parse(text.str(), nowS);
}

// The book written to `path` whole, through a file beside it renamed over it: a start never reads half a book. False,
// with the file as it was, when it could not be written.
inline bool saveCreditsBook(const std::string& path, const CreditsBook& book) {
    const std::string temp = path + ".new";
    {
        std::ofstream out(temp, std::ios::trunc);
        if (!out) return false;
        out << book.text();
        out.flush();
        if (!out) return false;
    }
    return std::rename(temp.c_str(), path.c_str()) == 0;
}

} // namespace nexus::server
