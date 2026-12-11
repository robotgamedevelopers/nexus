// A JSON value, with the original text of that value kept so a schema can be re-checked as it was written.
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::schemacheck {

enum class JsonKind { Null, Bool, Number, String, Array, Object };

struct Json {
    JsonKind kind = JsonKind::Null;
    bool boolean = false;
    double number = 0;
    std::string text;  // string contents, or the number literal
    std::string raw;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;

    const Json* field(std::string_view key) const;
};

// Parses one JSON value. On failure returns false and sets error; nothing is fetched.
bool parseJson(std::string_view in, Json& out, std::string& error);

}  // namespace nexus::schemacheck
