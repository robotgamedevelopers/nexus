#include "app/engine/attention_facts.h"

#include "app/sync/attention_record.h"

#include <utility>

namespace nexus::app::engine {
namespace {

using sync::AttentionReason;

// The AI's last text since the last prompt: empty when it said nothing after it (v1 Hub::lastReply).
std::string last_reply(const drivers::SessionSnapshot& snap) {
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    for (auto it = snap.transcript.rbegin(); it != snap.transcript.rend(); ++it) {
        if (it->kind == Kind::AiText) return it->text;
        if (it->kind == Kind::UserPrompt) return {};
    }
    return {};
}

}  // namespace

AttentionFacts::AttentionFacts(store::Store& store, std::function<std::uint64_t()> long_turn_ms)
    : store_(store), long_turn_ms_(std::move(long_turn_ms)) {}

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

store::Status AttentionFacts::session_polled(const drivers::SessionSnapshot& snap, std::uint64_t sid, bool running,
                                             std::uint64_t now_ms) {
    const auto [it, made] = seen_.try_emplace(sid);
    Seen& was = it->second;
    const Seen before = was;
    was.running = running;
    was.errored = snap.last_turn_errored;
    was.next_turn = snap.next_turn;
    if (made) {
        // What the session came with is from before: it tells the person nothing new.
        was.began_ms = running ? now_ms : 0;
        return store::Status::ok();
    }
    // A turn may open and end between two polls: its number moved on.
    const bool turned = snap.next_turn != before.next_turn;
    if (running) {
        if (!before.running) was.began_ms = now_ms;
        if (!snap.last_turn_errored || (before.errored && !turned)) return store::Status::ok();
    }
    AttentionReason reason = AttentionReason::None;
    std::string text;
    // Out of credits and signed out are shown by the cursor and the sign-in card, never said as an error (v1 keeps no
    // notice for either, so they mark nothing).
    const bool said_elsewhere = snap.credits.out() || snap.sign_in_held;
    if (snap.last_turn_errored && said_elsewhere) return store::Status::ok();
    if (snap.last_turn_errored && (!before.errored || turned)) {
        reason = AttentionReason::Failed;
    } else if (!running && !snap.last_turn_errored && (before.running || turned)) {
        const std::uint64_t ran = before.running && now_ms > before.began_ms ? now_ms - before.began_ms : 0;
        text = last_reply(snap);
        reason = sync::turnEnded(text, ran, long_turn_ms_ ? long_turn_ms_() : 0);
    }
    if (!desk_.event(sid, reason, text)) return store::Status::ok();
    codes_[sid] = reason == AttentionReason::Failed ? snap.last_error_code : std::string();
    return write_mark(sid);
}

store::Status AttentionFacts::write_mark(std::uint64_t sid) {
    const std::string key = std::to_string(sid);
    const sync::AttentionMark mark = desk_.mark(sid);
    if (mark.level == sync::AttentionLevel::None) {
        codes_.erase(sid);
        if (!store_.get(sync::kKindAttention, key)) return store::Status::ok();
        return store_.transact([&](store::Transaction& tx) { return tx.erase(sync::kKindAttention, key); });
    }
    const store::Bytes value = sync::encode_attention_record({sid, mark, codes_[sid]});
    return store_.transact([&](store::Transaction& tx) { return tx.put(sync::kKindAttention, key, value); });
}

store::Status AttentionFacts::view(const std::string& client, std::uint64_t sid) {
    if (client.empty()) return store::Status::refused("a view needs its window's client id");
    const std::uint64_t was = desk_.viewing(client);
    const auto cleared = desk_.view(client, sid);
    if (was != sid) {
        const auto put = store_.transact([&](store::Transaction& tx) {
            if (sid == 0) return tx.erase(sync::kKindWindowView, client);
            return tx.put(sync::kKindWindowView, client, sync::encode_attention_number(sid));
        });
        if (!put.is_ok()) return put;
    }
    for (const std::uint64_t id : cleared) {
        if (const auto st = write_mark(id); !st.is_ok()) return st;
    }
    return store::Status::ok();
}

store::Status AttentionFacts::gone(const std::string& client) {
    if (desk_.viewing(client) == 0) return store::Status::ok();
    desk_.gone(client);
    return store_.transact([&](store::Transaction& tx) { return tx.erase(sync::kKindWindowView, client); });
}

store::Status AttentionFacts::link_ended() {
    for (const store::Record& held : store_.list(sync::kKindWindowView)) {
        if (const auto st = gone(held.key); !st.is_ok()) return st;
    }
    return store::Status::ok();
}

}  // namespace nexus::app::engine
