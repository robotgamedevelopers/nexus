// nexus application, layer A9: what nexus_own list and a return summary say is in flight for an AI, in v1.0.80's words and
// order (src/sync/ledger.cpp:239-317 renderLedger). Text only: whoever knows a part fills it, and the order is here.
// Header-only, with nothing but the standard library, so the bus's side and the engine can both use it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::bus {

// The most messages, or other conversations, each part names one by one; the rest are counted (v1 kMaxLedgerMail).
inline constexpr std::size_t kMaxLedgerMail = 20;
// In a return summary what the AI sent, and its other conversations not at work, are old: the newest few are named (v1's).
inline constexpr std::size_t kReturnSentNamed = 3;
inline constexpr std::size_t kReturnOthersNamed = 5;
inline constexpr const char* kLedgerHead = "[nexus: your ledger]";

struct LedgerView {
    struct Mail {
        std::string who;      // the sender of one that waits, the recipient of one sent
        std::string subject;
        std::string sent;     // a UTC time
        std::string where;    // where it is
        std::string id{};     // of one sent
    };
    std::vector<std::string> changed;     // what changed while the AI was away, a sentence each
    std::vector<std::string> unavailable; // the collaborators who are not there, a sentence each
    std::vector<Mail> waiting;            // for the AI, oldest first
    std::size_t person_queued = 0;        // the person's prompts that wait for it
    std::vector<std::string> ended_work;  // lines as they are shown, their marks with them
    std::vector<std::string> working;     // its other conversations at work
    std::vector<std::string> owned;       // what it declared (owned_line), oldest first
    std::size_t owned_folded = 0;         // more of it, that an earlier summary named and that has not changed
    std::vector<std::string> others;      // its other conversations not at work: not in flight
    std::vector<Mail> sent;               // not yet given to their recipients, oldest first
    std::string presence = "on duty";

    [[nodiscard]] bool in_flight() const {
        return !waiting.empty() || person_queued != 0 || !ended_work.empty() || !working.empty() || !owned.empty() ||
               owned_folded != 0 || !sent.empty();
    }
};

// One declaration. `until` and `declared` are UTC times; `until` is empty when none was given.
inline std::string owned_line(const std::string& id, const std::string& what, const std::string& declared,
                              const std::string& until, bool past_until, const std::string& how_to_stop) {
    std::string line = id + ": " + what + " (declared " + (declared.empty() ? std::string("a time not known") : declared);
    if (!until.empty()) line += (past_until ? ", past its until time " : ", until ") + until;
    return line + "). To stop: " + (how_to_stop.empty() ? std::string("not given") : how_to_stop) +
           ". Its state now: unknown to nexus, which cannot see it; check it before starting it again";
}

// `sent_named`, `others_named`: how many of those it names, the newest.
inline std::string render_ledger(const LedgerView& view, std::string_view head, std::size_t sent_named = kMaxLedgerMail,
                                 std::size_t others_named = kMaxLedgerMail) {
    std::string out(head);
    const auto lines = [&out](const std::vector<std::string>& all) {
        for (const std::string& line : all) out += "\n- " + line;
    };
    if (!view.changed.empty()) {
        out += "\nWhat changed while you were away:";
        lines(view.changed);
    }
    if (!view.unavailable.empty()) {
        out += "\nCollaborator availability:";
        lines(view.unavailable);
    }
    if (!view.waiting.empty() || view.person_queued != 0) {
        out += "\nWaiting for you, oldest first:";
        std::map<std::string, std::string> last_from;
        for (std::size_t i = 0; i < view.waiting.size(); ++i) {
            const LedgerView::Mail& m = view.waiting[i];
            if (i == kMaxLedgerMail) {
                out += "\n- and " + std::to_string(view.waiting.size() - kMaxLedgerMail) + " more";
                break;
            }
            out += "\n- from " + m.who + ", sent " + m.sent + ", \"" + m.subject + "\"";
            if (const auto before = last_from.find(m.who); before != last_from.end()) {
                out += " (follows " + m.who + "'s message of " + before->second + ")";
            }
            if (!m.where.empty()) out += " [" + m.where + "]";
            last_from[m.who] = m.sent;
        }
        if (view.person_queued != 0) {
            out += "\n- the person: " + std::to_string(view.person_queued) +
                   (view.person_queued == 1 ? " prompt queued" : " prompts queued");
        }
    }
    if (!view.ended_work.empty()) {
        out += "\nWhat became of your previous drivers' background work, not yet confirmed received:";
        for (const std::string& line : view.ended_work) out += "\n" + line;
    }
    if (!view.working.empty() || !view.owned.empty() || view.owned_folded != 0) {
        out += "\nWhat you left running:";
        lines(view.working);
        lines(view.owned);
        if (view.owned_folded != 0) {
            out += "\n- and " + std::to_string(view.owned_folded) +
                   " more you declared, named in an earlier summary and unchanged since; nexus_own list names every one";
        }
    }
    if (!view.others.empty()) {
        const std::size_t named = std::min(others_named, view.others.size());
        out += "\nYour other conversations, not working now";
        if (named < view.others.size()) {
            out += " (" + std::to_string(view.others.size()) + "; the newest " + std::to_string(named) + " named here, up to " +
                   std::to_string(kMaxLedgerMail) + " in nexus_own list)";
        }
        out += ":";
        for (std::size_t i = view.others.size() - named; i < view.others.size(); ++i) out += "\n- " + view.others[i];
    }
    if (!view.sent.empty()) {
        const std::size_t named = std::min(sent_named, view.sent.size());
        out += named < view.sent.size()
                   ? "\nYou sent " + std::to_string(view.sent.size()) +
                         " messages not yet given to their recipients; the newest " + std::to_string(named) +
                         " named here, every one in nexus_own list, each one's place by nexus_bus_status delivery with its id:"
                   : std::string("\nYou sent, not yet given to its recipient:");
        for (std::size_t i = view.sent.size() - named; i < view.sent.size(); ++i) {
            const LedgerView::Mail& m = view.sent[i];
            out += "\n- to " + m.who + ", sent " + m.sent + ", \"" + m.subject + "\"";
            if (!m.id.empty()) out += " (id " + m.id + ")";
            out += ": " + m.where;
        }
    }
    if (!view.in_flight()) out += "\nNothing is in flight.";
    return out + "\nYour presence: " + view.presence + ".";
}

}  // namespace nexus::app::bus
