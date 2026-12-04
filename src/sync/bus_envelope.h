// What an AI of this Nexus is given of a message on the bus, from another AI of this Nexus (Hub::sendBus) or from
// outside it (server/bus_inbox.h BusInbox::receive); docs/accounts.md, "What an AI is given of a message". It reaches
// the AI as a prompt or into its running turn, in the same text channel as the person's words, so the text says whose
// it is in a form its sender cannot forge: a header (whose it is, its id, what it replies to: names and ids the server
// has checked), then everything the sender wrote, its subject on one line and its text whole, between two lines that
// hold a mark the server draws at random for that message and that nothing in the message holds, then Nexus's own
// words about it, if any. The sender cannot know the mark, so it can neither end its text early nor write past it: a
// line it wrote that reads as a header, a mark, Nexus's words or the person's stays inside, and is the sender's. A
// summary that seeds a fresh harness session carries the prompt again, its lines indented under "Message bus:"
// (summaryLines). A bus message still wakes its AI as before; only how its text is framed changed (audit BUS-1,
// 2026-11-30).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace nexus::sync {

// A subject as one line: each control character in it (C0, DEL, C1, and the line and paragraph separators U+2028 and
// U+2029) becomes a space, so that a subject never starts a line of its own (and a quoted line of a helper's, the same
// way). A byte that does not start a UTF-8 character is kept as it is (the callers refuse text that is not UTF-8).
std::string busSubjectLine(std::string_view subject);

// Whether a subject is one line as it is (busSubjectLine would change nothing): a send refuses any other.
bool busSubjectOneLine(std::string_view subject);

struct BusEnvelope {
    std::string head;       // the first line: whose message it is and its id
    std::string sender;     // the sender's name, as the framing names it
    std::string replyTo;    // the id it replies to; empty for none
    std::string subject;    // shown on one line (busSubjectLine); empty for none
    std::string text;       // the sender's text, whole
    std::string attachment; // instead of the text: the server's path of the file that holds it, as the AI reads it
    std::string note;       // Nexus's own words about the message, after the sender's text; empty for none
};

// The prompt for `envelope`, its mark drawn from `draw` (64 bits at a time) until no field of the envelope holds it.
// The default draws from the system's random source.
std::string busPrompt(const BusEnvelope& envelope, const std::function<std::uint64_t()>& draw);
std::string busPrompt(const BusEnvelope& envelope);

// A conversation entry's text as it stands in a summary that seeds a fresh harness session (server/drivers.cpp
// summaryOf), a bus message's prompt among them: each line after its first indented by two spaces under the line that
// says whose the entry is, so that nothing in it starts a line that reads as an entry of its own ("The person: ...") or
// as Nexus's ("[nexus: ...]"). Every break a model may read as a new line starts one: \r\n (one break), \r, \n, \v, \f,
// U+0085, U+2028 and U+2029.
std::string summaryLines(std::string_view text);

} // namespace nexus::sync
