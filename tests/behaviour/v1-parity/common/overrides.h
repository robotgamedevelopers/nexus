#pragma once

// One loader for every v1-parity suite. The file is overrides.json beside that suite's case file.
// Missing file: no overrides. Shape:
//   {"about":"<one line>","overrides":[{"case":"<the case id or name>","reason":"<one sentence>","patch":{...}}]}
// patch is a JSON merge patch (RFC 7396) on that case object. A null member deletes the key.
// A patch may not contain "steps": a merge patch replaces an array whole, so the override would
// keep a private copy of every step and silently put old answers back when the record changes.
// Name those answers instead:
//   "answers":[{"index":3,"expect":{...}}] or {"id":"<step id>","isError":false,"text":"..."}
// index is the 0-based steps index. id matches a step's id. An answer may set expect, or isError
// and text, and nothing else on the step. A replacement expect must already be on the step and keep
// that object's keys. isError or text is refused when the recorded answer lives inside expect.
// Exit-2 failures, each message naming the entry: no such case, an empty reason, a patch and
// answers together, a patch that replaces steps, an answer that changes nothing or names a step
// twice, a repeated case, or a result equal to the original case.
// Each applied override is printed as "<suite>: named difference: <case>: <reason>".
// The suite prints the summary "<suite>: N cases, D named differences, F failed" itself.

#include "app/broker/json.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <string_view>
#include <utility>
#include <vector>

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

// Top-level key set. A nested object's own keys belong to the value, not this set.
inline bool overrides_same_keys(const JsonValue& recorded, const JsonValue& replacement) {
    if (!recorded.is_object() || !replacement.is_object()) return false;
    for (const auto& kv : recorded.object_val) {
        if (replacement.find(kv.first) == nullptr) return false;
    }
    for (const auto& kv : replacement.object_val) {
        if (recorded.find(kv.first) == nullptr) return false;
    }
    return true;
}

// Replace one step's answer. expect replaces that object only when the step already has an
// expect object and the replacement has the same keys. isError and text are set on the step,
// and refused when that answer lives inside expect. Anything else on the answer is refused:
// the record's arguments stay the record's.
inline bool apply_step_answers(JsonValue& target, const JsonValue& answers, const std::string& case_name,
                               std::string& error) {
    if (!answers.is_array() || answers.array_val.empty()) {
        error = case_name + ": answers must be a non-empty array";
        return false;
    }
    JsonValue* steps = target.mutable_find("steps");
    if (steps == nullptr || !steps->is_array()) {
        error = case_name + ": the case has no steps";
        return false;
    }
    std::vector<bool> seen(steps->array_val.size(), false);
    for (std::size_t a = 0; a < answers.array_val.size(); ++a) {
        const JsonValue& ans = answers.array_val[a];
        const std::string where = case_name + " answer " + std::to_string(a + 1);
        if (!ans.is_object()) {
            error = where + ": is not an object";
            return false;
        }
        for (const auto& kv : ans.object_val) {
            const std::string& key = kv.first;
            if (key != "index" && key != "id" && key != "expect" && key != "isError" && key != "text") {
                error = where + ": a change outside the step's answer: " + key;
                return false;
            }
        }
        const bool has_index = ans.find("index") != nullptr;
        const bool has_id = ans.find("id") != nullptr;
        if (has_index == has_id) {
            error = where + ": name the step by index or id";
            return false;
        }
        const bool has_expect = ans.find("expect") != nullptr;
        const bool has_flag = ans.find("isError") != nullptr;
        const bool has_text = ans.find("text") != nullptr;
        if (has_expect && (has_flag || has_text)) {
            error = where + ": expect is the whole answer, so isError and text stay out of it";
            return false;
        }
        if (!has_expect && !has_flag && !has_text) {
            error = where + ": names no expect, isError, or text";
            return false;
        }
        std::size_t idx = 0;
        if (has_index) {
            std::int64_t n = -1;
            if (!ans.get_int("index", n) || n < 0 || static_cast<std::size_t>(n) >= steps->array_val.size()) {
                error = where + ": index is outside steps";
                return false;
            }
            idx = static_cast<std::size_t>(n);
        } else {
            std::string want;
            if (!ans.get_string("id", want) || want.empty()) {
                error = where + ": id is empty";
                return false;
            }
            int found = 0;
            for (std::size_t s = 0; s < steps->array_val.size(); ++s) {
                std::string id;
                if (steps->array_val[s].is_object() && steps->array_val[s].get_string("id", id) && id == want) {
                    idx = s;
                    ++found;
                }
            }
            if (found != 1) {
                error = where + ": id " + want + (found == 0 ? " names no step" : " matches more than one step");
                return false;
            }
        }
        if (seen[idx]) {
            error = where + ": step " + std::to_string(idx) + " is named twice";
            return false;
        }
        seen[idx] = true;
        JsonValue& step = steps->array_val[idx];
        if (!step.is_object()) {
            error = case_name + ": step " + std::to_string(idx) + " is not an object";
            return false;
        }
        const std::string step_where = case_name + ": step " + std::to_string(idx);
        const JsonValue* recorded_expect = step.find("expect");
        const bool answer_in_expect = recorded_expect != nullptr && recorded_expect->is_object();
        if ((has_flag || has_text) && answer_in_expect) {
            error = step_where + ": the answer lives inside expect";
            return false;
        }
        if (has_expect) {
            const JsonValue* exp = ans.find("expect");
            if (!exp->is_object()) {
                error = step_where + ": expect is not an object";
                return false;
            }
            if (!answer_in_expect) {
                error = step_where + ": the step has no expect";
                return false;
            }
            if (!overrides_same_keys(*recorded_expect, *exp)) {
                error = step_where + ": expect must have the same keys as the recorded one";
                return false;
            }
            if (overrides_equal(*recorded_expect, *exp)) {
                error = step_where + ": expect equals the record";
                return false;
            }
            step.set("expect", *exp);
        }
        if (has_flag) {
            bool flag = false;
            if (!ans.get_bool("isError", flag)) {
                error = step_where + ": isError is not a bool";
                return false;
            }
            bool old_flag = false;
            const bool had = step.get_bool("isError", old_flag);
            if (had && old_flag == flag) {
                error = step_where + ": isError equals the record";
                return false;
            }
            step.set("isError", JsonValue::make_bool(flag));
        }
        if (has_text) {
            std::string text;
            if (!ans.get_string("text", text)) {
                error = step_where + ": text is not a string";
                return false;
            }
            std::string old_text;
            if (step.get_string("text", old_text) && old_text == text) {
                error = step_where + ": text equals the record";
                return false;
            }
            step.set("text", JsonValue::make_string(text));
        }
    }
    return true;
}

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
        const bool has_patch = entry.find("patch") != nullptr;
        const bool has_answers = entry.find("answers") != nullptr;
        if (has_patch && has_answers) {
            error = path.filename().string() + ": " + case_name + ": has a patch and answers";
            return false;
        }
        if (!has_patch && !has_answers) {
            error = path.filename().string() + ": " + case_name + ": needs a patch or answers";
            return false;
        }
        const JsonValue* patch = entry.find("patch");
        if (has_patch && (patch == nullptr || !patch->is_object())) {
            error = path.filename().string() + ": " + case_name + ": patch is not an object";
            return false;
        }
        if (has_patch && patch->find("steps") != nullptr) {
            error = path.filename().string() + ": " + case_name +
                    ": a patch may not replace steps; name that step's answer by index or id";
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
        if (has_patch) {
            merge_patch(*target, *patch);
        } else if (!apply_step_answers(*target, *entry.find("answers"), case_name, error)) {
            error = path.filename().string() + ": " + error;
            return false;
        }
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
