// A JSON value, with the original text of that value kept so a schema can be re-checked as it was written.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nexus::schemacheck {

enum class JsonKind { Null, Bool, Number, String, Array, Object };

struct JsonMember;

struct Json {
    JsonKind kind = JsonKind::Null;
    bool boolean = false;
    bool number_overflow = false;
    double number = 0;
    std::string text;  // string contents, or the number literal
    std::string raw;
    std::vector<Json> array;
    std::vector<JsonMember> object;

    Json();
    ~Json();
    Json(const Json&);
    Json(Json&&) noexcept;
    Json& operator=(const Json&);
    Json& operator=(Json&&) noexcept;

    const Json* field(std::string_view key) const;
};

struct JsonMember {
    std::string first;
    Json second;
};

// Parses one JSON value. On failure returns false and sets error; nothing is fetched.
bool parseJson(std::string_view in, Json& out, std::string& error);

}  // namespace nexus::schemacheck
