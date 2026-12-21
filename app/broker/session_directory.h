#pragma once

#include "app/broker/traits.h"

#include <algorithm>
#include <charconv>
#include <map>

namespace nexus::app::broker {

// The host supplies a single account's live directory and serializes its updates.
struct DirectorySession {
    std::uint64_t id = 0;
    std::string ai, name, harness_name, prompt_name;
    std::vector<std::string> prompts;
    std::string model, effort, catalog_json;
};

struct SessionDirectory {
    std::vector<std::string> ais;
    std::vector<DirectorySession> sessions;
};

namespace session_directory_detail {

inline std::string short_name(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    text.remove_prefix(first);
    text = text.substr(0, text.find('\n'));
    text = text.substr(0, text.find_last_not_of(" \t\r") + 1);
    std::size_t chars = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80 && ++chars > 48)
            return std::string(text.substr(0, i)) + "\u2026";
    }
    return std::string(text);
}

inline std::string title(const DirectorySession& row) {
    if (!row.name.empty()) return row.name;
    if (!row.harness_name.empty()) return row.harness_name;
    if (!row.prompt_name.empty()) return row.prompt_name;
    for (const auto& prompt : row.prompts) {
        auto line = short_name(prompt);
        if (!line.empty() && line.front() != '/') return line;
    }
    return "new session";
}

inline std::string cell(std::string value) {
    for (char& c : value) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return value;
}

inline std::pair<std::string, std::string> settings(const DirectorySession& row) {
    JsonValue catalog;
    std::string why;
    if (!row.catalog_json.empty() && !parse_json(row.catalog_json, catalog, why)) catalog = {};
    const auto lookup = [&](std::string_view section, const std::string& key) {
        std::string result;
        if (const auto* dict = catalog.find(section)) dict->get_string(key, result);
        return result;
    };
    const auto describe = [](const std::string& label, const std::string& detail) {
        return cell(detail.empty() || label == detail ? label : label + " (" + detail + ")");
    };
    // An unspecified default stays unknown even when the catalog has an order.
    const bool use_default = row.model.empty() || row.model == "default";
    std::string model;
    if (use_default) catalog.get_string("default", model);
    else model = row.model;
    const auto value = model.empty() ? std::string{} : lookup("values", model);
    auto full = model.empty() ? std::string{} : lookup("resolved", model);
    const auto variant = value.find('[');
    if (full.empty()) full = value;
    else if (variant != std::string::npos && full.find('[') == std::string::npos) full += value.substr(variant);
    const auto shown = use_default
        ? describe("default", full.empty() || full == model ? model : model + ", " + full)
        : describe(model, full);
    if (!row.effort.empty() && row.effort != "default") return {shown, cell(row.effort)};
    auto effort = model.empty() ? std::string{} : lookup("default_efforts", model);
    if (effort.empty() && !full.empty()) effort = lookup("default_efforts", full);
    return {shown, describe("default", effort)};
}

inline bool valid_filter(std::string_view name) {
    constexpr std::string_view letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    return !name.empty() && name.size() <= 64 && letters.find(name.front()) != letters.npos &&
           std::all_of(name.begin(), name.end(), [&](char c) {
               return letters.find(c) != letters.npos || c == '.' || c == '-' || c == '_';
           });
}

}  // namespace session_directory_detail

inline std::pair<bool, std::string> session_directory_action(
    SessionDirectory& directory, const CallerContext& caller, const JsonValue& args) {
    namespace detail = session_directory_detail;
    const auto registered = [&](const std::string& ai) {
        return std::find(directory.ais.begin(), directory.ais.end(), ai) != directory.ais.end();
    };
    DirectorySession* source = nullptr;
    for (auto& row : directory.sessions) {
        if (!row.id || std::to_string(row.id) != caller.session_id) continue;
        if (source || row.ai != caller.ai_name) return {false, "Invalid session caller."};
        source = &row;
    }
    if (!source || !caller.is_valid() || !registered(caller.ai_name)) return {false, "Invalid session caller."};

    std::string action;
    args.get_string("action", action);
    if (action != "show sessions" && args.find("after")) return {false, "Only show sessions takes after."};
    if (action == "name") {
        std::string text;
        if (args.object_val.size() != 2 || !args.get_string("text", text) ||
            text.find_first_not_of(" \t\n\r\f\v") == std::string::npos ||
            std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; }) > 1024)
            return {false, "Give the name action the session's name as text (some words), and nothing else."};
        auto name = detail::short_name(text);
        for (char& c : name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (name.empty() || name == "clear") return {true, "Give the name as some words."};
        source->name = name;
        return {true, "This session is named \"" + name + "\": its AI's session menu shows it."};
    }
    if (action != "show sessions") return {false, "Invalid session directory query."};
    std::string ai, cursor = "0";
    constexpr auto invalid = "List tabs with an optional AI name and last session ID.";
    for (const auto& field : args.object_val) {
        if (field.first != "action" && field.first != "name" && field.first != "after") return {false, invalid};
    }
    if (args.find("name") && (!args.get_string("name", ai) || !detail::valid_filter(ai))) return {false, invalid};
    if (args.find("after") && (!args.get_string("after", cursor) || cursor.empty() || cursor.size() > 20 ||
                               cursor.find_first_not_of("0123456789") != std::string::npos)) return {false, invalid};
    std::uint64_t after = 0;
    const auto parsed = std::from_chars(cursor.data(), cursor.data() + cursor.size(), after);
    if (parsed.ec != std::errc{} || parsed.ptr != cursor.data() + cursor.size()) return {true, "Invalid session ID."};
    if (!ai.empty() && !registered(ai)) return {true, "No such Nexus AI."};

    std::map<std::uint64_t, const DirectorySession*> matches;
    for (const auto& row : directory.sessions) {
        if (row.id > after && (ai.empty() || ai == row.ai) && registered(row.ai)) matches.emplace(row.id, &row);
    }
    std::string output = "ID\tAI\tTab name\tAddress\tModel\tEffort";
    unsigned count = 0;
    for (const auto& [id, row] : matches) {
        if (++count > 32) return {true, output + "\nMore sessions: repeat with after=" + std::to_string(after)};
        const auto [model, effort] = detail::settings(*row);
        const auto number = std::to_string(id);
        output += "\n" + number + "\t" + row->ai + "\t" + detail::cell(detail::title(*row)) +
                  "\tnexus-" + row->ai + "-" + number + "\t" + model + "\t" + effort;
        after = id;
    }
    return {true, std::move(output)};
}

}  // namespace nexus::app::broker
