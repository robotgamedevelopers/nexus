#include "check.h"

#include "json_value.h"
#include "re2_syntax.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <utility>

namespace nexus::schemacheck {
namespace {

std::string oneLine(std::string_view text) {
    std::string out;
    bool space = false;
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
            space = true;
            continue;
        }
        if (space && !out.empty()) out.push_back(' ');
        space = false;
        out.push_back(c);
    }
    return out;
}

std::string goQuote(std::string_view text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\x%02x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
    return out;
}

bool portable(std::string_view key) {
    static const char* kWords[] = {
        "additionalProperties", "description", "enum", "items", "maxItems", "maxLength", "maximum",
        "minItems", "minLength", "minimum", "pattern", "properties", "required", "type",
    };
    for (const char* word : kWords) {
        if (key == word) return true;
    }
    return false;
}

bool allowedKeyword(std::string_view source, std::string_view key) {
    if (portable(key)) return true;
    return source == "claude" && (key == "$schema" || key == "propertyNames");
}

bool toolNameOk(std::string_view name) {
    if (name.empty() || name.size() > 46) return false;
    const unsigned char head = static_cast<unsigned char>(name[0]);
    if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z') || head == '_')) return false;
    for (unsigned char c : name) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

std::string shown(const Json* value) {
    if (value == nullptr || value->kind == JsonKind::Null) return "<nil>";
    if (value->kind == JsonKind::String) return value->text;
    if (value->kind == JsonKind::Bool) return value->boolean ? "true" : "false";
    if (value->kind == JsonKind::Number) return value->text;
    if (value->kind == JsonKind::Array) return "array";
    return "object";
}

bool sameJson(const Json& a, const Json& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case JsonKind::Null: return true;
        case JsonKind::Bool: return a.boolean == b.boolean;
        case JsonKind::Number: return a.number == b.number;
        case JsonKind::String: return a.text == b.text;
        case JsonKind::Array:
            if (a.array.size() != b.array.size()) return false;
            for (std::size_t i = 0; i < a.array.size(); ++i) {
                if (!sameJson(a.array[i], b.array[i])) return false;
            }
            return true;
        case JsonKind::Object:
            if (a.object.size() != b.object.size()) return false;
            for (const auto& entry : a.object) {
                const Json* other = b.field(entry.first);
                if (other == nullptr || !sameJson(entry.second, *other)) return false;
            }
            return true;
    }
    return false;
}

bool integerValue(const Json& value, long& out) {
    if (value.kind != JsonKind::Number || !std::isfinite(value.number)) return false;
    if (std::floor(value.number) != value.number) return false;
    if (value.number < -2147483648.0 || value.number > 2147483647.0) return false;
    out = static_cast<long>(value.number);
    return true;
}

bool jsonTypeName(std::string_view name) {
    return name == "null" || name == "boolean" || name == "object" || name == "array" || name == "number" ||
           name == "string" || name == "integer";
}

enum class Meta { Absent, String, Bool, Number, NonNeg, Positive, Schema, Schemas, Strings, Any, Enum, Vocab, DepReq, Type, Map };

Meta metaKind(std::string_view key) {
    struct Row {
        const char* name;
        Meta kind;
    };
    static const Row kRows[] = {
        {"$anchor", Meta::String}, {"$comment", Meta::String}, {"$defs", Meta::Map},
        {"$dynamicAnchor", Meta::String}, {"$dynamicRef", Meta::String}, {"$id", Meta::String},
        {"$ref", Meta::String}, {"$schema", Meta::String}, {"$vocabulary", Meta::Vocab},
        {"additionalProperties", Meta::Schema}, {"allOf", Meta::Schemas}, {"anyOf", Meta::Schemas},
        {"const", Meta::Any}, {"contains", Meta::Schema}, {"contentEncoding", Meta::String},
        {"contentMediaType", Meta::String}, {"contentSchema", Meta::Schema}, {"default", Meta::Any},
        {"dependentRequired", Meta::DepReq}, {"dependentSchemas", Meta::Map}, {"deprecated", Meta::Bool},
        {"description", Meta::String}, {"else", Meta::Schema}, {"enum", Meta::Enum}, {"examples", Meta::Schemas},
        {"exclusiveMaximum", Meta::Number}, {"exclusiveMinimum", Meta::Number}, {"format", Meta::String},
        {"if", Meta::Schema}, {"items", Meta::Schema}, {"maxContains", Meta::NonNeg}, {"maxItems", Meta::NonNeg},
        {"maxLength", Meta::NonNeg}, {"maxProperties", Meta::NonNeg}, {"maximum", Meta::Number},
        {"minContains", Meta::NonNeg}, {"minItems", Meta::NonNeg}, {"minLength", Meta::NonNeg},
        {"minProperties", Meta::NonNeg}, {"minimum", Meta::Number}, {"multipleOf", Meta::Positive},
        {"not", Meta::Schema}, {"oneOf", Meta::Schemas}, {"pattern", Meta::String},
        {"patternProperties", Meta::Map}, {"prefixItems", Meta::Schemas}, {"properties", Meta::Map},
        {"propertyNames", Meta::Schema}, {"readOnly", Meta::Bool}, {"required", Meta::Strings},
        {"then", Meta::Schema}, {"title", Meta::String}, {"type", Meta::Type},
        {"unevaluatedItems", Meta::Schema}, {"unevaluatedProperties", Meta::Schema}, {"uniqueItems", Meta::Bool},
        {"writeOnly", Meta::Bool},
    };
    for (const Row& row : kRows) {
        if (key == row.name) return row.kind;
    }
    return Meta::Absent;
}

void metaCheck(const Json& schema, const std::string& path, std::vector<std::string>& errors);

bool metaSchema(const Json& value, const std::string& path, std::vector<std::string>& errors) {
    if (value.kind == JsonKind::Bool) return true;
    if (value.kind != JsonKind::Object) {
        errors.push_back(path + " is not a schema");
        return false;
    }
    metaCheck(value, path, errors);
    return true;
}

void metaCheck(const Json& schema, const std::string& path, std::vector<std::string>& errors) {
    std::vector<std::string> keys;
    keys.reserve(schema.object.size());
    for (const auto& entry : schema.object) keys.push_back(entry.first);
    std::sort(keys.begin(), keys.end());
    for (const std::string& key : keys) {
        const Json& value = *schema.field(key);
        const std::string at = path + "/" + key;
        const Meta kind = metaKind(key);
        if (kind == Meta::Absent) {
            errors.push_back(at + ": keyword is not in the JSON Schema 2020-12 vocabularies");
            continue;
        }
        if (kind == Meta::Any) continue;
        if (kind == Meta::String && value.kind != JsonKind::String) {
            errors.push_back(at + " must be a string");
            continue;
        }
        if (kind == Meta::Bool && value.kind != JsonKind::Bool) {
            errors.push_back(at + " must be a boolean");
            continue;
        }
        if (kind == Meta::Number || kind == Meta::Positive) {
            if (value.kind != JsonKind::Number) {
                errors.push_back(at + " must be a number");
                continue;
            }
            if (kind == Meta::Positive && !(value.number > 0)) errors.push_back(at + " must be greater than 0");
            continue;
        }
        if (kind == Meta::NonNeg) {
            long n = 0;
            if (!integerValue(value, n) || n < 0) errors.push_back(at + " must be a non-negative integer");
            continue;
        }
        if (kind == Meta::Schema) {
            metaSchema(value, at, errors);
            continue;
        }
        if (kind == Meta::Schemas) {
            // examples is typed as Schemas by mistake? handled below if key == examples
        }
        if (key == "examples") {
            if (value.kind != JsonKind::Array) errors.push_back(at + " must be an array");
            continue;
        }
        if (kind == Meta::Schemas) {
            if (value.kind != JsonKind::Array || value.array.empty()) {
                errors.push_back(at + " must be a non-empty array of schemas");
                continue;
            }
            for (std::size_t i = 0; i < value.array.size(); ++i) {
                metaSchema(value.array[i], at + "/" + std::to_string(i), errors);
            }
            continue;
        }
        if (kind == Meta::Strings || kind == Meta::Enum) {
            if (value.kind != JsonKind::Array || (kind == Meta::Enum && value.array.empty())) {
                errors.push_back(at + (kind == Meta::Enum ? " must be a non-empty array" : " must be an array of strings"));
                continue;
            }
            std::set<std::string> seen;
            for (std::size_t i = 0; i < value.array.size(); ++i) {
                if (kind == Meta::Strings) {
                    if (value.array[i].kind != JsonKind::String) {
                        errors.push_back(at + " must be an array of strings");
                        break;
                    }
                    if (!seen.insert(value.array[i].text).second) errors.push_back(at + " has a duplicate");
                } else {
                    for (std::size_t j = 0; j < i; ++j) {
                        if (sameJson(value.array[i], value.array[j])) {
                            errors.push_back(at + " has a duplicate");
                            break;
                        }
                    }
                }
            }
            continue;
        }
        if (kind == Meta::Map) {
            if (value.kind != JsonKind::Object) {
                errors.push_back(at + " must be an object of schemas");
                continue;
            }
            std::vector<std::string> names;
            for (const auto& entry : value.object) names.push_back(entry.first);
            std::sort(names.begin(), names.end());
            for (const std::string& name : names) metaSchema(*value.field(name), at + "/" + name, errors);
            continue;
        }
        if (kind == Meta::Vocab) {
            if (value.kind != JsonKind::Object) {
                errors.push_back(at + " must be an object of booleans");
                continue;
            }
            for (const auto& entry : value.object) {
                if (entry.second.kind != JsonKind::Bool) errors.push_back(at + " values must be booleans");
            }
            continue;
        }
        if (kind == Meta::DepReq) {
            if (value.kind != JsonKind::Object) {
                errors.push_back(at + " must be an object");
                continue;
            }
            for (const auto& entry : value.object) {
                if (entry.second.kind != JsonKind::Array) {
                    errors.push_back(at + "/" + entry.first + " must be an array of strings");
                    continue;
                }
                std::set<std::string> seen;
                for (const Json& item : entry.second.array) {
                    if (item.kind != JsonKind::String || !seen.insert(item.text).second) {
                        errors.push_back(at + "/" + entry.first + " must be unique strings");
                        break;
                    }
                }
            }
            continue;
        }
        if (kind == Meta::Type) {
            if (value.kind == JsonKind::String) {
                if (!jsonTypeName(value.text)) errors.push_back(at + " is not a JSON Schema type");
            } else if (value.kind == JsonKind::Array && !value.array.empty()) {
                std::set<std::string> seen;
                for (const Json& item : value.array) {
                    if (item.kind != JsonKind::String || !jsonTypeName(item.text) || !seen.insert(item.text).second) {
                        errors.push_back(at + " must be unique JSON Schema types");
                        break;
                    }
                }
            } else {
                errors.push_back(at + " must be a type name or an array of type names");
            }
        }
    }
}

std::string metaschemaProblem(const Json& schema) {
    std::vector<std::string> errors;
    metaCheck(schema, "", errors);
    if (errors.empty()) return {};
    std::string joined;
    for (const std::string& error : errors) {
        if (!joined.empty()) joined += "; ";
        joined += error;
    }
    return "not valid against the JSON Schema 2020-12 metaschema: " + oneLine(joined);
}

enum class Sdk { Unknown, Str, Bool, Num, Int, Schema, Items, List, Map, Strs, Any, Enum, Examples, Vocab, DepReq, Deps };

Sdk sdkKind(std::string_view key) {
    struct Row {
        const char* name;
        Sdk kind;
    };
    static const Row kRows[] = {
        {"$anchor", Sdk::Str}, {"$comment", Sdk::Str}, {"$defs", Sdk::Map}, {"$dynamicAnchor", Sdk::Str},
        {"$dynamicRef", Sdk::Str}, {"$id", Sdk::Str}, {"$ref", Sdk::Str}, {"$schema", Sdk::Str},
        {"$vocabulary", Sdk::Vocab}, {"additionalItems", Sdk::Schema}, {"additionalProperties", Sdk::Schema},
        {"allOf", Sdk::List}, {"anyOf", Sdk::List}, {"const", Sdk::Any}, {"contains", Sdk::Schema},
        {"contentEncoding", Sdk::Str}, {"contentMediaType", Sdk::Str}, {"contentSchema", Sdk::Schema},
        {"default", Sdk::Any}, {"definitions", Sdk::Map}, {"dependencies", Sdk::Deps},
        {"dependentRequired", Sdk::DepReq}, {"dependentSchemas", Sdk::Map}, {"deprecated", Sdk::Bool},
        {"description", Sdk::Str}, {"else", Sdk::Schema}, {"enum", Sdk::Enum}, {"examples", Sdk::Examples},
        {"exclusiveMaximum", Sdk::Num}, {"exclusiveMinimum", Sdk::Num}, {"format", Sdk::Str}, {"if", Sdk::Schema},
        {"items", Sdk::Items}, {"maxContains", Sdk::Int}, {"maxItems", Sdk::Int}, {"maxLength", Sdk::Int},
        {"maxProperties", Sdk::Int}, {"maximum", Sdk::Num}, {"minContains", Sdk::Int}, {"minItems", Sdk::Int},
        {"minLength", Sdk::Int}, {"minProperties", Sdk::Int}, {"minimum", Sdk::Num}, {"multipleOf", Sdk::Num},
        {"not", Sdk::Schema}, {"oneOf", Sdk::List}, {"pattern", Sdk::Str}, {"patternProperties", Sdk::Map},
        {"prefixItems", Sdk::List}, {"properties", Sdk::Map}, {"propertyNames", Sdk::Schema}, {"readOnly", Sdk::Bool},
        {"required", Sdk::Strs}, {"then", Sdk::Schema}, {"title", Sdk::Str}, {"type", Sdk::Items},
        {"unevaluatedItems", Sdk::Schema}, {"unevaluatedProperties", Sdk::Schema}, {"uniqueItems", Sdk::Bool},
        {"writeOnly", Sdk::Bool},
    };
    // type is string or array of strings, not items. Handled as Items only for the union shape; checked below.
    for (const Row& row : kRows) {
        if (key == row.name) return row.kind;
    }
    return Sdk::Unknown;
}

std::string sdkRead(const Json& schema);

std::string readSchema(const Json& value) {
    if (value.kind == JsonKind::Bool || value.kind == JsonKind::Object) return sdkRead(value);
    return "not a schema";
}

std::string sdkRead(const Json& schema) {
    if (schema.kind == JsonKind::Bool) return {};
    if (schema.kind != JsonKind::Object) return "schema is not an object or a boolean";
    for (const auto& entry : schema.object) {
        const Sdk kind = sdkKind(entry.first);
        const Json& value = entry.second;
        std::string error;
        switch (kind) {
            case Sdk::Unknown:
            case Sdk::Any: break;
            case Sdk::Str:
                if (value.kind != JsonKind::String) error = "not a string";
                break;
            case Sdk::Bool:
                if (value.kind != JsonKind::Bool) error = "not a boolean";
                break;
            case Sdk::Num:
                if (value.kind != JsonKind::Number) error = "not a number";
                break;
            case Sdk::Int: {
                long n = 0;
                if (!integerValue(value, n)) error = "not an integer value";
                break;
            }
            case Sdk::Schema: error = readSchema(value); break;
            case Sdk::Items:
                if (entry.first == "type") {
                    if (value.kind == JsonKind::String) break;
                    if (value.kind != JsonKind::Array) {
                        error = "invalid value for type";
                        break;
                    }
                    for (const Json& item : value.array) {
                        if (item.kind != JsonKind::String) error = "type array is not strings";
                    }
                    break;
                }
                if (value.kind == JsonKind::Array) {
                    for (const Json& item : value.array) {
                        const std::string nested = readSchema(item);
                        if (!nested.empty()) error = nested;
                    }
                } else {
                    error = readSchema(value);
                }
                break;
            case Sdk::List:
                if (value.kind != JsonKind::Array) {
                    error = "not an array of schemas";
                    break;
                }
                for (const Json& item : value.array) {
                    const std::string nested = readSchema(item);
                    if (!nested.empty()) error = nested;
                }
                break;
            case Sdk::Map:
                if (value.kind != JsonKind::Object) {
                    error = "not an object of schemas";
                    break;
                }
                for (const auto& child : value.object) {
                    const std::string nested = readSchema(child.second);
                    if (!nested.empty()) error = nested;
                }
                break;
            case Sdk::Strs:
                if (value.kind != JsonKind::Array) {
                    error = "not an array of strings";
                    break;
                }
                for (const Json& item : value.array) {
                    if (item.kind != JsonKind::String) error = "not an array of strings";
                }
                break;
            case Sdk::Enum:
                if (value.kind != JsonKind::Array) error = "not an array";
                break;
            case Sdk::Examples:
                if (value.kind != JsonKind::Array) error = "not an array";
                break;
            case Sdk::Vocab:
                if (value.kind != JsonKind::Object) {
                    error = "not an object";
                    break;
                }
                for (const auto& child : value.object) {
                    if (child.second.kind != JsonKind::Bool) error = "not a boolean";
                }
                break;
            case Sdk::DepReq:
                if (value.kind != JsonKind::Object) {
                    error = "not an object";
                    break;
                }
                for (const auto& child : value.object) {
                    if (child.second.kind != JsonKind::Array) {
                        error = "not an array of strings";
                        break;
                    }
                    for (const Json& item : child.second.array) {
                        if (item.kind != JsonKind::String) error = "not an array of strings";
                    }
                }
                break;
            case Sdk::Deps:
                if (value.kind != JsonKind::Object) {
                    error = "not an object";
                    break;
                }
                for (const auto& child : value.object) {
                    if (child.second.kind == JsonKind::Array) {
                        for (const Json& item : child.second.array) {
                            if (item.kind != JsonKind::String) error = "not an array of strings";
                        }
                    } else {
                        const std::string nested = readSchema(child.second);
                        if (!nested.empty()) error = nested;
                    }
                }
                break;
        }
        if (!error.empty()) return entry.first + ": " + error;
    }
    return {};
}

std::string unescapePointer(std::string_view token) {
    std::string out;
    for (std::size_t i = 0; i < token.size(); ++i) {
        if (token[i] == '~' && i + 1 < token.size() && (token[i + 1] == '0' || token[i + 1] == '1')) {
            out.push_back(token[i + 1] == '0' ? '~' : '/');
            ++i;
        } else {
            out.push_back(token[i]);
        }
    }
    return out;
}

const Json* pointer(const Json& root, std::string_view ref, std::string& error) {
    if (ref.empty() || ref[0] != '#') {
        error = "cannot resolve a remote $ref";
        return nullptr;
    }
    if (ref == "#") return &root;
    if (ref.size() < 2 || ref[1] != '/') {
        error = "cannot resolve $ref";
        return nullptr;
    }
    const Json* current = &root;
    std::size_t i = 2;
    while (i <= ref.size()) {
        const std::size_t slash = ref.find('/', i);
        const std::size_t end = slash == std::string_view::npos ? ref.size() : slash;
        const std::string token = unescapePointer(ref.substr(i, end - i));
        if (current->kind == JsonKind::Object) {
            current = current->field(token);
            if (current == nullptr) {
                error = "unresolved $ref";
                return nullptr;
            }
        } else if (current->kind == JsonKind::Array) {
            if (token.empty() || !std::all_of(token.begin(), token.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                error = "unresolved $ref";
                return nullptr;
            }
            std::size_t index = 0;
            for (char c : token) index = index * 10 + static_cast<std::size_t>(c - '0');
            if (index >= current->array.size()) {
                error = "unresolved $ref";
                return nullptr;
            }
            current = &current->array[index];
        } else {
            error = "unresolved $ref";
            return nullptr;
        }
        if (slash == std::string_view::npos) break;
        i = slash + 1;
    }
    return current;
}

void resolveNode(const Json& root, const Json& schema, std::vector<std::string>& errors) {
    if (schema.kind == JsonKind::Bool) return;
    if (schema.kind != JsonKind::Object) return;
    if (schema.field("$defs") != nullptr && schema.field("definitions") != nullptr) {
        errors.push_back("both $defs and definitions are set");
    }
    if (const Json* vocab = schema.field("$vocabulary")) {
        const Json* declared = schema.field("$schema");
        if (vocab->kind == JsonKind::Object &&
            (declared == nullptr || declared->kind != JsonKind::String ||
             declared->text != "https://json-schema.org/draft/2020-12/schema")) {
            errors.push_back("cannot validate a schema with $vocabulary");
        }
    }
    if (const Json* pattern = schema.field("pattern"); pattern != nullptr && pattern->kind == JsonKind::String) {
        const std::string why = re2Refusal(pattern->text);
        if (!why.empty()) errors.push_back("pattern: " + why);
    }
    if (const Json* patterns = schema.field("patternProperties"); patterns != nullptr && patterns->kind == JsonKind::Object) {
        for (const auto& entry : patterns->object) {
            const std::string why = re2Refusal(entry.first);
            if (!why.empty()) errors.push_back("patternProperties: " + why);
        }
    }
    auto refOf = [&](const char* key) {
        const Json* ref = schema.field(key);
        if (ref == nullptr || ref->kind != JsonKind::String) return;
        std::string error;
        if (pointer(root, ref->text, error) == nullptr) errors.push_back(std::string(key) + ": " + error);
    };
    refOf("$ref");
    refOf("$dynamicRef");
    for (const auto& entry : schema.object) {
        const Sdk kind = sdkKind(entry.first);
        const Json& value = entry.second;
        if (kind == Sdk::Schema) resolveNode(root, value, errors);
        else if (kind == Sdk::Items && entry.first != "type") {
            if (value.kind == JsonKind::Array) {
                for (const Json& item : value.array) resolveNode(root, item, errors);
            } else {
                resolveNode(root, value, errors);
            }
        } else if (kind == Sdk::List) {
            if (value.kind == JsonKind::Array) {
                for (const Json& item : value.array) resolveNode(root, item, errors);
            }
        } else if (kind == Sdk::Map) {
            if (value.kind == JsonKind::Object) {
                for (const auto& child : value.object) resolveNode(root, child.second, errors);
            }
        } else if (kind == Sdk::Deps && value.kind == JsonKind::Object) {
            for (const auto& child : value.object) {
                if (child.second.kind != JsonKind::Array) resolveNode(root, child.second, errors);
            }
        }
    }
}

std::string sdkResolve(const Json& schema) {
    std::vector<std::string> errors;
    resolveNode(schema, schema, errors);
    if (errors.empty()) return {};
    std::string joined;
    for (const std::string& error : errors) {
        if (!joined.empty()) joined += "; ";
        joined += error;
    }
    return joined;
}

bool inList(const char* const* words, std::string_view key) {
    for (std::size_t i = 0; words[i] != nullptr; ++i) {
        if (key == words[i]) return true;
    }
    return false;
}

void walk(const Json& schema, const std::string& path, std::string_view source, std::vector<std::string>& problems) {
    if (schema.kind != JsonKind::Object) return;
    std::vector<std::string> keys;
    for (const auto& entry : schema.object) keys.push_back(entry.first);
    std::sort(keys.begin(), keys.end());
    for (const std::string& key : keys) {
        if (!allowedKeyword(source, key)) {
            problems.push_back(path + "/" + key + ": keyword " + goQuote(key) +
                               " is outside the subset every harness shown it accepts (tools/schemacheck/check.cpp portable)");
        }
    }
    if (const Json* pattern = schema.field("pattern"); pattern != nullptr && pattern->kind == JsonKind::String) {
        const std::string why = re2Refusal(pattern->text);
        if (!why.empty()) {
            problems.push_back(path + "/pattern " + goQuote(pattern->text) + ": Go's regexp (RE2) refuses it: " + oneLine(why));
        }
    }
    if (const Json* patterns = schema.field("patternProperties");
        patterns != nullptr && patterns->kind == JsonKind::Object) {
        std::vector<std::string> names;
        for (const auto& entry : patterns->object) names.push_back(entry.first);
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            const std::string why = re2Refusal(name);
            if (!why.empty()) {
                problems.push_back(path + "/patternProperties " + goQuote(name) +
                                   ": Go's regexp (RE2) refuses it: " + oneLine(why));
            }
        }
    }
    if (const Json* required = schema.field("required"); required != nullptr && required->kind == JsonKind::Array) {
        const Json* properties = schema.field("properties");
        for (const Json& item : required->array) {
            const std::string name = item.kind == JsonKind::String ? item.text : "";
            const bool found = properties != nullptr && properties->kind == JsonKind::Object && properties->field(name) != nullptr;
            if (!found) problems.push_back(path + "/required: " + goQuote(name) + " is not among its properties");
        }
    }
    static const char* kValued[] = {"additionalItems", "additionalProperties", "contains", "contentSchema", "else",
                                    "if", "items", "not", "propertyNames", "then", "unevaluatedItems",
                                    "unevaluatedProperties", nullptr};
    static const char* kLists[] = {"allOf", "anyOf", "oneOf", "prefixItems", nullptr};
    static const char* kMaps[] = {"$defs", "definitions", "dependentSchemas", "patternProperties", "properties", nullptr};
    for (const std::string& key : keys) {
        const Json& value = *schema.field(key);
        if (inList(kValued, key)) {
            if (value.kind == JsonKind::Object) walk(value, path + "/" + key, source, problems);
            else if (key == "items" && value.kind == JsonKind::Array) {
                for (std::size_t i = 0; i < value.array.size(); ++i) {
                    if (value.array[i].kind == JsonKind::Object) {
                        walk(value.array[i], path + "/items/" + std::to_string(i), source, problems);
                    }
                }
            }
        } else if (inList(kLists, key) && value.kind == JsonKind::Array) {
            for (std::size_t i = 0; i < value.array.size(); ++i) {
                if (value.array[i].kind == JsonKind::Object) {
                    walk(value.array[i], path + "/" + key + "/" + std::to_string(i), source, problems);
                }
            }
        } else if (inList(kMaps, key) && value.kind == JsonKind::Object) {
            std::vector<std::string> names;
            for (const auto& entry : value.object) names.push_back(entry.first);
            std::sort(names.begin(), names.end());
            for (const std::string& name : names) {
                const Json& child = *value.field(name);
                if (child.kind == JsonKind::Object) walk(child, path + "/" + key + "/" + name, source, problems);
            }
        }
    }
}

std::string readFile(const std::string& path, std::string& error) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        error = "open " + path + ": no such file or directory";
        return {};
    }
    std::string data;
    char buf[4096];
    while (true) {
        const std::size_t n = std::fread(buf, 1, sizeof buf, file);
        data.append(buf, n);
        if (n < sizeof buf) break;
    }
    if (std::ferror(file)) {
        std::fclose(file);
        error = "open " + path + ": read error";
        return {};
    }
    std::fclose(file);
    return data;
}

}  // namespace

Dump readDump(std::string_view data) {
    Dump dump;
    Json root;
    std::string error;
    if (!parseJson(data, root, error)) {
        dump.error = "not a dump of tools: " + error;
        return dump;
    }
    if (root.kind != JsonKind::Object) {
        dump.error = "not a dump of tools: expected an object";
        return dump;
    }
    const Json* tools = root.field("tools");
    if (tools == nullptr || tools->kind == JsonKind::Null || (tools->kind == JsonKind::Array && tools->array.empty())) {
        dump.error = "lists no tool: the dump is empty, so nothing would be checked";
        return dump;
    }
    if (tools->kind != JsonKind::Array) {
        dump.error = "not a dump of tools: tools is not an array";
        return dump;
    }
    for (std::size_t i = 0; i < tools->array.size(); ++i) {
        const Json& tool = tools->array[i];
        if (tool.kind != JsonKind::Object) {
            dump.error = "tool " + std::to_string(i) + " has no source, name or inputSchema";
            return dump;
        }
        const Json* source = tool.field("source");
        const Json* name = tool.field("name");
        const Json* schema = tool.field("inputSchema");
        const Json* listing = tool.field("listing");
        if (source == nullptr || source->kind != JsonKind::String || source->text.empty() || name == nullptr ||
            name->kind != JsonKind::String || name->text.empty() || schema == nullptr || schema->raw.empty()) {
            dump.error = "tool " + std::to_string(i) + " has no source, name or inputSchema";
            return dump;
        }
        if (listing != nullptr && listing->kind != JsonKind::String && listing->kind != JsonKind::Null) {
            dump.error = "tool " + std::to_string(i) + " has no source, name or inputSchema";
            return dump;
        }
        Tool out;
        out.source = source->text;
        out.name = name->text;
        out.listing = listing != nullptr && listing->kind == JsonKind::String ? listing->text : "";
        out.input_schema = schema->raw;
        dump.tools.push_back(std::move(out));
    }
    return dump;
}

std::vector<std::string> checkSchema(std::string_view source, std::string_view raw) {
    Json root;
    std::string error;
    if (!parseJson(raw, root, error)) return {"inputSchema is not JSON: " + error};
    if (root.kind != JsonKind::Object) return {"inputSchema is not an object"};
    std::vector<std::string> problems;
    const Json* type = root.field("type");
    if (type == nullptr || type->kind != JsonKind::String || type->text != "object") {
        problems.push_back("inputSchema's type is " + shown(type) +
                           ", not \"object\": every harness takes a tool's arguments as an object");
    }
    const std::string meta = metaschemaProblem(root);
    if (!meta.empty()) problems.push_back(meta);
    const std::string read = sdkRead(root);
    if (!read.empty()) {
        problems.push_back("the Go MCP SDK's schema package does not read it: " + oneLine(read));
    } else {
        const std::string resolved = sdkResolve(root);
        if (!resolved.empty()) {
            problems.push_back("the Go MCP SDK's schema package does not resolve it: " + oneLine(resolved));
        }
    }
    walk(root, "", source, problems);
    return problems;
}

std::vector<std::string> checkTools(const std::vector<Tool>& tools) {
    std::vector<std::string> problems;
    std::set<std::string> seen;
    for (const Tool& tool : tools) {
        const std::string at = tool.source + " " + tool.name;
        auto say = [&](const std::string& message) { problems.push_back(at + ": " + message); };
        if (tool.source != "rpc" && tool.source != "claude") {
            say("source " + goQuote(tool.source) +
                " is not one the check knows (rpc, claude): say which harnesses are shown it");
            continue;
        }
        if (!toolNameOk(tool.name)) {
            say("name " + goQuote(tool.name) + " is not 1 to 46 letters, digits, _ or -, starting with a letter or _");
        }
        const std::string key = tool.source + std::string(1, '\0') + tool.listing + std::string(1, '\0') + tool.name;
        if (!seen.insert(key).second) {
            say("listed twice in listing " + goQuote(tool.listing) +
                ": a harness refuses a toolbox with two tools of one name");
        }
        for (const std::string& problem : checkSchema(tool.source, tool.input_schema)) say(problem);
    }
    return problems;
}

int run(const std::vector<std::string>& args, std::string& stdout_text, std::string& stderr_text) {
    if (args.empty()) {
        stderr_text +=
            "usage: schemacheck FILE... (dumps of tool schemas: drivers/rpc/tool_schemas.py dump, drivers/claude/test/dump-tools.ts)\n";
        return 2;
    }
    std::vector<Tool> tools;
    for (const std::string& path : args) {
        std::string error;
        const std::string data = readFile(path, error);
        if (!error.empty()) {
            stderr_text += "schemacheck: " + error + "\n";
            return 2;
        }
        const Dump dump = readDump(data);
        if (!dump.error.empty()) {
            stderr_text += "schemacheck: " + path + ": " + dump.error + "\n";
            return 2;
        }
        tools.insert(tools.end(), dump.tools.begin(), dump.tools.end());
    }
    const std::vector<std::string> problems = checkTools(tools);
    for (const std::string& problem : problems) stderr_text += problem + "\n";
    if (!problems.empty()) {
        stderr_text += "schemacheck: " + std::to_string(problems.size()) + " problems in " + std::to_string(tools.size()) +
                       " tools; a harness shown such a schema can refuse the AI's whole toolbox\n";
        return 1;
    }
    stdout_text += "schemacheck: " + std::to_string(tools.size()) + " tools, every schema accepted\n";
    return 0;
}

}  // namespace nexus::schemacheck
