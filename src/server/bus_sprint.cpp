#include "server/bus_sprint.h"

#include "pr/json.h"
#include "sync/bus_envelope.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <system_error>
#include <utility>
#include <vector>

namespace nexus::server {

namespace {

using namespace std::chrono_literals;

PrStringView pr(std::string_view s) { return PrStringView{s.data(), s.size()}; }

std::string_view view(PrStringView s) { return s.data == nullptr ? std::string_view() : std::string_view(s.data, s.size); }

// A JSON string, escaped as Prax's writer escapes it.
std::string jsonString(std::string_view s) {
    PrJsonWriter* w = prJsonWriterCreate();
    prJsonWriterString(w, pr(s));
    std::string out(view(prJsonWriterText(w)));
    prJsonWriterDestroy(w);
    return out;
}

// nova-bus's escapes for one field of a message's line, both ways (nova-sprint's busEscape and busUnescape).
std::string escaped(std::string_view field) {
    std::string out;
    for (const char c : field) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out += c;
        }
    }
    return out;
}

std::string unescaped(std::string_view field) {
    std::string out;
    for (std::size_t i = 0; i < field.size(); ++i) {
        if (field[i] != '\\' || i + 1 == field.size()) {
            out += field[i];
            continue;
        }
        switch (field[++i]) {
        case '\\': out += '\\'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        default: out += '\\'; out += field[i];
        }
    }
    return out;
}

// The lines of `text`, split at each newline.
std::vector<std::string_view> linesOf(std::string_view text) {
    std::vector<std::string_view> lines;
    for (;;) {
        const auto eol = text.find('\n');
        lines.push_back(text.substr(0, eol));
        if (eol == text.npos) return lines;
        text.remove_prefix(eol + 1);
    }
}

bool blank(std::string_view line) { return line.find_first_not_of(" \t\r") == line.npos; }

// A nag's line: the ready nudge (steps/hand.go) and the merge queue's nag (steps/nag.go), the two nova-sprint sends as
// NUDGE.
bool nagLine(std::string_view line) { return line.starts_with("NUDGE ") || line.starts_with("MERGING "); }

// The first line of `text` that is not blank, at most `most` bytes of it, cut at a character's start, on one line: each
// control character in it is a space (sync::busSubjectLine), so that where Nexus quotes it (its note on a deal it
// could not take, which stands after the sprint's text; the server's log) it never starts a line of its own.
std::string firstLine(std::string_view text, std::size_t most) {
    for (const std::string_view line : linesOf(text)) {
        if (blank(line)) continue;
        if (line.size() <= most) return sync::busSubjectLine(line);
        std::size_t cut = most;
        while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) --cut;
        return sync::busSubjectLine(line.substr(0, cut)) + "...";
    }
    return {};
}

// A card's reference as nova-sprint writes it in a take, `<card>@<generation>` ("c1@2"), quoted for a shell or not: the
// card's id in nova's name characters, the generation in digits. Nothing else is one, so that a reference Nexus repeats
// in its own note is never more than that.
bool cardRef(std::string_view ref) {
    if (ref.size() >= 2 && ref.front() == '\'' && ref.back() == '\'') ref = ref.substr(1, ref.size() - 2);
    const auto at = ref.find('@');
    return at != 0 && at != ref.npos && at + 1 < ref.size() && ref.size() <= 128 &&
           ref.substr(0, at).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
               ref.npos &&
           ref.substr(at + 1).find_first_not_of("0123456789") == ref.npos;
}

// nova-secrets exec's own line, which the sprint helper puts on its standard error (seat, key count, command; never a
// value): for the server's log, never the AI (as drivers/claude/src/tool-helper.ts startedLines).
constexpr std::string_view kStarted = "SECRETS EXEC STARTING ";

std::string withoutStarted(std::string_view err) {
    std::string kept;
    for (const std::string_view line : linesOf(err)) {
        if (line.starts_with(kStarted)) continue;
        if (!kept.empty()) kept += '\n';
        kept += line;
    }
    return kept;
}

// How the helper's wake ended, for the server's log.
std::string ended(const CommandResult& wake) {
    switch (wake.end) {
    case CommandResult::End::NotFound:
    case CommandResult::End::NotStarted: return "could not be started";
    case CommandResult::End::TimedOut: return "was ended at its deadline";
    case CommandResult::End::Signaled: return "was ended by signal " + std::to_string(wake.code);
    case CommandResult::End::Exited: break;
    }
    return "exited " + std::to_string(wake.code);
}

// A deal's card, from its reference: <card>@<generation>, as nova-sprint quotes it for a shell.
std::string_view cardOf(std::string_view ref) {
    if (ref.size() >= 2 && ref.front() == '\'' && ref.back() == '\'') ref = ref.substr(1, ref.size() - 2);
    return ref.substr(0, ref.find('@'));
}

} // namespace

BusAdmit busAdmit(std::string_view from, bool retained) {
    if (retained || from.find('/') != from.npos) return BusAdmit::Filter;
    return from == kSprintBusName ? BusAdmit::Sprint : BusAdmit::Roster;
}

SprintSorted sortSprintMail(std::string_view subject, std::string_view body) {
    SprintSorted out;
    if (subject == "NUDGE") {
        out.kind = SprintMail::Quiet;
        for (const std::string_view line : linesOf(body))
            if (nagLine(line)) ++out.nags;
        out.nags = std::max<std::uint64_t>(out.nags, 1);
        return out;
    }
    if (subject != "SPRINT") {
        out.kind = subject == "DEAL" ? SprintMail::Take : SprintMail::Turn;
        out.body = std::string(body);
        return out;
    }
    bool deal = false, kept = false, said = false;
    for (const std::string_view line : linesOf(body)) {
        if (nagLine(line)) {
            ++out.nags;
            continue;
        }
        if (kept) out.body += '\n';
        out.body += line;
        kept = true;
        said = said || !blank(line);
        deal = deal || line.starts_with("DEAL ");
    }
    if (!said) {
        out.body.clear();
        out.kind = SprintMail::Quiet;
    } else {
        out.kind = deal ? SprintMail::Take : SprintMail::Turn;
    }
    return out;
}

std::string sprintTakeRef(std::string_view line, std::string_view ai) {
    constexpr std::string_view kTake = "nova-sprint take ";
    const auto at = line.find(kTake);
    if (at == line.npos) return {};
    std::string_view rest = line.substr(at + kTake.size());
    std::vector<std::string_view> words;
    constexpr std::string_view kSpace = " \t\r\n\v\f";
    while (words.size() < 5) {
        const auto start = rest.find_first_not_of(kSpace);
        if (start == rest.npos) break;
        rest.remove_prefix(start);
        const auto end = rest.find_first_of(kSpace);
        words.push_back(rest.substr(0, end));
        rest = end == rest.npos ? std::string_view() : rest.substr(end);
    }
    if (words.size() < 5) return {};
    std::string_view as, epoch;
    for (const std::size_t flag : {std::size_t{1}, std::size_t{3}}) {
        if (words[flag] == "--as") as = words[flag + 1];
        if (words[flag] == "--epoch") epoch = words[flag + 1];
    }
    if (as != ai || epoch.empty() || !cardRef(words[0])) return {};
    return std::string(words[0]);
}

std::string sprintWakeRequest(const BusMessage& message) {
    const std::string line = escaped(message.id) + "\t" + escaped(message.from) + "\t" +
                             (message.replyTo.empty() ? std::string("-") : escaped(message.replyTo)) + "\t" +
                             escaped(message.subject) + "\t" + escaped(message.body) + "\n";
    return "{\"action\":\"wake\",\"args\":[],\"stdin\":" + jsonString(line) + "}";
}

SprintShown sprintTaken(std::string_view ai, const BusMessage& message, const CommandResult& wake, int seconds) {
    const auto notTaken = [&](const std::string& why) {
        return SprintShown{message.body, "nexus could not take this deal for you (" + why +
                                             "); take it with nexus_sprint, as it says."};
    };
    switch (wake.end) {
    case CommandResult::End::NotFound:
    case CommandResult::End::NotStarted: return notTaken("the sprint helper, nexus-sprint, could not be started");
    case CommandResult::End::TimedOut:
        return notTaken("the take did not finish within " + std::to_string(seconds) +
                        " s, so it may have been taken; nexus_sprint next shows your hand");
    case CommandResult::End::Signaled: return notTaken("the sprint helper was ended by signal " + std::to_string(wake.code));
    case CommandResult::End::Exited: break;
    }
    if (wake.code != 0) {
        const std::string said = firstLine(wake.out.empty() ? withoutStarted(wake.err) : wake.out, 200);
        return notTaken("the sprint helper exited " + std::to_string(wake.code) + (said.empty() ? "" : ": " + said));
    }
    // wake prints the message back as one line, as it read it but for the body. Anything else the helper printed (it
    // gives nova-sprint's standard error with its output) is skipped.
    const std::string head = escaped(message.id) + "\t" + std::string(kSprintBusName) + "\t";
    std::optional<std::string> shown;
    for (const std::string_view line : linesOf(wake.out)) {
        if (!line.starts_with(head)) continue;
        std::vector<std::string_view> fields;
        std::size_t at = 0;
        for (auto tab = line.find('\t'); tab != line.npos && fields.size() < 4; tab = line.find('\t', at)) {
            fields.push_back(line.substr(at, tab - at));
            at = tab + 1;
        }
        fields.push_back(line.substr(at));
        if (fields.size() != 5) continue;
        shown = unescaped(fields[4]);
        break;
    }
    if (!shown) return notTaken("the sprint helper's answer did not read as the message");
    const std::vector<std::string_view> lines = linesOf(*shown);
    // A deal that wake answered with nova-sprint's refusal goes at the end of the sprint's text, as the sprint
    // wrote it: it is the sprint's, and stays inside its text; Nexus's note says only where it is.
    std::string text = *shown, notes;
    const auto note = [&notes](const std::string& words) { notes += (notes.empty() ? "" : "\n\n") + words; };
    for (const std::string_view line : linesOf(message.body)) {
        const std::string ref = sprintTakeRef(line, ai);
        if (ref.empty()) continue;
        const std::string receipt = "TAKEN " + std::string(cardOf(ref)) + " ";
        if (std::ranges::any_of(lines, [&](std::string_view l) { return l.starts_with(receipt); })) continue;
        if (std::ranges::find(lines, line) != lines.end()) {
            note("nexus could not take " + ref + " for you: nova-sprint's wake had no time left for its take, so its "
                 "line is as the sprint wrote it. Take it as it says.");
        } else {
            text += "\n" + std::string(line);
            note("nexus could not take " + ref + " for you: nova-sprint's answer is in its place, and the deal as the "
                 "sprint wrote it is at the end of the sprint's text. Take it as it says.");
        }
    }
    return SprintShown{text, notes};
}

SprintDesk::SprintDesk(std::string helper, std::string services, Runner run, Spawn spawn,
                       std::function<void(const std::string&)> report)
    : helper_(std::move(helper)), services_(std::move(services)), run_(std::move(run)), spawn_(std::move(spawn)),
      report_(std::move(report)) {}

void SprintDesk::count(const std::string& ai, const BusMessage& message, std::uint64_t nags) {
    std::string& last = counted_[ai];
    if (last == message.id) return;
    last = message.id;
    std::uint64_t& total = nags_[ai];
    const std::uint64_t before = total;
    total += nags;
    if (!report_ || std::bit_width(before) == std::bit_width(total)) return;
    std::string latest;
    for (const std::string_view line : linesOf(message.body))
        if (nagLine(line)) latest = firstLine(line, 200);
    if (latest.empty()) latest = firstLine(message.body, 200);
    report_(ai + ": " + std::to_string(total) + (total == 1 ? " nag" : " nags") + " from " +
            std::string(kSprintBusName) + " counted, never a turn, never shown and never kept (NUDGE and MERGING); "
            "the latest, in message " + message.id + ": " + latest);
}

SprintDesk::Step SprintDesk::receive(const std::string& ai, const std::string& dir, const BusMessage& message,
                                     SprintShown* shown) {
    SprintSorted sorted = sortSprintMail(message.subject, message.body);
    if (sorted.nags > 0) count(ai, message, sorted.nags);
    switch (sorted.kind) {
    case SprintMail::Quiet: return Step::Quiet;
    case SprintMail::Turn: *shown = SprintShown{std::move(sorted.body), {}}; return Step::Show;
    case SprintMail::Take: break;
    }
    BusMessage deal = message;
    deal.body = std::move(sorted.body);
    auto take = takes_.find(ai);
    if (take != takes_.end() && take->second.id != message.id) {
        // The hook delivers one message at a time: one of another id means the one before is done with. A take still
        // running ends first, so that it is never cut and never runs beside another of the same AI.
        if (!take->second.shown && take->second.wake.wait_for(0ms) != std::future_status::ready) return Step::Wait;
        takes_.erase(take);
        take = takes_.end();
    }
    if (take == takes_.end()) {
        if (helper_.empty() || !run_) {
            *shown = sprintTaken(ai, deal, CommandResult{}, kTakeSeconds);
            return Step::Show;
        }
        // As a driver runs it for nexus_sprint: no environment, the AI's name, the services.json, the AI's directory.
        const nexus::Command wake{"/usr/bin/env", {"-i", helper_, "mcp-call", ai, services_, dir},
                           "nexus-sprint mcp-call " + ai + " (wake)"};
        std::function<CommandResult()> job = [run = run_, wake, request = sprintWakeRequest(deal)] {
            return run(wake, kTakeSeconds, request);
        };
        try {
            std::future<CommandResult> running = spawn_ ? spawn_(std::move(job))
                                                         : std::async(std::launch::async, std::move(job));
            take = takes_.emplace(ai, Take{message.id, std::move(running), {}}).first;
        } catch (const std::system_error&) {
            *shown = sprintTaken(ai, deal, CommandResult{}, kTakeSeconds);
            return Step::Show;
        }
    }
    if (!take->second.shown) {
        if (take->second.wake.wait_for(0ms) != std::future_status::ready) return Step::Wait;
        const CommandResult wake = take->second.wake.get();
        take->second.shown = sprintTaken(ai, deal, wake, kTakeSeconds);
        if (report_) {
            for (const std::string_view line : linesOf(wake.err))
                if (line.starts_with(kStarted)) report_(ai + ": nexus-sprint wake: " + std::string(line));
            report_(ai + ": message " + message.id + " from " + std::string(kSprintBusName) + ", " + message.subject +
                    ", went to nexus-sprint wake to take its deals before it is shown, which " + ended(wake));
        }
    }
    *shown = *take->second.shown;
    return Step::Show;
}

std::uint64_t SprintDesk::nags(const std::string& ai) const {
    const auto n = nags_.find(ai);
    return n == nags_.end() ? 0 : n->second;
}

std::string SprintDesk::taking(const std::string& ai) const {
    const auto take = takes_.find(ai);
    return take == takes_.end() ? std::string() : take->second.id;
}

void SprintDesk::rehook(const std::string& ai) {
    std::erase_if(rehooks_, [](const auto& running) { return running.wait_for(0ms) == std::future_status::ready; });
    if (helper_.empty() || !run_) return;
    // As the wake runs it: no environment; the server's own mode of the helper, which no driver runs for an AI.
    const nexus::Command command{"/usr/bin/env", {"-i", helper_, "rehook", ai, services_}, "nexus-sprint rehook " + ai};
    std::function<CommandResult()> job = [run = run_, report = report_, command, ai] {
        CommandResult result = run(command, kRehookSeconds, "");
        if (report) {
            const std::string said = firstLine(result.out.empty() ? withoutStarted(result.err) : result.out, 200);
            report(ai + ": its bus hook claimed the name again, so nexus-sprint rehook ran, which " + ended(result) +
                   (said.empty() ? "" : ": " + said));
        }
        return result;
    };
    try {
        rehooks_.push_back(spawn_ ? spawn_(std::move(job)) : std::async(std::launch::async, std::move(job)));
    } catch (const std::system_error&) {
        if (report_) report_(ai + ": its bus hook claimed the name again, and nexus-sprint rehook could not be started");
    }
}

} // namespace nexus::server
