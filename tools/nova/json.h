#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::nova {

struct JsonValue {
    enum class Kind { Null, Bool, Number, String, Array, Object };

    Kind kind = Kind::Null;
    bool boolean = false;
    std::string text;  // decoded string contents or raw number token
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    const JsonValue* find(std::string_view key) const;
    bool asInt(int& out) const;
};

bool parseJson(std::string_view in, JsonValue& out, std::string& error);
std::string encodeJsonString(std::string_view s);
std::string encodeJsonStringArray(const std::vector<std::string>& items);

}  // namespace nexus::nova
