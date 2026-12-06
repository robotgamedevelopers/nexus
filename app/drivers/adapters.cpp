#include "adapters.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>

namespace nexus::app::drivers {

namespace {

bool is_valid_catalog_id(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    if (!std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == ':' || c == '/' || c == '-')) return false;
    }
    return true;
}

std::string safe_label_trunc(std::string_view s) {
    return proto::sanitize_child_label(s);
}

void collect_acp_option_values(const JsonValue& options_val, std::vector<std::string>& out) {
    const auto* arr = options_val.as_array();
    if (!arr) return;
    for (const auto& item : *arr) {
        if (const JsonValue* nested = item.get("options")) {
            collect_acp_option_values(*nested, out);
        } else if (auto v = item.get_str("value"); v && is_valid_catalog_id(*v)) {
            if (std::find(out.begin(), out.end(), *v) == out.end()) out.push_back(*v);
        }
    }
}

const JsonValue* find_acp_config(const JsonValue& configs_arr, std::string_view category,
                                   std::string_view id_a, std::string_view id_b) {
    const auto* arr = configs_arr.as_array();
    if (!arr) return nullptr;
    for (const auto& item : *arr) {
        const auto cat = item.get_str("category");
        const auto id = item.get_str("id");
        if ((cat && *cat == category) || (id && (*id == id_a || *id == id_b))) {
            return &item;
        }
    }
    return nullptr;
}

std::optional<std::uint64_t> parse_iso8601_utc_seconds(std::string_view s) {
    if (s.size() < 20 || s[4] != '-' || s[7] != '-' || (s[10] != 'T' && s[10] != ' ') ||
        s[13] != ':' || s[16] != ':') {
        return std::nullopt;
    }
    auto num = [&](std::size_t pos, std::size_t len, int& out) -> bool {
        int v = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const char c = s[pos + i];
            if (c < '0' || c > '9') return false;
            v = v * 10 + (c - '0');
        }
        out = v;
        return true;
    };
    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (!num(0, 4, yr) || !num(5, 2, mo) || !num(8, 2, dy) ||
        !num(11, 2, hr) || !num(14, 2, mn) || !num(17, 2, sc)) {
        return std::nullopt;
    }
    if (mo < 1 || mo > 12 || dy < 1 || dy > 31 || hr > 23 || mn > 59 || sc > 60) return std::nullopt;
    std::int64_t y = yr - (mo <= 2 ? 1 : 0);
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + dy - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = era * 146097 + doe - 719468;
    const std::int64_t secs = days * 86400 + hr * 3600 + mn * 60 + sc;
    return secs >= 0 ? std::optional<std::uint64_t>(static_cast<std::uint64_t>(secs)) : std::nullopt;
}

bool parse_acp_usage_fields(const JsonValue& u, proto::Usage& out) {
    bool any = false;
    auto pick_u64 = [&](std::initializer_list<const char*> keys, std::optional<std::uint64_t>& dst) {
        for (const char* k : keys) {
            if (auto v = u.get_u64(k)) {
                dst = v;
                any = true;
                return;
            }
        }
    };
    pick_u64({"inputTokens", "input_tokens", "promptTokens", "prompt_tokens"}, out.input);
    pick_u64({"outputTokens", "output_tokens", "completionTokens", "completion_tokens"}, out.output);
    pick_u64({"cachedReadTokens", "cacheReadTokens", "cachedTokens", "cached_tokens",
              "cached_read_tokens", "cache_read_input_tokens"}, out.cache_read);
    pick_u64({"cacheCreationTokens", "cachedWriteTokens", "cache_creation_input_tokens"}, out.cache_write);
    pick_u64({"contextUsed", "context_used", "used", "usedTokens", "totalTokens", "total_tokens"}, out.context_used);
    pick_u64({"contextWindow", "context_window", "size", "sizeTokens"}, out.context_window);
    return any;
}

std::string build_jsonrpc_req(std::uint64_t req_id, std::string_view method, JsonValue params) {
    JsonValue::Object o;
    o["jsonrpc"] = "2.0";
    o["id"] = JsonValue(req_id);
    o["method"] = std::string(method);
    o["params"] = std::move(params);
    return JsonValue(std::move(o)).dump();
}

} // namespace

bool ModelCatalogStore::needs_refresh(const std::optional<HarnessCatalog>& current, std::uint64_t now_ms,
                                      std::uint64_t interval_ms) {
    if (!current.has_value() || current->models.empty()) return true;
    if (now_ms < current->refreshed_at_ms) return false;
    return (now_ms - current->refreshed_at_ms) >= interval_ms;
}

Status ModelCatalogStore::save(store::Store& st, const HarnessCatalog& cat) {
    JsonValue::Object root;
    root["harness"] = std::string(harness_name(cat.harness));
    root["refreshed_at_ms"] = JsonValue(cat.refreshed_at_ms);
    JsonValue::Array arr;
    for (const auto& m : cat.models) {
        JsonValue::Object mo;
        mo["id"] = m.id;
        mo["is_default"] = m.is_default;
        if (!m.default_effort.empty()) mo["default_effort"] = m.default_effort;
        JsonValue::Array ea;
        for (const auto& e : m.efforts) ea.emplace_back(e);
        mo["efforts"] = JsonValue(std::move(ea));
        arr.emplace_back(std::move(mo));
    }
    root["models"] = JsonValue(std::move(arr));
    const std::string dumped = JsonValue(std::move(root)).dump();
    Bytes raw(reinterpret_cast<const std::uint8_t*>(dumped.data()),
              reinterpret_cast<const std::uint8_t*>(dumped.data()) + dumped.size());
    return st.transact([&](store::Transaction& tx) {
        return tx.put(std::string(kKind), std::string(harness_name(cat.harness)), raw,
                      store::SchemaVersion{1, 0, 1});
    });
}

Status ModelCatalogStore::load(const store::Store& st, Harness harness, std::optional<HarnessCatalog>& out) {
    out.reset();
    auto rec = st.get(std::string(kKind), std::string(harness_name(harness)));
    if (!rec.has_value()) return Status::ok();
    const std::string txt(reinterpret_cast<const char*>(rec->value.data()), rec->value.size());
    JsonValue doc;
    Status ps = parse_json(txt, doc);
    if (!ps.is_ok()) return ps;
    HarnessCatalog cat;
    cat.harness = harness;
    cat.refreshed_at_ms = doc.get_u64("refreshed_at_ms").value_or(0);
    if (const JsonValue* ma = doc.get("models"); ma && ma->as_array()) {
        for (const auto& item : *ma->as_array()) {
            auto id = item.get_str("id");
            if (!id) continue;
            CatalogModelEntry e;
            e.id = *id;
            e.is_default = item.get_bool("is_default").value_or(false);
            e.default_effort = item.get_str("default_effort").value_or("");
            if (const JsonValue* ea = item.get("efforts"); ea && ea->as_array()) {
                for (const auto& ev : *ea->as_array()) {
                    if (const auto* s = ev.as_string()) e.efforts.push_back(*s);
                }
            }
            cat.models.push_back(std::move(e));
        }
    }
    out = std::move(cat);
    return Status::ok();
}

Status parse_claude_catalog(const JsonValue& init_response, std::uint64_t now_ms, HarnessCatalog& out) {
    const JsonValue* arr = init_response.get("models");
    if (!arr || !arr->as_array() || arr->as_array()->empty()) {
        return Status::refused("Claude catalog missing models array");
    }
    out = HarnessCatalog{Harness::Claude, now_ms, {}};
    for (const auto& row : *arr->as_array()) {
        auto val = row.get_str("value");
        if (!val || !is_valid_catalog_id(*val)) continue;
        CatalogModelEntry e;
        e.id = *val;
        e.is_default = (*val == "default");
        if (const JsonValue* ef = row.get("supportedEffortLevels"); ef && ef->as_array()) {
            for (const auto& lv : *ef->as_array()) {
                if (const auto* s = lv.as_string(); s && is_valid_catalog_id(*s)) e.efforts.push_back(*s);
            }
        }
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("Claude catalog had zero valid models") : Status::ok();
}

Status parse_codex_catalog(const JsonValue& model_list_result, std::uint64_t now_ms, HarnessCatalog& out) {
    const JsonValue* data = model_list_result.get("data");
    if (!data || !data->as_array()) return Status::refused("Codex catalog missing data array");
    out = HarnessCatalog{Harness::Codex, now_ms, {}};
    for (const auto& row : *data->as_array()) {
        if (row.get_bool("hidden").value_or(false)) continue;
        auto id = row.get_str("id");
        if (!id || !is_valid_catalog_id(*id)) continue;
        CatalogModelEntry e;
        e.id = *id;
        e.is_default = row.get_bool("isDefault").value_or(false);
        e.default_effort = row.get_str("defaultReasoningEffort").value_or("");
        if (const JsonValue* se = row.get("supportedReasoningEfforts"); se && se->as_array()) {
            for (const auto& r : *se->as_array()) {
                if (auto ef = r.get_str("reasoningEffort"); ef && is_valid_catalog_id(*ef)) {
                    e.efforts.push_back(*ef);
                }
            }
        }
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("Codex catalog had zero visible models") : Status::ok();
}

Status parse_muse_catalog(const JsonValue& model_list_result, std::uint64_t now_ms, HarnessCatalog& out) {
    const JsonValue* models = model_list_result.get("models");
    if (!models || !models->as_array()) return Status::refused("Muse catalog missing models array");
    out = HarnessCatalog{Harness::Muse, now_ms, {}};
    for (const auto& row : *models->as_array()) {
        auto id = row.get_str("modelId");
        if (!id || !is_valid_catalog_id(*id)) continue;
        CatalogModelEntry e;
        e.id = *id;
        e.is_default = row.get_bool("isDefault").value_or(false);
        if (const JsonValue* va = row.get("variants"); va && va->as_array()) {
            for (const auto& v : *va->as_array()) {
                if (const auto* s = v.as_string(); s && is_valid_catalog_id(*s)) e.efforts.push_back(*s);
            }
        }
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("Muse catalog had zero valid models") : Status::ok();
}

Status parse_acp_catalog(Harness h, const JsonValue& session_new_result, std::uint64_t now_ms, HarnessCatalog& out) {
    out = HarnessCatalog{h, now_ms, {}};
    std::vector<std::string> model_ids;
    std::vector<std::string> effort_ids;
    std::string current_model;
    if (const JsonValue* cfgs = session_new_result.get("configOptions")) {
        if (const JsonValue* mc = find_acp_config(*cfgs, "model", "model", "model")) {
            if (const JsonValue* opts = mc->get("options")) collect_acp_option_values(*opts, model_ids);
            current_model = mc->get_str("currentValue").value_or("");
        }
        if (const JsonValue* ec = find_acp_config(*cfgs, "thought_level", "reasoning_effort", "effort")) {
            if (const JsonValue* opts = ec->get("options")) collect_acp_option_values(*opts, effort_ids);
        }
    }
    if (model_ids.empty()) {
        if (const JsonValue* leg = session_new_result.get("models")) {
            if (const JsonValue* am = leg->get("availableModels"); am && am->as_array()) {
                for (const auto& r : *am->as_array()) {
                    if (auto id = r.get_str("modelId"); id && is_valid_catalog_id(*id)) model_ids.push_back(*id);
                }
            }
            if (current_model.empty()) current_model = leg->get_str("currentModelId").value_or("");
        }
    }
    for (const auto& mid : model_ids) {
        CatalogModelEntry e;
        e.id = mid;
        e.is_default = (!current_model.empty() && mid == current_model);
        if (mid == current_model || current_model.empty()) e.efforts = effort_ids;
        out.models.push_back(std::move(e));
    }
    return out.models.empty() ? Status::refused("ACP catalog had zero models") : Status::ok();
}

Status parse_antigravity_quota(const JsonValue& doc, std::uint64_t now_ms, std::vector<proto::Quota>& out) {
    out.clear();
    if (!doc.is_object()) return Status::refused("Antigravity quota must be a JSON object");

    const JsonValue* meta_agy = nullptr;
    if (const JsonValue* m = doc.get("_meta")) meta_agy = m->get("antigravity");
    const JsonValue* tier_obj = doc.get("tier");
    if (!tier_obj && meta_agy) tier_obj = meta_agy->get("tier");
    bool has_g1_fallback = doc.get_bool("hasFallbackCredits").value_or(false) ||
                           doc.get_bool("useG1Credits").value_or(false);
    if (tier_obj && tier_obj->is_object()) {
        const std::string tid = tier_obj->get_str("id").value_or("");
        if (tid.find("g1-") != std::string::npos || tid.find("pro") != std::string::npos ||
            tid.find("ultra") != std::string::npos) {
            has_g1_fallback = true;
        }
    }

    const JsonValue* list = doc.get("buckets");
    if (!list) list = doc.get("quotaBuckets");
    if (!list) list = doc.get("models");
    if (!list && meta_agy) {
        if (const JsonValue* mq = meta_agy->get("quota")) {
            list = mq->get("buckets") ? mq->get("buckets") : (mq->as_array() ? mq : nullptr);
        }
        if (!list) list = meta_agy->get("buckets");
    }
    if (!list || !list->as_array()) {
        return Status::refused("Antigravity quota JSON missing buckets/models array");
    }

    for (const auto& b : *list->as_array()) {
        if (!b.is_object()) continue;
        std::string model = b.get_str("modelId").value_or("");
        if (model.empty()) model = b.get_str("model").value_or("");
        if (model.empty()) model = b.get_str("name").value_or("");
        if (!model.empty() && !is_valid_catalog_id(model)) continue;

        double used_pct_f = -1.0;
        if (auto rf = b.get_double("remainingFraction")) {
            const double clamped = std::max(0.0, std::min(1.0, *rf));
            used_pct_f = (1.0 - clamped) * 100.0;
        } else if (auto rp = b.get_double("remainingPercent")) {
            const double norm = (*rp <= 1.0 && *rp >= 0.0 && b.get_bool("fraction").value_or(false)) ? (*rp * 100.0) : *rp;
            used_pct_f = 100.0 - std::max(0.0, std::min(100.0, norm));
        } else if (auto up = b.get_double("usedPercent")) {
            used_pct_f = std::max(0.0, std::min(100.0, *up));
        } else if (auto uf = b.get_double("usedFraction")) {
            used_pct_f = std::max(0.0, std::min(100.0, *uf)) * 100.0;
        }
        if (used_pct_f < 0.0) continue;

        proto::Quota q;
        q.model = model;
        q.minutes = static_cast<unsigned>(b.get_u64("windowDurationMins").value_or(
            b.get_u64("windowMinutes").value_or(300)));
        if (q.minutes == 0) q.minutes = 300;
        q.used_percent = static_cast<unsigned>(std::max(0, std::min(100, static_cast<int>(used_pct_f + 0.5))));
        q.has_fallback_credits = has_g1_fallback || b.get_bool("hasFallbackCredits").value_or(false);
        if (auto rt_s = b.get_str("resetTime")) {
            q.resets_at = parse_iso8601_utc_seconds(*rt_s);
        } else if (auto rms = b.get_u64("resetsAtMs")) {
            q.resets_at = *rms / 1000ULL;
        } else if (auto rs = b.get_u64("resetsAt")) {
            q.resets_at = *rs;
        } else if (auto sec_left = b.get_u64("resetInSeconds")) {
            q.resets_at = (now_ms / 1000ULL) + *sec_left;
        }
        out.push_back(std::move(q));
    }
    return out.empty() ? Status::refused("Antigravity quota contained zero valid buckets") : Status::ok();
}

Status parse_antigravity_quota_json(std::string_view json_text, std::uint64_t now_ms, std::vector<proto::Quota>& out) {
    JsonValue doc;
    Status ps = parse_json(json_text, doc);
    if (!ps.is_ok()) return ps;
    return parse_antigravity_quota(doc, now_ms, out);
}

std::optional<std::pair<std::string, JsonValue>> CodexGoalTracker::make_request(std::string_view prompt) const {
    if (prompt == "/goal") {
        JsonValue::Object p;
        p["threadId"] = thread_id;
        return std::make_pair(std::string("thread/goal/get"), JsonValue(std::move(p)));
    }
    if (prompt.rfind("/goal ", 0) != 0) return std::nullopt;
    const std::string_view obj = prompt.substr(6);
    if (obj == "clear") {
        JsonValue::Object p;
        p["threadId"] = thread_id;
        return std::make_pair(std::string("thread/goal/clear"), JsonValue(std::move(p)));
    }
    JsonValue::Object p;
    p["threadId"] = thread_id;
    p["objective"] = std::string(obj);
    p["origin"] = "user";
    p["status"] = "active";
    return std::make_pair(std::string("thread/goal/set"), JsonValue(std::move(p)));
}

Status CodexGoalTracker::on_notification(std::string_view method, const JsonValue& params, bool* changed) {
    if (changed) *changed = false;
    if (params.get_str("threadId").value_or("") != thread_id) return Status::ok();
    if (method == "thread/goal/cleared") {
        const bool ch = (status != "cleared" || !objective.empty());
        status = "cleared";
        objective.clear();
        ++revision;
        if (changed) *changed = ch;
        return Status::ok();
    }
    if (method == "thread/goal/updated") {
        const JsonValue* g = params.get("goal");
        if (!g || g->is_null()) {
            const bool ch = (status != "cleared" || !objective.empty());
            status = "cleared";
            objective.clear();
            ++revision;
            if (changed) *changed = ch;
            return Status::ok();
        }
        auto obj = g->get_str("objective");
        auto st = g->get_str("status");
        if (!obj || obj->empty() || !st) return Status::refused("invalid Codex goal notification");
        const bool ch = (*st != status || *obj != objective);
        status = *st;
        objective = *obj;
        ++revision;
        if (changed) *changed = ch;
    }
    return Status::ok();
}

Status CodexGoalTracker::on_answer(std::string_view method, const JsonValue& result, std::uint64_t at_revision,
                                   bool* changed) {
    if (changed) *changed = false;
    if (at_revision != revision) return Status::ok(); // Newer notification supersedes late answer.
    if (method == "thread/goal/clear") {
        if (!result.get_bool("cleared").has_value()) return Status::refused("Codex goal clear missing cleared flag");
        const bool ch = (status != "cleared" || !objective.empty());
        status = "cleared";
        objective.clear();
        if (changed) *changed = ch;
        return Status::ok();
    }
    const JsonValue* g = result.get("goal");
    if (!g || g->is_null()) {
        if (method == "thread/goal/set") return Status::refused("Codex goal set returned null goal");
        const bool ch = (status != "cleared" || !objective.empty());
        status = "cleared";
        objective.clear();
        if (changed) *changed = ch;
        return Status::ok();
    }
    auto obj = g->get_str("objective");
    auto st = g->get_str("status");
    if (!obj || obj->empty() || !st) return Status::refused("invalid Codex goal answer");
    const bool ch = (*st != status || *obj != objective);
    status = *st;
    objective = *obj;
    if (changed) *changed = ch;
    return Status::ok();
}

std::optional<std::string> format_grok_permission_refusal(const JsonValue& params, const JsonValue& outcome) {
    const auto out_kind = outcome.get_str("outcome").value_or("");
    const auto chosen_id = outcome.get_str("optionId").value_or("");
    if (out_kind == "selected") {
        if (const JsonValue* opts = params.get("options"); opts && opts->as_array()) {
            for (const auto& o : *opts->as_array()) {
                if (o.get_str("optionId").value_or("") == chosen_id) {
                    const auto k = o.get_str("kind").value_or("");
                    if (k == "allow_once" || k == "allow_always") return std::nullopt;
                }
            }
        }
    }
    const JsonValue* call = params.get("toolCall");
    const JsonValue* raw = call ? call->get("rawInput") : nullptr;
    const JsonValue* meta = call ? call->get("_meta") : nullptr;
    std::string name = "an unnamed tool";
    if (raw && raw->get_str("tool_name") && !raw->get_str("tool_name")->empty()) name = *raw->get_str("tool_name");
    else if (call && call->get_str("name") && !call->get_str("name")->empty()) name = *call->get_str("name");
    else if (call && call->get_str("title") && !call->get_str("title")->empty()) name = *call->get_str("title");
    if (raw && raw->get_str("subagent_type")) {
        name += " (sub-agent type " + *raw->get_str("subagent_type") + ")";
    }
    const auto asker = meta ? meta->get_str("x.ai/requestingSessionId") : std::nullopt;
    const auto sid = params.get_str("sessionId");
    const bool child = asker.has_value() && sid.has_value() && *asker != *sid;
    return "nexus-rpc-driver: refused " + safe_label_trunc(name) + (child ? " for a sub-agent" : "") +
           ": not a tool nexus serves to this session; the harness may end that agent's turn over it";
}

HarnessAdapter::HarnessAdapter(Harness harness) : harness_(harness) {}

void HarnessAdapter::record_child_start(const std::string& id, std::string_view label) {
    const std::string clean = safe_label_trunc(label);
    if (active_children_.find(id) == active_children_.end()) {
        child_order_.push_back(id);
    }
    active_children_[id] = clean;
}

bool HarnessAdapter::record_child_end(const std::string& id) {
    if (active_children_.erase(id) == 0) return false;
    child_order_.erase(std::remove(child_order_.begin(), child_order_.end(), id), child_order_.end());
    return true;
}

std::vector<std::string> HarnessAdapter::active_child_labels() const {
    std::vector<std::string> out;
    for (const auto& cid : child_order_) {
        if (out.size() >= proto::kMaxChildLabels) break;
        auto it = active_children_.find(cid);
        if (it != active_children_.end()) out.push_back(it->second);
    }
    return out;
}

bool HarnessAdapter::seal_text_block(std::uint64_t active_turn, std::vector<proto::DriverMessage>& events_out) {
    if (!in_text_block_) return false;
    in_text_block_ = false;
    events_out.push_back(proto::TextEnd{active_turn});
    return true;
}

std::string HarnessAdapter::active_mcp_title() const {
    if (active_mcp_calls_.empty()) return {};
    return active_mcp_calls_.begin()->second;
}

proto::ChildAgents HarnessAdapter::make_child_agents_msg() const {
    proto::ChildAgents msg;
    msg.count = static_cast<std::uint32_t>(active_children_.size());
    msg.labels = active_child_labels();
    return msg;
}

std::string HarnessAdapter::encode_initialize(std::uint64_t req_id, std::string_view startup_context) const {
    switch (harness_) {
        case Harness::Claude: {
            JsonValue::Object req;
            req["subtype"] = "initialize";
            if (!startup_context.empty()) req["appendSystemPrompt"] = std::string(startup_context);
            JsonValue::Object root;
            root["type"] = "control_request";
            root["request_id"] = "init-" + std::to_string(req_id);
            root["request"] = JsonValue(std::move(req));
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Antigravity:
        case Harness::Grok: {
            JsonValue::Object p;
            p["protocolVersion"] = 1;
            p["clientCapabilities"] = JsonValue::object();
            return build_jsonrpc_req(req_id, "initialize", JsonValue(std::move(p)));
        }
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Object ci;
            ci["name"] = "nexus";
            ci["version"] = "2";
            JsonValue::Object caps;
            caps["experimentalApi"] = true;
            JsonValue::Object p;
            p["clientInfo"] = JsonValue(std::move(ci));
            p["capabilities"] = JsonValue(std::move(caps));
            return build_jsonrpc_req(req_id, "initialize", JsonValue(std::move(p)));
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::ServerInfo{{}, "", "", "2.0", "", "", ""});
    }
    return "{}";
}

std::string HarnessAdapter::encode_session_open(std::uint64_t req_id, std::string_view cwd,
                                                std::string_view resume_id, bool include_mcp,
                                                std::string_view model, std::string_view effort) const {
    if (harness_ == Harness::Antigravity || harness_ == Harness::Grok) {
        JsonValue::Object p;
        p["cwd"] = std::string(cwd);
        p["mcpServers"] = JsonValue::array();
        if (!resume_id.empty()) {
            p["sessionId"] = std::string(resume_id);
            return build_jsonrpc_req(req_id, "session/load", JsonValue(std::move(p)));
        }
        (void)include_mcp; (void)model; (void)effort;
        return build_jsonrpc_req(req_id, "session/new", JsonValue(std::move(p)));
    }
    if (harness_ == Harness::Codex) {
        JsonValue::Object p;
        p["cwd"] = std::string(cwd);
        if (!model.empty()) p["model"] = std::string(model);
        if (!effort.empty()) p["effort"] = std::string(effort);
        if (!resume_id.empty()) {
            p["threadId"] = std::string(resume_id);
            return build_jsonrpc_req(req_id, "thread/resume", JsonValue(std::move(p)));
        }
        return build_jsonrpc_req(req_id, "thread/start", JsonValue(std::move(p)));
    }
    if (harness_ == Harness::Muse) {
        JsonValue::Object p;
        p["workspaceRoot"] = std::string(cwd);
        p["approvalMode"] = "denyUnmatched";
        if (!resume_id.empty()) p["sessionId"] = std::string(resume_id);
        return build_jsonrpc_req(req_id, "session/start", JsonValue(std::move(p)));
    }
    return {};
}

std::string HarnessAdapter::encode_turn_start(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid,
                                              std::string_view prompt, std::string_view model,
                                              std::string_view effort) const {
    switch (harness_) {
        case Harness::Claude: {
            JsonValue::Object msg;
            msg["role"] = "user";
            msg["content"] = std::string(prompt);
            JsonValue::Object root;
            root["type"] = "user";
            root["message"] = JsonValue(std::move(msg));
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Antigravity:
        case Harness::Grok: {
            JsonValue::Object block;
            block["type"] = "text";
            block["text"] = std::string(prompt);
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            p["prompt"] = JsonValue(JsonValue::Array{JsonValue(std::move(block))});
            return build_jsonrpc_req(req_id, "session/prompt", JsonValue(std::move(p)));
        }
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Object item;
            item["type"] = "text";
            item["text"] = std::string(prompt);
            JsonValue::Object p;
            p[harness_ == Harness::Codex ? "threadId" : "sessionId"] = std::string(vendor_sid);
            p["input"] = JsonValue(JsonValue::Array{JsonValue(std::move(item))});
            if (!model.empty()) p["model"] = std::string(model);
            if (!effort.empty()) p["effort"] = std::string(effort);
            return build_jsonrpc_req(req_id, "turn/start", JsonValue(std::move(p)));
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::Send{turn, std::string(prompt), false, false});
    }
    return {};
}

std::string HarnessAdapter::encode_steer(std::uint64_t req_id, std::uint64_t turn, std::uint64_t steer_id,
                                         std::string_view vendor_sid, std::string_view text) const {
    switch (harness_) {
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Object item;
            item["type"] = "text";
            item["text"] = std::string(text);
            JsonValue::Object p;
            p[harness_ == Harness::Codex ? "threadId" : "sessionId"] = std::string(vendor_sid);
            p["input"] = JsonValue(JsonValue::Array{JsonValue(std::move(item))});
            return build_jsonrpc_req(req_id, "turn/steer", JsonValue(std::move(p)));
        }
        case Harness::Grok: {
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            p["text"] = std::string(text);
            return build_jsonrpc_req(req_id, "_x.ai/interject", JsonValue(std::move(p)));
        }
        case Harness::Antigravity: {
            JsonValue::Object block;
            block["type"] = "text";
            block["text"] = std::string(text);
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            p["prompt"] = JsonValue(JsonValue::Array{JsonValue(std::move(block))});
            return build_jsonrpc_req(req_id, "session/prompt", JsonValue(std::move(p)));
        }
        case Harness::Claude:
        case Harness::Mock:
            return proto::encode_server_message(proto::Steer{turn, steer_id, std::string(text), false});
    }
    return {};
}

std::string HarnessAdapter::encode_stop(std::uint64_t req_id, std::uint64_t turn, std::string_view vendor_sid) const {
    switch (harness_) {
        case Harness::Claude: {
            JsonValue::Object req;
            req["subtype"] = "interrupt";
            JsonValue::Object root;
            root["type"] = "control_request";
            root["request_id"] = "stop-" + std::to_string(req_id);
            root["request"] = JsonValue(std::move(req));
            return JsonValue(std::move(root)).dump();
        }
        case Harness::Antigravity:
        case Harness::Grok: {
            JsonValue::Object p;
            p["sessionId"] = std::string(vendor_sid);
            return build_jsonrpc_req(req_id, "session/cancel", JsonValue(std::move(p)));
        }
        case Harness::Codex:
        case Harness::Muse: {
            JsonValue::Object p;
            p[harness_ == Harness::Codex ? "threadId" : "sessionId"] = std::string(vendor_sid);
            return build_jsonrpc_req(req_id, "turn/interrupt", JsonValue(std::move(p)));
        }
        case Harness::Mock:
            return proto::encode_server_message(proto::Stop{turn});
    }
    return {};
}

std::string HarnessAdapter::encode_catalog_query(std::uint64_t req_id) const {
    if (harness_ == Harness::Codex || harness_ == Harness::Muse) {
        return build_jsonrpc_req(req_id, "model/list", JsonValue::object());
    }
    if (harness_ == Harness::Claude) {
        return encode_initialize(req_id);
    }
    return {};
}

void HarnessAdapter::set_image_scope(CodexImageScope scope) {
    image_scope_ = std::move(scope);
}

void HarnessAdapter::emit_codex_image(const JsonValue& item, std::uint64_t active_turn,
                                      std::vector<proto::DriverMessage>& events_out) {
    auto md = codex_images_.handle_item(item, image_scope_);
    if (!md) return;
    if (in_text_block_) {
        in_text_block_ = false;
        events_out.push_back(proto::TextEnd{active_turn});
    }
    events_out.push_back(proto::Text{active_turn, std::move(*md)});
    events_out.push_back(proto::TextEnd{active_turn});
}

Status HarnessAdapter::feed_vendor_line(std::string_view line, std::uint64_t active_turn,
                                        std::vector<proto::DriverMessage>& events_out) {
    events_out.clear();
    if (line.empty()) return Status::ok();
    if (harness_ == Harness::Mock) {
        proto::DriverMessage dm;
        Status ds = proto::decode_driver_message(line, dm);
        if (!ds.is_ok()) return ds;
        events_out.push_back(std::move(dm));
        return Status::ok();
    }

    JsonValue doc;
    Status ps = parse_json(line, doc, 64u << 20);
    if (!ps.is_ok()) return ps;
    if (!doc.is_object()) return Status::refused("vendor stream line must be a JSON object");

    if (harness_ == Harness::Claude) {
        const auto type = doc.get_str("type").value_or("");
        if (type == "system" && doc.get_str("subtype").value_or("") == "init") {
            if (auto sid = doc.get_str("session_id"); sid && !sid->empty()) {
                vendor_sid_ = *sid;
                events_out.push_back(proto::Session{*sid});
            }
            return Status::ok();
        }
        if (type == "stream_event") {
            if (const JsonValue* ev = doc.get("event")) {
                const auto et = ev->get_str("type").value_or("");
                if (et == "content_block_delta") {
                    if (const JsonValue* d = ev->get("delta"); d && d->get_str("type").value_or("") == "text_delta") {
                        in_text_block_ = true;
                        events_out.push_back(proto::Text{active_turn, d->get_str("text").value_or("")});
                    }
                } else if (et == "content_block_stop" && in_text_block_) {
                    in_text_block_ = false;
                    events_out.push_back(proto::TextEnd{active_turn});
                }
            }
            return Status::ok();
        }
        if (type == "assistant") {
            if (const JsonValue* msg = doc.get("message")) {
                if (const JsonValue* content = msg->get("content"); content && content->as_array()) {
                    for (const auto& blk : *content->as_array()) {
                        if (blk.get_str("type").value_or("") == "tool_use") {
                            const auto name = blk.get_str("name").value_or("tool");
                            const auto id = blk.get_str("id").value_or("");
                            std::string summary;
                            if (const JsonValue* inp = blk.get("input")) {
                                summary = inp->get_str("description")
                                              .value_or(inp->get_str("command").value_or(inp->get_str("path").value_or("")));
                            }
                            events_out.push_back(proto::Tool{active_turn, name, safe_label_trunc(summary)});
                            if ((name == "Task" || name == "Agent") && !id.empty()) {
                                record_child_start(id, summary);
                                events_out.push_back(make_child_agents_msg());
                            }
                        }
                    }
                }
            }
            return Status::ok();
        }
        if (type == "user") {
            if (const JsonValue* msg = doc.get("message")) {
                if (const JsonValue* content = msg->get("content"); content && content->as_array()) {
                    bool changed = false;
                    for (const auto& blk : *content->as_array()) {
                        if (blk.get_str("type").value_or("") == "tool_result") {
                            if (auto tid = blk.get_str("tool_use_id"); tid && record_child_end(*tid)) changed = true;
                        }
                    }
                    if (changed) events_out.push_back(make_child_agents_msg());
                }
            }
            return Status::ok();
        }
        if (type == "rate_limit_event") {
            if (const JsonValue* info = doc.get("rate_limit_info")) {
                if (info->get_str("status").value_or("") == "rejected") {
                    proto::Error err;
                    err.code = proto::ErrorCode::UsageLimit;
                    err.turn = active_turn;
                    err.cause = info->get_str("message").value_or("Out of credits");
                    err.resets_at = info->get_u64("resetsAt");
                    events_out.push_back(std::move(err));
                }
            }
            return Status::ok();
        }
        if (type == "result") {
            if (in_text_block_) {
                in_text_block_ = false;
                events_out.push_back(proto::TextEnd{active_turn});
            }
            proto::Done done;
            done.turn = active_turn;
            const bool is_err = doc.get_bool("is_error").value_or(false);
            done.outcome = is_err ? proto::Outcome::Error : proto::Outcome::Ok;
            done.session_cost_usd = doc.get_double("total_cost_usd");
            if (const JsonValue* u = doc.get("usage")) {
                proto::Usage pu;
                pu.input = u->get_u64("input_tokens");
                pu.output = u->get_u64("output_tokens");
                pu.cache_read = u->get_u64("cache_read_input_tokens");
                pu.cache_write = u->get_u64("cache_creation_input_tokens");
                pu.context_used = doc.get_u64("context_used");
                pu.context_window = doc.get_u64("context_window");
                done.usage = pu;
            }
            events_out.push_back(std::move(done));
            return Status::ok();
        }
        return Status::ok();
    }

    // JSON-RPC 2.0 notifications & responses for Antigravity (ACP), Grok (ACP), Codex, Muse:
    const auto method = doc.get_str("method").value_or("");
    const JsonValue* params = doc.get("params");
    const JsonValue* result = doc.get("result");
    const JsonValue* error_obj = doc.get("error");

    if (error_obj && error_obj->is_object()) {
        proto::Error err;
        err.cause = error_obj->get_str("message").value_or("harness JSON-RPC error");
        if (active_turn > 0) err.turn = active_turn;
        const auto code_num = error_obj->get_i64("code").value_or(0);
        if (const JsonValue* data = error_obj->get("data")) {
            err.resets_at = data->get_u64("resetsAt");
        }
        if (err.cause.find("quota") != std::string::npos || err.cause.find("credits") != std::string::npos ||
            code_num == -32029) {
            err.code = proto::ErrorCode::UsageLimit;
        } else if (err.cause.find("rate limit") != std::string::npos) {
            err.code = proto::ErrorCode::RateLimit;
        } else {
            err.code = proto::ErrorCode::Harness;
        }
        events_out.push_back(std::move(err));
        return Status::ok();
    }

    if (result && result->is_object()) {
        if (auto sid = result->get_str("sessionId"); sid && !sid->empty()) {
            vendor_sid_ = *sid;
            events_out.push_back(proto::Session{*sid});
        } else if (const JsonValue* thr = result->get("thread")) {
            if (auto tid = thr->get_str("id"); tid && !tid->empty()) {
                vendor_sid_ = *tid;
                goal_.thread_id = *tid;
                events_out.push_back(proto::Session{*tid});
            }
        }
        const JsonValue* meta_agy = nullptr;
        if (const JsonValue* meta = result->get("_meta")) meta_agy = meta->get("antigravity");
        if (meta_agy) {
            if (const JsonValue* tier = meta_agy->get("tier"); tier && tier->is_object()) {
                std::string plan = tier->get_str("name").value_or(tier->get_str("id").value_or(""));
                if (!plan.empty()) events_out.push_back(proto::Credential{proto::Billing::Subscription, plan});
            }
            std::vector<proto::Quota> qrows;
            if (parse_antigravity_quota(*result, 0, qrows).is_ok()) {
                for (auto& qr : qrows) events_out.push_back(std::move(qr));
            }
        } else if (result->get("buckets") || result->get("quotaBuckets")) {
            std::vector<proto::Quota> qrows;
            if (parse_antigravity_quota(*result, 0, qrows).is_ok()) {
                for (auto& qr : qrows) events_out.push_back(std::move(qr));
            }
        }

        proto::Usage parsed_usage;
        bool has_usage = false;
        if (const JsonValue* u = result->get("usage"); u && u->is_object()) {
            has_usage = parse_acp_usage_fields(*u, parsed_usage);
        } else if (meta_agy) {
            if (const JsonValue* mu = meta_agy->get("usage"); mu && mu->is_object()) {
                has_usage = parse_acp_usage_fields(*mu, parsed_usage);
            }
        }
        if (auto cu = result->get_u64("contextUsed").value_or(0); cu > 0 && !parsed_usage.context_used) {
            parsed_usage.context_used = cu;
            has_usage = true;
        }
        if (auto cw = result->get_u64("contextWindow").value_or(0); cw > 0 && !parsed_usage.context_window) {
            parsed_usage.context_window = cw;
            has_usage = true;
        }
        std::optional<double> result_cost = result->get_double("costUsd");
        if (!result_cost) {
            if (const JsonValue* c = result->get("cost"); c && c->is_object() &&
                c->get_str("currency").value_or("USD") == "USD") {
                result_cost = c->get_double("amount");
            }
        }

        if (auto stop_reason = result->get_str("stopReason")) {
            (void)seal_text_block(active_turn, events_out);
            turn_active_ = false;
            active_mcp_calls_.clear();
            proto::Done dn;
            dn.turn = active_turn;
            dn.outcome = (*stop_reason == "cancelled") ? proto::Outcome::Stopped : proto::Outcome::Ok;
            dn.session_cost_usd = result_cost;
            if (has_usage) dn.usage = parsed_usage;
            events_out.push_back(std::move(dn));
        } else if (has_usage) {
            events_out.push_back(std::move(parsed_usage));
        }
        return Status::ok();
    }

    if (method == "session/update" && params) {
        const JsonValue* upd = params->get("update");
        if (!upd) return Status::ok();
        const auto kind = upd->get_str("sessionUpdate").value_or("");
        if (kind == "agent_message_chunk") {
            if (const JsonValue* c = upd->get("content")) {
                if (auto txt = c->get_str("text"); txt && !txt->empty()) {
                    in_text_block_ = true;
                    events_out.push_back(proto::Text{active_turn, *txt});
                }
            }
        } else if (kind == "tool_call") {
            const auto tid = upd->get_str("toolCallId").value_or("");
            const auto call_kind = upd->get_str("kind").value_or("");
            const auto title = upd->get_str("title").value_or(call_kind.empty() ? std::string("tool") : call_kind);
            events_out.push_back(proto::Tool{active_turn, title, ""});
            if (call_kind == "subagent" && !tid.empty()) {
                record_child_start(tid, title);
                events_out.push_back(make_child_agents_msg());
            } else if (!tid.empty() && (call_kind == "mcp" || title.rfind("mcp_", 0) == 0 ||
                                        title.rfind("nexus_", 0) == 0 || upd->get_bool("mcp").value_or(false))) {
                active_mcp_calls_[tid] = safe_label_trunc(title);
            }
        } else if (kind == "tool_call_update") {
            const auto tid = upd->get_str("toolCallId").value_or("");
            const auto st = upd->get_str("status").value_or("");
            if ((st == "completed" || st == "failed") && !tid.empty()) {
                active_mcp_calls_.erase(tid);
                if (record_child_end(tid)) {
                    events_out.push_back(make_child_agents_msg());
                }
            }
        } else if (kind == "usage_update") {
            proto::MeterUpdate mu;
            mu.context_used = upd->get_u64("used");
            if (!mu.context_used) mu.context_used = upd->get_u64("usedTokens");
            if (!mu.context_used) mu.context_used = upd->get_u64("contextUsed");
            if (!mu.context_used) mu.context_used = upd->get_u64("context_used");
            mu.context_window = upd->get_u64("size");
            if (!mu.context_window) mu.context_window = upd->get_u64("sizeTokens");
            if (!mu.context_window) mu.context_window = upd->get_u64("contextWindow");
            if (!mu.context_window) mu.context_window = upd->get_u64("context_window");
            if (const JsonValue* cost = upd->get("cost"); cost && cost->is_object() &&
                cost->get_str("currency").value_or("USD") == "USD") {
                mu.cost_usd = cost->get_double("amount");
            } else if (auto cu = upd->get_double("costUsd")) {
                mu.cost_usd = cu;
            }
            proto::Usage u;
            bool got_tok = false;
            if (const JsonValue* uobj = upd->get("usage"); uobj && uobj->is_object()) {
                got_tok = parse_acp_usage_fields(*uobj, u);
            } else {
                got_tok = parse_acp_usage_fields(*upd, u);
            }
            if (got_tok) {
                if (!mu.context_used && u.context_used) mu.context_used = u.context_used;
                if (!mu.context_window && u.context_window) mu.context_window = u.context_window;
                mu.usage = std::move(u);
            }
            std::vector<proto::Quota> qrows;
            if (parse_antigravity_quota(*upd, 0, qrows).is_ok()) {
                mu.quota = std::move(qrows);
            }
            events_out.push_back(std::move(mu));
        }
    } else if (method == "_x.ai/session_notification" && params) {
        const auto ev_type = params->get_str("type").value_or("");
        const auto sub_sid = params->get_str("subagentSessionId").value_or("");
        if (ev_type == "subagent_started" && !sub_sid.empty()) {
            record_child_start(sub_sid, params->get_str("description").value_or(""));
            events_out.push_back(make_child_agents_msg());
            events_out.push_back(proto::Busy{true});
        } else if (ev_type == "subagent_finished" && !sub_sid.empty()) {
            if (record_child_end(sub_sid)) {
                events_out.push_back(make_child_agents_msg());
                if (active_children_.empty() && active_turn == 0) {
                    events_out.push_back(proto::Busy{false});
                    events_out.push_back(proto::Wake{params->get_str("summary").value_or("Background sub-agent finished.")});
                }
            }
        }
    } else if (method == "item/agentMessage/delta" && params) {
        if (auto delta = params->get_str("delta"); delta && !delta->empty()) {
            in_text_block_ = true;
            events_out.push_back(proto::Text{active_turn, *delta});
        }
    } else if (method == "item/completed" && params && harness_ == Harness::Codex) {
        if (const JsonValue* item = params->get("item"); item && item->is_object()) {
            emit_codex_image(*item, active_turn, events_out);
        }
    } else if (method == "turn/started") {
        turn_active_ = true;
        codex_images_.reset();
    } else if (method == "turn/completed" && params) {
        const JsonValue* turn_obj = params->get("turn");
        if (harness_ == Harness::Codex) {
            const JsonValue* items = (turn_obj && turn_obj->is_object() && turn_obj->get("items"))
                                         ? turn_obj->get("items")
                                         : params->get("items");
            if (items && items->as_array()) {
                for (const auto& item : *items->as_array()) {
                    if (item.is_object()) emit_codex_image(item, active_turn, events_out);
                }
            }
        }
        if (in_text_block_) {
            in_text_block_ = false;
            events_out.push_back(proto::TextEnd{active_turn});
        }
        turn_active_ = false;
        codex_images_.reset();
        proto::Done dn;
        dn.turn = active_turn;
        const auto st = (turn_obj && turn_obj->is_object() && turn_obj->get_str("status"))
                            ? *turn_obj->get_str("status")
                            : params->get_str("status").value_or("completed");
        dn.outcome = (st == "interrupted") ? proto::Outcome::Stopped
                     : (st == "failed")    ? proto::Outcome::Error
                                           : proto::Outcome::Ok;
        events_out.push_back(std::move(dn));
    } else if (method == "thread/tokenUsage/updated" && params) {
        proto::MeterUpdate mu;
        proto::Usage u;
        u.input = params->get_u64("inputTokens");
        u.output = params->get_u64("outputTokens");
        u.cache_read = params->get_u64("cachedInputTokens");
        mu.usage = u;
        mu.context_used = params->get_u64("contextUsed");
        mu.context_window = params->get_u64("contextWindow");
        events_out.push_back(std::move(mu));
    } else if (method == "account/rateLimits/updated" && params) {
        const JsonValue* lim = params->get("rateLimits");
        if (lim && lim->is_object()) {
            const JsonValue* cr = lim->get("credits");
            const bool has_fb = cr && (cr->get_bool("hasCredits").value_or(false) ||
                                       cr->get_bool("unlimited").value_or(false));
            for (const char* k : {"primary", "secondary"}) {
                if (const JsonValue* w = lim->get(k); w && w->is_object()) {
                    proto::Quota q;
                    q.minutes = static_cast<unsigned>(w->get_u64("windowDurationMins").value_or(0));
                    q.used_percent = static_cast<unsigned>(w->get_u64("usedPercent").value_or(0));
                    q.resets_at = w->get_u64("resetsAt");
                    q.has_fallback_credits = has_fb;
                    if (q.minutes > 0) events_out.push_back(std::move(q));
                }
            }
        }
    } else if ((method == "thread/goal/updated" || method == "thread/goal/cleared") && params) {
        Status gs = goal_.on_notification(method, *params);
        if (!gs.is_ok()) return gs;
    }

    return Status::ok();
}

} // namespace nexus::app::drivers
