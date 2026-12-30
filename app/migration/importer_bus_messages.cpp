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
//   stage                Delivered, or Returned when v1 gave it back. A message v1 held and has not given (nexus:held
//                        for that session without nexus:mail, and not moved to another by a merge or a close, or given
//                        back by one: v1 Hub::readHeld) is not in the bus at all while v1, running beside v2, may give it
//                        itself: its record waits under importer.h kV1GatedMailKind, Queued, and the gate puts it in the
//                        bus once v1 is stopped, which then gives it as any other mail.
//   off duty             a message that waited in the driver of an AI that then went off duty, or was in the turn v1 cut, waits
//                        the same way, given (with v1's words for one given again) once the AI is back.
//   several copies       a message to several of an AI's tabs (nexus-<ai>-*), or one a merge moved, has one id and an
//                        entry in each session. The bus's record is the copy a session was given (the lowest-numbered),
//                        else the one still held. Each other copy v1 still holds is a message of its own with a bus
//                        internal id, so that its tab is given it too; a reply by v1's id is that first copy's alone.
//                        Other copies stay in their transcripts.
//   not carried          a bus entry with no prompt (written before v1 kept one) has no id: it stays in its
//                        transcript only.
#include "importer.h"
#include "importer_gate.h"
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

// What became of one session's copy of a message, the better record first.
enum class Copy : std::uint8_t { Given = 0, Returned = 1, Held = 2, Gone = 3 };

struct Found {
    Copy copy = Copy::Given;
    bool extra = false;  // another session's copy is the message's record
    std::uint64_t at_ms = 0;
    std::uint64_t session = 0;
    std::size_t index = 0;
    Header header;
    const V1Entry* entry = nullptr;
    std::string ai;
    std::string prompt;  // what it is given by
};

// v1.0.80 src/sync/hub.cpp Hub::deliverBus and deliverHeld (nexus:held with the entry, nexus:mail once given),
// Hub::readHeld and src/sync/merge.h movedKey, mailBackKey (a held copy that is another session's now).
Copy copy_of(const V1StoreState& store, const Header& h, std::uint64_t session) {
    const std::string s = std::to_string(session) + ":" + h.id;
    const std::string head = "nexus:mail-returned:" + h.id + ":" + std::to_string(session) + ":";
    const auto it = store.raw_applied.lower_bound(head);
    if (it != store.raw_applied.end() && starts_with(it->first, head)) return Copy::Returned;
    if (!h.native || v1_applied(store, "nexus:held:" + s) == 0 || v1_applied(store, "nexus:mail:" + s) != 0) {
        return Copy::Given;
    }
    const bool gone = v1_applied(store, "nexus:merge-moved:" + s) % 2 == 1 ||
                      v1_applied(store, "nexus:merge-mail-back:" + s) != 0;
    return gone ? Copy::Gone : Copy::Held;
}

class BusMessagesKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        other_tabs_ = 0;
        cleared_.clear();
        away_.clear();
        found_.clear();  // a run may read v1 again (a v1 still running): each read starts over
        epoch_.clear();
        if (const Status st = read_v1_session_store(v1, kKind, store_); !st.ok()) return st;
        if (!store_.present) return Status::Ok();
        V1NotesState notes;
        if (const Status st = read_v1_notes(v1, kKind, notes); !st.ok()) return st;
        epoch_ = notes.epoch;
        V1Registry roster;
        bool has_roster = false;
        if (const Status st = read_v1_roster(v1, kKind, roster, has_roster); !st.ok()) return st;
        returned_.clear();
        std::map<std::string, std::vector<Found>> natives;
        for (const auto& [sid, s] : store_.sessions) {
            const std::size_t context = v1_context_start(s.transcript);
            const bool gone = v1_ai_gone(roster, has_roster, s.info.ai_name);
            const std::map<std::size_t, std::string> off_duty = v1_mail_off_duty(store_, sid, s, gone);
            std::set<std::string> back;  // written into a turn of an AI that is gone: its sender's again
            if (gone && !s.info.closed && !s.info.archived) {  // v1's next start looks at the open ones
                for (const auto& [mail, prompt] : v1_cut_mail(store_, sid, s)) back.insert(mail);
            }
            if (!back.empty()) returned_[s.info.ai_name] += back.size();
            for (std::size_t i = 0; i < s.transcript.size(); ++i) {
                const V1Entry& e = s.transcript[i];
                if (e.kind != 5u || e.bus_prompt.empty()) continue;
                Found f;
                if (!parse_header(e.bus_prompt, f.header)) continue;
                f.at_ms = e.at_ms;
                f.session = sid;
                f.index = i;
                f.entry = &e;
                f.ai = s.info.ai_name;
                f.prompt = e.bus_prompt;
                f.copy = copy_of(store_, f.header, sid);
                if (f.copy == Copy::Held && i < context) {
                    f.copy = Copy::Gone;  // cleared: v1's readHeld finds it no more
                    cleared_.push_back(v1_tab(sid, s.info));
                }
                if (f.header.native && i >= context && back.count(f.header.id) != 0) f.copy = Copy::Returned;
                if (const auto waits = off_duty.find(i); waits != off_duty.end()) {
                    f.copy = Copy::Held;
                    f.prompt = waits->second;
                }
                if (f.copy == Copy::Held && gone) ++away_[s.info.ai_name];
                if (f.header.native) natives[f.header.id].push_back(std::move(f));
                else found_.push_back(std::move(f));
            }
        }
        for (auto& [id, copies] : natives) {
            std::stable_sort(copies.begin(), copies.end(), [](const Found& a, const Found& b) {
                return std::tie(a.copy, a.session, a.index) < std::tie(b.copy, b.session, b.index);
            });
            std::set<std::uint64_t> sessions;
            for (std::size_t k = 0; k < copies.size(); ++k) {
                Found& f = copies[k];
                if (f.copy == Copy::Gone || !sessions.insert(f.session).second) continue;
                f.extra = k != 0;
                if (f.extra) ++other_tabs_;
                if (!f.extra || f.copy == Copy::Held) found_.push_back(std::move(f));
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
        for (const std::string& tab : cleared_) {
            notices_.push_back(kCameWithout + tab + ": 1 message" + kLeftClearedMail + ": v1 gives it no more, and its words stay in v1's store");
        }
        for (const auto& [ai, n] : away_) {
            notices_.push_back(std::to_string(n) + (n == 1 ? " message" : " messages") + " v1 holds for " + ai + ", which is not in ais.json: " +
                               (n == 1 ? "it comes over, and is" : "they come over, and are") + " given when " + ai + " is put back");
        }
        for (const auto& [ai, n] : returned_) {
            notices_.push_back(std::to_string(n) + (n == 1 ? " message" : " messages") + " in a turn of " + ai + ", an AI no "
                               "longer on v1's roster, " + (n == 1 ? "is" : "are") + " returned, as v1's next start would have it: "
                               "nobody tells the sender, who finds it where the message is asked after (nexus_bus_status "
                               "delivery)");
        }
        // Checksum: SHA-256 over "<kind>\n<id>\n<length>\n<bytes>" for each message written, in seq order, then the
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
                m.id = f.extra ? "nx-0-" + std::to_string(m.seq) : f.header.id;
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
            m.prompt = f.prompt;
            const bool held = f.copy == Copy::Held;
            m.stage = held ? bus::MessageStage::Queued
                           : f.copy == Copy::Returned ? bus::MessageStage::Returned : bus::MessageStage::Delivered;
            if (held) {
                m.delivered_at_ms = 0;
                m.given_at_ms = 0;
            }
            puts.push_back(V2Put{held ? kV1GatedMailKind : "bus.msg", m.id, bus::encode_message(m), {}});
        }
        if (other_tabs_ != 0) {
            notices_.push_back(std::to_string(other_tabs_) + " more cop" + (other_tabs_ == 1 ? "y" : "ies") +
                               " of messages sent to several tabs at once: a tab still owed its copy is given it, but only "
                               "one tab can answer such a message by its id");
        }
        if (const Status st = commit_v2_bus(b, kKind, puts, summed); !st.ok()) return st;
        tally_.count = puts.size();
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    V1StoreState store_;
    std::string epoch_;
    std::vector<Found> found_;
    std::map<std::string, std::size_t> returned_;  // by the AI that is gone: the messages its cut turn gives back
    std::map<std::string, std::size_t> away_;  // held for an AI v1's roster no longer has
    std::vector<std::string> cleared_;  // the tab of each message held and cleared there
    std::size_t other_tabs_ = 0;  // sessions that have a message whose record is another session's
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::map<std::size_t, std::string> v1_mail_off_duty(const V1StoreState& store, std::uint64_t id, const V1Session& s, bool gone) {
    std::map<std::size_t, std::string> out;
    if (s.info.closed || s.info.archived || !v1_off_duty(store, s.info.ai_name)) return out;
    const std::vector<std::string> waiting = v1_waiting_prompts(store, id, s, gone);
    std::set<std::string> taken;  // an outside message is given once, though two entries show it
    for (std::size_t i = 0; i < s.transcript.size(); ++i) {
        const V1Entry& e = s.transcript[i];
        Header h;
        if (e.kind != 5u || e.bus_prompt.empty() || !parse_header(e.bus_prompt, h) ||
            copy_of(store, h, id) != Copy::Given) {
            continue;
        }
        for (const std::string& p : {e.bus_prompt, e.bus_prompt + std::string(kV1ReplayNote)}) {
            if (std::find(waiting.begin(), waiting.end(), p) == waiting.end()) continue;
            if (taken.insert(h.id).second || h.native) out.emplace(i, p);
            break;
        }
    }
    return out;
}

std::unique_ptr<ImportKind> make_bus_messages_kind() { return std::make_unique<BusMessagesKind>(); }

}  // namespace nexus::app::migration
