// The open picker and what it chooses from (scripts/views/window_pickers.star; the facts are app/sync/picker_info.h's and
// ai_info.h's): only what its kind shows, so that a long list of sessions is made for the picker that lists them.
#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"
#include "app/sync/ai_info.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_info.h"

#include <algorithm>
#include <vector>

namespace nexus::app::engine::window_sections {

namespace {

namespace jl = nexus::starlark::detail;

std::string text(const char* name, const std::string& value) {
    return "\"" + std::string(name) + "\":" + jl::json_escape(value);
}

void member(std::string& object, const std::string& name, const std::string& json) {
    object += (object.empty() ? "" : ",") + jl::json_escape(name) + ":" + json;
}

// v1's catalog as its rules read it (SessionInfo::catalog), but for its labels, which the game words from the contexts.
std::string catalog_json(const sync::ModelCatalogRecord& catalog) {
    std::string order, models, contexts, resolved, defaults;
    for (const auto& m : catalog.models) {
        order += (order.empty() ? "" : ",") + jl::json_escape(m.id);
        std::string efforts;
        for (const auto& e : m.efforts) efforts += (efforts.empty() ? "" : ",") + jl::json_escape(e);
        member(models, m.id, "[" + efforts + "]");
        if (!m.family.empty()) member(contexts, m.id, "{" + text("family", m.family) + "," + text("context", m.context) + "}");
        if (!m.resolved.empty()) member(resolved, m.id, jl::json_escape(m.resolved));
        if (!m.default_effort.empty()) member(defaults, m.id, jl::json_escape(m.default_effort));
    }
    return "{\"order\":[" + order + "],\"models\":{" + models + "},\"contexts\":{" + contexts + "},\"resolved\":{" + resolved +
           "},\"default_efforts\":{" + defaults + "}}";
}

}  // namespace

std::string linked_accounts_json(const sync::WindowSync* sync, const std::string& ai) {
    if (sync == nullptr) return "null";
    const auto all = sync::read_replicated_ai_infos(*sync);
    const auto found = std::find_if(all.begin(), all.end(), [&](const auto& info) { return info.ai == ai; });
    if (found == all.end()) return "null";
    std::string out = "[";
    for (const auto& a : found->accounts) {
        out += std::string(out.size() == 1 ? "" : ",") + "{" + text("name", a.name) + "," + text("label", a.label) + "," +
               text("email", a.email) + ",\"needs_sign_in\":" + (a.needs_sign_in ? "true" : "false") + "}";
    }
    return out + "]";
}

std::string archived_sessions_json(const sync::WindowSync* sync, const std::string& ai) {
    std::string out = "[";
    if (sync != nullptr) {
        for (const auto& s : sync::read_replicated_archived_sessions(*sync, ai)) {
            out += std::string(out.size() == 1 ? "" : ",") + "{\"id\":\"" + std::to_string(s.session_id) + "\"," +
                   text("label", s.name) + "}";
        }
    }
    return out + "]";
}

std::string picker(const WindowStateInput& in) {
    const auto* open = in.shell.picker();
    const auto* tab = in.shell.tab_strip().active_tab();
    if (open == nullptr || tab == nullptr) return "{}";
    std::string out = "{" + text("kind", open->kind) + "," + text("value", open->value);
    if (in.sync == nullptr) return out + "}";
    const auto info = sync::read_replicated_session_info(*in.sync, tab->session_id);
    const std::string ai = info ? info->ai : tab->title;
    if (open->kind == "load") {
        // A record goes to a window once, so the whole list is always here (v1 asked for it page by page).
        out += ",\"archived\":" + (open->rows.empty() ? "[]" : open->rows) + ",\"archived_end\":true";
    } else if (open->kind == "account") {
        out += "," + text("account", info ? info->account : std::string()) + ",\"accounts\":" + linked_accounts_json(in.sync, ai);
    } else if (info) {
        out += "," + text("model", info->model) + "," + text("effort", info->effort);
        if (const auto catalog = sync::read_replicated_model_catalog(*in.sync, info->harness, info->account)) {
            out += ",\"catalog\":" + catalog_json(*catalog);
        }
    }
    return out + "}";
}

}  // namespace nexus::app::engine::window_sections
