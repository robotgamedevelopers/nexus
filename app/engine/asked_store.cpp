#include "app/engine/asked_store.h"

#include <string>
#include <vector>

namespace nexus::app::engine {

namespace {

namespace asked = broker::asked;

std::string seq_key(std::uint64_t n) {
    std::string digits = std::to_string(n);
    return std::string(digits.size() < 20 ? 20 - digits.size() : 0, '0') + digits;
}

bool parse_seq(const std::string& key, std::uint64_t& out) {
    if (key.size() != 20 || key.find_first_not_of("0123456789") != std::string::npos) return false;
    out = std::stoull(key);
    return true;
}

}  // namespace

std::uint64_t A2AskedStore::next_unlocked() {
    if (next_ == 0) {
        next_ = 1;
        for (const store::Record& rec : store_.list(kKind)) {
            std::uint64_t n = 0;
            if (parse_seq(rec.key, n) && n >= next_) next_ = n + 1;
        }
    }
    return next_;
}

bool A2AskedStore::load(std::vector<asked::Record>& out, std::string& why) {
    std::lock_guard<std::mutex> lock(mu_);
    out.clear();
    if (store_.failed()) {
        why = "the A2 store has failed; the asked records cannot be read";
        return false;
    }
    // list() is in key order, and the key is the place appended.
    for (const store::Record& rec : store_.list(kKind)) {
        std::uint64_t n = 0;
        if (!parse_seq(rec.key, n)) continue;
        const std::string value(rec.value.begin(), rec.value.end());
        const std::size_t nl = value.find('\n');
        if (nl == std::string::npos) continue;
        asked::Record r;
        r.stream = asked::unescape(std::string_view(value).substr(0, nl));
        std::string_view line = std::string_view(value).substr(nl + 1);
        if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
        for (auto& kv : asked::parse_record(line)) r.fields.emplace_back(kv.first, std::move(kv.second));
        out.push_back(std::move(r));
    }
    (void)next_unlocked();
    return true;
}

bool A2AskedStore::append(const std::vector<asked::Record>& records, std::string& why) {
    std::lock_guard<std::mutex> lock(mu_);
    std::uint64_t n = next_unlocked();
    const store::Status st = store_.transact([&](store::Transaction& tx) {
        std::uint64_t k = n;
        for (const asked::Record& r : records) {
            const std::string value = asked::escape(r.stream) + "\n" + asked::record_line(r.fields);
            const store::Status ps = tx.put(kKind, seq_key(k++), store::Bytes(value.begin(), value.end()));
            if (!ps.is_ok()) return ps;
        }
        return store::Status::ok();
    });
    if (!st.is_ok()) {
        why = "A2 store error: " + st.message();
        return false;
    }
    next_ = n + records.size();
    return true;
}

}  // namespace nexus::app::engine
