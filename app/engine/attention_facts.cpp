#include "app/engine/attention_facts.h"

#include "app/sync/attention_record.h"

#include <algorithm>
#include <utility>

namespace nexus::app::engine {
namespace {

using sync::AttentionReason;

// The AI's last text since the last prompt, the person's or the bus's: empty when it said nothing after it (v1 Hub::lastReply).
std::string last_reply(const drivers::SessionSnapshot& snap) {
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    for (auto it = snap.transcript.rbegin(); it != snap.transcript.rend(); ++it) {
        if (it->kind == Kind::AiText) return it->text;
        if (it->kind == Kind::UserPrompt || it->kind == Kind::Bus) return {};
    }
    return {};
}

}  // namespace

AttentionFacts::AttentionFacts(store::Store& store, std::function<std::uint64_t()> long_turn_ms,
                               std::function<bool(std::uint64_t)> holds)
    : store_(store), long_turn_ms_(std::move(long_turn_ms)), holds_(std::move(holds)) {}

store::Status AttentionFacts::open(std::uint64_t run) {
    return store_.transact([&](store::Transaction& tx) {
        for (const char* kind : {sync::kKindAttention, sync::kKindWindowView}) {
            for (const store::Record& held : tx.list(kind)) {
                if (const auto st = tx.erase(kind, held.key); !st.is_ok()) return st;
            }
        }
        return tx.put(sync::kKindServerRun, sync::kServerRunKey, sync::encode_attention_number(run));
    });
}

void AttentionFacts::session_polled(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                    drivers::SessionActivity activity, std::uint64_t now_ms) {
    using drivers::SessionActivity;
    const auto is_running = [](SessionActivity a) { return a == SessionActivity::Busy || a == SessionActivity::Working; };
    const auto [it, made] = seen_.try_emplace(sid);
    const Seen was = it->second;
    Seen& now = it->second;
    now.activity = activity;
    now.next_turn = snap.next_turn;
    now.entries = snap.transcript.size();
    // An error told in plain words, with its technical text under it (v1 Hub::commit).
    for (std::size_t i = made ? now.entries : std::min(was.entries, now.entries); i < now.entries; ++i) {
        const auto& entry = snap.transcript[i];
        if (entry.kind == drivers::SessionSnapshot::TranscriptItem::Kind::Notice && entry.detail_start != 0)
            told(sid, entry.text.substr(0, entry.detail_start));
    }
    const bool running = is_running(activity);
    if (made) {
        // What the session came with is from before: it tells the person nothing new.
        now.began_ms = now_ms;
        return;
    }
    if (running) {
        if (!is_running(was.activity)) now.began_ms = now_ms;
        return;
    }
    // The end is the return to idle; a session that went down is told by its cursor. A turn may open and end between
    // two polls: its number moved on.
    const bool ran = is_running(was.activity);
    if (activity != SessionActivity::Idle || (!ran && snap.next_turn == was.next_turn)) return;
    // v2's driver manager shows a session idle again after most errors, where v1's showed it down.
    if (snap.last_turn_errored) return;
    const std::uint64_t took = ran && now_ms > was.began_ms ? now_ms - was.began_ms : 0;
    const std::string reply = last_reply(snap);
    mark(sid, sync::turnEnded(reply, took, long_turn_ms_ ? long_turn_ms_() : 0), reply, {});
}

void AttentionFacts::failed(std::uint64_t sid, const std::string& code) {
    mark(sid, AttentionReason::Failed, {}, code);
}

void AttentionFacts::told(std::uint64_t sid, const std::string& sentence) {
    mark(sid, AttentionReason::Failed, sentence, {});
}

void AttentionFacts::mark(std::uint64_t sid, AttentionReason reason, const std::string& text, const std::string& code) {
    if (!desk_.event(sid, reason, text)) return;
    codes_[sid] = code;
    marks_owed_.insert(sid);
}

store::Status AttentionFacts::view(const std::string& client, std::uint64_t sid) {
    if (client.empty()) return store::Status::refused("a view needs its window's client id");
    const bool held = sid == 0 || (holds_ && holds_(sid));
    const std::uint64_t views = held ? sid : 0;
    if (desk_.viewing(client) != views) views_owed_.insert(client);
    for (const std::uint64_t cleared : desk_.view(client, views)) marks_owed_.insert(cleared);
    if (views == 0) viewers_.erase(client);
    else viewers_.insert(client);
    if (!held) return store::Status::refused("a view of a session this server does not hold");
    return store::Status::ok();
}

void AttentionFacts::gone(const std::string& client) {
    if (viewers_.erase(client) == 0) return;
    desk_.gone(client);
    views_owed_.insert(client);
}

void AttentionFacts::closed(std::uint64_t sid) {
    desk_.forget(sid);
    codes_.erase(sid);
    seen_.erase(sid);
    marks_owed_.insert(sid);
}

void AttentionFacts::link_ended() {
    const std::set<std::string> clients = viewers_;
    for (const std::string& client : clients) gone(client);
}

store::Status AttentionFacts::flush() {
    if (marks_owed_.empty() && views_owed_.empty()) return store::Status::ok();
    if (fail_writes_for_test) return store::Status::failed("a write failed for a test");
    // An empty value is an erase; one of nothing there writes nothing.
    const auto put = [](store::Transaction& tx, const char* kind, const std::string& key, const store::Bytes& value) {
        if (!value.empty()) return tx.put(kind, key, value);
        return tx.get(kind, key) ? tx.erase(kind, key) : store::Status::ok();
    };
    const auto written = store_.transact([&](store::Transaction& tx) {
        for (const std::uint64_t sid : marks_owed_) {
            const sync::AttentionMark held = desk_.mark(sid);
            store::Bytes value;
            if (held.level != sync::AttentionLevel::None) {
                value = sync::encode_attention_record({sid, held, codes_[sid]});
            }
            if (const auto st = put(tx, sync::kKindAttention, std::to_string(sid), value); !st.is_ok()) return st;
        }
        for (const std::string& client : views_owed_) {
            const std::uint64_t sid = desk_.viewing(client);
            store::Bytes value;
            if (sid != 0) value = sync::encode_attention_number(sid);
            if (const auto st = put(tx, sync::kKindWindowView, client, value); !st.is_ok()) return st;
        }
        return store::Status::ok();
    });
    if (!written.is_ok()) return written;
    marks_owed_.clear();
    views_owed_.clear();
    return store::Status::ok();
}

}  // namespace nexus::app::engine
