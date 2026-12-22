// The bus messages kind (row 5.3): every message v1 gave an AI, into the bus's own records (bus.msg, one per message,
// written with the bus's codec), so that v2 answers delivery status for them and a reply to one resolves to it
// (importer.h).
//
// Where v1 keeps them (v1.0.80): a message given to an AI is a bus entry (kind 5) of the recipient session's
// transcript (src/store/store.h), its text as v1 shows it ("nexus/<sender>\n<subject>\n\n<body>") and its tail the
// prompt the AI was given (src/sync/bus_envelope.h busPrompt). The prompt's header names the message: "Nexus message
// from <sender> (id nx-<sending session>-<32 hex>)" for an AI of this nexus (src/sync/hub.cpp Hub::sendBus), "Message
// from <sender> on the message bus (id <bus id>)" for one from outside it (src/server/bus_inbox.h), then "Sent: <UTC>"
// and, for a reply, "In reply to: <id>". Its fate is a receipt in the store's applied map: nexus:mail:<session>:<id>
// (given), nexus:held:<session>:<id> (held first), nexus:mail-returned:<id>:<session>:<sender> (given back).
//
// What maps to what (app/bus/types.h BusMessage):
//   id                   an AI of this nexus's message keeps v1's id: a reply names it. One from outside the nexus
//                        gets the bus's own internal id (nx-0-<seq>, as BusEngine::receive_bridge would) and keeps
//                        v1's as its upstream id.
//   from                 the sender's name, its session (from the id), and v1's server id: <v1 server id>.<session>
//                        resolves through the predecessor the sessions kind wrote.
//   to                   the session that holds the entry, its AI, and its identity under v1's server id.
//   times                sent: the header's "Sent:" time, else the entry's; given and delivered: the entry's time.
//   stage                Delivered, Returned when v1 gave it back, and Held (bus kV1HoldReason, "v1 holds it until
//                        it stops") when v1 held it and has not given it (nexus:held:<s>:<id> without
//                        nexus:mail:<s>:<id>). v1, which keeps running beside v2, gives such a message itself: the bus
//                        leaves it held, holding no newer mail behind it, until the importer's gate releases it once
//                        v1 is confirmed stopped (its entry is in the transcript already, so the release gives the
//                        prompt with no second entry, as v1's Hub::deliverHeld does).
//   not carried          a bus entry with no prompt (written before v1 kept one) has no id: it stays in its
//                        transcript only. A message sent to several of an AI's sessions at once has one id: the
//                        copy in the lowest-numbered session is the message, the others stay in their transcripts.
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "../bus/types.h"
#include "../store/store.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;

constexpr std::string_view kKind = "bus_messages";

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

// v1's native message id: nx-<session>-<32 lowercase hex> (src/sync/hub.cpp Hub::sendBus).
bool native_id(std::string_view id, std::uint64_t& session) {
    if (!starts_with(id, "nx-")) return false;
    const auto dash = id.find('-', 3);
    if (dash == std::string_view::npos || dash == 3 || dash > 23 || id.size() != dash + 33) return false;
    std::uint64_t n = 0;
    for (std::size_t i = 3; i < dash; ++i) {
        if (id[i] < '0' || id[i] > '9') return false;
        n = n * 10 + static_cast<std::uint64_t>(id[i] - '0');
    }
    for (std::size_t i = dash + 1; i < id.size(); ++i) {
        const char c = id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    session = n;
    return n != 0;
}

struct Header {
    bool native = false;
    std::string sender, id, reply_to;
    std::uint64_t from_session = 0;
    std::uint64_t sent_ms = 0;
};

// The prompt's header, up to the line that says where the sender's words start (src/sync/bus_envelope.cpp).
bool parse_header(std::string_view prompt, Header& h) {
    std::size_t at = 0;
    bool first = true;
    while (at <= prompt.size()) {
        const auto nl = prompt.find('\n', at);
        const std::string_view line = prompt.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at);
        if (first) {
            first = false;
            const auto open = line.rfind(" (id ");
            if (open == std::string_view::npos || !ends_with(line, ")")) return false;
            h.id = std::string(line.substr(open + 5, line.size() - open - 6));
            if (starts_with(line, "Nexus message from ")) {
                h.native = true;
                h.sender = std::string(line.substr(19, open - 19));
                if (!native_id(h.id, h.from_session)) return false;
            } else if (starts_with(line, "Message from ") && ends_with(line.substr(0, open), " on the message bus")) {
                h.sender = std::string(line.substr(13, open - 13 - 19));
            } else {
                return false;
            }
            if (h.sender.empty() || h.id.empty()) return false;
        } else if (starts_with(line, "Sent: ")) {
            if (const auto t = bus::parse_utc(line.substr(6))) h.sent_ms = *t;
        } else if (starts_with(line, "In reply to: ")) {
            h.reply_to = std::string(line.substr(13));
        } else if (starts_with(line, "What ")) {
            break;
        }
        if (nl == std::string_view::npos) break;
        at = nl + 1;
    }
    return true;
}

// The subject and the body from the entry v1 shows: "<label>\n<subject>\n\n<body>" (Hub::deliverBus).
void split_display(std::string_view text, std::string& subject, std::string& body) {
    const auto nl = text.find('\n');
    const std::string_view rest = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    const auto gap = rest.find("\n\n");
    if (gap == std::string_view::npos) {
        subject.clear();
        body = std::string(rest);
    } else {
        subject = std::string(rest.substr(0, gap));
        body = std::string(rest.substr(gap + 2));
    }
}

struct Found {
    std::uint64_t at_ms = 0;
    std::uint64_t session = 0;
    std::size_t index = 0;
    Header header;
    const V1Entry* entry = nullptr;
    std::string ai;
};

class BusMessagesKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        found_.clear();  // a run may read v1 again (a v1 still running): each read starts over
        epoch_.clear();
        if (const Status st = read_v1_session_store(v1, kKind, store_); !st.ok()) return st;
        if (!store_.present) return Status::Ok();
        V1NotesState notes;
        if (const Status st = read_v1_notes(v1, kKind, notes); !st.ok()) return st;
        epoch_ = notes.epoch;
        std::set<std::string> ids;
        for (const auto& [sid, s] : store_.sessions) {
            for (std::size_t i = 0; i < s.transcript.size(); ++i) {
                const V1Entry& e = s.transcript[i];
                if (e.kind != 5u || e.bus_prompt.empty()) continue;
                Found f;
                if (!parse_header(e.bus_prompt, f.header)) continue;
                if (f.header.native && !ids.insert(f.header.id).second) continue;
                f.at_ms = e.at_ms;
                f.session = sid;
                f.index = i;
                f.entry = &e;
                f.ai = s.info.ai_name;
                found_.push_back(std::move(f));
            }
        }
        std::stable_sort(found_.begin(), found_.end(), [](const Found& a, const Found& b) {
            const auto ta = a.header.sent_ms != 0 ? a.header.sent_ms : a.at_ms;
            const auto tb = b.header.sent_ms != 0 ? b.header.sent_ms : b.at_ms;
            return std::tie(ta, a.session, a.index) < std::tie(tb, b.session, b.index);
        });
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        notices_.clear();
        // Checksum: SHA-256 over "bus.msg\n<id>\n<length>\n<bytes>" for each message written, in seq order, then the
        // registry rewritten with the next seq (commit_v2_bus). Count: the messages.
        std::string summed;
        tally_ = KindTally{};
        if (found_.empty()) {
            tally_.sha256 = sha256_hex_str(summed);
            return Status::Ok();
        }
        V2Bus b;
        if (const Status st = open_v2_bus(v2, kKind, epoch_, b, notices_); !st.ok()) return st;
        const std::string& v1_id = b.v1_id;
        std::vector<V2Put> puts;
        for (const Found& f : found_) {
            bus::BusMessage m;
            m.seq = b.meta.next_seq++;
            if (f.header.native) {
                m.id = f.header.id;
                m.from_server = v1_id;
                m.from_session = f.header.from_session;
            } else {
                m.id = "nx-0-" + std::to_string(m.seq);
                m.upstream_id = f.header.id;
                b.meta.seen_upstream_ids.insert(f.header.id);
            }
            m.from_ai = f.header.sender;
            m.from_address = f.header.sender;
            m.sent_at_ms = f.header.sent_ms != 0 ? f.header.sent_ms : f.at_ms;
            m.given_at_ms = f.at_ms;
            m.delivered_at_ms = f.at_ms;
            m.to_address = v1_id + "." + std::to_string(f.session);
            m.to_ai = f.ai;
            m.to_session = f.session;
            m.origin_session = f.session;
            m.reply_to = f.header.reply_to;
            split_display(f.entry->text, m.subject, m.body);
            m.prompt = f.entry->bus_prompt;
            if (returned(m.id, f.session)) {
                m.stage = bus::MessageStage::Returned;
            } else if (held_only(f.header.id, f.session)) {
                m.stage = bus::MessageStage::Held;
                m.hold_reason = bus::kV1HoldReason;
                m.delivered_at_ms = 0;
                m.given_at_ms = 0;
            } else {
                m.stage = bus::MessageStage::Delivered;
            }
            puts.push_back(V2Put{"bus.msg", m.id, bus::encode_message(m), {}});
        }
        if (const Status st = commit_v2_bus(b, kKind, puts, summed); !st.ok()) return st;
        tally_.count = puts.size();
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    // v1 held it (Hub::deliverBus writes nexus:held:<session>:<id> with the entry) and has not given it since (it
    // writes nexus:mail:<session>:<id> when it does, deliverHeld).
    bool held_only(const std::string& id, std::uint64_t session) const {
        const std::string s = std::to_string(session) + ":" + id;
        return store_.raw_applied.count("nexus:held:" + s) != 0 && store_.raw_applied.count("nexus:mail:" + s) == 0;
    }

    bool returned(const std::string& id, std::uint64_t session) const {
        const std::string head = "nexus:mail-returned:" + id + ":" + std::to_string(session) + ":";
        const auto it = store_.raw_applied.lower_bound(head);
        return it != store_.raw_applied.end() && starts_with(it->first, head);
    }

    V1StoreState store_;
    std::string epoch_;
    std::vector<Found> found_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_bus_messages_kind() { return std::make_unique<BusMessagesKind>(); }

}  // namespace nexus::app::migration
