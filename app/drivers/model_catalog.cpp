// The models a harness offers, by the account it runs on (v1.0.80 src/server/drivers.cpp Drivers::catalog, which reads
// what the drivers discover: drivers/claude/src/discovery.ts, drivers/rpc/nexus_rpc/catalog.py). Every driver that starts
// learns them again, so a new model shows with the next driver:
//   - Claude names them in its answer to initialize;
//   - Grok and Antigravity in their answer to the session's opening, the effort levels for the model it runs alone;
//   - Codex and Muse are asked with model/list, page by page, and their answer is nobody else's: a harness that refuses
//     the question has no catalog, which is no error of the turn that runs.
// The last catalog known is kept in the store, by harness and account; one written before stays until a driver says
// otherwise. A name Claude has no clean word for ("claude-fable-5-2[1m]") is offered under one ("fable"), and given to
// Claude as its own value (catalog_value). A session with no model chosen runs on the first one its driver
// was offered (v1 catalog.ts startModel and modelAfterStart; backends.py: turn.model or first).
#include "sessions.h"

#include "json.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {
// v1's bound on a catalog (src/server/drivers.cpp:1402, drivers/rpc/nexus_rpc/catalog.py publish): a larger one is not kept.
constexpr std::size_t kMaxCatalogBytes = 16384;
// v1's bound on the pages of one list (catalog.py listed_catalog).
constexpr std::size_t kMaxCatalogPages = 32;

bool has(std::string_view line, std::string_view word) { return line.find(word) != std::string_view::npos; }
} // namespace

const HarnessCatalog* DriverSessionManager::catalog(Harness harness, const std::string& account) const {
    const auto it = catalogs_.find({harness, account});
    return it == catalogs_.end() ? nullptr : &it->second;
}

std::optional<std::vector<std::string>> DriverSessionManager::grok_efforts(const SessionConfig& cfg) const {
    const HarnessCatalog* known = cfg.harness == Harness::Grok ? catalog(cfg.harness, cfg.account) : nullptr;
    if (known == nullptr) return std::nullopt;
    for (const auto& m : known->models) {
        if (!m.efforts.empty()) return m.efforts;
    }
    return std::vector<std::string>{};
}

std::string DriverSessionManager::catalog_value(const SessionConfig& cfg) const {
    if (const HarnessCatalog* known = catalog(cfg.harness, cfg.account)) {
        for (const auto& m : known->models) {
            if (m.id == cfg.model && !m.value.empty()) return m.value;
        }
    }
    return cfg.model;
}

std::string DriverSessionManager::first_offered(const HarnessCatalog* known) const {
    // Grok and Antigravity are never given a model yet, and Muse not in its own way (session_settings.cpp).
    if (known == nullptr || known->models.empty() || (known->harness != Harness::Claude && known->harness != Harness::Codex)) return {};
    const auto& first = known->models.front();
    return first.value.empty() ? first.id : first.value;
}

std::string DriverSessionManager::model_given(const Runtime& rt) const {
    return rt.snap.config.model.empty() ? rt.settings.first : catalog_value(rt.snap.config);
}

void DriverSessionManager::note_catalog(Runtime& rt, HarnessCatalog found) {
    if (found.models.empty()) return;
    // A name once, in its first place, as it was told last (v1's catalogs are keyed by name).
    std::vector<CatalogModelEntry> once;
    for (auto& m : found.models) {
        const auto same = std::find_if(once.begin(), once.end(), [&](const auto& o) { return o.id == m.id; });
        if (same == once.end()) once.push_back(std::move(m));
        else *same = std::move(m);
    }
    found.models = std::move(once);
    if (rt.adapter) rt.adapter->apply_catalog_for_agents(found);
    found.account = rt.snap.config.account;
    // This driver's own answer, once: what another session learns later changes nothing under a running conversation.
    rt.settings.first = first_offered(&found);
    auto& held = catalogs_[{found.harness, found.account}];
    if (found.harness == Harness::Grok || found.harness == Harness::Antigravity) {
        // Only the running model's effort levels are told: the others' stay as last told.
        for (auto& m : found.models) {
            if (m.is_default || !m.efforts.empty()) continue;     // the running one's are told, none among them
            const auto was = std::find_if(held.models.begin(), held.models.end(), [&](const auto& h) { return h.id == m.id; });
            if (was == held.models.end()) continue;
            m.efforts = was->efforts;
            m.default_effort = was->default_effort;
        }
        // Which one runs is the session's, not the catalog's.
        for (auto& m : found.models) m.is_default = false;
    }
    if (held.models == found.models) return;
    const std::string of = std::string(harness_name(found.harness)) + " on account " + found.account;
    if (ModelCatalogStore::encode(found).size() > kMaxCatalogBytes) {
        log_line("nexus drivers: the models of " + of + " are too many to keep");
        return;
    }
    if (const Status s = ModelCatalogStore::save(store_, found); !s.is_ok()) {
        log_line("nexus drivers: the models of " + of + " were not kept: " + s.message());
        return;
    }
    held = std::move(found);
    ++catalogs_version_;
}

void DriverSessionManager::ask_catalog(Runtime& rt) {
    rt.catalog_ask = {};
    const std::uint64_t id = rt.next_req_id;
    const std::string line = rt.adapter->encode_model_list(id, {});
    if (line.empty()) return;
    ++rt.next_req_id;
    // Not sent, not asked: what the driver is for goes on without it.
    if (rt.proc->write_line(line).is_ok()) rt.catalog_ask.id = id;
}

bool DriverSessionManager::catalog_answered(Runtime& rt, std::string_view line, std::uint64_t now_ms) {
    const Harness harness = rt.snap.config.harness;
    JsonValue doc;
    const auto read = [&] { return parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok() && doc.is_object(); };
    HarnessCatalog found;
    if (harness == Harness::Claude) {
        if (!has(line, "\"control_response\"") || !has(line, "\"models\"") || !read()) return false;
        const JsonValue* said = doc.get("response");
        if (said == nullptr || said->get_str("request_id").value_or("").compare(0, 5, "init-") != 0) return false;
        const JsonValue* answer = said->get("response");
        if (answer != nullptr && parse_claude_catalog(*answer, now_ms, found).is_ok()) note_catalog(rt, std::move(found));
        return false;
    }
    if (harness == Harness::Grok || harness == Harness::Antigravity) {
        if (!has(line, "\"result\"") || !(has(line, "\"configOptions\"") || has(line, "\"availableModels\"")) || !read()) return false;
        const JsonValue* result = doc.get("result");
        if (result != nullptr && doc.get("method") == nullptr && parse_acp_catalog(harness, *result, now_ms, found).is_ok()) {
            note_catalog(rt, std::move(found));
        }
        return false;   // the opening's own answer still
    }
    auto& ask = rt.catalog_ask;
    if (!ask.id || !has(line, "\"id\"") || !read() || doc.get("method") != nullptr || doc.get_u64("id") != ask.id) return false;
    ask.id.reset();
    const JsonValue* result = doc.get("result");
    if (result == nullptr) return true;
    if (harness == Harness::Muse) {
        if (parse_muse_catalog(*result, now_ms, found).is_ok()) note_catalog(rt, std::move(found));
        return true;
    }
    if (const JsonValue* rows = result->get("data"); rows != nullptr && rows->as_array()) {
        for (const auto& row : *rows->as_array()) ask.rows.push_back(row);
    }
    const std::string next = result->get_str("nextCursor").value_or("");
    if (next.empty()) {
        JsonValue::Object whole;
        whole["data"] = JsonValue(std::move(ask.rows));
        ask = {};
        if (parse_codex_catalog(JsonValue(std::move(whole)), now_ms, found).is_ok()) note_catalog(rt, std::move(found));
    } else if (ask.seen.size() < kMaxCatalogPages && ask.seen.insert(next).second) {
        const std::uint64_t id = rt.next_req_id++;
        if (rt.proc && rt.proc->write_line(rt.adapter->encode_model_list(id, next)).is_ok()) ask.id = id;
    } else {
        ask = {};       // a list that goes round is none
    }
    return true;
}

} // namespace nexus::app::drivers
