#include "app/engine/own_facts.h"

#include "app/broker/traits.h"
#include "app/bus/bus.h"
#include "app/bus/presence.h"
#include "app/drivers/sessions.h"

#include <algorithm>
#include <charconv>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {
namespace {

std::string lower_copy(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

bool same_ai(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lo = [](char c) {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        if (lo(a[i]) != lo(b[i])) return false;
    }
    return true;
}

bool parse_u64(std::string_view text, std::uint64_t& out) {
    if (text.empty()) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

std::uint64_t session_number(const std::string& id) {
    const auto dot = id.rfind('.');
    const std::string_view tail = dot == std::string::npos ? std::string_view(id) : std::string_view(id).substr(dot + 1);
    std::uint64_t n = 0;
    return parse_u64(tail, n) ? n : 0;
}

bool undelivered(bus::MessageStage stage) {
    switch (stage) {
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

const drivers::SessionSnapshot* find_snap(drivers::DriverSessionManager& drivers, const std::string& guid,
                                          std::uint64_t id) {
    const std::string sid = std::to_string(id);
    if (const drivers::SessionSnapshot* snap = drivers.session(sid)) return snap;
    if (!guid.empty()) {
        if (const drivers::SessionSnapshot* snap = drivers.session(guid + "." + sid)) return snap;
    }
    return nullptr;
}

std::string with_name(std::uint64_t id, const std::string& slug) {
    std::string line = "your conversation " + std::to_string(id);
    if (!slug.empty()) line += " (\"" + slug + "\")";
    return line;
}

std::string working_line(std::uint64_t id, const drivers::SessionSnapshot& snap) {
    std::string line = "your conversation " + std::to_string(id) + " is working";
    if (snap.child_count > 0) {
        line += " (" + std::to_string(snap.child_count) + " sub-agents or background programs)";
    }
    return line;
}

std::string idle_line(std::uint64_t id, const std::string& slug, const drivers::SessionSnapshot& snap) {
    std::string line = with_name(id, slug) + ": ";
    line += snap.driver_down ? "stopped, its driver down" : "idle, no turn open";
    line += ". nexus started nothing there for you";
    return line;
}

struct Conv {
    std::uint64_t id = 0;
    std::string slug;
    const drivers::SessionSnapshot* snap = nullptr;
};

void fill_conversations(jobs::OwnLedgerFacts& facts, const std::vector<Conv>& rows, std::uint64_t caller_session) {
    std::size_t queued = 0;
    bool queue_known = true;
    for (const Conv& row : rows) {
        const bool caller = caller_session != 0 && row.id == caller_session;
        if (row.snap == nullptr) {
            queue_known = false;
            if (!caller) facts.unknown_activity.push_back(with_name(row.id, row.slug) +
                                                          ": no store of whether it is at work");
            continue;
        }
        if (queue_known) {
            for (const auto& prompt : row.snap->queue) {
                if (!prompt.is_peer && !prompt.is_wake) ++queued;
            }
        }
        if (caller) continue;
        if (row.snap->open_turn != 0 || row.snap->child_count > 0) facts.working.push_back(working_line(row.id, *row.snap));
        else if (row.snap->next_turn > 1) facts.others.push_back(idle_line(row.id, row.slug, *row.snap));
    }
    facts.person_queue_known = queue_known;
    facts.person_queued = queue_known ? queued : 0;
}

}  // namespace

jobs::OwnLedgerFacts own_ledger_facts(drivers::DriverSessionManager* drivers, bus::BusEngine* bus,
                                      const std::string& server_guid, const broker::CallerContext& caller,
                                      std::uint64_t now_ms) {
    jobs::OwnLedgerFacts facts;
    facts.presence_known = false;
    facts.presence.clear();
    facts.person_queue_known = false;
    std::uint64_t caller_session = 0;
    (void)parse_u64(caller.session_id, caller_session);

    bus::BusState state;
    bool snap_ok = false;
    if (bus != nullptr) {
        const bus::Status status = bus->snapshot_checked(state);
        snap_ok = status.ok;
    }
    if (snap_ok) {
        const auto found = state.presences.find(lower_copy(caller.ai_name));
        const bus::Presence presence = found == state.presences.end() ? bus::Presence{} : found->second;
        facts.presence_known = true;
        facts.presence = bus::presence_line(presence, now_ms);
        facts.presence_off = presence.duty == bus::Duty::Off;
        const std::string held = facts.presence_off ? "held by nexus until you are back on duty" : "held by nexus";
        for (const bus::BusMessage& message : state.messages) {
            if (!undelivered(message.stage) || message.from_timer) continue;
            if (same_ai(message.to_ai, caller.ai_name)) {
                jobs::OwnMail mail;
                mail.who = message.from_ai;
                mail.sent = bus::utc_time(message.sent_at_ms);
                mail.subject = message.subject;
                mail.where = held;
                mail.id = message.id;
                facts.waiting.push_back(std::move(mail));
            } else if (same_ai(message.from_ai, caller.ai_name)) {
                jobs::OwnMail mail;
                mail.who = message.to_ai;
                mail.sent = bus::utc_time(message.sent_at_ms);
                mail.subject = message.subject;
                mail.id = message.id;
                facts.sent.push_back(std::move(mail));
            }
        }
        const auto by_time = [](const jobs::OwnMail& a, const jobs::OwnMail& b) {
            return a.sent != b.sent ? a.sent < b.sent : a.id < b.id;
        };
        std::stable_sort(facts.waiting.begin(), facts.waiting.end(), by_time);
        std::stable_sort(facts.sent.begin(), facts.sent.end(), by_time);
        for (jobs::OwnMail& mail : facts.sent) mail.where = bus->delivery_status(caller.ai_name, mail.id);
        facts.messages = jobs::StoreKind::Known;
    } else {
        facts.messages = jobs::StoreKind::Missing;
    }

    if (drivers == nullptr) {
        facts.conversations = jobs::StoreKind::Missing;
        facts.person_queue_known = false;
        return facts;
    }
    facts.conversations = jobs::StoreKind::Known;
    std::vector<Conv> rows;
    if (snap_ok) {
        for (const bus::SessionEndpoint& session : state.sessions) {
            if (session.archived || !same_ai(session.ai_name, caller.ai_name) || session.id == 0) continue;
            rows.push_back(Conv{session.id, session.slug, find_snap(*drivers, server_guid, session.id)});
        }
    } else {
        for (const std::string& id : drivers->session_ids()) {
            const drivers::SessionSnapshot* snap = drivers->session(id);
            if (snap == nullptr || !same_ai(snap->config.ai_name, caller.ai_name)) continue;
            const std::uint64_t number = session_number(id);
            if (number == 0) continue;
            rows.push_back(Conv{number, "", snap});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Conv& a, const Conv& b) { return a.id < b.id; });
    fill_conversations(facts, rows, caller_session);
    return facts;
}

}  // namespace nexus::app::engine
