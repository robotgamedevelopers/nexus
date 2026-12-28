#pragma once

// Muse's host-command admission: when Muse's sub-agents fill her command
// slots, she refuses the next call, and the call waits and is sent again until
// she admits it. Ported from v1's rpc driver at commit 6f134f9c4
// (drivers/rpc/nexus_rpc/driver.py: ADMISSION_WAITS, ADMISSION_REDECIDE_SECONDS,
// harness_busy, _Busy, busy_words, admission_wait, and Rpc._call's wait loop
// with its "sent again until admitted" and "still waits" words; the decide
// and steer paths with their "decided again" and "offered again" words).
//
// Aurora, 2026-12-20: Muse refused turn/start with "host command admission
// capacity 4 is exhausted" while seven sub-agents' approval/decide commands
// held her slots; the driver took the refusal as a failure and the session
// broke. That refusal is never a failure: the command waits, reading the
// harness's stream as always, and is sent again with a new commandId until
// admitted. The waits below are pacing only, never a count of tries: the last
// entry repeats, so a slot that never frees waits in v1's words, not in
// silence. A /stop, a clear, or the driver's death ends the waiting instead
// (the call does not run then). The wait is per session and per call, so other
// AIs and sessions never wait behind it.
//
// Nothing here does I/O, keeps time, or owns the resend: the adapters own the
// per-session waits (HarnessAdapter, MuseApprovals), the session manager owns
// the resend, and both call only these pure helpers. This file is the whole
// port; the seams in adapters.cpp, agent_requests.cpp, muse_host.cpp and
// sessions.cpp are a few lines each.

#include "json.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace nexus::app::drivers::muse_admission {

// v1 driver.py:160 at 6f134f9c4: the waits between tries, in seconds, the last
// repeated: pacing, never a count of tries.
inline constexpr double kAdmissionWaits[] = {0.25, 0.5, 1.0, 2.0, 5.0};
// v1 driver.py:162: an approval/decide Muse could not admit is decided again
// by a sweep this soon, not at the next quiet sweep.
inline constexpr double kAdmissionRedecideSeconds = 2.0;
inline constexpr std::uint64_t kAdmissionRedecideMs = 2000;

// v1 admission_wait (driver.py:317-319): the wait before try `tries` + 1 of a
// command the harness could not admit, in milliseconds. Every try past the
// table waits its last entry: there is no try after which the driver gives up.
inline std::uint64_t admission_wait_ms(std::uint64_t tries) {
    constexpr std::uint64_t kLast = sizeof(kAdmissionWaits) / sizeof(kAdmissionWaits[0]) - 1;
    const double wait = kAdmissionWaits[tries < kLast ? static_cast<std::size_t>(tries) : kLast];
    return static_cast<std::uint64_t>(wait * 1000.0);
}

namespace detail {

// Lowercase ASCII in place (v1 re.I on the admission words).
inline std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}

// v1 _MUSE_ADMISSION (driver.py:291): r"\badmission capacity \d+ is exhausted\b".
inline bool admission_exhausted(std::string_view message) {
    const std::string hay = lowered(message);
    const std::string_view needle = "admission capacity ";
    std::string::size_type at = hay.find(needle);
    if (at == std::string::npos) return false;
    if (at > 0) {
        const char before = hay[at - 1];
        if ((before >= 'a' && before <= 'z') || (before >= '0' && before <= '9') || before == '_') return false;
    }
    std::string::size_type digits = at + needle.size();
    if (digits >= hay.size() || hay[digits] < '0' || hay[digits] > '9') return false;
    while (digits < hay.size() && hay[digits] >= '0' && hay[digits] <= '9') ++digits;
    constexpr std::string_view rest = " is exhausted";
    if (hay.compare(digits, rest.size(), rest) != 0) return false;
    const std::string::size_type after = digits + rest.size();
    if (after < hay.size()) {
        const char c = hay[after];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') return false;
    }
    return true;
}

}  // namespace detail

// v1 harness_busy (driver.py:295-305): whether `err` is Muse saying her host
// cannot admit the command now and a later try can succeed: her MSP kind
// `overloaded` or `backpressured`, her codes -32001/-32031, or her words for a
// full admission, never with retryable false. Call sites admit Muse only.
// Her provider's throttling comes as turn/retryScheduled and a terminal
// modelError, never this.
inline bool is_muse_host_busy(const JsonValue& err) {
    if (!err.is_object()) return false;
    const JsonValue* data = err.get("data");
    const bool has_data = data && data->is_object();
    if (has_data && data->get_bool("retryable") == false) return false;
    if (has_data) {
        const auto kind = data->get_str("kind");
        if (kind == "overloaded" || kind == "backpressured") return true;
    }
    const auto code = err.get_i64("code");
    if (code == -32001 || code == -32031) return true;
    const auto message = err.get_str("message");
    return message && detail::admission_exhausted(*message);
}

// v1 busy_words (driver.py:312-314): the harness's own words for a command it
// could not admit yet: one line, at most 300 characters.
inline std::string busy_words(const JsonValue& err) {
    const auto message = err.is_object() ? err.get_str("message") : std::nullopt;
    std::string out;
    if (!message) return "busy";
    bool gap = false;
    for (char c : *message) {
        const bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
        if (space) {
            gap = !out.empty();
            continue;
        }
        if (gap) out.push_back(' ');
        gap = false;
        out.push_back(c);
        if (out.size() >= 300) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out.empty() ? std::string("busy") : out;
}

// v1 Rpc._call's first wait (driver.py:624-626): "{harness}: {method} waits
// for the harness's admission (Muse: {busy}); sent again until admitted".
inline std::string waits_log(std::string_view harness, std::string_view method, std::string_view words) {
    return std::string(harness) + ": " + std::string(method) +
           " waits for the harness's admission (Muse: " + std::string(words) + "); sent again until admitted";
}

// v1 Rpc._call's sixtieth and every sixtieth wait after (driver.py:628-629):
// "{harness}: {method} still waits for the harness's admission after {tries}
// tries".
inline std::string still_waits_log(std::string_view harness, std::string_view method, std::uint64_t tries) {
    return std::string(harness) + ": " + std::string(method) + " still waits for the harness's admission after " +
           std::to_string(tries) + " tries";
}

// v1's steer wait (driver.py:557-558): "muse: a steer waits for Muse's
// admission (Muse: {busy_words}); offered again".
inline std::string steer_waits_log(std::string_view words) {
    return "muse: a steer waits for Muse's admission (Muse: " + std::string(words) + "); offered again";
}

// v1's decide wait (driver.py:479-480): "muse: approval/decide for approval
// {approval} ({tool}) waits for Muse's admission (Muse: {busy_words});
// decided again in {ADMISSION_REDECIDE_SECONDS:g} s".
inline std::string decide_waits_log(std::string_view approval, std::string_view tool, std::string_view words) {
    char seconds[32];
    std::snprintf(seconds, sizeof seconds, "%g", kAdmissionRedecideSeconds);
    return "muse: approval/decide for approval " + std::string(approval) + " (" + std::string(tool) +
           ") waits for Muse's admission (Muse: " + std::string(words) + "); decided again in " + seconds + " s";
}

// The turn's own prompt while its answer may still refuse it for admission:
// the exact line sent (ids are patched on each resend), and the wait.
struct PendingStart {
    std::string line;
    std::uint64_t turn = 0;
    std::uint64_t req = 0;
    std::uint64_t tries = 0;
    std::uint64_t due_ms = 0;
    std::uint64_t driver = 0;
    std::string words;
};

// A steer Muse could not admit yet: it stays first in line and is offered
// again after its wait, with new params (a new commandId).
struct SteerWait {
    std::uint64_t tries = 0;
    std::uint64_t due_ms = 0;
    std::string words;
};

// A session/setModel Muse could not admit yet: sent again when due, each try
// with its own answer budget.
struct ModelWait {
    std::uint64_t tries = 0;
    std::uint64_t due_ms = 0;
    std::uint64_t driver = 0;
    std::string words;
};

}  // namespace nexus::app::drivers::muse_admission
