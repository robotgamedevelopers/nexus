#include "sync_facts.h"

#include "ai_info.h"
#include "attention_record.h"
#include "common/json_needle.h"
#include "prompt_outbox.h"
#include "session_cursor.h"
#include "dashboards.h"
#include "session_info.h"
#include "picker_info.h"

#include <cstdint>
#include <vector>

namespace nexus::app::sync {
namespace {

class Obj {
public:
    Obj& str(std::string_view name, std::string_view v) {
        key(name);
        out_ += '"';
        out_ += common::json_escape_needle(v, false, false, false);
        out_ += '"';
        return *this;
    }
    Obj& num(std::string_view name, std::uint64_t v) {
        key(name);
        out_ += std::to_string(v);
        return *this;
    }
    Obj& snum(std::string_view name, std::int64_t v) {
        key(name);
        out_ += std::to_string(v);
        return *this;
    }
    Obj& flag(std::string_view name, bool v) {
        key(name);
        out_ += v ? "true" : "false";
        return *this;
    }
    Obj& null(std::string_view name) {
        key(name);
        out_ += "null";
        return *this;
    }
    Obj& raw(std::string_view name, const std::string& json) {
        key(name);
        out_ += json;
        return *this;
    }
    std::string done() { return out_ + "}"; }

private:
    void key(std::string_view name) {
        out_ += first_ ? "" : ",";
        first_ = false;
        out_ += '"';
        out_ += name;
        out_ += "\":";
    }
    std::string out_ = "{";
    bool first_ = true;
};

std::string array_of(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += ",";
        out += items[i];
    }
    return out + "]";
}

std::string quoted(std::string_view v) {
    return "\"" + common::json_escape_needle(v, false, false, false) + "\"";
}

std::optional<std::string> cursor_facts(const store::Record& r) {
    SessionCursorRecord c;
    if (!decode_session_cursor_record(r.value, c)) return std::nullopt;
    return Obj()
        .num("session_id", c.session_id)
        .str("ai", c.ai)
        .str("activity", activity_name(c.activity))
        .num("active_agents", c.active_agents)
        .flag("credits_out", c.credits_out)
        .done();
}

std::optional<std::string> meter_facts(const store::Record& r) {
    SessionMeter m;
    if (!decode_session_meter_record(r.value, m)) return std::nullopt;
    std::vector<std::string> windows;
    windows.reserve(m.quota_windows.size());
    for (const QuotaWindow& q : m.quota_windows) {
        windows.push_back(Obj()
                              .str("label", q.label)
                              .snum("remaining_percent", q.remaining_percent)
                              .num("resets_in_sec", q.resets_in_sec)
                              .done());
    }
    Obj o;
    o.num("session_id", m.session_id)
        .str("harness", m.harness)
        .str("account", m.account)
        .str("model", m.model)
        .num("context_used", m.context_used)
        .num("context_size", m.context_size)
        .num("input_tokens", m.input_tokens)
        .num("output_tokens", m.output_tokens)
        .num("cached_read_tokens", m.cached_read_tokens)
        .num("cached_write_tokens", m.cached_write_tokens);
    if (m.has_cost) o.num("cost_ten_thousandths", m.cost_ten_thousandths);
    else o.null("cost_ten_thousandths");
    return o.raw("quota_windows", array_of(windows)).done();
}

std::optional<std::string> agents_facts(const store::Record& r) {
    SessionAgentsRecord a;
    if (!decode_session_agents_record(r.value, a)) return std::nullopt;
    std::vector<std::string> children;
    children.reserve(a.children.size());
    for (const ChildAgentRun& c : a.children) {
        children.push_back(Obj().str("label", c.label).str("model", c.model).str("effort", c.effort).done());
    }
    return Obj()
        .num("session_id", a.session_id)
        .str("harness", a.harness)
        .str("parent_model", a.parent_model)
        .str("parent_effort", a.parent_effort)
        .num("total_agents", a.total_agents)
        .num("child_count", a.child_count)
        .raw("children", array_of(children))
        .done();
}

std::optional<std::string> status_facts(const store::Record& r) {
    SessionStatusRecord s;
    if (!decode_session_status_record(r.value, s)) return std::nullopt;
    Obj o;
    o.str("session_id", s.session_id)
        .num("open_turn_id", s.open_turn_id)
        .flag("driver_alive", s.driver_alive)
        .flag("driver_down", s.driver_down)
        .flag("sign_in_held", s.sign_in_held)
        .flag("credits_out", s.credits_out)
        .flag("has_terminal_error", s.has_terminal_error)
        .flag("uncertain_dispatch", s.uncertain_dispatch);
    if (s.last_exit_status) o.snum("last_exit_status", *s.last_exit_status);
    else o.null("last_exit_status");
    // error_message is left out: it is a sentence made in C++ (engine.cpp record_prompt_result). A view words
    // the error from error_code (scripts/views/session_labels.star session_status_text).
    return o.str("error_code", s.error_code).str("uncertain_request_id", s.uncertain_request_id).done();
}

std::optional<std::string> queue_facts(const store::Record& r) {
    std::vector<std::string> prompts;
    if (!decode_session_prompt_queue(r.value, prompts)) return std::nullopt;
    std::vector<std::string> items;
    items.reserve(prompts.size());
    for (const auto& p : prompts) items.push_back(quoted(p));
    return Obj().raw("prompts", array_of(items)).done();
}

std::optional<std::string> info_facts(const store::Record& r) {
    SessionInfoRecord i;
    if (!decode_session_info_record(r.value, i)) return std::nullopt;
    return Obj()
        .num("session_id", i.session_id)
        .str("ai", i.ai)
        .str("harness", i.harness)
        .str("account", i.account)
        .str("model", i.model)
        .str("effort", i.effort)
        .done();
}

std::optional<std::string> credits_facts(const store::Record& r) {
    SessionCreditsRecord c;
    if (!decode_session_credits_record(r.value, c)) return std::nullopt;
    return Obj()
        .num("session_id", c.session_id)
        .flag("out", c.out)
        .num("reset_at", c.reset_at)
        .str("account", c.account)
        .str("account_email", c.account_email)
        .str("account_label", c.account_label)
        .done();
}

std::optional<std::string> goal_facts(const store::Record& r) {
    SessionGoalRecord g;
    if (!decode_session_goal_record(r.value, g)) return std::nullopt;
    return Obj().num("session_id", g.session_id).str("goal", g.goal).done();
}

std::optional<std::string> compacting_facts(const store::Record& r) {
    std::uint64_t sid = 0;
    if (!decode_session_compacting_record(r.value, sid)) return std::nullopt;
    return Obj().num("session_id", sid).done();
}

std::optional<std::string> dashboards_facts(const store::Record& r) {
    std::vector<Dashboard> list;
    if (!decode_dashboards_record(r.value, list)) return std::nullopt;
    std::vector<std::string> items;
    items.reserve(list.size());
    for (const Dashboard& d : list) items.push_back(Obj().str("name", d.name).str("url", d.url).str("id", d.id).done());
    return Obj().raw("dashboards", array_of(items)).done();
}

std::optional<std::string> ai_facts(const store::Record& r) {
    AiInfoRecord a;
    if (!decode_ai_info_record(r.value, a)) return std::nullopt;
    std::vector<std::string> accounts;
    accounts.reserve(a.accounts.size());
    for (const LinkedAccount& x : a.accounts) {
        accounts.push_back(Obj()
                               .str("name", x.name)
                               .str("label", x.label)
                               .str("email", x.email)
                               .str("provider", x.provider)
                               .flag("needs_sign_in", x.needs_sign_in)
                               .done());
    }
    const AiReadyCause& c = a.cause;
    return Obj()
        .str("ai", a.ai)
        .num("order", a.order)
        .flag("can_auto_account", a.can_auto_account)
        .raw("accounts", array_of(accounts))
        .str("readiness", ai_readiness_name(a.readiness))
        .str("check", c.check)
        .str("harness", c.harness)
        .str("account", c.account)
        .str("path", c.path)
        .str("error", c.error)
        .str("place", c.place)
        .flag("opened", c.opened)
        .str("machine", c.machine)
        .str("default_home", c.default_home)
        .done();
}

// In the shape v1's picker reads (window_rules.star picker_state): the names in order, and what each has by its name.
std::optional<std::string> catalog_facts(const store::Record& r) {
    ModelCatalogRecord c;
    if (!decode_model_catalog_record(r.value, c)) return std::nullopt;
    std::vector<std::string> order;
    Obj models, contexts, resolved, defaults;
    for (const CatalogModel& m : c.models) {
        order.push_back(quoted(m.id));
        std::vector<std::string> efforts;
        for (const auto& e : m.efforts) efforts.push_back(quoted(e));
        models.raw(m.id, array_of(efforts));
        if (!m.family.empty()) contexts.raw(m.id, Obj().str("family", m.family).str("context", m.context).done());
        if (!m.resolved.empty()) resolved.str(m.id, m.resolved);
        if (!m.default_effort.empty()) defaults.str(m.id, m.default_effort);
    }
    return Obj()
        .str("harness", c.harness)
        .str("account", c.account)
        .raw("order", array_of(order))
        .raw("models", models.done())
        .raw("contexts", contexts.done())
        .raw("resolved", resolved.done())
        .raw("default_efforts", defaults.done())
        .done();
}

std::optional<std::string> archived_facts(const store::Record& r) {
    ArchivedSessionRecord a;
    if (!decode_archived_session_record(r.value, a)) return std::nullopt;
    return Obj().num("session_id", a.session_id).str("ai", a.ai).str("name", a.name).done();
}

std::optional<std::string> attention_facts(const store::Record& r) {
    AttentionRecord a;
    if (!decode_attention_record(r.value, a)) return std::nullopt;
    return Obj()
        .num("session_id", a.session_id)
        .str("reason", attention_reason_name(a.mark.reason))
        .num("seq", a.mark.seq)
        .str("text", a.mark.text)
        .str("code", a.code)
        .done();
}

std::string text_of(const store::Record& r) {
    return std::string(r.value.begin(), r.value.end());
}

// Well-formed UTF-8 with no zero byte: what a JSON reader takes.
bool text_ok(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c == 0) return false;
        const std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += len;
    }
    return true;
}

std::optional<std::string> decoded_facts(std::string_view kind, const store::Record& record);

}  // namespace

bool facts_text_ok(std::string_view text) noexcept { return text_ok(text); }

std::optional<std::string> record_facts_json(std::string_view kind, const store::Record& record) {
    // A record whose text is not well-formed UTF-8 is not a fact a script can read: it is left out, so one bad
    // record never fails a whole sync_facts call.
    auto facts = decoded_facts(kind, record);
    if (!facts || !text_ok(*facts)) return std::nullopt;
    return facts;
}

bool sync_facts_kind(std::string_view kind) noexcept {
    return kind == "roster" || kind == kKindSessionName || kind == kKindSessionCursor || kind == kKindSessionMeter ||
           kind == kKindSessionAgents || kind == kKindSessionStatus || kind == kKindSessionPromptQueue ||
           kind == kKindSessionInfo || kind == kKindSessionCredits || kind == kKindSessionGoal ||
           kind == kKindSessionCompacting || kind == kKindDashboards ||
           kind == kKindAiInfo || kind == kKindAttention || kind == kKindServerRun || kind == kKindWindowView ||
           kind == kKindModelCatalog || kind == kKindArchivedSession;
}

namespace {

std::optional<std::string> decoded_facts(std::string_view kind, const store::Record& record) {
    if (kind == "roster") return Obj().str("value", text_of(record)).done();
    if (kind == kKindSessionName) return Obj().str("name", text_of(record)).done();
    if (kind == kKindSessionCursor) return cursor_facts(record);
    if (kind == kKindSessionMeter) return meter_facts(record);
    if (kind == kKindSessionAgents) return agents_facts(record);
    if (kind == kKindSessionStatus) return status_facts(record);
    if (kind == kKindSessionPromptQueue) return queue_facts(record);
    if (kind == kKindSessionInfo) return info_facts(record);
    if (kind == kKindSessionCredits) return credits_facts(record);
    if (kind == kKindSessionGoal) return goal_facts(record);
    if (kind == kKindSessionCompacting) return compacting_facts(record);
    if (kind == kKindDashboards) return dashboards_facts(record);
    if (kind == kKindAiInfo) return ai_facts(record);
    if (kind == kKindModelCatalog) return catalog_facts(record);
    if (kind == kKindArchivedSession) return archived_facts(record);
    if (kind == kKindAttention) return attention_facts(record);
    if (kind == kKindServerRun || kind == kKindWindowView) {
        std::uint64_t value = 0;
        if (!decode_attention_number(record.value, value)) return std::nullopt;
        return Obj().num(kind == kKindServerRun ? "run" : "session_id", value).done();
    }
    return std::nullopt;
}

}  // namespace

}  // namespace nexus::app::sync
