// nexus application, layers A7+A9: nexus_duty kept by the bus. The presence, its until and note, and the holding of other
// AIs' messages while off are BusEngine::set_duty's (app/bus/bus.cpp); this gives v1's checks in v1's order and v1's
// answers (src/sync/hub.cpp Hub::setDuty), and on coming back from off v1's return summary (src/sync/ledger.cpp
// renderLedger with kReturnHead), drawn from the bus.
// Header-only: include it only where both nexus_app_broker and nexus_app_bus are linked (the engine, its tests).
#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/broker/bus_mcp.h"
#include "app/broker/duty_tool.h"
#include "app/bus/bus.h"
#include "app/bus/presence.h"

namespace nexus::app::broker {

// v1's return summary (src/sync/ledger.h); its body is render_ledger's (ledger_view.h).
inline constexpr const char* kReturnHead = "[nexus: since you were last here]";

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

inline std::string v1_time_of(std::uint64_t ms) {
    if (ms == 0) return "at a time not known (before the server last started)";
    return "at " + bus::utc_time(ms);
}

using HeldByDriver = bus::HeldByDriver;
using HeldByDriverFn = std::function<std::vector<HeldByDriver>(std::uint64_t session)>;

inline const HeldByDriver* held_delivery(const std::vector<HeldByDriver>& held, const bus::BusMessage& m) {
    if (m.stage != bus::MessageStage::Delivered || m.attempt == 0) return nullptr;
    for (const HeldByDriver& h : held) {
        if (h.attempt == m.attempt) return &h;
    }
    return nullptr;
}

// v1 Hub::busDelivery's (src/sync/hub.cpp, v1.0.80): how long, in whole minutes.
inline std::string v1_held_minutes(std::uint64_t since, std::uint64_t now) {
    if (since == 0) return "for a time not known";
    const std::uint64_t m = now > since ? (now - since) / 60'000 : 0;
    return m == 0 ? std::string("for under a minute") : "for " + std::to_string(m) + " min";
}

// How many messages the running turn holds, and since when the oldest (0: not known).
struct HeldInTurn {
    std::size_t count = 0;
    std::uint64_t oldest = 0;
};
inline HeldInTurn held_in_turn(const bus::BusState& st, const std::vector<HeldByDriver>& held) {
    HeldInTurn out;
    for (const HeldByDriver& h : held) {
        if (h.queued) continue;
        std::size_t of_it = 0;
        for (const auto& m : st.messages) {
            if (h.attempt == 0 || m.attempt != h.attempt || m.stage != bus::MessageStage::Delivered) continue;
            ++of_it;
            if (m.delivered_at_ms != 0 && (out.oldest == 0 || m.delivered_at_ms < out.oldest)) out.oldest = m.delivered_at_ms;
        }
        out.count += std::max<std::size_t>(1, of_it);
    }
    return out;
}

inline std::string v1_stage_line(const bus::BusState& st, const bus::BusMessage& m,
                                 const std::vector<HeldByDriver>& held = {}, std::uint64_t now = 0) {
    const bool person_stopped = st.stopped.count(bus::ascii_lower(m.to_ai)) != 0;
    std::string stopped_suffix;
    if (person_stopped) {
        stopped_suffix = " STOPPED: the person stopped " + m.to_ai +
                        ", so that turn opens only once the person prompts " + m.to_ai +
                        ". There is no need to send it again.";
    }
    switch (m.stage) {
        case bus::MessageStage::Held:
            return "QUEUED since " + bus::utc_time(m.sent_at_ms) + ": nexus holds it. " +
                   m.hold_reason;
        case bus::MessageStage::Queued:
        case bus::MessageStage::TakenPending: {
            const std::uint64_t when = m.stage == bus::MessageStage::Queued
                                           ? m.sent_at_ms
                                           : (m.given_at_ms != 0 ? m.given_at_ms : m.sent_at_ms);
            std::string line = "QUEUED " + v1_time_of(when) + ": given to " + m.to_ai + "'s driver, for its next turn.";
            if (const HeldInTurn turn = held_in_turn(st, held); turn.count != 0) {
                line += " " + m.to_ai + "'s running turn holds " + std::to_string(turn.count) +
                        " message(s) its harness has not taken in (the oldest held " + v1_held_minutes(turn.oldest, now) +
                        "), so this one waits for that turn to end, however long its work runs.";
            }
            return line + stopped_suffix;
        }
        case bus::MessageStage::Delivered:
            if (const HeldByDriver* h = held_delivery(held, m)) {
                if (h->queued) {
                    return "QUEUED " + v1_time_of(m.delivered_at_ms) + ": given to " + m.to_ai +
                           "'s driver, for its next turn." + stopped_suffix;
                }
                return "WRITTEN " + v1_time_of(m.delivered_at_ms) + " into " + m.to_ai + "'s running turn, but " + m.to_ai +
                       "'s harness has not taken it in (held by its driver " + v1_held_minutes(m.delivered_at_ms, now) + ", " +
                       std::to_string(held_in_turn(st, held).count) + " message(s) so held), so " + m.to_ai +
                       " has not read it. It goes in when the harness takes input again, or first in " + m.to_ai +
                       "'s next turn. There is no need to send it again.";
            }
            return "DELIVERED " + v1_time_of(m.delivered_at_ms) + ": " + m.to_ai +
                   " was given it in a turn.";
        case bus::MessageStage::WakeFailed: {
            const std::string why =
                m.wake_error.empty()
                    ? m.to_ai + "'s driver could not be started for it; nexus starts it again for what waits."
                    : m.wake_error;
            return "WAKE FAILED " + v1_time_of(m.sent_at_ms) + ": " + why;
        }
        case bus::MessageStage::Returned:
            if (!m.hold_reason.empty()) {
                if (m.hold_reason.rfind("RETURNED", 0) == 0) return m.hold_reason;
                return "RETURNED: " + m.hold_reason;
            }
            return "RETURNED: " + m.to_ai +
                   " is no longer an AI of this nexus, and a restart of nexus cut the turn this message was given in, so it may never have been read. It will not be given again; send it to another AI if it is still wanted.";
        case bus::MessageStage::Unknown:
            return "UNKNOWN: may have been accepted by " +
                   (m.to_address.empty() ? m.to_ai : m.to_address);
        case bus::MessageStage::Refused:
            return "REFUSED";
    }
    return "UNKNOWN";
}

// Session "0" came over no session's endpoint. Any other id must be a live session of this caller.
inline std::optional<DutyAnswer> bus_session_gate(const CallerContext& caller, const bus::BusState& st,
                                                 std::uint64_t session) {
    if (caller.session_id == "0") return DutyAnswer{false, kSeatUnbound};
    if (session == 0) return DutyAnswer{false, "This conversation is not a live session."};
    const bus::SessionEndpoint* found = nullptr;
    for (const auto& sess : st.sessions) {
        if (!sess.archived && sess.id == session) {
            found = &sess;
            break;
        }
    }
    if (found == nullptr) return DutyAnswer{false, "This conversation is not a live session."};
    if (bus::ascii_lower(found->ai_name) != bus::ascii_lower(caller.ai_name)) {
        return DutyAnswer{false, kSessionNotCallers};
    }
    return std::nullopt;
}

class BusDutyHost final : public DutyHost, public PeerBusHost {
public:
    // A tab's model and effort as its driver runs them, for who <name>; nullopt when no driver holds the tab.
    using TabSettingsFn = std::function<std::optional<std::pair<std::string, std::string>>(std::uint64_t)>;
    // who: nexus_bus_status who as the engine answers it (UnifiedServerEngine::who), from its reading of every driver;
    // asked is "", "live", "offline" or an AI's name. Without one, what the bus alone knows.
    using WhoFn = std::function<std::string(const std::string& caller, const std::string& asked)>;

    BusDutyHost(bus::BusEngine& bus, const bus::Clock& clock, TabSettingsFn tab_settings = {}, WhoFn who = {},
                HeldByDriverFn held = {})
        : bus_(bus), clock_(clock), tab_settings_(std::move(tab_settings)), who_(std::move(who)), held_(std::move(held)) {}

    // The parts of an AI's ledger the bus does not know: what it declared, its other conversations than `session`, and the
    // person's prompts that wait. Unset: they are not there.
    using LedgerFill = std::function<void(const std::string& ai, std::uint64_t session, LedgerView& view)>;
    void set_ledger_fill(LedgerFill fill) { fill_ = std::move(fill); }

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
        LedgerView view = ledger_of(bus_.snapshot(), ask.ai, session_of(ask.session_id), next, now);
        view.changed.push_back(set + " You were off duty since " + bus::utc_time(was.since_ms) + ".");
        return {true, render_ledger(view, kReturnHead)};
    }

    DutyAnswer peer_send(const CallerContext& caller, const std::string& to,
                         const std::string& subject, const std::string& body, const std::string& reply_to) override {
        const std::uint64_t session = session_of(caller.session_id);
        if (!configured(caller.ai_name)) return {false, kDutyCallerRefusal};
        if (caller.session_id == "0") return {false, kSeatUnbound};
        bus::BusState gate_state;
        if (const auto loaded = bus_.snapshot_checked(gate_state); !loaded.ok) return {false, loaded.message};
        if (const auto refused = bus_session_gate(caller, gate_state, session)) return *refused;
        bus::SendRequest ask;
        ask.from_session = session;
        ask.from_ai = caller.ai_name;
        ask.to = to;
        ask.subject = subject;
        ask.body = body;
        ask.reply_to = reply_to;
        const auto receipt = bus_.send(ask);
        if (!receipt.status.ok) return {false, receipt.status.message};
        bus::BusState sent_state;
        if (const auto loaded = bus_.snapshot_checked(sent_state); !loaded.ok) {
            return {true, receipt.message_id + "\n" + receipt.status_line};
        }
        const bus::BusMessage* sent_msg = nullptr;
        for (const auto& item : sent_state.messages) {
            if (item.id == receipt.message_id) sent_msg = &item;
        }
        if (sent_msg == nullptr) {
            return {true, receipt.message_id + "\n" + receipt.status_line};
        }
        return {true, receipt.message_id + "\n" + v1_stage_line(sent_state, *sent_msg, held_by(sent_msg->to_session), clock_.now_ms())};
    }

    DutyAnswer peer_query(const CallerContext& caller, const PeerBusQuery& query) override;
    DutyAnswer peer_ledger(const CallerContext& caller, LedgerView& out) override {
        bus::BusState state;
        if (const auto status = bus_.snapshot_checked(state); !status.ok) return {false, status.message};
        if (!configured(caller.ai_name, state)) return {false, kDutyCallerRefusal};
        const auto ai = std::find_if(state.presences.begin(), state.presences.end(), [&](const auto& item) {
            return same_ai(item.first, caller.ai_name);
        });
        const auto presence = ai != state.presences.end() ? ai->second : bus::Presence{};
        out = ledger_of(state, caller.ai_name, session_of(caller.session_id), presence, clock_.now_ms());
        return {true, {}};
    }

private:
    std::vector<HeldByDriver> held_by(std::uint64_t session) const {
        return held_ && session != 0 ? held_(session) : std::vector<HeldByDriver>{};
    }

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
        return configured(ai, bus_.snapshot());
    }

    static bool configured(const std::string& ai, const bus::BusState& st) {
        if (ai.empty()) return false;
        for (const auto& a : st.ais) {
            if (!a.removed && same_ai(a.name, ai)) return true;
        }
        return false;
    }

    // The bus's parts of the ledger, and the session manager's (`fill_`), for nexus_own list and the way back from off duty.
    LedgerView ledger_of(const bus::BusState& st, const std::string& ai, std::uint64_t session, const bus::Presence& presence,
                         std::uint64_t now) const {
        LedgerView view;
        if (fill_) fill_(ai, session, view);
        std::map<std::uint64_t, std::vector<HeldByDriver>> held_cache;
        const auto& held_for = [&](std::uint64_t sid) -> const std::vector<HeldByDriver>& {
            auto it = held_cache.find(sid);
            if (it == held_cache.end()) it = held_cache.emplace(sid, held_by(sid)).first;
            return it->second;
        };
        std::vector<const bus::BusMessage*> in, out_msgs;
        for (const auto& m : st.messages) {
            if (m.from_timer) continue;
            const bool to_me = same_ai(m.to_ai, ai);
            const bool from_me = !to_me && same_ai(m.from_ai, ai);
            if (!to_me && !from_me) continue;
            const HeldByDriver* h = m.stage == bus::MessageStage::Delivered ? held_delivery(held_for(m.to_session), m) : nullptr;
            if (!undelivered(m.stage) && (h == nullptr || !h->queued)) continue;
            if (to_me) in.push_back(&m);
            else out_msgs.push_back(&m);
        }
        const auto by_time = [](const bus::BusMessage* a, const bus::BusMessage* b) {
            return a->sent_at_ms != b->sent_at_ms ? a->sent_at_ms < b->sent_at_ms : a->seq < b->seq;
        };
        // v1 Hub::ledgerView (src/sync/hub.cpp:6178-6180, 6208-6211): mail in the driver's queue first, then mail nexus holds.
        std::stable_sort(in.begin(), in.end(), [&](const bus::BusMessage* a, const bus::BusMessage* b) {
            const bool a_in_driver = a->stage == bus::MessageStage::Delivered;
            const bool b_in_driver = b->stage == bus::MessageStage::Delivered;
            return a_in_driver != b_in_driver ? a_in_driver : by_time(a, b);
        });
        std::stable_sort(out_msgs.begin(), out_msgs.end(), by_time);
        const std::string held_where = presence.duty == bus::Duty::Off ? "held by nexus until you are back on duty"
                                                                         : "held by nexus";
        for (const auto* m : in) {
            const std::string where = m->stage == bus::MessageStage::Delivered ? "for this turn or the next" : held_where;
            view.waiting.push_back({m->from_ai, m->subject, bus::utc_time(m->sent_at_ms), where});
        }
        for (const auto* m : out_msgs) {
            view.sent.push_back({m->to_ai, m->subject, bus::utc_time(m->sent_at_ms),
                                 v1_stage_line(st, *m, held_for(m->to_session), now), m->id});
        }
        view.presence = bus::presence_line(presence, now);
        return view;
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
    TabSettingsFn tab_settings_;
    WhoFn who_;
    HeldByDriverFn held_;
    LedgerFill fill_;
};

#include "app/broker/bus_query_impl.inl"

}  // namespace nexus::app::broker
