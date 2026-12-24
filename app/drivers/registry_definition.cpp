#include "registry_definition.h"

#include "json.h"

#include <algorithm>

namespace nexus::app::drivers {
namespace {

bool alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

// ai_identity.py IDENTIFIER: [a-zA-Z0-9][a-zA-Z0-9._:/-]{0,127}
bool identifier(std::string_view s) {
    return !s.empty() && s.size() <= 128 && alnum(s.front()) && std::all_of(s.begin(), s.end(), [](char c) {
        return alnum(c) || c == '.' || c == '_' || c == ':' || c == '/' || c == '-';
    });
}

// resolve's name: [A-Za-z0-9][A-Za-z0-9._-]{0,63}
bool registry_name(std::string_view s) {
    return s.size() <= 64 && identifier(s) && s.find(':') == std::string_view::npos && s.find('/') == std::string_view::npos;
}

bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\v\f") == std::string_view::npos; }

}  // namespace

Status parse_identities_config(std::string_view text, std::vector<std::string>& command) {
    command.clear();
    JsonValue doc;
    if (!parse_json(text, doc).is_ok() || !doc.is_object()) return Status::refused("identities.json must be an object");
    const JsonValue* named = doc.get("nova_config");
    if (named == nullptr) {
        command = {"nova-config"};
        return Status::ok();
    }
    const auto* list = named->as_array();
    bool ok = list != nullptr && !list->empty();
    for (std::size_t i = 0; ok && i < list->size(); ++i) {
        const std::string* word = (*list)[i].as_string();
        ok = word != nullptr && !word->empty() && word->find('\0') == std::string::npos;
        if (ok) command.push_back(*word);
    }
    if (ok) return Status::ok();
    command.clear();
    return Status::refused("nova_config must be a program and its arguments");
}

std::vector<std::string> registry_show_argv(const std::vector<std::string>& command, const std::string& ai) {
    if (command.empty()) return {};
    std::vector<std::string> argv{command.front(), "friend", "show", ai, "--json"};
    argv.insert(argv.end(), command.begin() + 1, command.end());
    return argv;
}

Status parse_registry_definition(std::string_view answer, const std::string& ai, const std::string& harness,
                                 CommittedInstructionsRequest& out) {
    out = CommittedInstructionsRequest{};
    if (!registry_name(ai)) return Status::refused("invalid AI name");
    JsonValue doc;
    const JsonValue* result = nullptr;
    const JsonValue* items = nullptr;
    if (parse_json(answer, doc).is_ok() && doc.is_object()) {
        result = doc.get("result");
        items = doc.get("items");
    }
    if (result == nullptr || !result->is_object() || result->get_str("status") != std::string("ok") || items == nullptr ||
        items->as_array() == nullptr) {
        return Status::refused("nova-config could not read the AI registry");
    }
    const auto& rows = *items->as_array();
    // nova-config's row kind is "friend"; the word stays only at this boundary.
    if (rows.size() != 1 || rows.front().get_str("kind") != std::string("friend") || rows.front().get("fields") == nullptr ||
        !rows.front().get("fields")->is_object()) {
        return Status::refused("nova-config returned no unique definition for " + ai);
    }
    const JsonValue& row = *rows.front().get("fields");
    if (row.get_str("name") != ai || row.get_bool("enabled") != true) {
        return Status::refused(ai + " is missing or disabled in nova-config");
    }
    const std::string route = row.get_str("harness").value_or("");
    const JsonValue* model = row.get("model");
    if (!identifier(route) ||
        (model != nullptr && (!model->is_string() || (!model->as_string()->empty() && !identifier(*model->as_string()))))) {
        return Status::refused("invalid harness or model in the nova-config definition for " + ai);
    }
    if (harness != route) {
        return Status::refused(ai + " uses the " + route + " harness in nova-config; the configured driver is " + harness);
    }
    const JsonValue* spec = row.get("startup");
    if (spec == nullptr || !spec->is_object() || spec->as_object()->empty()) {
        return Status::refused("no startup definition for " + ai + " in nova-config");
    }
    if (const JsonValue* old = spec->get("no_sandbox"); old != nullptr && !spec->get_bool("no_sandbox").has_value()) {
        return Status::refused("no_sandbox must be boolean");  // retired: still checked, and it grants nothing
    }
    const std::string home = spec->get_str("home").value_or("");
    const std::string prefix = spec->get_str("prefix").value_or("");
    if (home.empty() || home.front() != '/' || home.find('\0') != std::string::npos || blank(prefix)) {
        return Status::refused(ai + " needs an absolute home checkout and startup prefix");
    }
    const JsonValue* files = spec->get("files");
    const auto* list = files != nullptr ? files->as_array() : nullptr;
    if (list == nullptr || list->empty() || list->size() > 32) {
        return Status::refused(ai + " needs an ordered list of home files");
    }
    for (const auto& f : *list) {
        if (f.as_string() == nullptr) return Status::refused("home files must be relative paths inside the checkout");
        out.files.push_back(*f.as_string());
    }
    // v1's definition: these keys, in this order, each only when the row has it, whatever its value.
    std::string definition = "{";
    for (const char* key : {"name", "harness", "model", "pronouns", "note"}) {
        const JsonValue* v = row.get(key);
        if (v == nullptr) continue;
        if (definition.size() > 1) definition += ", ";
        definition += python_json_string(key) + ": " + (v->is_string() ? python_json_string(*v->as_string()) : v->dump());
    }
    out.definition_json = definition + "}";
    out.ai_name = ai;
    out.harness = route;
    out.model = model != nullptr ? *model->as_string() : "";
    out.pronouns = row.get_str("pronouns").value_or("");
    out.note = row.get_str("note").value_or("");
    out.home_repo_dir = home;
    out.prefix = prefix;
    return Status::ok();
}

}  // namespace nexus::app::drivers
