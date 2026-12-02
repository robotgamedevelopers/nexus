// nova-config accepts AI names through 128 bytes. A registered sender can live on another host
// or harness, so the local Nexus ai/driver limit of 64 bytes does not apply to its source label.
#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::sync {
// A slash cannot occur in an external bus sender. Keep the two origins distinct in durable history.
inline constexpr std::string_view kNativeBusPrefix = "nexus/";
inline constexpr std::size_t kMaxBusPeerBytes = 128;
inline constexpr std::string_view kBusPeerCharacters =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";

inline bool busPeerName(std::string_view name) {
    return !name.empty() && name.size() <= kMaxBusPeerBytes &&
           name.find_first_not_of(kBusPeerCharacters) == name.npos;
}

// A sender as an envelope on the bus may name it: a peer name's characters, of any length (a service's hook may have
// a name longer than an AI's), or one holding '/'. No AI outside Nexus may have '/' in its name (owner, 2026-11-30),
// so such mail is refused, never delivered (BusInbox::receive); it is read whole, so that it is acknowledged and
// refused rather than left to block every message behind it in the inbox.
inline bool busEnvelopeSender(std::string_view name) {
    return !name.empty() &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/") == name.npos;
}

// The name a Nexus AI goes by on the message bus outside Nexus: the one place it is made (its inbox's hook, and a
// send it makes to an AI outside Nexus, server/bus_relay.h). With the prefixed names (the server's bus-names setting,
// server/home.h), kNativeBusPrefix + name, "nexus/rowan" (owner, 2026-11-30: "Friends/AIs inside nexus will have
// their names prefixed as nexus/*"), which nova-bus takes from nova-tools after v2.0.93; else the bare name, as before.
inline std::string outsideBusName(std::string_view ai, bool prefixed) {
    return prefixed ? std::string(kNativeBusPrefix) + std::string(ai) : std::string(ai);
}

// nova-bus acts as a prefixed name only for the Nexus server, which says so with this flag; nova-bus takes it only
// where the server's mark file is (server/bus_listener.h busNamesMark).
inline constexpr std::string_view kNexusServerFlag = "--nexus-server";

// What the prefixed names need on a machine, in the words the server's reports use.
inline constexpr std::string_view kPrefixedNamesNeed = "nova-tools after v2.0.93 and nova-sprint after v2.0.64";

// The words a nova-bus verb takes to act as the Nexus AI ai: --as and its outside name, and kNexusServerFlag with the
// prefixed names.
inline std::vector<std::string> outsideBusAs(std::string_view ai, bool prefixed) {
    std::vector<std::string> words{"--as", outsideBusName(ai, prefixed)};
    if (prefixed) words.emplace_back(kNexusServerFlag);
    return words;
}

// The line every delivered message's header carries with the time it was sent, in UTC: "Sent: 2026-12-01T14:03:07Z".
// The time it arrives is not the time it was sent: an hours-old queued message read as fresh beside live replies
// (Emma, 2026-12-01). A time not known (0) says so.
inline std::string busSentLine(std::uint64_t unixMs) {
    if (unixMs == 0) return "Sent: at a time not known";
    const std::time_t seconds = static_cast<std::time_t>(unixMs / 1000);
    std::tm utc{};
#if defined(_WIN32)
    if (gmtime_s(&utc, &seconds) != 0) return "Sent: at a time not known";
#else
    if (gmtime_r(&seconds, &utc) == nullptr) return "Sent: at a time not known";
#endif
    char text[32];
    if (std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) return "Sent: at a time not known";
    return std::string("Sent: ") + text;
}

// The time a message bus message was sent: its stream id ("1796003830024-0") begins with the Unix milliseconds the
// bus stamped it with when it was added. Nothing for an id that is not one.
inline std::optional<std::uint64_t> busStreamMs(std::string_view id) {
    const auto dash = id.find('-');
    if (dash == 0 || dash == id.npos) return std::nullopt;
    std::uint64_t ms = 0;
    const auto [end, ec] = std::from_chars(id.data(), id.data() + dash, ms);
    if (ec != std::errc{} || end != id.data() + dash) return std::nullopt;
    return ms;
}

// The header of a message from the message bus as the receiving AI is given it: who sent it, its id, when it was sent,
// what it replies to and its subject; then the body.
inline std::string busInboxPrompt(std::string_view from, std::string_view id, std::string_view replyTo,
                                  std::string_view subject, std::string_view body) {
    std::string prompt = "Message from " + std::string(from) + " on the message bus (id " + std::string(id) + ")";
    prompt += "\n" + busSentLine(busStreamMs(id).value_or(0));
    if (!replyTo.empty()) prompt += "\nIn reply to: " + std::string(replyTo);
    if (!subject.empty()) prompt += "\nSubject: " + std::string(subject);
    return prompt + "\n\n" + std::string(body);
}

// Whether a prompt is another AI's message as the server gives it to the AI: a Nexus AI's native send ("Nexus message
// from <name> (id nx-...)") or a message from the message bus ("Message from <name> on the message bus (id ...)").
inline bool busPrompt(std::string_view prompt) {
    const auto line = prompt.substr(0, prompt.find('\n'));
    return (line.starts_with("Nexus message from ") || line.starts_with("Message from ")) &&
           line.find(" (id ") != line.npos && line.ends_with(")") &&
           (line.starts_with("Nexus ") || line.find(" on the message bus (id ") != line.npos);
}

// Whether a line nova-bus printed says it does not know kNexusServerFlag: a nova-bus older than the prefixed names.
inline bool novaBusTooOld(std::string_view line) {
    return line.starts_with("nova-bus ") && line.find(": unknown flag --nexus-server") != line.npos;
}
} // namespace nexus::sync
