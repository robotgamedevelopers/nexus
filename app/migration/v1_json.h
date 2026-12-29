// Bounded, zero-UB RFC 8259 JSON parser, canonical encoder, and v1.0.38 JSON schema validators
// (accounts.json, ais.json, credentials.json, ui-layer.json, tab-layout.json, sprint.json).
#pragma once

#include "v1_types.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::migration {

inline constexpr std::size_t kMaxJsonBytes = 8u * 1024u * 1024u;
inline constexpr std::size_t kMaxJsonDepth = 32;

struct JsonValue {
    enum class Kind : std::uint8_t {
        Null = 0,
        Bool = 1,
        Int = 2,
        Double = 3,
        String = 4,
        Array = 5,
        Object = 6,
    };

    Kind kind = Kind::Null;
    bool b = false;
    std::int64_t i = 0;
    double d = 0.0;
    std::string s;
    std::vector<JsonValue> arr;
    std::vector<std::pair<std::string, JsonValue>> obj;

    const JsonValue* find(std::string_view key) const noexcept;
    bool is_object() const noexcept { return kind == Kind::Object; }
    bool is_array() const noexcept { return kind == Kind::Array; }
    bool is_string() const noexcept { return kind == Kind::String; }
    bool is_bool() const noexcept { return kind == Kind::Bool; }
    bool is_int() const noexcept { return kind == Kind::Int; }
};

[[nodiscard]] Status parse_json(std::string_view text, JsonValue& out, bool reject_duplicate_keys = false);
std::string encode_json_canonical(const JsonValue& v);

// v1's identifier rule, shared by account, instance, sprint stream and card IDs as well as AI names.
[[nodiscard]] bool is_v1_name(std::string_view name) noexcept;
// An AI name, which becomes a v2 directory (<state_dir>/work/<ai>, vault/<ai>/...): v1's identifier rule plus the AI
// name rule the bus, broker and wall spec share (app/common/ai_name.h). On refusal, *why says which rule.
[[nodiscard]] bool is_v1_ai_name(std::string_view name, std::string* why = nullptr);
[[nodiscard]] bool is_v1_provider(std::string_view provider) noexcept;
[[nodiscard]] bool is_v1_machine(std::string_view machine) noexcept;
[[nodiscard]] bool is_v1_abs_dir(std::string_view dir) noexcept;
[[nodiscard]] bool is_valid_utf8(std::string_view s) noexcept;

// The vault name a v1 account secret is imported under (accounts/<account>/<what>): ACCT_, the account, _, the file's
// name, each folded to upper-case letters, digits and '_', the whole cut at 120 bytes.
std::string canonical_vault_secret_name(std::string_view account, std::string_view what);
// Refuses, naming both, two v1 account secrets that canonical_vault_secret_name would import under one vault name
// (including case, '.', '-' and '_' folds across account or file names, and 120-byte truncation collisions).
[[nodiscard]] Status check_vault_secret_names_distinct(const std::vector<V1SecretFile>& secrets);

// Single authority choosing at most one designated AI recipient for a shared v1 account's one-time
// vendor login seed across the configured roster (`primary_accounts[j]` is each AI's primary account:
// `preferred` when non-empty, else `accounts.front()`). Returns the AI with `primary_accounts[j] == account`
// whose name matches `account` case-insensitively if any, else the first matching AI in roster order,
// else, given each AI's linked accounts, the first AI in roster order that lists it: every account's login goes to one
// AI, and to one home (drivers/rooms.h harness_home). "" when there is none (no winner = no seed).
[[nodiscard]] std::string designated_login_seed_recipient(
    std::string_view account,
    const std::vector<std::string>& ai_names,
    const std::vector<std::string>& primary_accounts,
    const std::vector<std::vector<std::string>>& linked_accounts = {});

[[nodiscard]] Status parse_v1_accounts_json(std::string_view text, V1Registry& reg);
[[nodiscard]] Status parse_v1_ais_json(std::string_view text, V1Registry& reg);
[[nodiscard]] Status validate_v1_registry(const V1Registry& reg, std::string_view home_dir);
[[nodiscard]] Status parse_v1_credentials_json(std::string_view text, std::string& canonical_out);
[[nodiscard]] Status parse_v1_ui_layer(std::string_view json_text, std::string_view history_jsonl,
                                       V1ClientHomeState& out);
[[nodiscard]] Status parse_v1_tab_layout_json(std::string_view text, V1ClientHomeState& out);
[[nodiscard]] Status parse_v1_sprint_bundle_json(std::string_view text, V1SprintState& out);

} // namespace nexus::app::migration
