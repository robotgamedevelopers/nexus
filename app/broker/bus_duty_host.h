// nexus application, layers A7+A9: nexus_duty kept by the bus. The presence, its until and note, and the holding of other
// AIs' messages while off are BusEngine::set_duty's (app/bus/bus.cpp); this gives v1's checks in v1's order and v1's
// answers (src/sync/hub.cpp Hub::setDuty), and on coming back from off v1's return summary (src/sync/ledger.cpp
// renderLedger with kReturnHead), drawn from the bus.
// Header-only: include it only where both nexus_app_broker and nexus_app_bus are linked (the engine, its tests).
#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/broker/duty_tool.h"
#include "app/bus/bus.h"
#include "app/bus/presence.h"

namespace nexus::app::broker {

// v1's return summary (src/sync/ledger.h).
inline constexpr const char* kReturnHead = "[nexus: since you were last here]";
inline constexpr std::size_t kMaxLedgerMail = 20;
inline constexpr std::size_t kReturnSentNamed = 3;

// v1 oneLine (src/sync/ledger.cpp): not empty, at most `bytes`, no C0 control or DEL, not only spaces.
inline bool v1_one_line(std::string_view text, std::size_t bytes) {
    if (text.empty() || text.size() > bytes) return false;
    bool blank = true;
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return false;
        if (c != ' ') blank = false;
    }
    return !blank;
}

class BusDutyHost final : public DutyHost {
public:
    BusDutyHost(bus::BusEngine& bus, const bus::Clock& clock) : bus_(bus), clock_(clock) {}

    DutyAnswer duty(const DutyAsk& ask) override {
        std::lock_guard<std::mutex> lock(mu_);
        const std::uint64_t now = clock_.now_ms();
        if (!configured(ask.ai)) return {false, kDutyCallerRefusal};
        const bus::Presence was = bus_.presence(ask.ai);
        if (ask.state.empty()) return {true, "Your presence: " + bus::presence_line(was, now) + "."};
        const std::optional<bus::Duty> duty = bus::duty_named(ask.state);
        if (!duty || ask.state == "on duty" || ask.state == "off duty") {
            return {false, kDutyStateRefusal};
        }
        // v1's order: until, then note; nothing is kept before every field is checked.
        if (!ask.until.empty() && !bus::until_of(ask.until, now)) return {false, kDutyUntilRefusal};
        if ((ask.has_note || !ask.note.empty()) && !v1_one_line(ask.note, kMaxDutyNoteBytes)) {
            return {false, kDutyNoteRefusal};
        }
        std::string bus_summary;  // asked for so the bus does not also put its own summary on the next wake
        const bus::Status st =
            bus_.set_duty(ask.ai, *duty, ask.until, ask.note, session_of(ask.session_id), &bus_summary);
        if (!st.ok) {
            if (st.code == "bad_until") return {false, kDutyUntilRefusal};
            if (st.code == "bad_note") return {false, kDutyNoteRefusal};
            if (st.code == "unknown_ai") return {false, kDutyCallerRefusal};
            return {false, "Your presence was not kept: " + st.message};
        }
        const bus::Presence next = bus_.presence(ask.ai);
        const std::string set = "You are " + bus::presence_line(next, now) + ".";
        if (was.duty != bus::Duty::Off || next.duty == bus::Duty::Off) {
            if (next.duty == bus::Duty::Off) return {true, set + kDutyOffAnswer};
            if (next.duty == bus::Duty::Available) return {true, set + kDutyAvailableAnswer};
            return {true, set};
        }
        // Back from off duty: the answer is the return summary; what was held goes to the AI now (the bus releases it).
        return {true, return_summary(ask.ai, set + " You were off duty since " + bus::utc_time(was.since_ms) + ".",
                                     next, now)};
    }

private:
    struct Mail {
        std::string who, sent, subject, where, id;
    };

    static bool undelivered(bus::MessageStage s) {
        switch (s) {
            case bus::MessageStage::Queued:
            case bus::MessageStage::Held:
            case bus::MessageStage::TakenPending:
            case bus::MessageStage::WakeFailed:
                return true;
            case bus::MessageStage::Delivered:
            case bus::MessageStage::Unknown:
            case bus::MessageStage::Returned:
            case bus::MessageStage::Refused:
                return false;
        }
        return false;
    }

    static bool same_ai(std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const auto lo = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
            if (lo(a[i]) != lo(b[i])) return false;
        }
        return true;
    }

    bool configured(const std::string& ai) const {
        if (ai.empty()) return false;
        const bus::BusState st = bus_.snapshot();
        for (const auto& a : st.ais) {
            if (!a.removed && same_ai(a.name, ai)) return true;
        }
        return false;
    }

    // v1 renderLedger(view, kReturnHead, kReturnSentNamed) over what the bus knows: what changed, who waits for the
    // AI (oldest first, "follows"), what it sent not yet given, "Nothing is in flight." and its presence.
    std::string return_summary(const std::string& ai, const std::string& changed, const bus::Presence& presence,
                               std::uint64_t now) const {
        const bus::BusState st = bus_.snapshot();
        std::vector<const bus::BusMessage*> in, out_msgs;
        for (const auto& m : st.messages) {
            if (!undelivered(m.stage)) continue;
            if (same_ai(m.to_ai, ai) && !m.from_timer) in.push_back(&m);
            else if (same_ai(m.from_ai, ai) && !m.from_timer) out_msgs.push_back(&m);
        }
        const auto by_time = [](const bus::BusMessage* a, const bus::BusMessage* b) {
            return a->sent_at_ms != b->sent_at_ms ? a->sent_at_ms < b->sent_at_ms : a->seq < b->seq;
        };
        std::stable_sort(in.begin(), in.end(), by_time);
        std::stable_sort(out_msgs.begin(), out_msgs.end(), by_time);
        const std::string held_where = presence.duty == bus::Duty::Off ? "held by nexus until you are back on duty"
                                                                         : "held by nexus";
        std::string text(kReturnHead);
        text += "\nWhat changed while you were away:\n- " + changed;
        if (!in.empty()) {
            text += "\nWaiting for you, oldest first:";
            std::map<std::string, std::string> last_from;
            for (std::size_t i = 0; i < in.size(); ++i) {
                if (i == kMaxLedgerMail) {
                    text += "\n- and " + std::to_string(in.size() - kMaxLedgerMail) + " more";
                    break;
                }
                const auto& m = *in[i];
                const std::string sent = bus::utc_time(m.sent_at_ms);
                text += "\n- from " + m.from_ai + ", sent " + sent + ", \"" + m.subject + "\"";
                if (const auto before = last_from.find(m.from_ai); before != last_from.end()) {
                    text += " (follows " + m.from_ai + "'s message of " + before->second + ")";
                }
                text += " [" + held_where + "]";
                last_from[m.from_ai] = sent;
            }
        }
        if (!out_msgs.empty()) {
            const std::size_t named = std::min(kReturnSentNamed, out_msgs.size());
            text += "\n";
            text += named < out_msgs.size()
                        ? "You sent " + std::to_string(out_msgs.size()) +
                              " messages not yet given to their recipients; the newest " + std::to_string(named) +
                              " named here, every one in nexus_own list, each one's place by nexus_bus_status "
                              "delivery with its id:"
                        : std::string("You sent, not yet given to its recipient:");
            for (std::size_t i = out_msgs.size() - named; i < out_msgs.size(); ++i) {
                const auto& m = *out_msgs[i];
                text += "\n- to " + m.to_ai + ", sent " + bus::utc_time(m.sent_at_ms) + ", \"" + m.subject + "\"";
                if (!m.id.empty()) text += " (id " + m.id + ")";
                text += ": " + bus_.delivery_status(ai, m.id);
            }
        }
        if (in.empty() && out_msgs.empty()) text += "\nNothing is in flight.";
        text += "\nYour presence: " + bus::presence_line(presence, now) + ".";
        return text;
    }

    // The bus session the caller's conversation is, when the broker was given it (decimal).
    static std::uint64_t session_of(const std::string& id) {
        std::uint64_t n = 0;
        const char* end = id.data() + id.size();
        const auto r = std::from_chars(id.data(), end, n);
        return (r.ec == std::errc{} && r.ptr == end) ? n : 0;
    }

    std::mutex mu_;
    bus::BusEngine& bus_;
    const bus::Clock& clock_;
};

}  // namespace nexus::app::broker
