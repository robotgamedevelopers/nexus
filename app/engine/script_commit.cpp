#include "app/engine/script_commit.h"

#include "app/starlark/json_lite.h"

#include <atomic>
#include <cstdio>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

store::Bytes to_bytes(const std::string& s) { return store::Bytes(s.begin(), s.end()); }
std::string to_text(const store::Bytes& b) { return std::string(b.begin(), b.end()); }

const char* op_name(ScriptEffect::Op op) {
    switch (op) {
    case ScriptEffect::Op::BusSend: return "bus_send";
    case ScriptEffect::Op::Claim: return "claim";
    case ScriptEffect::Op::Release: return "release";
    }
    return "";
}

constexpr std::size_t kMaxOutboxBytes = 4u * 1024u * 1024u;   // what json_lite reads back

std::string encode(const std::vector<ScriptEffect>& effects) {
    std::string out = "[";
    for (const ScriptEffect& e : effects) {
        if (out.size() > 1) out += ",";
        out += std::string("{\"op\":\"") + op_name(e.op) + "\",\"seat\":" + jl::json_escape(e.seat) +
               ",\"to\":" + jl::json_escape(e.to) + ",\"subject\":" + jl::json_escape(e.subject) +
               ",\"body\":" + jl::json_escape(e.body) + ",\"card\":" + jl::json_escape(e.card) + "}";
    }
    return out + "]";
}

bool decode(const std::string& text, std::vector<ScriptEffect>& out) {
    jl::JsonValue v;
    std::string err;
    if (!jl::parse_json(text, v, err)) return false;
    const auto* arr = v.as_array();
    if (arr == nullptr) return false;
    for (const jl::JsonValue& item : *arr) {
        const auto* obj = item.as_object();
        if (obj == nullptr) return false;
        const auto text_of = [&](const char* name, std::string& into) {
            const auto it = obj->find(name);
            const std::string* s = it == obj->end() ? nullptr : it->second.as_string();
            if (s == nullptr) return false;
            into = *s;
            return true;
        };
        ScriptEffect e;
        std::string op;
        if (!text_of("op", op) || !text_of("seat", e.seat) || !text_of("to", e.to) || !text_of("subject", e.subject) ||
            !text_of("body", e.body) || !text_of("card", e.card)) {
            return false;
        }
        if (op == op_name(ScriptEffect::Op::BusSend)) e.op = ScriptEffect::Op::BusSend;
        else if (op == op_name(ScriptEffect::Op::Claim)) e.op = ScriptEffect::Op::Claim;
        else if (op == op_name(ScriptEffect::Op::Release)) e.op = ScriptEffect::Op::Release;
        else return false;
        out.push_back(std::move(e));
    }
    return true;
}

// Unique for good: the store's sequence only grows, and the count tells two calls of one process apart.
std::string new_outbox_key(std::uint64_t version) {
    static std::atomic<std::uint64_t> count{0};
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%020llu-%010llu", static_cast<unsigned long long>(version),
                  static_cast<unsigned long long>(count.fetch_add(1)));
    return buf;
}

} // namespace

std::optional<ScriptTx::Item> ScriptTx::get(const std::string& key) const {
    if (const auto it = staged_.find(key); it != staged_.end()) {
        if (!it->second) return std::nullopt;
        return Item{key, *it->second, version_};
    }
    store::Record rec;
    if (!store_.get_into(kKind, key, rec)) return std::nullopt;
    return Item{key, to_text(rec.value), rec.version};
}

std::vector<ScriptTx::Item> ScriptTx::list(const std::string& prefix) const {
    std::map<std::string, Item> all;   // the store lists by key too
    for (const store::Record& rec : store_.list(kKind, prefix)) {
        all.emplace(rec.key, Item{rec.key, to_text(rec.value), rec.version});
    }
    for (const auto& [key, value] : staged_) {
        if (key.compare(0, prefix.size(), prefix) != 0) continue;
        if (value) all.insert_or_assign(key, Item{key, *value, version_});
        else all.erase(key);
    }
    std::vector<Item> out;
    out.reserve(all.size());
    for (auto& kv : all) out.push_back(std::move(kv.second));
    return out;
}

void ScriptTx::expect(const std::string& key, std::uint64_t version) {
    // A record this call has staged was held to the store's version when it was.
    if (staged_.count(key) == 0) base_.emplace(key, version);
}

store::Status ScriptTx::write(const std::map<std::string, std::optional<std::string>>& writes) {
    const auto probe = store_.begin();
    for (const auto& [key, value] : writes) {
        if (auto st = value ? probe->put(kKind, key, to_bytes(*value)) : probe->erase(kKind, key); !st.is_ok()) {
            probe->rollback();
            return st;
        }
    }
    probe->rollback();
    if (version_ == 0) version_ = store_.seq() + 1;
    for (const auto& [key, value] : writes) {
        store::Record rec;
        if (base_.count(key) == 0) expect(key, store_.get_into(kKind, key, rec) ? rec.version : 0);
        staged_[key] = value;
    }
    return store::Status::ok();
}

store::Status ScriptTx::commit() {
    if (empty()) return store::Status::ok();
    return store_.transact([&](store::Transaction& tx) -> store::Status {
        for (const auto& [key, version] : base_) {
            if (auto st = tx.expect_version(kKind, key, version); !st.is_ok()) return st;
        }
        for (const auto& [key, value] : staged_) {
            // Made and erased in one call: the store never had it.
            if (!value && base_.at(key) == 0) continue;
            if (auto st = value ? tx.put(kKind, key, to_bytes(*value)) : tx.erase(kKind, key); !st.is_ok()) return st;
        }
        if (effects_.empty()) return store::Status::ok();
        const std::string record = encode(effects_);
        if (record.size() > kMaxOutboxBytes) return store::Status::refused("one call's messages exceed 4 MiB");
        return tx.put(kOutboxKind, new_outbox_key(store_.seq() + 1), to_bytes(record));
    });
}

std::string script_upstream_id(const ScriptOutboxBatch& batch, std::size_t place) {
    return kScriptUpstreamPrefix + batch.key + "/" + std::to_string(place);
}

store::Status oldest_script_batch(const store::Store& store, std::optional<ScriptOutboxBatch>& out) {
    out.reset();
    const auto recs = store.list(ScriptTx::kOutboxKind);
    if (recs.empty()) return store::Status::ok();
    ScriptOutboxBatch batch;
    batch.key = recs.front().key;
    if (!decode(to_text(recs.front().value), batch.effects)) {
        return store::Status::failed("the sprint outbox record " + batch.key + " cannot be read");
    }
    out = std::move(batch);
    return store::Status::ok();
}

bool settle_script_outbox(store::Store& store, const ScriptOutboxHands& hands) {
    const auto stopped = [&](const char* step, const ScriptEffect* effect = nullptr) {
        return hands.stopped && hands.stopped(step, effect);
    };
    bool any = false;
    std::optional<ScriptOutboxBatch> batch;
    for (;;) {
        if (const auto st = oldest_script_batch(store, batch); !st.is_ok()) {
            // Kept, out of the way: one record that a newer build wrote must not stop every script.
            const auto recs = store.list(ScriptTx::kOutboxKind);
            if (recs.empty()) return false;
            const store::Record& bad = recs.front();
            const auto moved = store.transact([&](store::Transaction& tx) -> store::Status {
                if (auto ps = tx.put(ScriptTx::kOutboxAsideKind, bad.key, bad.value); !ps.is_ok()) return ps;
                return tx.erase(ScriptTx::kOutboxKind, bad.key);
            });
            if (!moved.is_ok()) return false;
            hands.refused(ScriptEffect{}, st.message() + "; set aside as " + ScriptTx::kOutboxAsideKind + "/" + bad.key);
            continue;
        }
        if (!batch) break;
        any = true;
        if (stopped("committed")) return false;
        for (std::size_t i = 0; i < batch->effects.size(); ++i) {
            const ScriptEffect& effect = batch->effects[i];
            std::string why;
            const auto outcome = hands.carry_out(effect, script_upstream_id(*batch, i), why);
            if (outcome == ScriptOutboxHands::Outcome::Owed) return false;
            if (outcome == ScriptOutboxHands::Outcome::Refused) hands.refused(effect, why);
            if (stopped("sent", &effect)) return false;
        }
        const auto erased = store.transact(
            [&](store::Transaction& tx) { return tx.erase(ScriptTx::kOutboxKind, batch->key); });
        if (!erased.is_ok()) return false;
        if (stopped("erased")) return false;
    }
    if (any) {
        hands.forget_ids();
        (void)stopped("forgot");
    }
    return true;
}

} // namespace nexus::app::engine
