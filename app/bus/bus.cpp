#include "bus.h"
#include "nova_bus.h"
#include "addressing.h"
#include "prune.h"
#include <cstdio>

#include "common/stop_rule.h"

#include <algorithm>
#include <exception>
#include <optional>
#include <random>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <charconv>

namespace nexus::app::bus {

namespace {

constexpr int kMaxCasRetries = 16;

bool cancelled_take(const BusMessage& m) {
    return m.from_timer && m.stage == MessageStage::TakenPending && m.hold_reason == kCancelledDuringDelivery;
}

// A delivery can cross another cadence boundary after the occurrence is claimed.
void advance_delivered_timer(BusState& st, const BusMessage& message, std::uint64_t accepted_at_ms) {
    if (auto* timer = repeating_timer_for(st, message); timer && timer->due_at_ms <= accepted_at_ms) {
        timer->due_at_ms = next_due(timer->start_at_ms, timer->every_ms, accepted_at_ms);
    }
}

constexpr std::string_view kGivenAgainNote =
    "\n\n(From nexus: this message is given to you again. A restart of nexus cut the turn it was first given in, so you "
    "may already have read it and acted on it. Check what you did before you act on it again, above all before anything "
    "that goes outside nexus.)";

// A restored cut group goes before ordinary waiting mail. Within that group retain the previous wire order.
bool waiting_before(const BusMessage* a, const BusMessage* b) {
    if (a->replay_order != b->replay_order) return a->replay_order > b->replay_order;
    if (a->replay_position != b->replay_position) return a->replay_position < b->replay_position;
    return a->seq < b->seq;
}

// A message its tab's driver does not have waits again: for that tab, for the AI's next live one, or held where it has
// none; to an AI no longer of this nexus it is returned.
void wait_again(BusState& st, BusMessage& m, const SessionEndpoint& origin, std::uint64_t now_ms, const char* removed) {
    const auto* ai = find_ai(st, m.to_ai);
    if (!ai || ai->removed) {
        m.stage = MessageStage::Returned;
        m.given_again = false;
        m.hold_reason = removed;
        return;
    }
    m.attempt = 0;
    if (origin.archived) {
        const auto cont = continuing_session_id(st, ai->ai_uid);
        if (!cont) {
            m.to_session = 0;
            m.stage = MessageStage::Held;
            m.hold_reason = "held, no session after reconcile";
            return;
        }
        m.to_session = *cont;
        m.moved_to = *cont;
        m.moved_at_ms = now_ms;
    }
    m.stage = MessageStage::Queued;
    m.given_at_ms = 0;
}

// Measure at dispatch, since a timely tick can still leave a wake queued for
// hours. Use the occurrence ID's exact due millisecond, not the rounded UTC
// display or the time tick() created the message. Do not rewrite the stored
// prompt on retry. Legacy rows do not distinguish recurring and one-shot
// occurrences, so leave their text alone.
void append_delivery_prompt(std::string& out, const BusMessage& msg, std::uint64_t now_ms,
                            bool lone_message = false) {
    std::string_view prompt = msg.prompt;
    if (msg.from_timer && prompt.substr(0, kOneShotHeader.size()) == kOneShotHeader) {
        prompt.remove_prefix(kOneShotHeader.size());
        const auto at = msg.id.rfind('@');
        if (at != std::string::npos) {
            std::uint64_t due = 0;
            const auto end = msg.id.data() + msg.id.size();
            const auto parsed = std::from_chars(msg.id.data() + at + 1, end, due);
            constexpr std::uint64_t minute = 60'000;
            if (parsed.ec == std::errc{} && parsed.ptr == end && now_ms >= due && now_ms - due >= minute) {
                const auto late = (now_ms - due) / minute * minute;
                // #1316: the line also says when the note was set. The posted time is carried in
                // the wake envelope head ("(posted <time>; id ...)") the message was built with.
                std::string set_text;
                const std::string_view first_line = prompt.substr(0, prompt.find('\n'));
                if (const auto pp = first_line.find("(posted "); pp != std::string_view::npos) {
                    const auto semi = first_line.find(';', pp);
                    if (semi != std::string_view::npos) {
                        const std::string_view cand = first_line.substr(pp + 8, semi - (pp + 8));
                        const bool stamp_like = !cand.empty() && cand.size() <= 32 &&
                            cand.front() >= '0' && cand.front() <= '9' &&
                            cand.find_first_not_of("0123456789TZ:.+-") == std::string_view::npos;
                        if (stamp_like) set_text = std::string(cand);
                    }
                }
                if (lone_message && !set_text.empty()) {
                    out += "A timed message came due while you were away or busy. It is marked OVERDUE "
                           "with the time it was due, how late it is and when it was set, then its "
                           "subject and text as its author wrote them; weigh whether it is still "
                           "wanted now.\n";
                }
                out += "OVERDUE: due " + utc_time(due) + " (" + duration_text(late) + " ago";
                if (!set_text.empty()) out += "; set " + set_text;
                out += ")\n";
            }
        }
    }
    out.append(prompt);
}

bool ascii_iequals_local(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool self_scheduled_wake(const BusMessage& message) {
    return message.from_timer && ascii_iequals_local(message.from_ai, message.to_ai);
}

Presence find_presence_ci(const BusState& st, std::string_view ai_name) {
    for (const auto& [k, v] : st.presences) {
        if (ascii_iequals_local(k, ai_name)) return v;
    }
    return Presence{};
}

// Session zero is internal traffic and retains its sequence-based namespace.
std::string internal_message_id(std::uint64_t seq) {
    return "nx-0-" + std::to_string(seq);
}

// Peer ids carry the sending session and a random 128-bit nonce (driver-protocol.md).
// Allocate before commit so a receipt, its prompt and later lookups all use the stored id.
Status build_message_id(const BusState& st, std::uint64_t from_session, std::uint64_t seq, std::string& id) {
    if (from_session == 0) {
        id = internal_message_id(seq);
        return Status::Ok();
    }
    const std::string prefix = "nx-" + std::to_string(from_session) + "-";
    try {
        std::random_device random;
        std::uniform_int_distribution<std::uint32_t> word;
        for (int attempt = 0; attempt < 4; ++attempt) {
            std::string candidate = prefix;
            for (int i = 0; i < 4; ++i) {
                const auto bits = word(random);
                for (int shift = 28; shift >= 0; shift -= 4) {
                    candidate += "0123456789abcdef"[(bits >> shift) & 15u];
                }
            }
            if (std::none_of(st.messages.begin(), st.messages.end(),
                             [&](const BusMessage& m) { return m.id == candidate; })) {
                id = std::move(candidate);
                return Status::Ok();
            }
        }
    } catch (const std::exception&) {
        return Status::Refused("message_id_unavailable", "cannot generate a message id", "retry the send");
    }
    return Status::Refused("message_id_collision", "cannot allocate a unique message id", "retry the send");
}

} // namespace

bool relies_on_by_mail(const BusState& st, const std::string& ai, const std::string& collaborator) {
    const std::string low_ai = ascii_lower(ai);
    const std::string low_c = ascii_lower(collaborator);
    if (low_ai == low_c) return false;
    for (const auto& m : st.messages) {
        if ((m.stage == MessageStage::Held || m.stage == MessageStage::Queued ||
             m.stage == MessageStage::TakenPending || m.stage == MessageStage::WakeFailed) &&
            ascii_lower(m.from_ai) == low_ai && ascii_lower(m.to_ai) == low_c) {
            return true;
        }
    }
    for (const auto& w : st.wakes) {
        if (ascii_lower(w.author_ai) == low_ai && ascii_lower(w.target_ai) == low_c) return true;
    }
    for (const auto& b : st.board) {
        if (b.taken_by.empty() && ascii_lower(b.author_ai) == low_ai && relies_on_mention(b.text, collaborator)) {
            return true;
        }
    }
    return false;
}

namespace {

void push_nexus_notice(BusState& st, std::string_view to_ai, std::string_view subject,
                       std::string_view body, std::uint64_t now_ms, bool from_timer) {
    BusMessage notice;
    notice.seq = st.next_seq++;
    notice.id = internal_message_id(notice.seq);
    notice.sent_at_ms = now_ms;
    notice.from_server = st.server_guid;
    notice.from_ai = "nexus";
    notice.from_address = "nexus";
    notice.to_ai = std::string(to_ai);
    if (const auto* auth = find_ai(st, to_ai); auth && !auth->removed) {
        if (const auto cont = continuing_session_id(st, auth->ai_uid)) {
            notice.to_session = *cont;
            notice.origin_session = *cont;
        }
    }
    notice.to_address = std::string(to_ai);
    notice.subject = std::string(subject);
    notice.body = std::string(body);
    notice.prompt = format_bus_prompt("Notice from nexus (id " + notice.id + ")", "nexus", {},
                                      notice.subject, notice.body);
    notice.stage = notice.to_session != 0 ? MessageStage::Queued : MessageStage::Held;
    notice.from_timer = from_timer;
    st.messages.push_back(std::move(notice));
}

void claim_homeless_held(BusState& st, std::string_view ai_name, std::uint64_t cont, std::uint64_t now_ms) {
    const std::string ai_low = ascii_lower(ai_name);
    for (auto& m : st.messages) {
        if (m.to_session == 0 && ascii_lower(m.to_ai) == ai_low && m.stage == MessageStage::Held) {
            m.to_session = cont;
            m.origin_session = cont;
            m.moved_to = cont;
            m.moved_at_ms = now_ms;
        }
    }
}

std::string format_findings_rule_list(const ScanResult& res) {
    std::string rules;
    for (std::size_t i = 0; i < res.findings.size(); ++i) {
        if (i > 0) rules += ", ";
        rules += res.findings[i].rule + "@" + std::to_string(res.findings[i].offset);
    }
    return rules;
}

} // namespace

BusEngine::BusEngine(StoreBackend& store, Clock& clock, SecretScanner& scanner, WakeSink& sink, BusOptions opts)
    : store_(store), clock_(clock), scanner_(scanner), sink_(sink), opts_(opts), started_ms_(clock.now_ms()) {}

namespace {

// The record format version in a record's header ("NXBUS\t<N>\n"), or -1 when the
// header is absent or unreadable (disk damage, not a newer build). A version is at
// most kMaxVersionDigits digits: a longer run is damage, never a build's version,
// and is never accumulated, so no header can overflow the count.
constexpr std::size_t kMaxVersionDigits = 6;
int record_version(std::string_view bytes) {
    if (bytes.rfind("NXBUS\t", 0) != 0) return -1;
    std::size_t i = 6;
    int v = 0;
    std::size_t digits = 0;
    while (i < bytes.size() && bytes[i] >= '0' && bytes[i] <= '9') {
        if (++digits > kMaxVersionDigits) return -1;
        v = v * 10 + (bytes[i] - '0');
        ++i;
    }
    return digits > 0 ? v : -1;
}

Status decode_keyed_snapshot(const KeyedSnapshot& snap, BusState& out, bool strict_quarantine) {
    out = BusState{};
    if (!snap.has_meta) {
        if (snap.has_legacy && !snap.legacy_bytes.empty()) {
            return decode_state(snap.legacy_bytes, out);
        }
        return Status::Ok();
    }
    if (!snap.meta_bytes.empty()) {
        if (const Status ms = decode_meta(snap.meta_bytes, out); !ms.ok) return ms;
    }
    // Records already set aside come back listed. Only these are retried for
    // revival (a record set aside by this very load was just decoded and failed):
    // one this build can now decode, whose decoded id equals its store key and
    // which is not already live, rejoins its own kind below.
    std::vector<QuarantinedRecord> seeded;
    for (const auto& kv : snap.quarantine) {
        const auto slash = kv.first.find('/');
        if (slash == std::string::npos) continue;
        seeded.push_back(QuarantinedRecord{kv.first.substr(0, slash),
                                           kv.first.substr(slash + 1), kv.second,
                                           "set aside by an earlier load",
                                           record_version(kv.second) > 2});
    }
    // A record that does not decode is set aside, never delivered and never
    // erased: it keeps its bytes under bus.quarantine until a build that can
    // decode it restores it. A record from a newer build (header version above
    // this build's) is set aside even by a strict load; a record at this build's own version
    // that fails to decode is disk damage or a bug here, so strict loads
    // refuse it instead. AppBus SetAside is this step with the commit that moves
    // it (SetAsideKept, SetAsideNoticed); Revive is the revival below. The meta and
    // legacy records still refuse: everything else hangs off them.
    const auto set_aside = [&](const char* kind, const std::string& key,
                               const std::string& bytes, const Status& failure) -> Status {
        const bool newer = record_version(bytes) > 2;
        if (!newer && strict_quarantine) return failure;
        out.quarantined.push_back(
            QuarantinedRecord{kind, key, bytes, failure.message, newer});
        return Status::Ok();
    };
    out.messages.reserve(snap.messages.size());
    for (const auto& kv : snap.messages) {
        BusMessage m;
        if (const Status ms = decode_message(kv.second, m); !ms.ok) {
            if (const Status q = set_aside("msg", kv.first, kv.second, ms); !q.ok) return q;
            continue;
        }
        out.messages.push_back(std::move(m));
    }
    std::sort(out.messages.begin(), out.messages.end(), [](const BusMessage& a, const BusMessage& b) {
        return a.seq != b.seq ? a.seq < b.seq : a.id < b.id;
    });
    out.wakes.reserve(snap.wakes.size());
    for (const auto& kv : snap.wakes) {
        ScheduledWake wk;
        if (const Status ws = decode_wake(kv.second, wk); !ws.ok) {
            if (const Status q = set_aside("wake", kv.first, kv.second, ws); !q.ok) return q;
            continue;
        }
        out.wakes.push_back(std::move(wk));
    }
    std::sort(out.wakes.begin(), out.wakes.end(), [](const ScheduledWake& a, const ScheduledWake& b) {
        if (a.posted_at_ms != b.posted_at_ms) return a.posted_at_ms < b.posted_at_ms;
        // The final component is an unpadded decimal counter. Preserve posting
        // order when a stable due-time sort encounters simultaneous timers.
        const auto suffix = [](std::string_view id) { return id.substr(id.rfind('-') + 1); };
        const auto x = suffix(a.id);
        const auto y = suffix(b.id);
        if (x.size() != y.size()) return x.size() < y.size();
        return x != y ? x < y : a.id < b.id;
    });
    out.board.reserve(snap.board.size());
    for (const auto& kv : snap.board) {
        BoardNote bn;
        if (const Status bs = decode_board_note(kv.second, bn); !bs.ok) {
            if (const Status q = set_aside("board", kv.first, kv.second, bs); !q.ok) return q;
            continue;
        }
        out.board.push_back(std::move(bn));
    }
    std::sort(out.board.begin(), out.board.end(), [](const BoardNote& a, const BoardNote& b) {
        if (a.posted_at_ms != b.posted_at_ms) return a.posted_at_ms < b.posted_at_ms;
        // IDs share the board epoch and end with an unpadded decimal counter.
        if (a.id.size() != b.id.size()) return a.id.size() < b.id.size();
        return a.id < b.id;
    });
    // Revival, seeded records only: a record rejoins only when the id it decodes
    // to is exactly its store key and that id is not already live, so a set-aside
    // copy can never duplicate a live record.
    {
        const auto live_id = [](const auto& list, const std::string& id) {
            for (const auto& item : list) {
                if (item.id == id) return true;
            }
            return false;
        };
        bool revived_any = false;
        for (const auto& q : seeded) {
            bool revived = false;
            if (q.kind == "msg") {
                BusMessage m;
                // One set aside while taken and unconfirmed stays set aside while its session holds another
                // unconfirmed message, and is tried again at the next load: a session holds one unconfirmed batch at
                // a time (dispatch_session; AppBus Revive, OneUnconfirmedBatch).
                const auto behind_unconfirmed = [&](const BusMessage& r) {
                    if (r.stage != MessageStage::TakenPending) return false;
                    return std::any_of(out.messages.begin(), out.messages.end(), [&](const BusMessage& x) {
                        return x.to_session == r.to_session && x.stage == MessageStage::TakenPending;
                    });
                };
                if (decode_message(q.bytes, m).ok && m.id == q.key && !live_id(out.messages, m.id) &&
                    !behind_unconfirmed(m)) {
                    out.messages.push_back(std::move(m));
                    revived = true;
                }
            } else if (q.kind == "wake") {
                ScheduledWake wk;
                if (decode_wake(q.bytes, wk).ok && wk.id == q.key && !live_id(out.wakes, wk.id)) {
                    out.wakes.push_back(std::move(wk));
                    revived = true;
                }
            } else if (q.kind == "board") {
                BoardNote bn;
                if (decode_board_note(q.bytes, bn).ok && bn.id == q.key && !live_id(out.board, bn.id)) {
                    out.board.push_back(std::move(bn));
                    revived = true;
                }
            }
            if (revived) {
                revived_any = true;
            } else {
                out.quarantined.push_back(q);
            }
        }
        if (revived_any) {
            std::sort(out.messages.begin(), out.messages.end(),
                      [](const BusMessage& a, const BusMessage& b) {
                          return a.seq != b.seq ? a.seq < b.seq : a.id < b.id;
                      });
            std::sort(out.wakes.begin(), out.wakes.end(),
                      [](const ScheduledWake& a, const ScheduledWake& b) {
                          if (a.posted_at_ms != b.posted_at_ms) return a.posted_at_ms < b.posted_at_ms;
                          const auto suffix = [](std::string_view id) { return id.substr(id.rfind('-') + 1); };
                          const auto x = suffix(a.id);
                          const auto y = suffix(b.id);
                          if (x.size() != y.size()) return x.size() < y.size();
                          return x != y ? x < y : a.id < b.id;
                      });
            std::sort(out.board.begin(), out.board.end(),
                      [](const BoardNote& a, const BoardNote& b) {
                          if (a.posted_at_ms != b.posted_at_ms) return a.posted_at_ms < b.posted_at_ms;
                          if (a.id.size() != b.id.size()) return a.id.size() < b.id.size();
                          return a.id < b.id;
                      });
        }
    }
    return Status::Ok();
}

KeyedDelta build_keyed_delta(const KeyedSnapshot& before, const BusState& after, bool delete_legacy) {
    KeyedDelta d;
    d.meta_bytes = encode_meta(after);
    d.delete_legacy = delete_legacy;

    std::set<std::string> seen_msgs;
    for (const auto& m : after.messages) {
        seen_msgs.insert(m.id);
        std::string enc = encode_message(m);
        const auto it = before.messages.find(m.id);
        if (it == before.messages.end() || it->second != enc) {
            d.msg_puts[m.id] = std::move(enc);
        }
    }
    for (const auto& kv : before.messages) {
        if (!seen_msgs.count(kv.first)) d.msg_dels.push_back(kv.first);
    }

    std::set<std::string> seen_wakes;
    for (const auto& wk : after.wakes) {
        seen_wakes.insert(wk.id);
        std::string enc = encode_wake(wk);
        const auto it = before.wakes.find(wk.id);
        if (it == before.wakes.end() || it->second != enc) {
            d.wake_puts[wk.id] = std::move(enc);
        }
    }
    for (const auto& kv : before.wakes) {
        if (!seen_wakes.count(kv.first)) d.wake_dels.push_back(kv.first);
    }

    std::set<std::string> seen_board;
    for (const auto& bn : after.board) {
        seen_board.insert(bn.id);
        std::string enc = encode_board_note(bn);
        const auto it = before.board.find(bn.id);
        if (it == before.board.end() || it->second != enc) {
            d.board_puts[bn.id] = std::move(enc);
        }
    }
    for (const auto& kv : before.board) {
        if (!seen_board.count(kv.first)) d.board_dels.push_back(kv.first);
    }
    // Set-aside records move to the quarantine kind in the same commit that drops
    // them from their own kind: never pruned, never overwritten, bytes untouched.
    for (const auto& q : after.quarantined) {
        // The copy under bus.quarantine and the delete from the record's own kind
        // land in the same commit, so the record is moved, never just deleted.
        const std::string qkey = q.kind + "/" + q.key;
        const auto it = before.quarantine.find(qkey);
        if (it == before.quarantine.end() || it->second != q.bytes) d.quarantine_puts[qkey] = q.bytes;
    }
    {
        std::set<std::string> still_aside;
        for (const auto& q : after.quarantined) still_aside.insert(q.kind + "/" + q.key);
        for (const auto& kv : before.quarantine) {
            if (still_aside.count(kv.first)) continue;
            const auto slash = kv.first.find('/');
            if (slash == std::string::npos) continue;
            // Not aside any more: this load revived it. Whether it is live again or this very operation then took
            // it (the prune forgets a revived record that was already finished, prune.h), its copy goes: kept, the
            // next load would revive it again, and the prune take it again, on every load.
            d.quarantine_dels.push_back(kv.first);
            // Revived before the person was told: nothing is aside to tell of (AppBus Revive).
            if (before.aside_owed.count(kv.first)) d.aside_owed_dels.push_back(kv.first);
        }
    }
    return d;
}

// True when committing the delta would leave every bus record exactly as the snapshot holds it.
// Quarantine copies and owed notices count: a commit that only moves, revives or drops one of them is a change.
bool keyed_delta_unchanged(const KeyedSnapshot& before, const KeyedDelta& d) {
    return !d.delete_legacy && d.msg_puts.empty() && d.msg_dels.empty() && d.wake_puts.empty() &&
           d.wake_dels.empty() && d.board_puts.empty() && d.board_dels.empty() && d.quarantine_puts.empty() &&
           d.quarantine_dels.empty() && d.aside_owed_puts.empty() && d.aside_owed_dels.empty() &&
           d.meta_bytes == before.meta_bytes;
}

// The order a load gives (decode_keyed_snapshot): messages by seq, wakes by posting, board notes by posting. A state
// an operation built is put in this order before it is kept, so a kept state reads exactly as a fresh load would.
void order_like_load(BusState& st) {
    std::sort(st.messages.begin(), st.messages.end(), [](const BusMessage& a, const BusMessage& b) {
        return a.seq != b.seq ? a.seq < b.seq : a.id < b.id;
    });
    std::sort(st.wakes.begin(), st.wakes.end(), [](const ScheduledWake& a, const ScheduledWake& b) {
        if (a.posted_at_ms != b.posted_at_ms) return a.posted_at_ms < b.posted_at_ms;
        const auto suffix = [](std::string_view id) { return id.substr(id.rfind('-') + 1); };
        const auto x = suffix(a.id);
        const auto y = suffix(b.id);
        if (x.size() != y.size()) return x.size() < y.size();
        return x != y ? x < y : a.id < b.id;
    });
    std::sort(st.board.begin(), st.board.end(), [](const BoardNote& a, const BoardNote& b) {
        if (a.posted_at_ms != b.posted_at_ms) return a.posted_at_ms < b.posted_at_ms;
        if (a.id.size() != b.id.size()) return a.id.size() < b.id.size();
        return a.id < b.id;
    });
}

// One kind's part of a delta between two decoded states: a record is encoded only where it is new or differs.
// A repeated id in `after` (only a fault walk makes one) sets `repeated`: the store then keeps one of them.
template <typename Rec, typename Same, typename Encode>
void delta_records(const std::vector<Rec>& before, const std::vector<Rec>& after, Same same, Encode encode,
                   std::map<std::string, std::string>& puts, std::vector<std::string>& dels, bool& repeated) {
    std::unordered_map<std::string_view, const Rec*> prev;
    prev.reserve(before.size());
    for (const auto& r : before) prev.emplace(r.id, &r);
    std::unordered_set<std::string_view> seen;
    seen.reserve(after.size());
    for (const auto& r : after) {
        if (!seen.insert(r.id).second) repeated = true;
        const auto it = prev.find(r.id);
        if (it == prev.end() || !same(*it->second, r)) puts[r.id] = encode(r);
    }
    for (const auto& r : before) {
        if (seen.count(r.id) == 0) dels.push_back(r.id);
    }
}

// Only for a kept state, which never has records set aside (mutate checks after.quarantined before calling it): a
// record set aside would need build_keyed_delta's moves, so `repeated` is raised to drop the kept state if one appears.
KeyedDelta build_delta_from_decoded(const BusState& before, const BusState& after, bool& repeated) {
    KeyedDelta d;
    if (!before.quarantined.empty() || !after.quarantined.empty()) repeated = true;
    d.meta_bytes = encode_meta(after);
    delta_records(before.messages, after.messages, same_message, encode_message, d.msg_puts, d.msg_dels, repeated);
    delta_records(before.wakes, after.wakes, same_wake, encode_wake, d.wake_puts, d.wake_dels, repeated);
    delta_records(before.board, after.board, same_board_note, encode_board_note, d.board_puts, d.board_dels, repeated);
    return d;
}

bool delta_has_records(const KeyedDelta& d) {
    return d.delete_legacy || !d.msg_puts.empty() || !d.msg_dels.empty() || !d.wake_puts.empty() ||
           !d.wake_dels.empty() || !d.board_puts.empty() || !d.board_dels.empty() || !d.quarantine_puts.empty() ||
           !d.quarantine_dels.empty() || !d.aside_owed_puts.empty() || !d.aside_owed_dels.empty();
}

struct WakeDestination {
    std::uint64_t session = 0;
    std::string address;
    bool forwarded = false;
};

WakeDestination wake_destination(const BusState& st, const AiEndpoint& target_ai, const ScheduledWake& w) {
    WakeDestination out{0, target_ai.name, false};
    // A wake an AI set for itself comes back to the session it was set in, while that session is open
    // and its own; otherwise, and for a wake from another AI, to the continuing session (v1 #968,
    // Hub::wakeSession; docs/notes.md).
    const SessionEndpoint* set_in =
        (w.author_session != 0 && ascii_lower(w.author_ai) == ascii_lower(target_ai.name))
            ? find_session(st, w.author_session)
            : nullptr;
    if ((w.target_is_bare_ai || w.target_identity.empty()) && set_in != nullptr && !set_in->archived &&
        ascii_lower(set_in->ai_name) == ascii_lower(target_ai.name)) {
        out.session = set_in->id;
        out.address = session_identity(st, out.session);
    } else if (w.target_is_bare_ai || w.target_identity.empty()) {
        if (const auto cont = continuing_session_id(st, target_ai.ai_uid)) {
            out.session = *cont;
            out.address = session_identity(st, out.session);
        }
    } else {
        const ResolvedTarget rt = resolve_target(st, w.target_identity);
        if (rt.kind == ResolvedTarget::Kind::Session) {
            out.session = rt.session_id;
            out.address = rt.canonical_address;
            out.forwarded = rt.via_moved_identity;
        }
    }
    return out;
}

} // namespace

bool BusEngine::cache_current_unlocked() const {
    if (!cache_.valid) return false;
    std::uint64_t version = 0;
    if (store_.peek_keyed_version(version) && version == cache_.version &&
        store_.outside_generation() == cache_.outside) {
        return true;
    }
    cache_ = DecodedCache{};
    return false;
}

void BusEngine::cache_set_unlocked(std::uint64_t version, std::uint64_t outside, const std::string& meta_bytes,
                                   const BusState& st) const {
    std::uint64_t peeked = 0;
    // Only a store that names its version can say later whether the kept state is still the store's.
    if (!store_.peek_keyed_version(peeked) || peeked != version) {
        cache_ = DecodedCache{};
        return;
    }
    cache_.valid = true;
    cache_.version = version;
    cache_.outside = outside;
    cache_.meta_bytes = meta_bytes;
    cache_.st = st;
}

void BusEngine::cache_after_commit_unlocked(std::uint64_t version, std::uint64_t outside,
                                            const std::string& meta_bytes, BusState&& st) const {
    // The meta as a load decodes it (what encode_meta keeps, and no more), with the records the operation built.
    BusState kept;
    if (version == 0 || !decode_meta(meta_bytes, kept).ok) {
        cache_ = DecodedCache{};
        return;
    }
    kept.messages = std::move(st.messages);
    kept.wakes = std::move(st.wakes);
    kept.board = std::move(st.board);
    order_like_load(kept);
    cache_.valid = true;
    cache_.version = version;
    cache_.outside = outside;
    cache_.meta_bytes = meta_bytes;
    cache_.st = std::move(kept);
}

Status BusEngine::load_checked_unlocked(BusState& out) const {
    out = BusState{};
    if (store_.supports_keyed()) {
        if (cache_current_unlocked()) {
            out = cache_.st;
            return Status::Ok();
        }
        // Read before the load: an outside write that lands during it moves the count, so it is never missed.
        const std::uint64_t outside = store_.outside_generation();
        KeyedSnapshot snap;
        if (const Status ls = store_.load_keyed(snap); !ls.ok) return ls;
        const Status ds = decode_keyed_snapshot(snap, out, opts_.strict_quarantine);
        // Never keep a state that has records set aside (or copies in bus.quarantine): their moves and revivals
        // are written by build_keyed_delta from the snapshot, which the kept state does not carry.
        if (ds.ok && snap.has_meta && snap.quarantine.empty() && snap.aside_owed.empty() && out.quarantined.empty()) {
            cache_set_unlocked(snap.meta_version, outside, snap.meta_bytes, out);
        }
        return ds;
    }
    StoredState raw;
    if (const Status ls = store_.load(raw); !ls.ok) return ls;
    if (raw.encoded_bytes.empty()) return Status::Ok();
    return decode_state(raw.encoded_bytes, out);
}

Status BusEngine::load_for_message_unlocked(const std::string& message_id, BusState& out) const {
    if (store_.supports_keyed()) {
        KeyedSnapshot snap;
        const Status ps = store_.load_keyed_message(message_id, snap);
        // A store without point reads, or a bus not yet moved to per-record keys, is read whole.
        if (ps.ok && (snap.has_meta || !snap.has_legacy)) {
            return decode_keyed_snapshot(snap, out, opts_.strict_quarantine);
        }
        if (!ps.ok && ps.code != "unsupported") return ps;
    }
    return load_checked_unlocked(out);
}

BusState BusEngine::load_unlocked() const {
    BusState st;
    if (!load_checked_unlocked(st).ok) return BusState{};
    return st;
}

Status BusEngine::migrate_legacy() {
    if (!store_.supports_keyed()) return Status::Ok();
    for (int attempt = 0; attempt < kMaxCasRetries; ++attempt) {
        KeyedSnapshot snap;
        if (const Status ls = store_.load_keyed(snap); !ls.ok) return ls;
        if (snap.has_meta || !snap.has_legacy) return Status::Ok();
        BusState legacy_st;
        if (!snap.legacy_bytes.empty()) {
            if (const Status ds = decode_state(snap.legacy_bytes, legacy_st); !ds.ok) return ds;
        }
        KeyedDelta delta = build_keyed_delta(KeyedSnapshot{}, legacy_st, true);
        if (fault_ == BusFault::MigrateDrop && !legacy_st.messages.empty()) {
            delta.msg_puts.erase(legacy_st.messages.back().id);
        }
        const Status cs = store_.commit_keyed(0, delta);
        if (cs.ok) return Status::Ok();
        if (cs.code != "cas_conflict") return cs;
    }
    return Status::Refused("cas_exhausted", "legacy migration conflicted across retries", "retry operation");
}

Status BusEngine::mutate(const std::function<Status(BusState&)>& fn, const KeyedCommit& commit) {
    if (store_.supports_keyed()) {
        for (int attempt = 0; attempt < kMaxCasRetries; ++attempt) {
            BusState st;
            KeyedDelta delta;
            std::uint64_t base_version = 0;
            bool migrating = false;
            bool repeated = false;
            bool unchanged = false;
            bool keepable = true;
            bool owes = false;
            std::uint64_t outside = 0;
            if (cache_current_unlocked()) {
                // Nothing wrote since the bus last read or wrote the store: start from what it holds decoded, and
                // encode only the records this operation changes.
                st = cache_.st;
                base_version = cache_.version;
                outside = cache_.outside;
                if (const Status fs = fn(st); !fs.ok) return fs;
                if (!st.quarantined.empty()) {
                    // A kept state never has records set aside; if one ever did, read the store whole instead.
                    cache_ = DecodedCache{};
                    continue;
                }
                delta = build_delta_from_decoded(cache_.st, st, repeated);
                unchanged = !delta_has_records(delta) && delta.meta_bytes == cache_.meta_bytes;
            } else {
                outside = store_.outside_generation();
                KeyedSnapshot snap;
                if (const Status ls = store_.load_keyed(snap); !ls.ok) return ls;
                migrating = !snap.has_meta && snap.has_legacy;
                if (const Status ds = decode_keyed_snapshot(snap, st, opts_.strict_quarantine); !ds.ok) return ds;
                // Set-aside records and quarantine copies are moved and revived from the snapshot (build_keyed_delta):
                // a state with any of them is never kept.
                keepable = snap.quarantine.empty() && snap.aside_owed.empty() && st.quarantined.empty();
                if (snap.has_meta && keepable) cache_set_unlocked(snap.meta_version, outside, snap.meta_bytes, st);
                base_version = snap.meta_version;
                if (const Status fs = fn(st); !fs.ok) return fs;
                delta = build_keyed_delta(migrating ? KeyedSnapshot{} : snap, st, migrating);
                // The records this commit moves into bus.quarantine (set aside by this
                // load, not there yet) are owed a notice to the person: written in the
                // same commit, durably (bus.aside_owed), so a restart before the engine
                // tells still tells (AppBus SetAside adds to asideOwed; Crash keeps it).
                // Nothing is written into the meta record for them.
                for (const auto& q : st.quarantined) {
                    const std::string qkey = q.kind + "/" + q.key;
                    if (snap.quarantine.count(qkey)) continue;
                    if (fault_ == BusFault::SkipAsideNotice) continue;
                    delta.aside_owed_puts[qkey] = q.newer ? "newer" : "corrupt";
                    owes = true;
                }
                if (migrating && fault_ == BusFault::MigrateDrop && !st.messages.empty()) {
                    delta.msg_puts.erase(st.messages.back().id);
                }
                unchanged = snap.has_meta && keyed_delta_unchanged(snap, delta);
            }
            // Write only what changed: a mutation that left every record as the store holds it commits
            // nothing (an idle tick, a poll of a driver that is still down). A caller's own commit still
            // runs: it may stage a record of its own beside the bus's.
            if (!commit && unchanged) return Status::Ok();
            std::uint64_t new_version = 0;
            const Status cs = commit ? commit(base_version, delta) :
                                       store_.commit_keyed_versioned(base_version, delta, new_version);
            if (cs.ok) {
                if (owes) aside_owed_maybe_ = true;
                if (commit || migrating || repeated || !keepable) {
                    cache_ = DecodedCache{};
                } else {
                    cache_after_commit_unlocked(new_version, outside, delta.meta_bytes, std::move(st));
                }
                return Status::Ok();
            }
            cache_ = DecodedCache{};
            if (cs.code != "cas_conflict") return cs;
        }
        return Status::Refused("cas_exhausted", "store commit conflicted across retries", "retry operation");
    }
    if (commit) return Status::Refused("no_keyed_store", "session commit needs a keyed backend",
                                       "use a keyed backend");
    for (int attempt = 0; attempt < kMaxCasRetries; ++attempt) {
        StoredState raw;
        if (const Status ls = store_.load(raw); !ls.ok) return ls;
        BusState st;
        if (!raw.encoded_bytes.empty()) {
            if (const Status ds = decode_state(raw.encoded_bytes, st); !ds.ok) return ds;
        }
        if (const Status fs = fn(st); !fs.ok) return fs;
        StoredState next;
        next.version = raw.version;
        next.encoded_bytes = encode_state(st);
        // Write only what changed (as the keyed path above).
        if (!raw.encoded_bytes.empty() && next.encoded_bytes == raw.encoded_bytes) return Status::Ok();
        const Status cs = store_.commit(raw.version, next);
        if (cs.ok) return Status::Ok();
        if (cs.code != "cas_conflict") return cs;
    }
    return Status::Refused("cas_exhausted", "store commit conflicted across retries", "retry operation");
}

Status BusEngine::settle_set_aside() {
    std::lock_guard<std::mutex> lock(mu_);
    if (!store_.supports_keyed()) return Status::Ok();
    KeyedSnapshot snap;
    if (const Status ls = store_.load_keyed(snap); !ls.ok) return ls;
    if (!snap.has_meta) return Status::Ok();
    BusState st;
    if (const Status ds = decode_keyed_snapshot(snap, st, opts_.strict_quarantine); !ds.ok) return ds;
    if (st.read_only) return Status::Ok();
    std::set<std::string> aside;
    bool owed = false;
    for (const auto& q : st.quarantined) {
        const std::string qkey = q.kind + "/" + q.key;
        aside.insert(qkey);
        if (!snap.quarantine.count(qkey)) owed = true;  // set aside by this load: to move
    }
    for (const auto& kv : snap.quarantine) {
        // A copy this load revived (it is no longer aside): its quarantine copy goes.
        if (kv.first.find('/') != std::string::npos && !aside.count(kv.first)) owed = true;
    }
    if (!owed) return Status::Ok();
    return mutate([](BusState&) { return Status::Ok(); });
}

std::vector<SetAsideMove> BusEngine::owed_set_aside_notices() {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<SetAsideMove> out;
    if (!aside_owed_maybe_ || !store_.supports_keyed()) return out;
    KeyedSnapshot snap;
    if (!store_.load_keyed(snap).ok) return out;  // asked again on the next tick
    for (const auto& kv : snap.aside_owed) {
        const auto slash = kv.first.find('/');
        if (slash == std::string::npos) continue;
        out.push_back(SetAsideMove{kv.first.substr(0, slash), kv.first.substr(slash + 1), kv.second == "newer"});
    }
    if (out.empty()) aside_owed_maybe_ = false;
    return out;
}

Status BusEngine::told_set_aside(const std::vector<SetAsideMove>& told) {
    if (told.empty()) return Status::Ok();
    std::lock_guard<std::mutex> lock(mu_);
    if (!store_.supports_keyed()) return Status::Ok();
    std::vector<std::string> keys;
    for (const auto& mv : told) keys.push_back(mv.kind + "/" + mv.key);
    return mutate([](BusState&) { return Status::Ok(); },
                  [&](std::uint64_t version, const KeyedDelta& delta) {
                      KeyedDelta d = delta;
                      for (const auto& k : keys) {
                          // Set aside again by this very commit: that move is owed its own notice.
                          if (!d.aside_owed_puts.count(k)) d.aside_owed_dels.push_back(k);
                      }
                      return store_.commit_keyed(version, d);
                  });
}

Status BusEngine::mutate_writable(const std::function<Status(BusState&)>& fn, const KeyedCommit& commit) {
    return mutate([&](BusState& st) {
        if (st.read_only) return Status::Refused("read_only", "read-only store refuses writes", "open writable store");
        return fn(st);
    }, commit);
}

void BusEngine::notify_sent_and_bridge_withdraw(BusState& st, std::string_view reserved_lower) {
    withdraw_colliding_addresses(st, reserved_lower);
}

Status BusEngine::init_home(std::string server_guid, std::string epoch) {
    if (!is_guid_shape(server_guid)) {
        return Status::Refused("bad_guid", "server GUID must have UUID 8-4-4-4-12 hex shape", "supply valid UUID");
    }
    if (epoch.empty()) {
        return Status::Refused("bad_epoch", "store epoch cannot be empty", "supply 16-hex epoch");
    }
    std::lock_guard<std::mutex> lock(mu_);
    return mutate([&](BusState& st) {
        if (!st.server_guid.empty() && st.read_only) {
            return Status::Refused("read_only", "read-only home cannot be re-initialized", "open writable store");
        }
        st.server_guid = ascii_lower(server_guid);
        st.epoch = epoch;
        st.read_only = false;
        st.retired = false;
        return Status::Ok();
    });
}

Status BusEngine::set_read_only(bool ro) {
    std::lock_guard<std::mutex> lock(mu_);
    return mutate([&](BusState& st) {
        st.read_only = ro;
        return Status::Ok();
    });
}

Status BusEngine::retire_home() {
    std::lock_guard<std::mutex> lock(mu_);
    return mutate([&](BusState& st) {
        st.retired = true;
        st.read_only = true;
        return Status::Ok();
    });
}

Status BusEngine::register_predecessor(std::string old_guid, std::uint64_t next_session_id) {
    if (!is_guid_shape(old_guid) || next_session_id == 0) {
        return Status::Refused("bad_predecessor", "predecessor requires valid GUID and positive next_session",
                               "check predecessor arguments");
    }
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        const std::string low = ascii_lower(old_guid);
        for (const auto& p : st.predecessors) {
            if (p.guid == low) return Status::Ok();
        }
        st.predecessors.push_back(PredecessorServer{low, next_session_id});
        return Status::Ok();
    });
}

Status BusEngine::add_ai(std::string name, std::string default_instance,
                         std::vector<std::string> outside_endpoints) {
    std::string why;
    if (!valid_ai_name(name, &why)) return Status::Refused("bad_ai_name", why, "choose valid AI name");
    if (default_instance.empty()) default_instance = "local";
    for (const auto& ep : outside_endpoints) {
        if (!valid_ai_name(ep, &why)) {
            return Status::Refused("bad_outside_endpoint", "invalid endpoint '" + ep + "': " + why,
                                   "use valid endpoint name");
        }
    }
    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = true;
    return mutate_writable([&](BusState& st) {
        if (const auto* existing = find_ai(st, name)) {
            if (!existing->removed) return Status::Ok();
        }
        AiEndpoint ep;
        ep.ai_uid = st.next_ai_uid++;
        ep.name = name;
        ep.default_instance = default_instance;
        ep.outside_endpoints = outside_endpoints;
        notify_sent_and_bridge_withdraw(st, ascii_lower(name));
        for (const auto& o : ep.outside_endpoints) notify_sent_and_bridge_withdraw(st, ascii_lower(o));
        st.ais.push_back(std::move(ep));
        return Status::Ok();
    });
}

Status BusEngine::add_outside_endpoint(std::string ai_name, std::string endpoint_name) {
    std::string why;
    if (!valid_ai_name(endpoint_name, &why)) {
        return Status::Refused("bad_outside_endpoint", why, "choose valid endpoint name such as '<ai>-code'");
    }
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        auto* ai = find_ai_mut(st, ai_name);
        if (!ai || ai->removed) return Status::Refused("unknown_ai", "AI '" + ai_name + "' not found", "add AI first");
        const std::string low = ascii_lower(endpoint_name);
        for (const auto& e : ai->outside_endpoints) {
            if (ascii_lower(e) == low) return Status::Ok();
        }
        ai->outside_endpoints.push_back(endpoint_name);
        notify_sent_and_bridge_withdraw(st, low);
        return Status::Ok();
    });
}

Status BusEngine::remove_ai(std::string name) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    std::string removed;
    std::vector<std::string> returned_to;  // each returned message's sender that wants to be told
    const Status done = mutate_writable([&](BusState& st) {
        removed.clear();
        returned_to.clear();
        auto* ai = find_ai_mut(st, name);
        if (!ai) return Status::Refused("unknown_ai", "AI '" + name + "' not found", "check AI list");
        if (ai->removed) return Status::Ok();

        const std::string ai_low = ascii_lower(ai->name);
        for (const auto& s : st.sessions) {
            if (s.ai_uid == ai->ai_uid) {
                if (const Status rs = reconcile_state_locked(st, s.id, true, now_ms); !rs.ok) return rs;
            }
        }
        for (auto& m : st.messages) {
            if (ascii_lower(m.to_ai) == ai_low &&
                (m.stage == MessageStage::Queued || m.stage == MessageStage::Held || m.stage == MessageStage::WakeFailed)) {
                m.stage = MessageStage::Returned;
                m.hold_reason = "recipient AI '" + ai->name + "' removed";
                const auto* from = find_ai(st, m.from_ai);
                if (from != nullptr && !from->removed && from != ai &&
                    (kinds_off_of(avail_, m.from_ai) & bit(NoteKind::AiRemoved)) == 0) {
                    returned_to.push_back(from->name);
                }
            }
        }
        st.continuing_sessions.erase(ai->ai_uid);
        for (auto it = st.wakes.begin(); it != st.wakes.end();) {
            if (ascii_lower(it->author_ai) == ai_low) {
                it = st.wakes.erase(it);
            } else if (ascii_lower(it->target_ai) == ai_low) {
                push_nexus_notice(st, it->author_ai, "Timer cancelled: recipient removed",
                                  "Scheduled wake " + it->id + " for " + ai->name + " was cancelled because " + ai->name + " was removed.",
                                  now_ms, false);
                it = st.wakes.erase(it);
            } else {
                ++it;
            }
        }
        st.stopped.erase(ai_low);
        st.await_person.erase(ai_low);
        ai->removed = true;
        removed = ai->name;
        return Status::Ok();
    });
    if (done.ok && !removed.empty()) {
        for (const auto& sender : returned_to) friend_notes_.returned(now_ms, sender, removed);
        friend_notes_.forget(removed);
        friends_dirty_ = true;
    }
    return done;
}

Status BusEngine::open_session(std::string ai_name, std::uint64_t& session_id_out, std::string slug,
                               std::string instance, bool authoritative_acceptance,
                               const SessionCommit& commit) {
    session_id_out = 0;
    std::uint64_t allocated = 0;
    KeyedCommit keyed_commit;
    if (commit) {
        keyed_commit = [&](std::uint64_t version, const KeyedDelta& delta) {
            return commit(version, delta, allocated);
        };
    }
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    const auto status = mutate_writable([&](BusState& st) {
        if (st.server_guid.empty()) {
            return Status::Refused("no_home", "home server GUID is not initialized", "call init_home first");
        }
        const auto* ai = find_ai(st, ai_name);
        if (!ai || ai->removed) {
            return Status::Refused("unknown_ai", "AI '" + ai_name + "' is unknown or removed", "add AI first");
        }
        if (!slug.empty()) {
            const std::string norm = normalize_slug(slug);
            if (norm.empty() || ends_with_dot_digits(norm)) {
                return Status::Refused("bad_slug", "invalid session slug '" + slug + "'", "avoid ending in .<digits>");
            }
            const std::string cand = ascii_lower(ai->name) + "-" + norm;
            if (short_address_taken(st, cand)) {
                return Status::Refused("address_taken", "'" + cand + "' is already registered; pick another name",
                                       "choose an unused session name");
            }
        }

        SessionEndpoint sess;
        sess.id = st.next_session_id++;
        sess.ai_uid = ai->ai_uid;
        sess.ai_name = ai->name;
        sess.instance = instance.empty() ? ai->default_instance : instance;
        sess.slug = slug;
        sess.authoritative_acceptance = authoritative_acceptance;
        st.sessions.push_back(sess);
        const std::uint64_t cont = ensure_continuing_session(st, ai->ai_uid);

        claim_homeless_held(st, ai->name, cont, now_ms);
        release_held_if_ready_locked(st, now_ms);
        allocated = sess.id;
        return Status::Ok();
    }, keyed_commit);
    if (status.ok) session_id_out = allocated;
    return status;
}

Status BusEngine::set_session_slug(std::uint64_t session_id, std::string slug) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        auto* sess = find_session_mut(st, session_id);
        if (!sess || sess->archived) {
            return Status::Refused("unknown_session", "live session not found", "choose a live session");
        }
        if (!slug.empty()) {
            const std::string norm = normalize_slug(slug);
            if (norm.empty() || ends_with_dot_digits(norm)) {
                return Status::Refused("bad_slug", "slug cannot be empty or end in .<digits>", "pick another slug");
            }
            const std::string cand = ascii_lower(sess->ai_name) + "-" + norm;
            if (short_address_taken(st, cand, session_id)) {
                return Status::Refused("address_taken", "'" + cand + "' is already an address in the table; pick another name",
                                       "choose a distinct slug");
            }
        }
        const std::string old_short = session_short_slug_address(*sess);
        sess->slug = std::move(slug);
        if (!old_short.empty() && old_short != session_short_slug_address(*sess)) {
            retire_bridge_stream(st, "nexus/" + old_short, sess->id, sess->ai_name, now_ms);
        }
        return Status::Ok();
    });
}

Status BusEngine::mark_session_replied(std::uint64_t session_id) {
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        auto* sess = find_session_mut(st, session_id);
        if (!sess) return Status::Refused("unknown_session", "session not found", "check session id");
        sess->has_replied = true;
        return Status::Ok();
    });
}

Status BusEngine::restore_session(std::uint64_t session_id, std::string_view ai_name) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        auto* sess = find_session_mut(st, session_id);
        const auto* ai = find_ai(st, ai_name);
        if (!sess || !ai || ai->removed || sess->ai_uid != ai->ai_uid || sess->instance != "local") {
            return Status::Refused("unknown_session", "no archived session " + std::to_string(session_id) + " of this AI",
                                   "choose one of its archived sessions");
        }
        if (!sess->archived) return Status::Ok();
        if (const auto slug = session_short_slug_address(*sess); !slug.empty() && short_address_taken(st, slug, session_id)) {
            sess->slug.clear();
        }
        sess->archived = false;
        ensure_continuing_session(st, sess->ai_uid);
        release_held_if_ready_locked(st, now_ms);
        return Status::Ok();
    });
}

Status BusEngine::archive_session(std::uint64_t session_id) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        auto* sess = find_session_mut(st, session_id);
        if (!sess) return Status::Refused("unknown_session", "session not found", "check session id");
        if (sess->archived) return Status::Ok();

        if (const Status rs = reconcile_state_locked(st, session_id, true, now_ms); !rs.ok) return rs;

        const std::string id_addr = session_id_address(*sess);
        const std::string slug_addr = session_short_slug_address(*sess);
        const std::string ident = session_identity(st, sess->id);
        st.last_holders[id_addr] = ident;
        retire_bridge_stream(st, "nexus/" + id_addr, sess->id, sess->ai_name, now_ms);
        if (!slug_addr.empty()) {
            st.last_holders[slug_addr] = ident;
            retire_bridge_stream(st, "nexus/" + slug_addr, sess->id, sess->ai_name, now_ms);
        }

        sess->archived = true;
        if (const auto cit = st.continuing_sessions.find(sess->ai_uid);
            cit != st.continuing_sessions.end() && cit->second == session_id) {
            st.continuing_sessions.erase(cit);
        }
        const std::uint64_t new_cont = ensure_continuing_session(st, sess->ai_uid);

        for (auto& m : st.messages) {
            if (m.to_session != session_id) continue;
            if (m.stage == MessageStage::Queued || m.stage == MessageStage::Held || m.stage == MessageStage::WakeFailed) {
                m.to_session = new_cont;
                m.moved_to = new_cont;
                m.moved_at_ms = now_ms;
                if (new_cont != 0 && m.from_session == new_cont) m.own_moved = true;
                if (new_cont == 0) {
                    m.stage = MessageStage::Held;
                    m.hold_reason = "held, no session";
                }
            }
        }
        release_held_if_ready_locked(st, now_ms);
        return Status::Ok();
    });
}

void BusEngine::release_held_if_ready_locked(BusState& st, std::uint64_t now_ms) const {
    std::vector<BusMessage*> held;
    for (auto& m : st.messages) {
        if (m.stage == MessageStage::Held && m.to_session != 0) held.push_back(&m);
    }
    std::sort(held.begin(), held.end(), waiting_before);
    std::set<std::uint64_t> blocked_sessions;
    for (BusMessage* m : held) {
        const auto* target = find_session(st, m->to_session);
        if (!target || target->archived) continue;
        const bool older_held = blocked_sessions.count(m->to_session) > 0;
        const auto driver = drivers_.find(m->to_session);
        const bool may_start = m->from_timer &&
            (driver == drivers_.end() || !driver->second.driver_running);
        const std::string reason = compute_hold_reason(st, *target, avail_, now_ms, may_start, m->from_ai,
                                                       older_held, m->replay_order != 0);
        if (reason.empty()) {
            m->stage = MessageStage::Queued;
            m->hold_reason.clear();
        } else {
            m->hold_reason = reason;
            if (!m->from_timer) blocked_sessions.insert(m->to_session);
        }
    }
}

std::size_t BusEngine::person_queued(std::uint64_t session_id) const {
    const auto it = drivers_.find(session_id);
    return it == drivers_.end() ? 0 : it->second.person_queued;
}

void BusEngine::refresh_held_locked(BusState& st, std::uint64_t now_ms) const {
    release_held_if_ready_locked(st, now_ms);
}

SendReceipt BusEngine::send(const SendRequest& req) { return send_shown(req, {}); }

Status BusEngine::check_send(SendRequest& req) {
    const SendRequest asked = req;
    return send_shown(asked, {}, &req).status;
}

Status BusEngine::forget_upstream_ids(std::string_view prefix) {
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        auto it = st.seen_upstream_ids.lower_bound(std::string(prefix));
        while (it != st.seen_upstream_ids.end() && it->compare(0, prefix.size(), prefix) == 0) {
            it = st.seen_upstream_ids.erase(it);
        }
        return Status::Ok();
    });
}

namespace {
// How a send that is only checked leaves mutate_writable: a refusal commits nothing.
constexpr const char* kWouldSend = "would_send";
Status would_send() { return Status::Refused(kWouldSend, "checked, not sent", ""); }
} // namespace

SendReceipt BusEngine::send_shown(const SendRequest& req, std::string_view shown_reply_to, SendRequest* check_only,
                                  bool from_outside_bridge, std::string_view outside_id,
                                  std::string_view outside_note) {
    SendReceipt rc;
    auto fail = [&](Status st) {
        rc.status = std::move(st);
        rc.stage = MessageStage::Refused;
        return rc;
    };
    if (!utf8_valid(req.subject) || !utf8_valid(req.body)) {
        return fail(Status::Refused("bad_utf8", "subject and body must be valid UTF-8", "encode text as UTF-8"));
    }
    if (!bus_subject_one_line(req.subject) || req.subject.empty() || utf8_chars(req.subject) > kMaxSubjectChars) {
        return fail(Status::Refused("bad_subject", "subject must be non-empty single-line text <= 4096 characters",
                                    "remove newlines and control characters from subject"));
    }
    if (req.body.size() > kMaxBodyBytes) {
        return fail(Status::Refused("body_too_long", "message body exceeds 1 MiB (1048576 bytes)",
                                    "shorten the body or attach the text as a board note file"));
    }

    std::string subj = req.subject;
    std::string body = req.body;
    BusFault active_fault = BusFault::None;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_fault = fault_;
        active_redactor = redactor_;
    }
    if (active_fault != BusFault::SecretMessage) {
        const ScanResult sub_scan = scan_text(subj, opts_.secret_policy, active_redactor);
        const ScanResult body_scan = scan_text(body, opts_.secret_policy, active_redactor);
        if (!sub_scan.clean || !body_scan.clean) {
            if (opts_.secret_policy == SecretPolicy::Refuse) {
                std::string detail = "potential secret detected (";
                if (!sub_scan.clean) detail += "subject:" + format_findings_rule_list(sub_scan);
                if (!sub_scan.clean && !body_scan.clean) detail += "; ";
                if (!body_scan.clean) detail += "body:" + format_findings_rule_list(body_scan);
                detail += ")";
                return fail(Status::Refused("secret_detected", detail,
                                            "remove secret material or pass opaque secret name via vault"));
            }
            if (!sub_scan.clean) subj = sub_scan.redacted_text;
            if (!body_scan.clean) body = body_scan.redacted_text;
        }
    }

    const std::uint64_t now_ms = clock_.now_ms();
    std::uint64_t auto_dispatch_sid = 0;
    std::uint64_t new_mail_sid = 0;
    std::string pending_outside_endpoint;
    std::string pending_outside_from;
    std::uint64_t pending_outside_seq = 0;

    Status mst;
    {
        std::lock_guard<std::mutex> lock(mu_);
        mst = mutate_writable([&](BusState& st) {
            if (!req.upstream_id.empty() && st.seen_upstream_ids.count(req.upstream_id)) {
                return Status::Refused("duplicate_upstream", "upstream id already accepted", "idempotent duplicate");
            }

            std::string from_ai = req.from_ai;
            std::string from_addr = req.from_ai;
            if (req.from_session != 0) {
                const auto* src = find_session(st, req.from_session);
                if (!src || src->archived) {
                    return Status::Refused("bad_sender_session", "sending session is unknown or archived",
                                           "send from a live session");
                }
                const auto* sai = find_ai(st, src->ai_name);
                if (!sai || sai->removed) {
                    return Status::Refused("removed_sender", "sending AI was removed", "send from an active AI");
                }
                const std::string prim = primary_address(st, *src);
                if (!req.from_ai.empty()) {
                    const std::string low_req = ascii_lower(req.from_ai);
                    if (low_req != ascii_lower(sai->name) && low_req != ascii_lower(prim) &&
                        low_req != ascii_lower(session_id_address(*src))) {
                        return Status::Refused("sender_mismatch",
                                               "from_ai '" + req.from_ai + "' does not match from_session owner '" +
                                                   sai->name + "'",
                                               "pass matching from_ai or omit from_ai when from_session is set");
                    }
                }
                from_ai = sai->name;
                from_addr = prim;
            } else if (from_ai.empty()) {
                return Status::Refused("missing_sender", "sender session or from_ai is required", "identify sender");
            }

            ResolvedTarget target = resolve_target(st, req.to);
            if (!target.error.ok) return target.error;

            if (!req.reply_to.empty() && target.kind == ResolvedTarget::Kind::OutsideBridge) {
                if (!outside_bus_id(req.reply_to)) {
                    return Status::Refused(
                        "bad_reply_to",
                        "Reply to an AI outside nexus with the message bus id of its message, or send without reply_to.",
                        "use an outside message bus id or omit reply_to");
                }
            } else if (!req.reply_to.empty()) {
                if (req.reply_to.size() > kMaxReplyToBytes) {
                    return Status::Refused("bad_reply_to", "reply_to id too long", "pass valid message id");
                }
                const BusMessage* orig = nullptr;
                for (const auto& m : st.messages) {
                    if (m.id == req.reply_to) { orig = &m; break; }
                }
                if (!orig) {
                    return Status::Refused("unknown_reply_to", "reply_to message '" + req.reply_to + "' not found",
                                           "reply with a valid received message id");
                }
                if (req.from_session != 0 && orig->to_session != req.from_session) {
                    return Status::Refused("reply_wrong_session", "reply_to was not delivered to this session",
                                           "reply from the session that received the message");
                }
                if (orig->from_ai.empty() && orig->from_session == 0) {
                    return Status::Refused("no_reply_identity", "original message has no sender identity",
                                           "send directly instead of reply_to");
                }
                if (ascii_lower(target.ai_name) != ascii_lower(orig->from_ai)) {
                    return Status::Refused("reply_target_mismatch",
                                           "reply_to target must match original sender AI '" + orig->from_ai + "'",
                                           "address the original sender by identity");
                }
                if (orig->from_session != 0) {
                    // A bare AI confirms the peer. Resolve the original sender by
                    // permanent identity so a rename cannot redirect the thread.
                    const auto sender = resolve_target(st, orig->from_server + "." + std::to_string(orig->from_session));
                    if (!sender.error.ok) return sender.error;
                    const auto address = ascii_lower(req.to);
                    const auto peer = ascii_lower(orig->from_ai);
                    const bool named_peer = address == peer || address == "nexus/" + peer;
                    if (ascii_lower(sender.ai_name) != peer ||
                        (!named_peer && (target.kind != sender.kind || target.session_id != sender.session_id))) {
                        return Status::Refused("reply_target_mismatch", "reply address differs from the original sender",
                                               "address the original sender by AI name");
                    }
                    target = sender;
                }
            }

            if (target.kind == ResolvedTarget::Kind::Session && req.from_session != 0 &&
                target.session_id == req.from_session) {
                return Status::Refused("self_send", "cannot send directly to your own current session",
                                       "address another session or use schedule(at/in/every) for a self-wake");
            }

            if (target.kind == ResolvedTarget::Kind::OutsideBridge) {
                if (!outside_relay_fn_) {
                    return Status::Refused("no_bridge_relay",
                                           "no outside bridge relay configured for '" + target.bridge_endpoint + "'",
                                           "register outside relay callback");
                }
                if (check_only != nullptr) return would_send();
                // The upstream id is recorded only after the relay took the message (below; BusBridge.tla
                // RecordedAfterRelay): recorded here, a failed relay would refuse every retry as a duplicate.
                pending_outside_endpoint = target.bridge_endpoint;
                pending_outside_from = from_ai;
                pending_outside_seq = st.next_seq++;
                return build_message_id(st, req.from_session, pending_outside_seq, rc.message_id);
            } else {
                pending_outside_endpoint.clear();
                pending_outside_seq = 0;
            }

            if (check_only != nullptr) return would_send();
            if (!req.upstream_id.empty()) st.seen_upstream_ids.insert(req.upstream_id);

            BusMessage msg;
            msg.seq = st.next_seq++;
            if (auto result = build_message_id(st, req.from_session, msg.seq, msg.id); !result.ok) return result;
            msg.upstream_id = req.upstream_id;
            const auto stream_ms = from_outside_bridge ? outside_bus_stream_ms(outside_id) : std::nullopt;
            msg.sent_at_ms = (stream_ms && *stream_ms > 0) ? *stream_ms : now_ms;
            msg.from_server = st.server_guid;
            msg.from_ai = from_ai;
            msg.from_address = from_addr;
            msg.from_session = req.from_session;
            msg.to_address = target.canonical_address;
            msg.to_ai = target.ai_name;
            msg.to_session = target.session_id;
            msg.origin_session = target.session_id;
            msg.reply_to = req.reply_to;
            msg.subject = subj;
            msg.body = body;
            // v1 src/sync/hub.cpp:1758-1761 & src/server/bus_inbox.cpp:181: native sends use "Nexus message from ...",
            // while outside bus deliveries use "Message from <sender> on the message bus (id <outside_id>)".
            const std::string named = ascii_lower(req.to), peer = ascii_lower(target.ai_name);
            const bool to_a_tab = !from_outside_bridge && req.from_session != 0 && named != peer && named != "nexus/" + peer;
            const std::string head = from_outside_bridge
                ? ("Message from " + from_ai + " on the message bus (id " + std::string(outside_id) + ")\n" +
                   outside_bus_sent_line(stream_ms.value_or(0)))
                : ("Nexus message from " + (req.from_session != 0 ? from_ai : from_addr) + " (id " + msg.id +
                   ")\nSent: " + utc_time(now_ms) +
                   (to_a_tab ? "\nReply address: nexus-" + from_ai + "-" + std::to_string(req.from_session) : std::string()));
            std::string extra_note;
            if (target.via_moved_identity) {
                extra_note = "Note: forwarded from archived session to " + target.canonical_address;
            }
            if (!outside_note.empty()) {
                extra_note = extra_note.empty() ? std::string(outside_note) : (extra_note + "\n\n" + std::string(outside_note));
            }
            msg.prompt = format_bus_prompt(head, from_ai,
                                           req.reply_to.empty() ? shown_reply_to : std::string_view(req.reply_to),
                                           subj, body, extra_note);

            if (target.kind == ResolvedTarget::Kind::ContinuingNoLiveSession) {
                msg.stage = MessageStage::Held;
                msg.hold_reason = "held, no session";
            } else {
                const auto* tsess = find_session(st, target.session_id);
                bool older_held = false;
                for (const auto& existing : st.messages) {
                    if (existing.to_session == target.session_id && existing.stage == MessageStage::Held &&
                        !existing.from_timer) {
                        older_held = true;
                        break;
                    }
                }
                const std::string hr = tsess ? compute_hold_reason(st, *tsess, avail_, now_ms, false, {}, older_held)
                                             : "held, no session";
                if (!hr.empty()) {
                    msg.stage = MessageStage::Held;
                    msg.hold_reason = hr;
                } else {
                    msg.stage = MessageStage::Queued;
                }
            }

            rc.status = Status::Ok();
            rc.message_id = msg.id;
            rc.seq = msg.seq;
            rc.sent_at_ms = msg.sent_at_ms;
            rc.stage = msg.stage;
            rc.target_session = msg.to_session;
            rc.resolved_address = msg.to_address;
            rc.status_line = (msg.stage == MessageStage::Held)
                ? ("QUEUED since " + utc_time(now_ms) + ": nexus holds it. " + msg.hold_reason)
                : ("QUEUED " + utc_time(now_ms) + ": waiting in inbox for " + msg.to_address);

            if (msg.stage == MessageStage::Queued) auto_dispatch_sid = msg.to_session;
            new_mail_sid = msg.to_session;
            st.messages.push_back(std::move(msg));
            return Status::Ok();
        });
        // New mail for a session is tried at once, whatever its driver said of the mail before it.
        if (mst.ok && new_mail_sid != 0) retry_at_.erase(new_mail_sid);
    }

    if (check_only != nullptr && mst.code == kWouldSend) {
        check_only->subject = subj;
        check_only->body = body;
        rc.status = Status::Ok();
        return rc;
    }
    if (!mst.ok && mst.code == kStoreUncertain) {
        // The message may be durable (BUS-9): never stage Refused; the id is the one it has if it landed. The
        // engine fails stop on it, so no RPC caller is answered (no ack, as v1): after the restart the message is
        // there or not, and a resend is the caller's, as for a lost ack.
        rc.status = std::move(mst);
        rc.stage = MessageStage::Unknown;
        rc.status_line.clear();
        return rc;
    }
    if (!mst.ok) return fail(mst);
    if (!pending_outside_endpoint.empty()) {
        OutsideRelayFn relay_fn;
        {
            std::lock_guard<std::mutex> lock(mu_);
            relay_fn = outside_relay_fn_;
        }
        if (!relay_fn) {
            return fail(Status::Refused("no_bridge_relay",
                                        "no outside bridge relay configured for '" + pending_outside_endpoint + "'",
                                        "register outside relay callback"));
        }
        // What is relayed is what was scanned (redacted under SecretPolicy::Redact), from the resolved sender, under
        // a key that stays the message's for its life: the sender's upstream id, else the bus's message id.
        SendRequest relayed = req;
        relayed.from_ai = pending_outside_from;
        relayed.subject = subj;
        relayed.body = body;
        if (relayed.upstream_id.empty()) relayed.upstream_id = rc.message_id;
        const Status rst = relay_fn(pending_outside_endpoint, relayed);
        if (!rst.ok) return fail(rst);
        if (!req.upstream_id.empty()) {
            // Best effort: the relay already dedupes this key, so a failed commit here sends nothing twice.
            std::lock_guard<std::mutex> lock(mu_);
            (void)mutate_writable([&](BusState& st) {
                st.seen_upstream_ids.insert(req.upstream_id);
                return Status::Ok();
            });
        }
        rc.status = Status::Ok();
        rc.seq = pending_outside_seq;
        rc.sent_at_ms = now_ms;
        rc.stage = MessageStage::Queued;
        rc.outside_bridge = true;
        rc.resolved_address = pending_outside_endpoint;
        // Queued, not relayed: the bridge has it in its outbox; it is relayed (or its sender told why not) later.
        rc.status_line = "QUEUED " + utc_time(now_ms) + ": waiting to be sent on the message bus to " +
                         pending_outside_endpoint;
        return rc;
    }
    if (opts_.auto_dispatch && auto_dispatch_sid != 0) {
        const DispatchReport rep = dispatch_session(auto_dispatch_sid);
        (void)rep;  // auto-dispatch is best-effort after durable send; queue state already persisted
    }
    return rc;
}

namespace {

std::string sanitize_log_token(std::string_view raw, std::size_t cap = 160) {
    std::string out;
    out.reserve(std::min(raw.size(), cap));
    for (std::size_t i = 0; i < raw.size() && i < cap; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        out.push_back((c < 0x20 || c == 0x7f) ? ' ' : static_cast<char>(c));
    }
    return out;
}

std::string pending_age_text(std::uint64_t ms) {
    const std::uint64_t s = ms / 1000;
    if (s < 60) return std::to_string(s) + "s";
    if (s < 3600) return std::to_string(s / 60) + "m";
    return std::to_string(s / 3600) + "h " + std::to_string(s % 3600 / 60) + "m";
}

std::string pending_one_cell(std::string text) {
    for (char& c : text) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

const HeldByDriver* pending_held_delivery(const std::vector<HeldByDriver>& held, const BusMessage& m) {
    if (m.stage != MessageStage::Delivered || m.attempt == 0) return nullptr;
    for (const HeldByDriver& h : held) {
        if (h.attempt == m.attempt) return &h;
    }
    return nullptr;
}

} // namespace

void BusEngine::set_outside_sender_allow_fn(OutsideSenderAllowFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    outside_sender_allow_fn_ = std::move(fn);
}

void BusEngine::set_bridge_refusal_log_fn(BridgeRefusalLogFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    bridge_refusal_log_fn_ = std::move(fn);
}

void BusEngine::set_outside_wake_refusal_fn(OutsideWakeRefusalFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    outside_wake_refusal_fn_ = std::move(fn);
}

std::string BusEngine::outside_wake_refusal_unlocked(const BusState& st,
                                                     std::string_view recipient_ai,
                                                     std::uint64_t specific_session,
                                                     std::uint64_t& check_sid_out,
                                                     OutsideWakeRefusalFn& ext_check_out,
                                                     std::string& canonical_ai_out) const {
    const auto* ai = find_ai(st, recipient_ai);
    canonical_ai_out = (ai != nullptr) ? ai->name : std::string(recipient_ai);
    check_sid_out = specific_session;
    if (check_sid_out == 0 && ai != nullptr && !ai->removed) {
        if (const auto cont = continuing_session_id(st, ai->ai_uid)) check_sid_out = *cont;
    }
    ext_check_out = outside_wake_refusal_fn_;
    const std::string ai_low = ascii_lower(canonical_ai_out);
    if (fault_ != BusFault::DeliverWhileOff && find_presence_ci(st, canonical_ai_out).duty == Duty::Off) {
        return canonical_ai_out + " is off duty; the message stays in its inbox and is delivered when it is back.";
    }
    if (st.stopped.count(ai_low) != 0 || st.await_person.count(ai_low) != 0) {
        return canonical_ai_out + " is stopped by the person; the message stays in its inbox and is delivered once the "
                                  "person prompts " + canonical_ai_out + ".";
    }
    if (const auto ait = avail_.find(ai_low); ait != avail_.end()) {
        const RuntimeAvailability& av = ait->second;
        if (av.signed_out) {
            return "Sign in to the recipient's account to receive this message.";
        }
        if (av.out_of_credits || (av.least_left && *av.least_left == 0)) {
            return canonical_ai_out +
                   "'s account is out of credits until its reset time, or its provider asked it to wait "
                   "after a rate limit; nexus gives it to " + canonical_ai_out + " then.";
        }
        if (av.person_queued > 0) {
            return "The recipient has older queued prompts. Delivery will retry after they are taken.";
        }
        if (av.blocked) {
            return canonical_ai_out + " is waiting on a person prompt; nexus gives it once unblocked.";
        }
        if (!av.driver_down_why.empty()) {
            return canonical_ai_out + "'s driver is down (" + av.driver_down_why + "); held until ready.";
        }
        if (av.machine_disconnected) {
            return canonical_ai_out + "'s machine is disconnected; held until connected.";
        }
    }
    return {};
}

std::string BusEngine::outside_wake_refusal(std::string_view recipient_ai, std::uint64_t specific_session) const {
    OutsideWakeRefusalFn wake_check;
    std::uint64_t check_sid = 0;
    std::string canonical_ai;
    {
        std::lock_guard<std::mutex> lock(mu_);
        BusState st;
        if (const Status ls = load_checked_unlocked(st); !ls.ok) {
            return "The message bus store is unavailable.";
        }
        const auto* ai = find_ai(st, recipient_ai);
        if (ai == nullptr || ai->removed) {
            return "The recipient has no configured nexus AI and driver.";
        }
        std::string hold_why =
            outside_wake_refusal_unlocked(st, ai->name, specific_session, check_sid, wake_check, canonical_ai);
        if (!hold_why.empty()) return hold_why;
    }
    if (wake_check) {
        return wake_check(canonical_ai, check_sid);
    }
    return {};
}

void BusEngine::log_bridge_refusal(std::string_view stream_name, std::string_view upstream_id,
                                   std::string_view sender_name, std::string_view code,
                                   std::string_view reason) const {
    BridgeRefusalLogFn fn;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fn = bridge_refusal_log_fn_;
    }
    BridgeRefusalLog entry{
        sanitize_log_token(stream_name),
        sanitize_log_token(upstream_id),
        sanitize_log_token(sender_name),
        sanitize_log_token(code, 64),
        sanitize_log_token(reason, 240),
    };
    if (fn) {
        fn(entry);
        return;
    }
    std::fprintf(stderr, "nexus-server: message bus: refused inbound on %s (id %s, from %s, %s): %s\n",
                 entry.stream_name.c_str(), entry.upstream_id.c_str(), entry.sender_name.c_str(),
                 entry.code.c_str(), entry.reason.c_str());
}

void BusEngine::note_outside_waiting_unlocked(std::string_view ai_low, std::string outside_id, std::string sender,
                                              std::string subject, std::uint64_t seen_at_ms,
                                              std::uint64_t target_session) {
    if (ai_low.empty() || outside_id.empty()) return;
    auto& list = outside_waiting_[std::string(ai_low)];
    for (auto& existing : list) {
        if (existing.mail.outside_id == outside_id) {
            existing.mail.sender = std::move(sender);
            existing.mail.subject = std::move(subject);
            existing.target_session = target_session;
            return;
        }
    }
    if (list.size() >= 256) return;
    list.push_back(StoredOutsideWaiting{
        OutsideWaitingMail{std::move(outside_id), std::move(sender), std::move(subject), seen_at_ms},
        target_session,
    });
}

void BusEngine::clear_outside_waiting_unlocked(std::string_view ai_low, std::string_view outside_id) {
    const auto it = outside_waiting_.find(std::string(ai_low));
    if (it == outside_waiting_.end()) return;
    if (outside_id.empty()) {
        outside_waiting_.erase(it);
        return;
    }
    auto& list = it->second;
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const StoredOutsideWaiting& w) { return w.mail.outside_id == outside_id; }),
               list.end());
    if (list.empty()) outside_waiting_.erase(it);
}

void BusEngine::note_outside_waiting(std::string_view ai_name, std::string outside_id, std::string sender,
                                     std::string subject, std::uint64_t seen_at_ms, std::uint64_t target_session) {
    const std::uint64_t now_ms = seen_at_ms != 0 ? seen_at_ms : clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    note_outside_waiting_unlocked(ascii_lower(ai_name), std::move(outside_id), std::move(sender),
                                  std::move(subject), now_ms, target_session);
    friends_dirty_ = true;
}

void BusEngine::clear_outside_waiting(std::string_view ai_name, std::string_view outside_id) {
    std::lock_guard<std::mutex> lock(mu_);
    clear_outside_waiting_unlocked(ascii_lower(ai_name), outside_id);
    friends_dirty_ = true;
}

std::vector<OutsideWaitingMail> BusEngine::outside_waiting_for_ai(std::string_view ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<OutsideWaitingMail> out;
    const auto it = outside_waiting_.find(ascii_lower(ai_name));
    if (it == outside_waiting_.end()) return out;
    out.reserve(it->second.size());
    for (const auto& w : it->second) out.push_back(w.mail);
    return out;
}

std::vector<OutsideWaitingMail> BusEngine::outside_waiting_for_session(const BusState& st,
                                                                       std::uint64_t session_id) const {
    std::vector<OutsideWaitingMail> out;
    const auto* sess = find_session(st, session_id);
    if (!sess || sess->archived) return out;
    const auto cont = continuing_session_id(st, sess->ai_uid);
    const bool is_continuing = cont.has_value() && *cont == session_id;
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = outside_waiting_.find(ascii_lower(sess->ai_name));
    if (it == outside_waiting_.end()) return out;
    for (const auto& w : it->second) {
        if (w.target_session == session_id || (w.target_session == 0 && is_continuing)) {
            out.push_back(w.mail);
        }
    }
    return out;
}

std::string BusEngine::pending_summary(std::uint64_t session_id, const std::vector<HeldByDriver>& in_driver) const {
    const std::uint64_t now = clock_.now_ms();
    BusState st;
    std::vector<OutsideWaitingMail> on_stream;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (const Status ls = load_checked_unlocked(st); !ls.ok) {
            return "ERROR [" + ls.code + "]: " + ls.message;
        }
        const auto* sess = find_session(st, session_id);
        if (sess && !sess->archived) {
            const auto cont = continuing_session_id(st, sess->ai_uid);
            const bool is_continuing = cont.has_value() && *cont == session_id;
            const auto it = outside_waiting_.find(ascii_lower(sess->ai_name));
            if (it != outside_waiting_.end()) {
                for (const auto& w : it->second) {
                    if (w.target_session == session_id || (w.target_session == 0 && is_continuing)) {
                        on_stream.push_back(w.mail);
                    }
                }
            }
        }
    }
    std::vector<const BusMessage*> held, waiting;
    for (const auto& m : st.messages) {
        if (m.to_session != session_id) continue;
        const HeldByDriver* untaken = pending_held_delivery(in_driver, m);
        if (m.stage == MessageStage::TakenPending || (untaken != nullptr && !untaken->queued)) held.push_back(&m);
        if (untaken != nullptr && untaken->queued) waiting.push_back(&m);
        if (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed) waiting.push_back(&m);
    }
    const auto by_time = [](const BusMessage* a, const BusMessage* b) {
        return a->sent_at_ms != b->sent_at_ms ? a->sent_at_ms < b->sent_at_ms : a->seq < b->seq;
    };
    std::stable_sort(held.begin(), held.end(), by_time);
    std::stable_sort(waiting.begin(), waiting.end(), by_time);
    const std::size_t count = held.size() + waiting.size() + on_stream.size();
    std::string out = "Waiting " + std::to_string(count), items;
    std::uint64_t oldest = 0;
    std::size_t shown = 0;
    const auto show = [&](const BusMessage& m, const std::string& where) {
        if (++shown <= 100) {
            const std::size_t nl = m.prompt.find('\n');
            const std::string_view first = nl == std::string::npos ? std::string_view(m.prompt)
                                                                   : std::string_view(m.prompt).substr(0, nl);
            const std::string head = (first.rfind("Message from ", 0) == 0)
                ? std::string(first)
                : ("Nexus message from " + m.from_ai);
            items += "\n" + head + "  " + pending_one_cell(m.subject) + where;
        }
    };
    for (const auto* m : held) {
        const std::uint64_t given = m->stage == MessageStage::Delivered ? m->delivered_at_ms : m->given_at_ms;
        const std::uint64_t age = now > given ? now - given : 0;
        oldest = std::max(oldest, age);
        show(*m, "  (held in the driver, " + pending_age_text(age) + ")");
    }
    for (const auto* m : waiting) show(*m, {});
    for (const auto& w : on_stream) {
        if (++shown <= 100) {
            items += "\nMessage from " + w.sender + " on the message bus (id " + w.outside_id + ")  " +
                     pending_one_cell(w.subject) + "  (waiting on the message bus)";
        }
    }
    if (!held.empty()) out += " (" + std::to_string(held.size()) + " in driver, oldest " + pending_age_text(oldest) + ")";
    if (count > 100) items += "\nShowing the first 100.";
    return out + items;
}

SendReceipt BusEngine::receive_bridge(const BridgeReceiveRequest& req) {
    SendReceipt rc;
    auto fail = [&](Status st) {
        rc.status = std::move(st);
        rc.stage = MessageStage::Refused;
        return rc;
    };
    const std::string shown_id = !req.outside_id.empty()
        ? req.outside_id
        : (!req.stream_name.empty() && req.upstream_id.rfind(req.stream_name + "#", 0) == 0
               ? req.upstream_id.substr(req.stream_name.size() + 1)
               : req.upstream_id);

    bool prefixed_stream = false;
    std::string short_part;
    if (!req.stream_name.empty() && ascii_lower(req.stream_name) == req.stream_name) {
        if (req.stream_name.rfind("nexus/", 0) == 0) {
            prefixed_stream = true;
            short_part = req.stream_name.substr(6);
        } else if (req.stream_name.find('/') == std::string::npos && bus_peer_name(req.stream_name)) {
            short_part = req.stream_name;
        }
    }
    if (short_part.empty() || short_part.find('/') != std::string::npos) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "bad_bridge_stream",
                           "bridge stream must be lowercase '<ai>' or 'nexus/<name>'");
        return fail(Status::Refused("bad_bridge_stream",
                                    "bridge stream '" + req.stream_name + "' must be lowercase '<ai>' or 'nexus/<name>'",
                                    "open lowercase bridge stream <ai>, nexus/<ai>.<id>, or nexus/<ai>-<slug>"));
    }
    if (req.upstream_id.empty()) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "missing_upstream_id",
                           "bridge message missing upstream_id");
        return fail(Status::Refused("missing_upstream_id", "bridge message missing upstream_id", "supply upstream id"));
    }
    if (req.upstream_id.rfind(kOwnUpstreamPrefix, 0) == 0) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "bad_upstream_id",
                           "bridge message carries an id of this server's own");
        return fail(Status::Refused("bad_upstream_id", "bridge message carries an id of this server's own", ""));
    }
    // The sender's name is printed outside its marks ("Message from <name> on the message bus"): only a name the
    // outside bus can hold (v1 src/sync/bus_peer.h busPeerName); one with '/' is never an AI outside nexus.
    if (!bus_peer_name(req.sender_name)) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "bad_sender",
                           "bridge message sender is not an outside bus name");
        return fail(Status::Refused("bad_sender", "bridge message sender is not an outside bus name",
                                    "an outside bus name is 1 to 128 of A-Z a-z 0-9 . _ -"));
    }

    const std::uint64_t now_ms = clock_.now_ms();
    std::string target_addr;
    std::string recipient_ai;
    std::uint64_t specific_target_session = 0;
    std::string spoof_why;
    std::string roster_why;
    {
        std::lock_guard<std::mutex> lock(mu_);
        BusState st;
        if (const Status ls = load_checked_unlocked(st); !ls.ok) return fail(ls);

        spoof_why = refused_outside_sender_reason(st, req.sender_name);
        if (spoof_why.empty()) {
            const ResolvedTarget direct = resolve_target(st, short_part);
            if (st.seen_upstream_ids.count(req.upstream_id)) {
                clear_outside_waiting_unlocked(ascii_lower(short_part), shown_id);
                if (!direct.ai_name.empty()) {
                    clear_outside_waiting_unlocked(ascii_lower(direct.ai_name), shown_id);
                }
                friends_dirty_ = true;
                rc.status = Status::Ok();
                rc.status_line = "DUPLICATE upstream_id ignored";
                return rc;
            }
            if (direct.kind == ResolvedTarget::Kind::Session ||
                direct.kind == ResolvedTarget::Kind::ContinuingNoLiveSession) {
                target_addr = direct.canonical_address;
                recipient_ai = direct.ai_name;
                if (direct.kind == ResolvedTarget::Kind::Session) {
                    const auto* ai = find_ai(st, direct.ai_name);
                    const auto cont = ai ? continuing_session_id(st, ai->ai_uid) : std::nullopt;
                    if (!cont || *cont != direct.session_id) specific_target_session = direct.session_id;
                }
            } else {
                const RetiredBridgeStream* matched_ret = nullptr;
                if (prefixed_stream) {
                    for (const auto& rb : st.retired_bridges) {
                        if (rb.stream_name == req.stream_name) { matched_ret = &rb; break; }
                    }
                }
                if (!matched_ret) {
                    spoof_why.clear();
                    roster_why = "__retired_unknown__";
                } else if (now_ms > matched_ret->retired_at_ms + kBridgeDrainMs) {
                    spoof_why.clear();
                    roster_why = "__retired_expired__";
                } else {
                    target_addr = session_identity(st, matched_ret->session_id);
                    recipient_ai = matched_ret->ai_name;
                }
            }

            if (roster_why.empty()) {
                const std::string sender_low = ascii_lower(req.sender_name);
                if (outside_sender_allow_fn_ && sender_low != "sprint" &&
                    !outside_sender_allow_fn_(recipient_ai, sender_low)) {
                    roster_why = "sender '" + sanitize_log_token(req.sender_name, 128) +
                                 "' is not in " + recipient_ai + "'s outside message bus roster";
                }
            }
        }
    }

    if (!spoof_why.empty()) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "own_ai_sender", spoof_why);
        return fail(Status::Refused("own_ai_sender", spoof_why,
                                    "outside senders cannot use a local nexus AI or session name"));
    }
    if (roster_why == "__retired_unknown__") {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "retired_address",
                           "refused: unknown or retired bridge stream address");
        return fail(Status::Refused("retired_address", "refused: retired address",
                                    "address continuing session or permanent identity"));
    }
    if (roster_why == "__retired_expired__") {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "retired_address",
                           "refused: retired bridge stream passed 7-day drain window");
        return fail(Status::Refused("retired_address", "refused: retired address",
                                    "stream passed 7-day drain window"));
    }
    if (!roster_why.empty()) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "outside_sender_not_in_roster", roster_why);
        return fail(Status::Refused("outside_sender_not_in_roster", roster_why,
                                    "register outside sender in nova-config"));
    }

    // Validate payload and secret policy before deciding whether to hold on stream (malformed/secret mail is
    // refused permanently rather than retried or shown in pending; logged with zero message text).
    if (!utf8_valid(req.subject) || !utf8_valid(req.body)) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "bad_utf8",
                           "subject and body must be valid UTF-8");
        return fail(Status::Refused("bad_utf8", "subject and body must be valid UTF-8", "encode text as UTF-8"));
    }
    if (!bus_subject_one_line(req.subject) || req.subject.empty() || utf8_chars(req.subject) > kMaxSubjectChars) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "bad_subject",
                           "subject must be non-empty single-line text <= 4096 characters");
        return fail(Status::Refused("bad_subject", "subject must be non-empty single-line text <= 4096 characters",
                                    "remove newlines and control characters from subject"));
    }
    if (req.body.size() > kMaxBodyBytes) {
        log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "body_too_long",
                           "message body exceeds 1 MiB (1048576 bytes)");
        return fail(Status::Refused("body_too_long", "message body exceeds 1 MiB (1048576 bytes)",
                                    "shorten the body or attach the text as a board note file"));
    }
    std::string scanned_subj = req.subject;
    {
        BusFault active_fault = BusFault::None;
        RedactorFn active_redactor;
        {
            std::lock_guard<std::mutex> lock(mu_);
            active_fault = fault_;
            active_redactor = redactor_;
        }
        if (active_fault != BusFault::SecretMessage) {
            const ScanResult sub_scan = scan_text(scanned_subj, opts_.secret_policy, active_redactor);
            const ScanResult body_scan = scan_text(req.body, opts_.secret_policy, active_redactor);
            if (!sub_scan.clean || !body_scan.clean) {
                if (opts_.secret_policy == SecretPolicy::Refuse) {
                    std::string detail = "potential secret detected (";
                    if (!sub_scan.clean) detail += "subject:" + format_findings_rule_list(sub_scan);
                    if (!sub_scan.clean && !body_scan.clean) detail += "; ";
                    if (!body_scan.clean) detail += "body:" + format_findings_rule_list(body_scan);
                    detail += ")";
                    log_bridge_refusal(req.stream_name, shown_id, req.sender_name, "secret_detected", detail);
                    return fail(Status::Refused("secret_detected", detail,
                                                "remove credentials/secrets before sending on bus"));
                }
                if (!sub_scan.clean) scanned_subj = sub_scan.redacted_text;
            }
        }
    }

    // Point (e), matching v1.0.80 Hub::deliverBus (src/sync/hub.cpp:1789-1794, 1834-1837): when the recipient AI is
    // off duty, stopped by the person, or signed out / unwakeable, leave the message on the outside stream (Retry)
    // and note it so pending and who count it.
    {
        OutsideWakeRefusalFn wake_check;
        std::uint64_t check_sid = 0;
        std::string canonical_ai;
        const std::string ai_low = ascii_lower(recipient_ai);
        {
            std::lock_guard<std::mutex> lock(mu_);
            BusState st;
            if (const Status ls = load_checked_unlocked(st); !ls.ok) return fail(ls);
            std::string hold_why = outside_wake_refusal_unlocked(
                st, recipient_ai, specific_target_session, check_sid, wake_check, canonical_ai);
            if (!hold_why.empty()) {
                note_outside_waiting_unlocked(ai_low, shown_id, req.sender_name, scanned_subj,
                                              outside_bus_stream_ms(shown_id).value_or(now_ms), specific_target_session);
                friends_dirty_ = true;
                return fail(Status::Refused("outside_retry", std::move(hold_why), "stays on outside bus stream"));
            }
        }
        if (wake_check) {
            std::string ext_why = wake_check(canonical_ai, check_sid);
            if (!ext_why.empty()) {
                std::lock_guard<std::mutex> lock(mu_);
                note_outside_waiting_unlocked(ai_low, shown_id, req.sender_name, scanned_subj,
                                              outside_bus_stream_ms(shown_id).value_or(now_ms), specific_target_session);
                friends_dirty_ = true;
                return fail(Status::Refused("outside_retry", std::move(ext_why), "stays on outside bus stream"));
            }
        }
    }

    SendRequest sreq;
    sreq.from_session = 0;
    sreq.from_ai = req.sender_name;
    sreq.to = target_addr;
    sreq.subject = req.subject;
    sreq.body = req.body;
    sreq.upstream_id = req.upstream_id;
    SendReceipt sent = send_shown(
        sreq, outside_bus_id(req.reply_to) ? std::string_view(req.reply_to) : std::string_view{},
        nullptr, true, shown_id, req.outside_note);
    if (sent.status.ok) {
        std::lock_guard<std::mutex> lock(mu_);
        clear_outside_waiting_unlocked(ascii_lower(recipient_ai), shown_id);
        friends_dirty_ = true;
    }
    return sent;
}

Status BusEngine::notice(std::string_view to_ai, std::string_view subject, std::string_view body) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        const auto* ai = find_ai(st, to_ai);
        if (!ai || ai->removed) {
            return Status::Refused("unknown_ai", "no AI '" + std::string(to_ai) + "' to tell", "name an active AI");
        }
        push_nexus_notice(st, ai->name, subject, body, now_ms, false);
        return Status::Ok();
    });
}

std::string BusEngine::delivery_status(std::string_view caller_ai, std::string_view message_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    if (const Status ls = load_for_message_unlocked(std::string(message_id), st); !ls.ok) {
        return "ERROR [" + ls.code + "]: " + ls.message;
    }
    const std::string low = ascii_lower(caller_ai);
    for (const auto& m : st.messages) {
        if (m.id != message_id) continue;
        if (ascii_lower(m.from_ai) != low) return {};
        return delivery_line(st, m);
    }
    return {};
}

std::string BusEngine::who(std::string_view name,
                           const std::map<std::uint64_t, TabSettings>& settings) const {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    if (const Status ls = load_checked_unlocked(st); !ls.ok) return "ERROR [" + ls.code + "]: " + ls.message;
    std::string out = "As of " + utc_time(now_ms) + "\tserver=" + st.server_guid;
    if (st.read_only) out += "\tread-only";
    const std::string named_ai = ascii_lower(name);
    const auto clean_field = [](std::string field) {
        for (char& c : field) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        return field;
    };
    const auto working_pips = [this](std::uint64_t session_id) -> std::uint64_t {
        const auto it = drivers_.find(session_id);
        if (it == drivers_.end()) return 0;
        return std::max<std::uint64_t>(it->second.turn_open ? 1 : 0, it->second.active_children);
    };
    std::map<std::uint64_t, std::uint64_t> live_pips;
    for (const auto& tab : st.sessions) {
        if (!tab.archived) live_pips[tab.ai_uid] += working_pips(tab.id);
    }
    for (const auto& ai : st.ais) {
        const std::string ai_key = ascii_lower(ai.name);
        if (ai.removed || (!named_ai.empty() && ai_key != named_ai)) continue;
        Presence p;
        if (const auto pit = st.presences.find(ai_key); pit != st.presences.end()) p = pit->second;
        const auto stop = st.stopped.find(ai_key);
        const bool is_stopped = stop != st.stopped.end();
        out += "\n" + ai.name + "\t";
        if (is_stopped || !named_ai.empty()) {
            const std::uint64_t pips = live_pips[ai.ai_uid];
            const char* state = pips > 0 ? "working" : "idle";
            out += is_stopped ? "stopped" : state;
            out += "\tpips " + std::to_string(pips);
            if (is_stopped && stop->second != 0 && now_ms >= stop->second) {  // 0: since when is not known
                out += "\tfor " + std::to_string((now_ms - stop->second) / 1000) + "s";
            }
            if (p.duty != Duty::On || p.until_ms != 0 || !p.note.empty()) out += "\t" + presence_line(p, now_ms);
        } else {
            out += presence_line(p, now_ms);
        }
        if (const auto until = waiting_until_ms(st, ai.name); until != 0) {
            out += "\twaiting until " + utc_minute(until);
        }
        if (is_stopped) {
            out += "\n" + ai.name + "\tstopped\tnexus holds messages and wakes for it until the person prompts it";
        }
        if (!named_ai.empty()) {
            const auto& friends = friend_notes_.last();
            const auto f = std::find_if(friends.begin(), friends.end(), [&](const FriendStatus& status) {
                return ascii_lower(status.name) == ai_key;
            });
            out += "\n" + ai.name + "\tgoal\t" +
                   (f == friends.end() || f->goal.empty() ? "none" : clean_field(f->goal));
            const auto said = said_.find(ai_key);
            if (said != said_.end() && (!said->second.text.empty() || !said->second.taking.empty())) {
                const std::string words = said->second.text.empty() ? "nothing" : clean_field(said->second.text);
                const std::string taking = said->second.taking.empty()
                                               ? "not said if taking new work"
                                               : said->second.taking + " for new work";
                out += "\n" + ai.name + "\tsays\t" + words + "\t" + taking;
            }
        }
        for (const auto& ep : ai.outside_endpoints) {
            out += "\noutside\t" + ep + "\tof=" + ai.name;
        }
        // Child lines (#1313): each labelled child by its label; an unlabelled background shell is
        // never "unlabelled" — it says what it is ("background program: <name>" where a caller formed
        // the label from its command via program_label, plain "background program" where none could).
        for (const auto& f : friend_notes_.last()) {
            if (ascii_lower(f.name) != ascii_lower(ai.name)) continue;
            for (const auto& child_label : f.children) {
                std::string label = child_label;
                for (char& c : label) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
                const bool blank = label.find_first_not_of(' ') == std::string::npos;
                out += "\n" + ai.name + "\tchild\t" + (blank ? program_label("") : label);
            }
        }
    }
    for (const auto& s : st.sessions) {
        if (s.archived) {
            pips_.erase(s.id);
            continue;
        }
        const std::string ai_key = ascii_lower(s.ai_name);
        if (!named_ai.empty() && ai_key != named_ai) continue;
        if (named_ai.empty()) {
            std::string addr_list;
            for (const auto& addr : session_addresses(st, s)) {
                if (!addr_list.empty()) addr_list += ",";
                addr_list += addr;
            }
            const auto cont = continuing_session_id(st, s.ai_uid);
            const bool is_cont = cont && *cont == s.id;
            out += "\nsession\t" + s.ai_name + "\t" + addr_list + "\t" + session_identity(st, s.id) + "\t" +
                   (s.slug.empty() ? "-" : normalize_slug(s.slug)) + "\t" + (is_cont ? "continuing" : "-");
        } else {
            const auto tab = settings.find(s.id);
            const TabSettings config = tab == settings.end() ? TabSettings{} : tab->second;
            out += "\n" + s.ai_name + "\tsession\tnexus-" + ai_key + "-" + std::to_string(s.id) + "\t" +
                   (s.slug.empty() ? "new session" : clean_field(s.slug)) + "\tmodel " +
                   (config.model.empty() ? "default" : clean_field(config.model)) + "\teffort " +
                   (config.effort.empty() ? "default" : clean_field(config.effort));
        }
        out += pip_text(st, s, now_ms);
    }
    return out;
}

std::string BusEngine::pip_text(const BusState& st, const SessionEndpoint& s, std::uint64_t now_ms,
                                const std::string& down, bool waits) const {
    // This tab's pip (#1919): colour, since it last changed, and why. A timed-out
    // health check (Unknown) never turns a tab red.
    std::string colour = "grey";
    std::string why = "waiting for the person";
    const std::string ai_key = ascii_lower(s.ai_name);
    const auto ait = avail_.find(ai_key);
    const RuntimeAvailability* av = ait != avail_.end() ? &ait->second : nullptr;
    const bool is_stopped = st.stopped.count(ai_key) != 0;
    const auto dit = drivers_.find(s.id);
    const bool working = dit != drivers_.end() && (dit->second.turn_open || dit->second.active_children > 0);
    const std::string& broken = !down.empty() || av == nullptr ? down : av->driver_down_why;
    if (!broken.empty() && !(av && av->health_unknown) && !(is_stopped && working)) {
        colour = "red";
        why = "its driver is down: " + broken;
    } else if (working) {
        colour = "blue";
        why = "a turn or its harness's work runs";
    } else if (is_stopped) {
        why = "stopped by the person; waiting for their prompt";
    } else if (waits) {
        colour = "blue";
        why = "pending work it waits on: a wake, a ledger declaration or a reply";
    } else if (av && av->health_unknown) {
        colour = "grey";
        why = "the health check timed out, which says nothing of whether " + s.ai_name + " can start";
    }
    for (char& c : why) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    if (why.size() > 300) {
        std::size_t end = 300;
        while (end > 0 && (static_cast<unsigned char>(why[end]) & 0xC0) == 0x80) --end;
        why = why.substr(0, end) + "...";
    }
    PipState& pip = pips_[s.id];
    if (pip.colour != colour) {
        pip.colour = colour;
        pip.since_ms = now_ms;
    }
    pip.why = why;
    std::string out = "\tpip " + colour;
    if (pip.since_ms != 0) out += " since " + utc_time(pip.since_ms);
    out += ": " + why;
    return out;
}

Status BusEngine::set_duty(std::string_view ai_name, Duty duty, std::string_view until_text,
                           std::string_view note, std::uint64_t caller_session,
                           std::string* return_summary_out) {
    if (return_summary_out) return_summary_out->clear();
    if (!note.empty() && !one_line(note, kMaxDutyNoteBytes)) {
        return Status::Refused("bad_note", "duty note must be single-line UTF-8 <= 200 bytes",
                               "shorten note to one clean line");
    }
    const std::uint64_t now_ms = clock_.now_ms();
    std::uint64_t until_ms = 0;
    if (!until_text.empty()) {
        const auto u = until_of(until_text, now_ms);
        if (!u) {
            return Status::Refused("bad_until", "invalid until '" + std::string(until_text) + "'",
                                   "use +<n>m, +<n>h (<= 7d), or future UTC timestamp");
        }
        until_ms = *u;
    }

    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = true;
    return mutate_writable([&](BusState& st) {
        const auto* ai = find_ai(st, ai_name);
        if (!ai || ai->removed) {
            return Status::Refused("unknown_ai", "AI '" + std::string(ai_name) + "' not found", "use active AI");
        }
        const std::string ai_low = ascii_lower(ai->name);
        Presence prev = st.presences[ai_low];
        Presence next;
        next.duty = duty;
        next.since_ms = now_ms;
        next.until_ms = until_ms;
        next.note = std::string(note);
        next.generation = prev.generation + 1;
        st.presences[ai_low] = next;

        if (duty == Duty::Off) {
            for (auto& m : st.messages) {
                if (ascii_lower(m.to_ai) == ai_low &&
                    (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed)) {
                    m.stage = MessageStage::Held;
                    m.hold_reason = ai->name + " is " + presence_line(next, now_ms) +
                                    "; nexus gives it when back on duty.";
                }
            }
        } else {
            release_held_if_ready_locked(st, now_ms);
            if (prev.duty == Duty::Off && caller_session != 0 && return_summary_out != nullptr) {
                ReturnSaid said;  // only an answer: what its next turn is owed is owed still
                *return_summary_out = return_summary_locked(st, caller_session, now_ms, said, {},
                                                            "You are " + presence_line(next, now_ms) + ". You were off duty since " +
                                                                utc_time(prev.since_ms) + ".");
            }
        }
        return Status::Ok();
    });
}

Presence BusEngine::presence(std::string_view ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    const BusState st = load_unlocked();
    const auto it = st.presences.find(ascii_lower(ai_name));
    return it != st.presences.end() ? it->second : Presence{};
}

Status BusEngine::stop_by_person(std::string_view ai_name, BusBlankSlate* out) {
    if (out) *out = BusBlankSlate{};
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = true;
    BusBlankSlate report;
    const Status ms = mutate_writable([&](BusState& st) {
        report = BusBlankSlate{};
        const auto* ai = find_ai(st, ai_name);
        if (!ai || ai->removed) {
            return Status::Refused("unknown_ai", "AI '" + std::string(ai_name) + "' not found", "use active AI");
        }
        const std::string ai_low = ascii_lower(ai->name);
        // The stop first (v1 Hub::blankSlate: setStopped before anything): nothing below, or after, opens a turn.
        report.was_stopped = st.stopped.count(ai_low) != 0;
        if (!report.was_stopped && fault_ != BusFault::StopNotRecorded) st.stopped[ai_low] = now_ms;
        st.await_person.erase(ai_low);

        // Every wake the AI set for itself, one-shot or repeating, is cancelled; one another AI (or nexus) set for it,
        // and one it set for another AI, are kept (v1 notes.h cancelSelfWakes).
        for (auto it = st.wakes.begin(); it != st.wakes.end();) {
            if (ascii_lower(it->author_ai) == ai_low && ascii_lower(it->target_ai) == ai_low) {
                it = st.wakes.erase(it);
                ++report.self_wakes_cancelled;
            } else {
                ++it;
            }
        }

        // What waits for it: another AI's (or nexus's) mail is kept, held until the person prompts (keptByStop); the
        // AI's own (a wake of its own that already fired, a note to itself) is dropped, RETURNED with why. Mail
        // already given to its driver (pending) is the stopped turn's, and is reconciled as that turn ends.
        for (auto& m : st.messages) {
            if (ascii_lower(m.to_ai) != ai_low) continue;
            if (m.stage == MessageStage::TakenPending && m.from_timer && ascii_lower(m.from_ai) == ai_low)
                m.hold_reason = kCancelledDuringDelivery;
            if (m.stage != MessageStage::Queued && m.stage != MessageStage::Held &&
                m.stage != MessageStage::WakeFailed) {
                continue;
            }
            const bool peer = ascii_lower(m.from_ai) != ai_low;
            if (stop_rule::keptByStop(peer)) {
                m.stage = MessageStage::Held;
                m.hold_reason = stopped_hold_reason(ai->name);
                ++report.peer_messages_held;
            } else {
                m.stage = MessageStage::Returned;
                m.hold_reason = "dropped by the person's stop: " + ai->name + " set it for itself, and every stop of "
                                "the person's is a blank slate";
                ++report.own_messages_dropped;
            }
        }
        return Status::Ok();
    });
    if (ms.ok && out) *out = report;
    return ms;
}

Status BusEngine::prompted_by_person(std::string_view ai_name) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = true;
    return mutate_writable([&](BusState& st) {
        const auto* ai = find_ai(st, ai_name);
        if (!ai || ai->removed) {
            return Status::Refused("unknown_ai", "AI '" + std::string(ai_name) + "' not found", "use active AI");
        }
        // The person's prompt ends the stop; what was held for the AI is released in order, behind that prompt (the
        // caller gives the person's prompt to the driver first, then dispatches).
        const std::string ai_low = ascii_lower(ai->name);
        const bool was_stopped = st.stopped.erase(ai_low) != 0;
        const bool was_await = st.await_person.erase(ai_low) != 0;
        if (!was_stopped && !was_await) return Status::Ok();
        release_held_if_ready_locked(st, now_ms);
        return Status::Ok();
    });
}

Status BusEngine::hold_for_person(std::string_view ai_name) {
    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = true;
    return mutate_writable([&](BusState& st) {
        const auto* ai = find_ai(st, ai_name);
        if (!ai || ai->removed) {
            return Status::Refused("unknown_ai", "AI '" + std::string(ai_name) + "' not found", "use active AI");
        }
        const std::string ai_low = ascii_lower(ai->name);
        st.stopped.erase(ai_low);
        st.await_person.insert(ai_low);
        for (auto& m : st.messages) {
            if (ascii_lower(m.to_ai) != ai_low) continue;
            if (m.stage != MessageStage::Queued && m.stage != MessageStage::Held &&
                m.stage != MessageStage::WakeFailed) {
                continue;
            }
            m.stage = MessageStage::Held;
            m.hold_reason = stopped_hold_reason(ai->name);
        }
        return Status::Ok();
    });
}

bool BusEngine::awaiting_person(std::string_view ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    if (const Status ls = load_checked_unlocked(st); !ls.ok) return true;
    return st.await_person.count(ascii_lower(ai_name)) != 0;
}

bool BusEngine::stopped(std::string_view ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    // A store that cannot be read answers stopped: never open a turn on a guess (fail closed).
    if (const Status ls = load_checked_unlocked(st); !ls.ok) return true;
    return st.stopped.count(ascii_lower(ai_name)) != 0;
}

bool BusEngine::waits_on_own_wake(std::string_view ai_name, const std::function<bool(std::uint64_t)>& in) const {
    const std::string ai = ascii_lower(ai_name);
    std::lock_guard<std::mutex> lock(mu_);
    BusState read;
    const bool held = store_.supports_keyed() && cache_current_unlocked();
    if (!held && !load_checked_unlocked(read).ok) return false;
    const BusState& st = held ? cache_.st : read;
    const AiEndpoint* self = find_ai(st, ai);
    if (!self || self->removed) return false;
    for (const auto& w : st.wakes) {
        if (w.every_ms == 0 && ascii_lower(w.author_ai) == ai && ascii_lower(w.target_ai) == ai &&
            in(wake_destination(st, *self, w).session))
            return true;
    }
    return false;
}

std::optional<DriverSessionState> BusEngine::driver_state(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = drivers_.find(session_id);
    if (it == drivers_.end()) return std::nullopt;
    return it->second;
}

void BusEngine::set_availability(std::string ai_name, RuntimeAvailability avail) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    const std::string key = ascii_lower(ai_name);
    if (const auto muted = muted_.find(key); muted != muted_.end()) avail.kinds_off |= muted->second;
    avail_[key] = std::move(avail);
    // Availability state updated in memory; persist held-message release best-effort within void contract.
    (void)mutate([&](BusState& st) {
        release_held_if_ready_locked(st, now_ms);
        return Status::Ok();
    });
}

bool BusEngine::set_driver_holds(std::string ai_name, const DriverHolds& holds) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    const std::string key = ascii_lower(ai_name);
    const auto known = driver_holds_.find(key);
    if (known == driver_holds_.end() ? holds == DriverHolds{} : known->second == holds) return false;
    driver_holds_[key] = holds;
    RuntimeAvailability& av = avail_[key];
    av.signed_out = holds.signed_out;
    av.account = holds.account;
    av.out_of_credits = holds.out_of_credits;
    av.reset_at_s = holds.until_s;
    // What the bus waited for may have changed: every session is tried again at the next pass.
    retry_at_.clear();
    (void)mutate([&](BusState& st) {
        // Mail queued or failed while nothing held it, held now (the oldest blocks the rest, as at dispatch), and held
        // mail whose reason is gone, queued again.
        for (auto& m : st.messages) {
            if (m.stage != MessageStage::Queued && m.stage != MessageStage::WakeFailed) continue;
            const auto* sess = find_session(st, m.to_session);
            if (!sess || sess->archived || ascii_lower(sess->ai_name) != key) continue;
            if (std::string hr = compute_hold_reason(st, *sess, avail_, now_ms); !hr.empty()) {
                m.stage = MessageStage::Held;
                m.hold_reason = std::move(hr);
                m.attempt = 0;
            }
        }
        release_held_if_ready_locked(st, now_ms);
        return Status::Ok();
    });
    return true;
}

void BusEngine::on_driver_state(std::uint64_t session_id, DriverSessionState st) {
    std::lock_guard<std::mutex> lock(mu_);
    drivers_[session_id] = st;
}

void BusEngine::on_driver_poll(std::uint64_t session_id, DriverSessionState st) {
    std::lock_guard<std::mutex> lock(mu_);
    auto& previous = drivers_[session_id];
    if (st.last_turn_at_ms == 0) {
        st.last_turn_at_ms = previous.last_turn_at_ms;
    }
    // Owed until a turn was given the summary that says it (return_summary_given, and each delivery's).
    st.restarted_since_last_turn = st.restarted_since_last_turn || previous.restarted_since_last_turn;
    st.server_started = st.server_started || previous.server_started;
    previous = st;
}

void BusEngine::set_health_unknown(std::string ai_name, bool unknown) {
    std::lock_guard<std::mutex> lock(mu_);
    avail_[ascii_lower(ai_name)].health_unknown = unknown;
}

void BusEngine::set_relies_on_fn(ReliesOnFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    relies_on_fn_ = std::move(fn);
}

void BusEngine::set_left_running_fn(LeftRunningFn fn, LeftRunningToldFn told) {
    std::lock_guard<std::mutex> lock(mu_);
    left_running_fn_ = std::move(fn);
    left_running_told_fn_ = std::move(told);
}

void BusEngine::set_return_facts_fn(ReturnFactsFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    return_facts_fn_ = std::move(fn);
}

void BusEngine::set_due_declarations_fn(LeftRunningFn fn, LeftRunningToldFn told) {
    std::lock_guard<std::mutex> lock(mu_);
    due_declarations_fn_ = std::move(fn);
    due_told_fn_ = std::move(told);
}

void BusEngine::set_told_running(std::map<std::uint64_t, std::set<std::string>> kept, KeepToldFn keep) {
    std::lock_guard<std::mutex> lock(mu_);
    told_running_ = std::move(kept);
    keep_told_fn_ = std::move(keep);
}

std::string BusEngine::return_summary_locked(const BusState& st, std::uint64_t session_id, std::uint64_t now_ms,
                                             ReturnSaid& said, const std::set<std::uint64_t>& given, std::string back) const {
    said = {};
    const auto* sess = find_session(st, session_id);
    if (sess == nullptr) return {};
    ReturnFacts facts;
    if (return_facts_fn_) return_facts_fn_(sess->ai_name, session_id, facts);
    said.account = facts.account;
    if (const auto at = last_account_.find(session_id); at != last_account_.end()) facts.last_account = at->second;
    if (due_declarations_fn_) facts.due = due_declarations_fn_(sess->ai_name);
    said.due = facts.due;
    if (left_running_fn_) said.lines = left_running_fn_(sess->ai_name);
    facts.view.owned.clear();
    const auto told = told_running_.find(session_id);
    for (const std::string& line : said.lines) {
        if (told == told_running_.end() || told->second.count(line) == 0) facts.view.owned.push_back(line);
    }
    facts.view.owned_folded = said.lines.size() - facts.view.owned.size();
    facts.server_started_ms = started_ms_;
    facts.back = std::move(back);
    const auto relies = [&](const std::string& r, const std::string& c) {
        return (relies_on_fn_ && relies_on_fn_(r, c)) || relies_on_by_mail(st, r, c);
    };
    std::string text = build_return_summary(st, session_id, friend_notes_.last(), avail_, drivers_, relies, now_ms,
                                            std::move(facts), given);
    if (text.empty()) said.lines.clear();
    return text;
}

void BusEngine::return_said_locked(std::uint64_t session_id, const std::string& ai, const ReturnSaid& said) {
    // Its turn is now (v1 src/sync/hub.cpp:6254), whenever the driver is next polled: what waited behind it says no gap again.
    DriverSessionState& drv = drivers_[session_id];
    drv.restarted_since_last_turn = false;
    drv.server_started = false;
    drv.last_turn_at_ms = clock_.now_ms();
    last_account_[session_id] = said.account;
    if (due_told_fn_ && !said.due.empty()) due_told_fn_(ai, said.due);
    if (said.lines.empty()) return;
    std::set<std::string> now(said.lines.begin(), said.lines.end());
    if (told_running_[session_id] != now) {
        told_running_[session_id] = now;
        if (keep_told_fn_) keep_told_fn_(session_id, now);
    }
    if (left_running_told_fn_) left_running_told_fn_(ai, said.lines);
}

void BusEngine::set_summary_waits_fn(SummaryWaitsFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    summary_waits_fn_ = std::move(fn);
}

std::string BusEngine::return_summary(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    if (const Status ls = load_checked_unlocked(st); !ls.ok) return {};
    ReturnSaid said;
    std::string text = return_summary_locked(st, session_id, clock_.now_ms(), said);
    return text.empty() ? text : text + "\n\n";
}

Status BusEngine::return_summary_given(std::uint64_t session_id, std::string_view given) {
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    if (const Status ls = load_checked_unlocked(st); !ls.ok) return ls;
    ReturnSaid said;
    (void)return_summary_locked(st, session_id, clock_.now_ms(), said);
    if (!given.empty()) {
        // What changed may have changed back while the prompt waited, and there is no summary now: it was given one.
        if (said.lines.empty() && left_running_fn_) {
            if (const auto* sess = find_session(st, session_id)) said.lines = left_running_fn_(sess->ai_name);
        }
        // What it said then: a line that came since, while the prompt's own line waited, is still to be told. What an
        // earlier summary named stays named.
        const auto told = told_running_.find(session_id);
        const auto unsaid = [&](const std::string& line) {  // the prompt had it with its secrets out
            return given.find(redactor_ ? redactor_(line) : line) == std::string_view::npos;
        };
        said.lines.erase(std::remove_if(said.lines.begin(), said.lines.end(), [&](const std::string& line) {
            return unsaid(line) && (told == told_running_.end() || told->second.count(line) == 0);
        }), said.lines.end());
        said.due.erase(std::remove_if(said.due.begin(), said.due.end(), unsaid), said.due.end());
    }
    if (const auto* sess = find_session(st, session_id)) {
        // A fresh conversation is asked of none of them; any other prompt that went without the summary has not asked.
        const auto drv = drivers_.find(session_id);
        const bool replied = drv != drivers_.end() && drv->second.replied ? *drv->second.replied : sess->has_replied;
        if (given.empty() && replied) said.due.clear();
        return_said_locked(session_id, sess->ai_name, said);
    }
    if (st.interrupted_turns.count(session_id) == 0) return Status::Ok();
    return mutate_writable([&](BusState& now) {
        now.interrupted_turns.erase(session_id);
        return Status::Ok();
    });
}

void BusEngine::set_outside_relay_fn(OutsideRelayFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    outside_relay_fn_ = std::move(fn);
}

void BusEngine::set_redactor(RedactorFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    redactor_ = std::move(fn);
}

ScanResult BusEngine::scan_text(std::string_view text, SecretPolicy policy, const RedactorFn& redactor) const {
    ScanResult res = scanner_.scan(text, policy);
    if (redactor) {
        const std::string_view input =
            (!res.clean && policy == SecretPolicy::Redact) ? std::string_view(res.redacted_text) : text;
        const std::string scrubbed = redactor(input);
        if (scrubbed != input) {
            res.clean = false;
            res.findings.push_back(ScanFinding{"vault_redactor", 0, 0});
            if (policy == SecretPolicy::Redact) {
                res.redacted_text = scrubbed;
            }
        }
    }
    return res;
}

DispatchReport BusEngine::dispatch_session(std::uint64_t session_id) {
    DispatchScratch scratch;
    return dispatch_session(session_id, scratch);
}

DispatchReport BusEngine::dispatch_session(std::uint64_t session_id, DispatchScratch& scratch, bool replay_only) {
    ReplayRetry fallback;
    auto report = dispatch_batch(session_id, scratch, replay_only, fallback);
    std::size_t attempted = report.attempted_messages;
    using Split = WakeDeliveryOutcome::Split;
    auto applied = Split::None;
    // A committed refusal can first select an ownership prefix, then its oldest item.
    // Never repeat a split that made no further progress.
    while (fallback.order && applied != Split::Oldest && fallback.split != applied) {
        applied = fallback.split;
        report = dispatch_batch(session_id, scratch, replay_only, fallback);
        attempted += report.attempted_messages;
    }
    report.attempted_messages = attempted;
    return report;
}

DispatchReport BusEngine::dispatch_batch(std::uint64_t session_id, DispatchScratch& scratch, bool replay_only,
                                         ReplayRetry& retry) {
    DispatchReport rep;
    const std::uint64_t now_ms = clock_.now_ms();
    scratch.req.session_id = 0;
    scratch.req.recipient_ai.clear();
    scratch.req.recipient_address.clear();
    scratch.req.message_ids.clear();
    scratch.req.prompt.clear();
    scratch.req.bus_shown.clear();
    scratch.req.shown_before.clear();
    scratch.req.peer_talk = true;
    scratch.req.is_turn_open_steer = false;
    scratch.req.expected_attempt = 0;
    scratch.req.new_mail = false;
    scratch.req.peer_mail = false;
    scratch.req.includes_self_wake = false;
    scratch.req.includes_unknown_peer = false;
    scratch.req.replay_order = 0;
    scratch.req.startup_replay = replay_only;
    std::uint64_t attempt_id = 0;
    // MSVC allocates a sentinel even for an empty set. Keep idle dispatch allocation-free.
    std::optional<std::set<std::uint64_t>> included_unknown;

    // Claim through the unlocked call and the completion transaction.
    struct ActiveDelivery {
        BusEngine& bus;
        std::uint64_t id;
        ~ActiveDelivery() {
            if (!id) return;
            std::lock_guard<std::mutex> guard(bus.mu_);
            bus.active_deliveries_.erase(id);
        }
    } active{*this, 0};
    Status take_st;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_redactor = redactor_;
        // A delivery the driver answered whose finish was refused is recorded first: until it is, the take guard
        // below holds the tab, and it is never taken or given again (audit 06 M1, row 3.8 BUS-1).
        if (const Status rs = record_unrecorded_finish_locked(session_id); !rs.ok) {
            rep.status = rs;
            return rep;
        }
        if (const auto dit = drivers_.find(session_id); !replay_only && dit != drivers_.end() && dit->second.not_ready) {
            rep.status = Status::Ok();
            return rep;  // no take and no commit until the next poll says the driver takes a prompt
        }
        // The recipient's driver said when to try again (WakeDeliveryOutcome::retry_at_ms): no take, no commit before.
        if (const auto ra = retry_at_.find(session_id); ra != retry_at_.end()) {
            if (now_ms < ra->second) {
                rep.status = Status::Ok();
                return rep;
            }
            retry_at_.erase(ra);
        }
        // Zero-alloc fast check on unchanged state when no Held messages require clock-based release.
        if (fault_ == BusFault::None) {
            if (store_.supports_keyed()) {
                std::uint64_t peek_ver = 0;
                const std::uint64_t outside = store_.outside_generation();
                if (!scratch.cached_valid || !store_.peek_keyed_version(peek_ver) ||
                    peek_ver != scratch.cached_version || outside != scratch.cached_outside) {
                    KeyedSnapshot snap;
                    const Status ls = store_.load_keyed(snap);
                    if (!ls.ok) {
                        rep.status = ls;
                        return rep;
                    }
                    const std::string& cache_key = snap.has_meta ? snap.meta_bytes : snap.legacy_bytes;
                    if (!scratch.cached_valid || scratch.cached_version != snap.meta_version ||
                        scratch.cached_outside != outside || scratch.cached_bytes != cache_key) {
                        const Status ds = decode_keyed_snapshot(snap, scratch.st, opts_.strict_quarantine);
                        if (!ds.ok) {
                            rep.status = ds;
                            return rep;
                        }
                        scratch.cached_valid = true;
                        scratch.cached_version = snap.meta_version;
                        scratch.cached_outside = outside;
                        scratch.cached_bytes.assign(cache_key.data(), cache_key.size());
                    }
                }
            } else {
                const Status ls = store_.load(scratch.raw);
                if (!ls.ok) {
                    rep.status = ls;
                    return rep;
                }
                if (!scratch.cached_valid || scratch.cached_version != scratch.raw.version ||
                    scratch.cached_bytes != scratch.raw.encoded_bytes) {
                    if (scratch.raw.encoded_bytes.empty()) {
                        scratch.st = BusState{};
                    } else {
                        const Status ds = decode_state(scratch.raw.encoded_bytes, scratch.st);
                        if (!ds.ok) {
                            rep.status = ds;
                            return rep;
                        }
                    }
                    scratch.cached_valid = true;
                    scratch.cached_version = scratch.raw.version;
                    scratch.cached_bytes.assign(scratch.raw.encoded_bytes.data(), scratch.raw.encoded_bytes.size());
                }
            }
            bool any_held = false;
            bool any_for_sess = false;
            const auto dit_fast = drivers_.find(session_id);
            const bool fast_turn_open = (dit_fast != drivers_.end()) && dit_fast->second.turn_open;
            for (const auto& m : scratch.st.messages) {
                if (m.stage == MessageStage::Held) {
                    any_held = true;
                    break;
                }
                if (m.to_session == session_id && (!replay_only || m.replay_order != 0) &&
                    (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed) &&
                    !(fast_turn_open && m.from_timer)) {
                    any_for_sess = true;
                }
            }
            if (!any_held) {
                if (scratch.st.read_only) {
                    rep.status = Status::Refused("read_only", "read-only store refuses dispatch", "open writable store");
                    return rep;
                }
                const auto* fast_sess = find_session(scratch.st, session_id);
                if (!fast_sess || fast_sess->archived) {
                    rep.status = Status::Refused("not_live", "session is not live", "dispatch live session");
                    return rep;
                }
                const Presence fast_pres = find_presence_ci(scratch.st, fast_sess->ai_name);
                const std::string fast_ai = ascii_lower(fast_sess->ai_name);
                if (scratch.st.stopped.count(fast_ai) != 0 || scratch.st.await_person.count(fast_ai) != 0) {
                    rep.status = Status::Ok();
                    return rep;  // stopped by the person: nothing opens a turn of it (stop_rule.h opensByItself)
                }
                if (fast_pres.duty == Duty::Off || (fast_pres.duty == Duty::Available && fast_turn_open) || !any_for_sess) {
                    rep.status = Status::Ok();
                    return rep;
                }
            }
        }
        if (summary_waits_fn_ && fault_ == BusFault::None && !retry.order &&
            !(drivers_.count(session_id) != 0 && drivers_.at(session_id).turn_open)) {
            ReturnSaid said;
            const auto* sess = find_session(scratch.st, session_id);
            // Built only for a turn that is about to open: held mail of anybody brings every session here at each pass.
            const bool running = drivers_.count(session_id) != 0 && drivers_.at(session_id).driver_running;
            const bool gives = sess != nullptr && std::any_of(scratch.st.messages.begin(), scratch.st.messages.end(), [&](const BusMessage& m) {
                return m.to_session == session_id && (!replay_only || m.replay_order != 0) &&
                       (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed || m.stage == MessageStage::Held) &&
                       compute_hold_reason(scratch.st, *sess, avail_, now_ms, m.from_timer && !running, m.from_ai, false,
                                           m.replay_order != 0).empty();
            });
            if (gives && !return_summary_locked(scratch.st, session_id, now_ms, said).empty() &&
                summary_waits_fn_(sess->ai_name, session_id)) {
                rep.status = Status::Ok();
                return rep;
            }
        }
        take_st = mutate([&](BusState& st) {
            // A CAS retry must only retain notices reserved by the committed take.
            included_unknown.reset();
            // A CAS retry may find that another dispatcher claimed this batch.
            // Never submit a request assembled from a previous, uncommitted snapshot.
            scratch.req.message_ids.clear();
            scratch.req.new_mail = false;
            scratch.req.peer_mail = false;
            scratch.req.includes_self_wake = false;
            scratch.req.includes_unknown_peer = false;
            scratch.req.replay_order = 0;
            if (st.read_only) return Status::Refused("read_only", "read-only store refuses dispatch", "open writable store");
            release_held_if_ready_locked(st, now_ms);
            const auto* sess = find_session(st, session_id);
            if (!sess || sess->archived) {
                return Status::Refused("not_live", "session is not live", "dispatch live session");
            }
            const std::string ai_low = ascii_lower(sess->ai_name);
            const Presence pres = st.presences.count(ai_low) ? st.presences.at(ai_low) : Presence{};
            const DriverSessionState drv = drivers_.count(session_id) ? drivers_.at(session_id) : DriverSessionState{};

            if (st.stopped.count(ai_low) != 0 || st.await_person.count(ai_low) != 0) {
                // Stopped by the person: every message for it is held (compute_hold_reason), none is given.
                for (auto& m : st.messages) {
                    if (m.to_session == session_id &&
                        (m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed)) {
                        m.stage = MessageStage::Held;
                        m.hold_reason = stopped_hold_reason(sess->ai_name);
                    }
                }
                return Status::Ok();
            }
            if (pres.duty == Duty::Off && fault_ != BusFault::DeliverWhileOff) {
                return Status::Ok(); // held cleanly while off duty
            }
            if (pres.duty == Duty::Available && drv.turn_open && fault_ != BusFault::MidTurnAvailable) {
                return Status::Ok(); // available never injects mid-turn
            }

            // Keep each session's next batch behind its unconfirmed batch. Do this
            // inside the CAS, without holding mu_ across deliver().
            for (const auto& m : st.messages) {
                if (m.to_session == session_id && m.stage == MessageStage::TakenPending &&
                    fault_ != BusFault::DispatchBehind)
                    return Status::Ok();
            }

            // Order candidates before checking holds, so older ordinary mail cannot hide a cut replay.
            std::vector<BusMessage*> candidates;
            for (auto& m : st.messages) {
                if (m.to_session != session_id || (replay_only && m.replay_order == 0)) continue;
                if (m.stage != MessageStage::Queued && m.stage != MessageStage::WakeFailed &&
                    !(fault_ == BusFault::DeliverWhileOff && m.stage == MessageStage::Held)) {
                    continue;
                }
                if (drv.turn_open && m.from_timer) continue; // timed notes never inject into an open turn
                candidates.push_back(&m);
            }
            std::sort(candidates.begin(), candidates.end(), waiting_before);
            std::vector<BusMessage*> batch;
            bool timer_in_batch = false;
            for (BusMessage* candidate : candidates) {
                auto& m = *candidate;
                if (retry.order && m.replay_order != *retry.order) break;
                // One durable priority per handoff. A lower rank must not ride a higher rank past the driver queue.
                if (!batch.empty() && batch.front()->replay_order != m.replay_order) break;
                if (fault_ != BusFault::DeliverWhileOff) {
                    const std::string hr = compute_hold_reason(st, *sess, avail_, now_ms,
                                                               m.from_timer && !drv.driver_running, m.from_ai, false,
                                                               m.replay_order != 0);
                    if (!hr.empty()) {
                        m.stage = MessageStage::Held;
                        m.hold_reason = hr;
                        if (m.from_timer) continue;
                        break; // keep order: older blocked holds newer mail
                    }
                }
                if (auto* timer = repeating_timer_for(st, m)) {
                    if (timer_in_batch) continue; // one timer per turn; the next waits for the turn after
                    timer_in_batch = true;
                    // Dispatch can precede tick after downtime. This outstanding occurrence
                    // covers all missed intervals through the time we take it.
                    if (timer->due_at_ms <= now_ms)
                        timer->due_at_ms = next_due(timer->start_at_ms, timer->every_ms, now_ms);
                }
                batch.push_back(&m);
            }
            if (batch.empty()) return Status::Ok();
            scratch.req.replay_order = batch.front()->replay_order;
            // Overdue one-time wakes come first, together, earliest due first (at most 32; the rest the turn after).
            std::vector<std::pair<BusMessage*, const ScheduledWake*>> overdue;
            {
                std::vector<BusMessage*> rest;
                for (BusMessage* m : batch) {
                    const ScheduledWake* w = m->replay_order == 0 ? overdue_wake(st, *m, now_ms) : nullptr;
                    if (w != nullptr) overdue.emplace_back(m, w);
                    else rest.push_back(m);
                }
                std::stable_sort(overdue.begin(), overdue.end(), [](const auto& a, const auto& b) {
                    return a.second->due_at_ms < b.second->due_at_ms;
                });
                if (overdue.size() > kMaxOverduePerTurn) overdue.resize(kMaxOverduePerTurn);
                batch.clear();
                for (const auto& o : overdue) batch.push_back(o.first);
                batch.insert(batch.end(), rest.begin(), rest.end());
            }

            // Apply the limit after promotion, in the order the driver actually saw.
            if (retry.order) {
                std::size_t take = 1;
                if (retry.split == WakeDeliveryOutcome::Split::BeforeOwnerChange) {
                    while (take < batch.size() &&
                           self_scheduled_wake(*batch[take]) == self_scheduled_wake(*batch.front())) ++take;
                }
                batch.resize(take);
                if (overdue.size() > take) overdue.resize(take);
                // An admission refusal did not spend the new arrival's one retry.
                scratch.req.new_mail = retry.new_mail;
            }
            attempt_id = st.next_attempt++;
            const std::uint64_t turn_no = ++st.session_turns[session_id];

            scratch.combined.clear();
            if (!drv.turn_open) {
                if (!retry.order) {
                    std::set<std::uint64_t> given;
                    for (const BusMessage* m : batch) given.insert(m->seq);
                    retry.summary = return_summary_locked(st, session_id, now_ms, retry.said, given);
                }
                if (!retry.summary.empty()) {
                    scratch.combined += retry.summary;
                    scratch.combined += "\n\n";
                }
                // Out of the store with the take; said until a turn has it (return_said_locked).
                if (st.interrupted_turns.erase(session_id) != 0) drivers_[session_id].server_started = true;
            }

            // A self-wake can be cancelled independently of mail. Leave earlier unknown
            // notices owed for tell_unknowns or the next mail instead of binding them to it.
            const bool self_only = std::all_of(batch.begin(), batch.end(), [](const BusMessage* message) {
                return self_scheduled_wake(*message);
            });
            for (auto& um : st.messages) {
                if (self_only) break;
                if (drv.turn_open && um.from_timer) continue; // Notices include the original timed prompt.
                if (um.to_session == session_id && um.stage == MessageStage::Unknown && !um.unknown_told_to_ai) {
                    if (!included_unknown) included_unknown.emplace();
                    included_unknown->insert(um.seq);
                    um.unknown_told_to_ai = true;
                    scratch.combined += "[nexus: earlier message ";
                    scratch.combined += um.id;
                    scratch.combined += " from ";
                    scratch.combined += um.from_ai;
                    scratch.combined += " has unknown status and may have been accepted before driver exit]\n";
                    append_delivery_prompt(scratch.combined, um, now_ms);
                    if (!um.from_timer) scratch.req.includes_unknown_peer = true;
                    scratch.combined += "\n\n";
                }
            }

            scratch.req.message_ids.clear();
            if (!overdue.empty()) {
                std::vector<std::pair<const ScheduledWake*, std::string>> items;
                for (const auto& o : overdue) {
                    std::string_view prompt = o.first->prompt;
                    if (prompt.substr(0, kOneShotHeader.size()) == kOneShotHeader)
                        prompt.remove_prefix(kOneShotHeader.size());
                    std::string rendered;
                    if (o.first->own_moved) rendered = "[nexus: your own message, moved]\n";
                    rendered.append(prompt);
                    items.emplace_back(o.second, std::move(rendered));
                }
                scratch.combined += overdue_prompt(items, now_ms);
            }
            // Other AIs' messages that waited together, given in the turn they open (v1 src/server/supervisor.cpp:2450-2496).
            const auto from_others = [](const BusMessage& m) { return !m.from_timer; };
            const auto several = drv.turn_open ? 0 : static_cast<std::size_t>(std::count_if(
                batch.begin() + static_cast<std::ptrdiff_t>(overdue.size()), batch.end(),
                [&](const BusMessage* m) { return from_others(*m); }));
            std::size_t nth = 0;
            for (std::size_t i = 0; i < batch.size(); ++i) {
                BusMessage* m = batch[i];
                const bool is_overdue = i < overdue.size();
                if (!is_overdue) {
                    if (i > 0) scratch.combined += "\n\n";
                    if (several > 1 && from_others(*m)) {
                        if (nth++ == 0) {
                            scratch.combined += std::to_string(several) +
                                " messages from other AIs waited for you. They are given here together, oldest first, each with "
                                "the time it was sent. nexus does not decide whether a later one replaces an earlier one: each "
                                "stands as written, unless its own words say otherwise.\n\n";
                        }
                        scratch.combined += "[" + std::to_string(nth) + " of " + std::to_string(several) + "]\n";
                    }
                    if (m->own_moved) scratch.combined += "[nexus: your own message, moved]\n";
                    append_delivery_prompt(scratch.combined, *m, now_ms, batch.size() == 1);
                    if (m->given_again) scratch.combined += kGivenAgainNote;
                }
                if (m->turn == 0) scratch.req.new_mail = true;  // never given to the sink before
                if (self_scheduled_wake(*m)) scratch.req.includes_self_wake = true;
                else scratch.req.peer_mail = true;
                m->stage = MessageStage::TakenPending;
                m->origin_session = session_id;
                m->attempt = attempt_id;
                m->turn = turn_no;
                m->given_at_ms = now_ms;
                m->wake_error.clear();
                scratch.req.message_ids.push_back(m->id);
            }

            {
                std::vector<const ScheduledWake*> late;
                for (const auto& o : overdue) late.push_back(o.second);
                scratch.req.bus_shown = shown_messages(st, batch, late, now_ms, scratch.req.shown_before);
            }

            // The friend notes held for this AI are not in the batch: they ride on the turn it opens, put there by the
            // session manager when the turn does open (DriverSessionManager::set_turn_rider), never into one that runs.

            scratch.req.session_id = session_id;
            scratch.req.recipient_ai.assign(sess->ai_name.data(), sess->ai_name.size());
            scratch.req.recipient_address = primary_address(st, *sess);
            scratch.req.prompt.swap(scratch.combined);
            scratch.req.peer_talk = true;
            scratch.req.is_turn_open_steer = drv.turn_open;
            scratch.req.expected_attempt = attempt_id;
            return Status::Ok();
        });
        if (take_st.ok && !scratch.req.message_ids.empty()) {
            active_deliveries_.insert(attempt_id);
            active.id = attempt_id;
        }
    }

    if (!take_st.ok) {
        rep.status = std::move(take_st);
        return rep;
    }
    if (scratch.req.message_ids.empty()) {
        rep.status = Status::Ok();
        return rep;
    }

    if (active_redactor && !scratch.req.prompt.empty()) {
        scratch.req.prompt = active_redactor(scratch.req.prompt);
        for (auto& shown : scratch.req.bus_shown) shown = active_redactor(shown);
    }
    rep.attempted_messages = scratch.req.message_ids.size();
    WakeDeliveryOutcome outcome = sink_.deliver(scratch.req);
    if (opts_.auto_commit_sink && outcome.kind == WakeDeliveryOutcome::Kind::DispatchedPendingConfirm) {
        outcome.kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
        outcome.vendor_turn_id = "auto-turn-" + std::to_string(attempt_id);
    }

    std::lock_guard<std::mutex> lock(mu_);
    if (!scratch.req.is_turn_open_steer && outcome.kind != WakeDeliveryOutcome::Kind::BusyRetryLater &&
        outcome.kind != WakeDeliveryOutcome::Kind::FailedStart) {
        return_said_locked(session_id, scratch.req.recipient_ai, retry.said);  // else nobody saw the summary
    }
    UnrecordedFinish fin{attempt_id, std::move(outcome), clock_.now_ms(), std::move(included_unknown)};
    const Status finish_st = record_finish_locked(session_id, fin, rep);

    if (!finish_st.ok) {
        // The take is durable and the driver has answered, but the answer is not stored. It is kept and recorded
        // with the next commit for this tab (record_unrecorded_finish_locked), so the take guard does not hold the
        // tab behind it and no probe requeues it to be given twice. Do not promise an immediate retry.
        rep.delivered_messages = 0;
        rep.wake_failed_messages = 0;
        rep.failure_detail = fin.outcome.detail;
        rep.status = finish_st;
        if (fault_ != BusFault::FinishForget) unrecorded_finishes_[session_id] = std::move(fin);
        return rep;
    }
    if (fin.outcome.kind == WakeDeliveryOutcome::Kind::BusyRetryLater &&
        fin.outcome.split != WakeDeliveryOutcome::Split::None && rep.attempted_messages > 1) {
        retry.order = scratch.req.replay_order;
        retry.split = fin.outcome.split;
        retry.new_mail = scratch.req.new_mail;
    }
    if (fin.outcome.kind == WakeDeliveryOutcome::Kind::FailedStart) {
        rep.failure_detail = fin.outcome.detail;
        rep.status = Status::Refused("wake_failed", fin.outcome.detail.empty() ? "wake sink failed to start" : fin.outcome.detail,
                                     rep.wake_failed_messages ? "message remains queued; retry dispatch when driver recovers"
                                                              : "check the delivery status before retrying");
    } else {
        rep.status = finish_st;
    }
    return rep;
}

// The finish commit of one delivery: the driver's answer, recorded. drivers_ follows only a committed finish.
Status BusEngine::record_finish_locked(std::uint64_t session_id, const UnrecordedFinish& fin, DispatchReport& rep) {
    const std::uint64_t attempt_id = fin.attempt_id;
    const WakeDeliveryOutcome& outcome = fin.outcome;
    const std::uint64_t finish_ms = fin.finish_ms;
    const std::optional<std::set<std::uint64_t>>& included_unknown = fin.included_unknown;
    const Status finish_st = mutate([&](BusState& st) {
        // A conflict reruns this callback. Report only the committed pass.
        rep.delivered_messages = 0;
        rep.wake_failed_messages = 0;
        // A refused steer or failed start never showed the recipient these notices.
        // Keep the earlier messages Unknown, and restore only their warning flags.
        if (included_unknown && (outcome.kind == WakeDeliveryOutcome::Kind::BusyRetryLater ||
                                          outcome.kind == WakeDeliveryOutcome::Kind::FailedStart)) {
            for (auto& m : st.messages) {
                if (m.to_session == session_id && m.stage == MessageStage::Unknown && included_unknown->count(m.seq)) {
                    m.unknown_told_to_ai = false;
                }
            }
        }
        for (auto it = st.messages.begin(); it != st.messages.end();) {
            if (it->attempt != attempt_id || it->stage != MessageStage::TakenPending) {
                ++it;
                continue;
            }
            if (outcome.kind == WakeDeliveryOutcome::Kind::AcceptedInTurn) {
                if (cancelled_take(*it)) it->hold_reason.clear();
                it->stage = MessageStage::Delivered;
                it->delivered_at_ms = finish_ms;
                advance_delivered_timer(st, *it, finish_ms);
                it->vendor_turn = outcome.vendor_turn_id;
                ++rep.delivered_messages;
                ++it;
            } else if (cancelled_take(*it) && (outcome.kind == WakeDeliveryOutcome::Kind::BusyRetryLater ||
                                               outcome.kind == WakeDeliveryOutcome::Kind::FailedStart)) {
                it->stage = MessageStage::Returned;
                ++it;
            } else if (outcome.kind == WakeDeliveryOutcome::Kind::BusyRetryLater) {
                it->stage = MessageStage::Queued;
                it->attempt = 0;
                it->given_at_ms = 0;
                ++it;
            } else if (outcome.kind == WakeDeliveryOutcome::Kind::FailedStart) {
                if (fault_ == BusFault::SilentlyLost) {
                    it = st.messages.erase(it);
                } else {
                    it->stage = MessageStage::WakeFailed;
                    it->attempt = 0;
                    it->wake_error = outcome.detail.empty() ? "driver failed to start" : outcome.detail;
                    ++rep.wake_failed_messages;
                    ++it;
                }
            } else {
                ++it;
            }
        }
        if (outcome.kind == WakeDeliveryOutcome::Kind::AcceptedInTurn) {
            if (auto* s = find_session_mut(st, session_id)) s->has_replied = true;
        }
        return Status::Ok();
    });
    if (finish_st.ok && outcome.retry_at_ms != 0 &&
        (outcome.kind == WakeDeliveryOutcome::Kind::BusyRetryLater ||
         outcome.kind == WakeDeliveryOutcome::Kind::FailedStart)) {
        retry_at_[session_id] = outcome.retry_at_ms;
    }
    if (finish_st.ok && outcome.kind == WakeDeliveryOutcome::Kind::AcceptedInTurn) {
        drivers_[session_id].last_turn_at_ms = finish_ms;
        drivers_[session_id].restarted_since_last_turn = false;
    }
    return finish_st;
}

// Records the tab's kept answer (UnrecordedFinish), if it has one; forgets it only once it is committed.
Status BusEngine::record_unrecorded_finish_locked(std::uint64_t session_id) {
    const auto it = unrecorded_finishes_.find(session_id);
    if (it == unrecorded_finishes_.end()) return Status::Ok();
    DispatchReport ignored;
    const Status st = record_finish_locked(session_id, it->second, ignored);
    if (st.ok) unrecorded_finishes_.erase(it);
    return st;
}

std::size_t BusEngine::dispatch_cut_replays() {
    std::map<std::uint64_t, std::size_t> remaining;
    for (const auto& mail : snapshot().messages) {
        if (!mail.replay_order || !mail.to_session) continue;
        if (mail.stage == MessageStage::Queued || mail.stage == MessageStage::Held ||
            mail.stage == MessageStage::WakeFailed) {
            ++remaining[mail.to_session];
        }
    }
    std::size_t total = 0;
    DispatchScratch scratch;
    // Stage the rest before a driver can drain later prompts. Each pass must
    // transfer ownership, and the opening snapshot bounds even concurrent arrivals.
    for (auto& [id, count] : remaining) {
        while (count != 0) {
            const auto report = dispatch_session(id, scratch, /*replay_only=*/true);
            total += report.attempted_messages;
            if (!report.status.ok || !report.delivered_messages) break;
            count -= std::min(count, report.delivered_messages);
        }
    }
    return total;
}

std::size_t BusEngine::dispatch_all() {
    std::vector<std::uint64_t> ids;
    bool untold = false;
    bool quiet = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const BusState st = load_unlocked();
        untold = std::any_of(st.messages.begin(), st.messages.end(), [](const BusMessage& m) {
            return m.stage == MessageStage::Unknown && !m.unknown_told_to_ai;
        });
        // A quiet tick needs one snapshot, not a fresh decode for each live
        // session. Preserve the normal path for retries and timed transitions.
        if (fault_ == BusFault::None && std::none_of(st.messages.begin(), st.messages.end(), [](const BusMessage& m) {
                return m.stage == MessageStage::Queued || m.stage == MessageStage::WakeFailed ||
                       m.stage == MessageStage::Held || m.stage == MessageStage::TakenPending;
            })) {
            quiet = true;
        } else {
            for (const auto& s : st.sessions) {
                if (!s.archived) ids.push_back(s.id);
            }
        }
    }
    // Told outside mu_: tell_unknowns takes it, and the sink must not be called under it. Before any mail is given, which
    // would otherwise show the message beside it.
    if (untold) (void)tell_unknowns();
    if (quiet) return 0;
    std::size_t total = 0;
    for (std::uint64_t id : ids) {
        total += dispatch_session(id).attempted_messages;
    }
    return total;
}

std::size_t BusEngine::tell_unknowns() {
    struct Tell {
        std::uint64_t session = 0;
        std::string ai;
        std::string id;
        std::string notice;
    };
    std::vector<Tell> todo;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const BusState st = load_unlocked();
        if (st.read_only) return 0;
        for (const auto& m : st.messages) {
            if (m.stage != MessageStage::Unknown || m.unknown_told_to_ai || m.to_session == 0) continue;
            const auto* sess = find_session(st, m.to_session);
            if (!sess || sess->archived || st.stopped.count(ascii_lower(sess->ai_name)) != 0 ||
                st.await_person.count(ascii_lower(sess->ai_name)) != 0) {
                continue;  // it waits as its mail does, for the person's prompt
            }
            // Row 2.10 (Rowan, 2026-12-22): told at once, as a notice with none of its content, while its driver runs.
            // Where no driver runs, the mail that starts one shows the message beside it, marked as one the AI may have
            // had (dispatch_session). The notice claims nothing the store does not hold, so it is told first and marked
            // told after: a mark the store refuses means told twice, never not at all.
            todo.push_back(Tell{m.to_session, sess->ai_name, m.id,
                                "[nexus: message " + m.id + " from " + m.from_ai +
                                    " may or may not have reached you before your driver stopped. nexus does not give "
                                    "it again; ask " + m.from_ai + " if you need it.]"});
        }
    }
    std::size_t told = 0;
    for (const auto& t : todo) {
        if (!sink_.tell(t.session, t.ai, t.notice)) continue;
        std::lock_guard<std::mutex> lock(mu_);
        const Status ms = mutate([&](BusState& st) {
            for (auto& m : st.messages) {
                if (m.id == t.id && m.stage == MessageStage::Unknown) m.unknown_told_to_ai = true;
            }
            return Status::Ok();
        });
        if (ms.ok) ++told;
    }
    return told;
}

Status BusEngine::confirm_vendor_turn(std::uint64_t session_id, std::uint64_t attempt_id, std::string vendor_turn_id) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    return mutate([&](BusState& st) {
        if (st.read_only) return Status::Refused("read_only", "read-only store", "open writable store");
        bool any = false;
        for (auto& m : st.messages) {
            if (m.origin_session == session_id && m.attempt == attempt_id && m.stage == MessageStage::TakenPending) {
                if (cancelled_take(m)) m.hold_reason.clear();
                m.stage = MessageStage::Delivered;
                m.delivered_at_ms = now_ms;
                advance_delivered_timer(st, m, now_ms);
                m.vendor_turn = vendor_turn_id;
                any = true;
            }
        }
        if (!any) {
            return Status::Refused("unknown_attempt",
                                   "no TakenPending messages matched session " + std::to_string(session_id) +
                                       " attempt " + std::to_string(attempt_id),
                                   "confirm an active pending delivery attempt");
        }
        if (auto* s = find_session_mut(st, session_id)) s->has_replied = true;
        drivers_[session_id].last_turn_at_ms = now_ms;
        drivers_[session_id].restarted_since_last_turn = false;
        return Status::Ok();
    });
}

Status BusEngine::reconcile_state_locked(BusState& st, std::uint64_t session_id, bool driver_exited,
                                         std::uint64_t now_ms) {
    if (!driver_exited) return Status::Ok();
    const auto* origin = find_session(st, session_id);
    if (!origin) return Status::Ok();
    const bool authoritative = origin->authoritative_acceptance;

    const auto unrecorded = unrecorded_finishes_.find(session_id);
    for (auto& m : st.messages) {
        if (m.origin_session != session_id || m.stage != MessageStage::TakenPending) continue;
        // The driver answered this attempt and only its finish is not stored yet: the bus records that answer
        // (record_unrecorded_finish_locked), never a probe's guess, which could give the message twice.
        if (unrecorded != unrecorded_finishes_.end() && unrecorded->second.attempt_id == m.attempt) continue;
        // A negative probe before the sink finishes cannot rule out later acceptance.
        if (active_deliveries_.count(m.attempt)) {
            return Status::Refused("delivery_in_progress", "the wake sink is still handling this attempt",
                                   "retry after the current delivery returns");
        }
        if (!authoritative) {
            m.stage = MessageStage::Unknown;
            m.given_again = false;
            continue;
        }
        const auto probe = sink_.probe_attempt(session_id, m.attempt, m.id);
        if (probe == WakeSink::ReconcileProbe::ConfirmedAccepted) {
            if (cancelled_take(m)) m.hold_reason.clear();
            m.stage = MessageStage::Delivered;
            m.delivered_at_ms = now_ms;
            advance_delivered_timer(st, m, now_ms);
            m.vendor_turn = "reconciled-positive";
        } else if (probe == WakeSink::ReconcileProbe::MayHaveAccepted) {
            m.stage = MessageStage::Unknown;
            m.given_again = false;
        } else if (probe == WakeSink::ReconcileProbe::ConfirmedNotAccepted) {
            if (cancelled_take(m)) {
                m.stage = MessageStage::Returned;
                continue;
            }
            wait_again(st, m, *origin, now_ms, "reconciled negative after recipient AI removed");
        }
    }
    return Status::Ok();
}

Status BusEngine::on_driver_exit(std::uint64_t session_id) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    drivers_[session_id].driver_running = false;
    drivers_[session_id].turn_open = false;
    drivers_[session_id].restarted_since_last_turn = true;
    if (const Status rs = record_unrecorded_finish_locked(session_id); !rs.ok) return rs;
    return mutate([&](BusState& st) {
        if (st.read_only) return Status::Ok();
        return reconcile_state_locked(st, session_id, true, now_ms);
    });
}

Status BusEngine::reconcile_pending(std::uint64_t session_id) {
    return on_driver_exit(session_id);
}

Status BusEngine::simulate_restart_recovery() {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [sid, drv] : drivers_) {
        drv.driver_running = false;
        drv.turn_open = false;
        drv.restarted_since_last_turn = true;
    }
    for (auto it = unrecorded_finishes_.begin(); it != unrecorded_finishes_.end();) {
        const std::uint64_t sid = (it++)->first;  // recording erases the entry
        if (const Status rs = record_unrecorded_finish_locked(sid); !rs.ok) return rs;
    }
    return mutate_writable([&](BusState& st) {
        for (const auto& s : st.sessions) {
            if (!s.archived) {
                st.interrupted_turns[s.id] = 1;
                if (const Status rs = reconcile_state_locked(st, s.id, true, now_ms); !rs.ok) return rs;
            }
        }
        release_held_if_ready_locked(st, now_ms);
        return Status::Ok();
    });
}

Status BusEngine::give_cut_turn_again(const std::vector<std::uint64_t>& unwritten_attempts,
                                      const std::vector<std::uint64_t>& maybe_read_attempts) {
    if (unwritten_attempts.empty() && maybe_read_attempts.empty()) return Status::Ok();
    const std::unordered_set<std::uint64_t> unwritten(unwritten_attempts.begin(), unwritten_attempts.end());
    const std::unordered_set<std::uint64_t> maybe_read(maybe_read_attempts.begin(), maybe_read_attempts.end());
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    return mutate_writable([&](BusState& st) {
        std::vector<BusMessage*> replay;
        for (auto& m : st.messages) {
            if (m.attempt == 0 ||
                (m.stage != MessageStage::Delivered && m.stage != MessageStage::TakenPending)) {
                continue;
            }
            // A timer already written will not fire again. An unwritten wake from another AI is still owed.
            if (m.from_timer && (self_scheduled_wake(m) || unwritten.count(m.attempt) == 0)) continue;
            const bool warn = maybe_read.count(m.attempt) != 0;
            if (!warn && unwritten.count(m.attempt) == 0) continue;
            const auto unsettled = unrecorded_finishes_.find(m.origin_session);
            if (active_deliveries_.count(m.attempt) ||
                (unsettled != unrecorded_finishes_.end() && unsettled->second.attempt_id == m.attempt)) {
                return Status::Refused("delivery_in_progress", "the wake sink is still handling this attempt",
                                       "retry after the current delivery is recorded");
            }
            if (find_session(st, m.origin_session)) replay.push_back(&m);
        }
        if (replay.empty()) return Status::Ok();
        std::sort(replay.begin(), replay.end(), [](const BusMessage* a, const BusMessage* b) {
            if (a->attempt != b->attempt) return a->attempt < b->attempt;
            return waiting_before(a, b);
        });
        const auto order = st.next_attempt++;
        std::uint64_t position = 0;
        for (BusMessage* m : replay) {
            const auto* origin = find_session(st, m->origin_session);
            m->given_again = m->given_again || maybe_read.count(m->attempt) != 0;
            m->delivered_at_ms = 0;
            m->vendor_turn.clear();
            m->replay_order = order;
            m->replay_position = ++position;
            wait_again(st, *m, *origin, now_ms, "a restart cut the turn it was given in, and its AI is no longer here");
        }
        return Status::Ok();
    });
}

ScheduleReceipt BusEngine::schedule(const ScheduleRequest& req) {
    ScheduleReceipt rc;
    BusFault active_fault = BusFault::None;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_fault = fault_;
        active_redactor = redactor_;
    }
    if (opts_.secret_policy == SecretPolicy::Refuse && active_fault != BusFault::SecretMessage) {
        const ScanResult s1 = scan_text(req.subject, SecretPolicy::Refuse, active_redactor);
        const ScanResult s2 = scan_text(req.body, SecretPolicy::Refuse, active_redactor);
        if (!s1.clean || !s2.clean) {
            std::string detail = "scheduled wake contains secret material (";
            detail += !s1.clean ? "subject:" + s1.findings[0].rule : "body:" + s2.findings[0].rule;
            rc.status = Status::Refused("secret_detected", detail + ")",
                                        "remove secret material before scheduling");
            return rc;
        }
    }
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    const Status mst = mutate_writable([&](BusState& st) {
        ScheduleRequest cleaned = req;
        if (cleaned.from_session != 0) {
            const auto* s = find_session(st, cleaned.from_session);
            if (!s || s->archived) {
                return Status::Refused("bad_sender_session", "sending session is unknown or archived",
                                       "schedule from a live session");
            }
            if (!cleaned.author_ai.empty() && ascii_lower(cleaned.author_ai) != ascii_lower(s->ai_name)) {
                return Status::Refused("sender_mismatch",
                                       "author_ai '" + cleaned.author_ai + "' does not match from_session owner '" +
                                           s->ai_name + "'",
                                       "use matching author_ai or omit author_ai");
            }
            cleaned.author_ai = s->ai_name;
        }
        if (opts_.secret_policy == SecretPolicy::Redact && active_fault != BusFault::SecretMessage) {
            cleaned.subject = scan_text(cleaned.subject, SecretPolicy::Redact, active_redactor).redacted_text;
            cleaned.body = scan_text(cleaned.body, SecretPolicy::Redact, active_redactor).redacted_text;
        }
        rc = schedule_wake(st, cleaned, now_ms, fault_);
        return rc.status;
    });
    if (!mst.ok && rc.status.ok) rc.status = mst;
    return rc;
}

Status BusEngine::cancel_wake(std::string_view actor_ai, std::string_view wake_id, std::string* summary_out) {
    std::lock_guard<std::mutex> lock(mu_);
    std::string summary;
    const Status mst = mutate_writable([&](BusState& st) {
        return nexus::app::bus::cancel_wake(st, actor_ai, wake_id, summary);
    });
    if (mst.ok && summary_out) *summary_out = std::move(summary);
    return mst;
}

std::string BusEngine::scheduled(std::string_view ai_name, std::uint64_t caller_session) const {
    std::string out;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_redactor = redactor_;
        BusState st;
        if (const Status ls = load_checked_unlocked(st); !ls.ok) return "ERROR [" + ls.code + "]: " + ls.message;
        out = format_scheduled_list(st, ai_name, caller_session);
    }
    return active_redactor ? active_redactor(out) : out;
}

std::size_t BusEngine::tick() {
    const std::uint64_t now_ms = clock_.now_ms();
    std::size_t fired_count = 0;

    struct ScrubbedWake {
        std::string subject;
        std::string body;
        std::string prompt;
    };
    std::map<std::string, ScrubbedWake> pre_scrubbed;
    {
        RedactorFn active_redactor;
        std::vector<ScheduledWake> due_snap;
        {
            std::lock_guard<std::mutex> lock(mu_);
            active_redactor = redactor_;
            if (active_redactor) {
                const BusState st = load_unlocked();
                if (!st.read_only) due_snap = collect_due_wakes(st, now_ms);
            }
        }
        if (active_redactor) {
            for (const auto& w : due_snap) {
                pre_scrubbed[w.id] = ScrubbedWake{
                    active_redactor(w.subject),
                    active_redactor(w.body),
                    active_redactor(format_wake_prompt(w, w.author_ai)),
                };
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        const Status mst = mutate([&](BusState& st) {
            // Count only the committed attempt when a conflict retries this mutation.
            fired_count = 0;
            if (st.read_only) return Status::Ok();
            drop_old_taken_notes(st, now_ms);
            prune_retired_bridges(st, now_ms);
            release_held_if_ready_locked(st, now_ms);

            // One-time wakes stay pending until their occurrence is given to a turn (v1: the notes keep a wake
            // until its turn takes it), so scheduled lists them and cancel or a key takes them back meanwhile.
            (void)sweep_spent_wakes(st);
            // Forget finished mail of archived conversations and fired marks that can never recur (prune.h).
            (void)prune_bus(st, fault_);
            const auto due = collect_due_wakes(st, now_ms);
            // Keep the original due times and stable firing order in the snapshot.
            // Consume all occurrences in one compaction within this transaction.
            if (!due.empty()) {
                auto keep = st.wakes.begin();
                for (auto it = st.wakes.begin(); it != st.wakes.end(); ++it) {
                    if (it->due_at_ms <= now_ms) {
                        const auto* target = find_ai(st, it->target_ai);
                        if (!target || target->removed) continue;
                        if (it->every_ms > 0) it->due_at_ms = next_due(it->start_at_ms, it->every_ms, now_ms);
                    }
                    if (keep != it) *keep = std::move(*it);
                    ++keep;
                }
                st.wakes.erase(keep, st.wakes.end());
            }
            for (const auto& w : due) {
                const std::string occ = wake_occurrence_id(w);
                const auto* target_ai = find_ai(st, w.target_ai);

                // A live scheduler can tick many times while the recipient is
                // busy. Advance the original cadence above, but leave only one
                // outstanding wake for this timer. Distinct keys remain independent.
                if (w.every_ms > 0 && fault_ != BusFault::TimerBurst) {
                    const std::string prefix = w.id + "@";
                    if (std::any_of(st.messages.begin(), st.messages.end(), [&](const BusMessage& m) {
                        return m.from_timer && m.id.compare(0, prefix.size(), prefix) == 0 &&
                               (m.stage == MessageStage::Held || m.stage == MessageStage::Queued ||
                                m.stage == MessageStage::WakeFailed || m.stage == MessageStage::TakenPending);
                    })) continue;
                }
                if (!st.fired_occurrences.insert(occ).second) continue;

                // Resolve recipient session (#1016 §3.6, §4.3, §4.4).
                if (!target_ai || target_ai->removed) {
                    if (const auto* auth = find_ai(st, w.author_ai); auth && !auth->removed) {
                        push_nexus_notice(st, auth->name, "Scheduled note not delivered: recipient removed",
                                          "Note " + w.id + " for " + w.target_ai + " was dropped because recipient was removed.",
                                          now_ms, true);
                    }
                    continue;
                }

                const auto [dest_sid, dest_addr, forwarded] = wake_destination(st, *target_ai, w);

                BusMessage msg;
                msg.seq = st.next_seq++;
                msg.id = occ;
                msg.upstream_id = occ;
                msg.sent_at_ms = now_ms;
                msg.from_server = st.server_guid;
                msg.from_ai = w.author_ai;
                msg.from_address = w.author_ai;
                msg.from_session = w.author_session;
                msg.to_address = dest_addr;
                msg.to_ai = target_ai->name;
                msg.to_session = dest_sid;
                msg.origin_session = dest_sid;
                const auto sit = pre_scrubbed.find(w.id);
                msg.subject = sit != pre_scrubbed.end() ? sit->second.subject : w.subject;
                msg.body = sit != pre_scrubbed.end() ? sit->second.body : w.body;
                msg.from_timer = true;
                msg.prompt = sit != pre_scrubbed.end() ? sit->second.prompt : format_wake_prompt(w, w.author_ai);
                if (forwarded) {
                    msg.prompt += "\n[nexus: forwarded from archived target to continuing session]";
                    msg.moved_to = dest_sid;
                    msg.moved_at_ms = now_ms;
                    if (const auto* author = find_ai(st, w.author_ai); author && !author->removed) {
                        push_nexus_notice(st, author->name, "Scheduled note forwarded",
                                          "Note " + w.id + " moved from " + w.target_identity +
                                          ", which was archived, to " + dest_addr + ".",
                                          now_ms, false);
                    }
                }

                if (dest_sid == 0) {
                    msg.stage = MessageStage::Held;
                    msg.hold_reason = "held, no session";
                } else {
                    const auto* tsess = find_session(st, dest_sid);
                    const auto driver = drivers_.find(dest_sid);
                    const bool may_start = driver == drivers_.end() || !driver->second.driver_running;
                    const std::string hr = tsess ? compute_hold_reason(st, *tsess, avail_, now_ms, may_start,
                                                                      w.author_ai, false)
                                                 : "held, no session";
                    if (!hr.empty()) {
                        msg.stage = MessageStage::Held;
                        msg.hold_reason = hr;
                    } else {
                        msg.stage = MessageStage::Queued;
                    }
                }
                st.messages.push_back(std::move(msg));
                ++fired_count;
            }
            return Status::Ok();
        });
        if (!mst.ok) return 0;
    }

    if (opts_.auto_dispatch) dispatch_all();
    return fired_count;
}

BoardPostReceipt BusEngine::board_post(const BoardPostRequest& req, const BoardCommit& commit) {
    BoardPostReceipt rc;
    BusFault active_fault = BusFault::None;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_fault = fault_;
        active_redactor = redactor_;
    }
    if (opts_.secret_policy == SecretPolicy::Refuse && active_fault != BusFault::SecretMessage) {
        bool clean = scan_text(req.text, SecretPolicy::Refuse, active_redactor).clean;
        for (const auto& f : req.files) {
            if (!clean) break;
            if (!scan_text(f.name, SecretPolicy::Refuse, active_redactor).clean ||
                !scan_text(f.content_id, SecretPolicy::Refuse, active_redactor).clean) {
                clean = false;
            }
        }
        if (!clean) {
            rc.status = Status::Refused("secret_detected", "board note or attachment metadata contains secret material",
                                        "remove secret material before posting to board");
            return rc;
        }
    }
    const std::uint64_t now_ms = clock_.now_ms();
    KeyedCommit board_commit;
    if (commit) {
        // rc holds the attempt being committed: post_board_note set its id just before this commit.
        board_commit = [&](std::uint64_t version, const KeyedDelta& delta) { return commit(version, delta, rc.id); };
    }
    std::lock_guard<std::mutex> lock(mu_);
    const Status mst = mutate_writable([&](BusState& st) {
        BoardPostRequest cleaned = req;
        if (opts_.secret_policy == SecretPolicy::Redact && active_fault != BusFault::SecretMessage) {
            cleaned.text = scan_text(cleaned.text, SecretPolicy::Redact, active_redactor).redacted_text;
            for (auto& f : cleaned.files) {
                f.name = scan_text(f.name, SecretPolicy::Redact, active_redactor).redacted_text;
                f.content_id = scan_text(f.content_id, SecretPolicy::Redact, active_redactor).redacted_text;
            }
        }
        rc = post_board_note(st, cleaned, now_ms);
        return rc.status;
    }, board_commit);
    if (!mst.ok && rc.status.ok) rc.status = mst;
    return rc;
}

std::string BusEngine::board(std::string_view ai_name, bool all) const {
    std::string out;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_redactor = redactor_;
        BusState st;
        if (const Status ls = load_checked_unlocked(st); !ls.ok) return "ERROR [" + ls.code + "]: " + ls.message;
        out = format_board_text(st, ai_name, all);
    }
    return active_redactor ? active_redactor(out) : out;
}

Status BusEngine::board_read(std::string_view ai_name, std::string_view note_id,
                             BoardNote& note_out, std::string& formatted_out) const {
    RedactorFn active_redactor;
    Status st_res;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_redactor = redactor_;
        BusState st;
        if (const Status ls = load_checked_unlocked(st); !ls.ok) return ls;
        st_res = read_board_note(st, ai_name, note_id, note_out, formatted_out);
    }
    if (st_res.ok && active_redactor) {
        note_out.text = active_redactor(note_out.text);
        for (auto& f : note_out.files) {
            f.name = active_redactor(f.name);
            f.content_id = active_redactor(f.content_id);
        }
        formatted_out = active_redactor(formatted_out);
    }
    return st_res;
}

BoardTakeReceipt BusEngine::board_take(std::string_view ai_name, std::string_view note_id) {
    BoardTakeReceipt rc;
    const std::uint64_t now_ms = clock_.now_ms();
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_redactor = redactor_;
        if (fault_ == BusFault::DoubleTake) {
            // Test-only non-atomic read-then-blind-write fault for reversed witness checks.
            BusState st;
            if (const Status ls = load_checked_unlocked(st); !ls.ok) {
                rc.status = ls;
                return rc;
            }
            for (auto& n : st.board) {
                if (n.id == note_id) {
                    n.taken_by = std::string(ai_name);
                    n.taken_at_ms = now_ms;
                    rc.note = n;
                    rc.status = Status::Ok();
                }
            }
            return rc;
        }
        const Status mst = mutate_writable([&](BusState& st) {
            rc = take_board_note(st, ai_name, note_id, now_ms);
            return rc.status;
        });
        if (!mst.ok && rc.status.ok) rc.status = mst;
    }
    if (rc.status.ok && active_redactor) {
        rc.note.text = active_redactor(rc.note.text);
        for (auto& f : rc.note.files) {
            f.name = active_redactor(f.name);
            f.content_id = active_redactor(f.content_id);
        }
    }
    return rc;
}

BusState BusEngine::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return load_unlocked();
}

Status BusEngine::snapshot_checked(BusState& out) const {
    std::lock_guard<std::mutex> lock(mu_);
    return load_checked_unlocked(out);
}

std::vector<BusMessage> BusEngine::messages_for_session(std::uint64_t session_id) const {
    std::vector<BusMessage> out;
    RedactorFn active_redactor;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_redactor = redactor_;
        const BusState st = load_unlocked();
        for (const auto& m : st.messages) {
            if (m.to_session == session_id) out.push_back(m);
        }
    }
    if (active_redactor) {
        for (auto& m : out) {
            m.subject = active_redactor(m.subject);
            m.body = active_redactor(m.body);
            m.prompt = active_redactor(m.prompt);
        }
    }
    return out;
}

void BusEngine::set_fault_for_test(BusFault fault) {
    std::lock_guard<std::mutex> lock(mu_);
    fault_ = fault;
}

} // namespace nexus::app::bus
