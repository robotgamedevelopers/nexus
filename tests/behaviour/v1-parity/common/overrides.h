#pragma once

// One loader for every v1-parity suite. The file is overrides.json beside that suite's case file.
// Missing file: no overrides. Shape:
//   {"about":"<one line>","overrides":[{"case":"<the case id or name>","reason":"<one sentence>","patch":{...}}]}
// patch is a JSON merge patch (RFC 7396) on that case object. A null member deletes the key.
// Exit-2 failures, each message naming the entry: no such case, an empty reason, a patch that
// leaves the case equal to the original, a repeated case, or a patch that is not an object.
// Each applied override is printed as "<suite>: named difference: <case>: <reason>".
// The suite prints the summary "<suite>: N cases, D named differences, F failed" itself.

#include "app/broker/json.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <string_view>
#include <utility>

namespace nexus::v1_parity {

namespace fs = std::filesystem;
using nexus::app::broker::JsonKind;
using nexus::app::broker::JsonValue;

inline bool overrides_equal(const JsonValue& a, const JsonValue& b) {
    if (a.kind != b.kind) {
        if (a.is_number() && b.is_number()) return a.as_double() == b.as_double();
        return false;
    }
    switch (a.kind) {
        case JsonKind::null_v: return true;
        case JsonKind::bool_v: return a.bool_val == b.bool_val;
        case JsonKind::int_v: return a.int_val == b.int_val;
        case JsonKind::double_v: return a.double_val == b.double_val;
        case JsonKind::string_v: return a.string_val == b.string_val;
        case JsonKind::array_v:
            if (a.array_val.size() != b.array_val.size()) return false;
            for (std::size_t i = 0; i < a.array_val.size(); ++i) {
                if (!overrides_equal(a.array_val[i], b.array_val[i])) return false;
            }
            return true;
        case JsonKind::object_v:
            if (a.object_val.size() != b.object_val.size()) return false;
            for (const auto& kv : a.object_val) {
                const JsonValue* other = b.find(kv.first);
                if (other == nullptr || !overrides_equal(kv.second, *other)) return false;
            }
            return true;
        default: return false;
    }
}

inline void overrides_erase_key(JsonValue& object, std::string_view key) {
    auto& entries = object.object_val;
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const auto& kv) { return kv.first == key; }),
                  entries.end());
}

// RFC 7396. A non-object patch replaces the target. A null member removes that key.
inline void merge_patch(JsonValue& target, const JsonValue& patch) {
    if (!patch.is_object()) {
        target = patch;
        return;
    }
    if (!target.is_object()) target = JsonValue::make_object();
    for (const auto& kv : patch.object_val) {
        if (kv.second.is_null()) {
            overrides_erase_key(target, kv.first);
            continue;
        }
        if (JsonValue* slot = target.mutable_find(kv.first)) {
            merge_patch(*slot, kv.second);
        } else {
            JsonValue created = JsonValue::make_null();
            merge_patch(created, kv.second);
            target.set(kv.first, std::move(created));
        }
    }
}

inline std::string overrides_read(const fs::path& path, bool* exists) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *exists = false;
        return {};
    }
    *exists = true;
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

inline bool case_key_is(const JsonValue& item, std::string_view want) {
    std::string id, name;
    const bool has_id = item.get_string("id", id);
    const bool has_name = item.get_string("name", name);
    return (has_id && id == want) || (has_name && name == want);
}

// Returns false and sets error on a bad file. named_differences counts applied patches.
// announce prints one line per applied override. A missing file succeeds with zero.
inline bool apply_case_overrides(JsonValue& cases, const fs::path& path, const std::string& suite,
                                 std::string& error, int& named_differences, bool announce = true) {
    named_differences = 0;
    if (!cases.is_array()) {
        error = "overrides: cases is not an array";
        return false;
    }
    std::error_code exists_ec;
    const bool present = fs::exists(path, exists_ec);
    if (exists_ec) {
        error = path.filename().string() + ": " + exists_ec.message();
        return false;
    }
    if (!present) return true;
    bool exists = false;
    const std::string text = overrides_read(path, &exists);
    if (!exists) {
        error = path.filename().string() + ": unreadable";
        return false;
    }
    JsonValue doc;
    if (!nexus::app::broker::parse_json(text, doc, error, true)) {
        error = path.filename().string() + ": " + error;
        return false;
    }
    std::string about;
    if (!doc.get_string("about", about) || about.empty() || about.find('\n') != std::string::npos) {
        error = path.filename().string() + ": about must be one non-empty line";
        return false;
    }
    const JsonValue* list = doc.find("overrides");
    if (list == nullptr || !list->is_array()) {
        error = path.filename().string() + ": overrides must be an array";
        return false;
    }
    for (std::size_t i = 0; i < list->array_val.size(); ++i) {
        const JsonValue& entry = list->array_val[i];
        const std::string nth = "entry " + std::to_string(i + 1);
        std::string case_name, reason;
        if (!entry.is_object() || !entry.get_string("case", case_name) || case_name.empty()) {
            error = path.filename().string() + ": " + nth + " has no case";
            return false;
        }
        if (!entry.get_string("reason", reason) || reason.empty()) {
            error = path.filename().string() + ": " + case_name + ": reason is empty";
            return false;
        }
        const JsonValue* patch = entry.find("patch");
        if (patch == nullptr || !patch->is_object()) {
            error = path.filename().string() + ": " + case_name + ": patch is not an object";
            return false;
        }
        int matches = 0;
        JsonValue* target = nullptr;
        for (JsonValue& item : cases.array_val) {
            if (!item.is_object() || !case_key_is(item, case_name)) continue;
            ++matches;
            target = &item;
        }
        if (matches == 0) {
            error = path.filename().string() + ": " + case_name + ": names no case";
            return false;
        }
        if (matches != 1) {
            error = path.filename().string() + ": " + case_name + ": matches more than one case";
            return false;
        }
        for (std::size_t j = 0; j < i; ++j) {
            std::string prev;
            list->array_val[j].get_string("case", prev);
            if (prev == case_name) {
                error = path.filename().string() + ": " + case_name + ": listed twice";
                return false;
            }
        }
        const JsonValue before = *target;
        merge_patch(*target, *patch);
        if (overrides_equal(*target, before)) {
            error = path.filename().string() + ": " + case_name + ": patched case equals the original";
            return false;
        }
        ++named_differences;
        if (announce) {
            std::printf("%s: named difference: %s: %s\n", suite.c_str(), case_name.c_str(), reason.c_str());
        }
    }
    return true;
}

}  // namespace nexus::v1_parity
