#include "v1_json.h"
#include "wall/nexus_dirs.h"

#include "common/ai_name.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>

namespace nexus::app::migration {

const char* status_code_name(StatusCode code) noexcept {
    switch (code) {
        case StatusCode::Ok: return "ok";
        case StatusCode::Busy: return "busy";
        case StatusCode::Corrupt: return "corrupt";
        case StatusCode::Refused: return "refused";
        case StatusCode::IoError: return "io_error";
        case StatusCode::HealthFailed: return "health_failed";
        case StatusCode::ConcurrentV1Mutation: return "concurrent_v1_mutation";
        case StatusCode::Uncertain: return "uncertain";
    }
    return "unknown";
}

bool is_valid_utf8(std::string_view s) noexcept {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::size_t len = 0;
        std::uint32_t cp = 0;
        std::uint32_t min_cp = 0;
        if ((c & 0xE0u) == 0xC0u) {
            len = 2; cp = c & 0x1Fu; min_cp = 0x80u;
        } else if ((c & 0xF0u) == 0xE0u) {
            len = 3; cp = c & 0x0Fu; min_cp = 0x800u;
        } else if ((c & 0xF8u) == 0xF0u) {
            len = 4; cp = c & 0x07u; min_cp = 0x10000u;
        } else {
            return false;
        }
        if (i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k) {
            const auto b = static_cast<unsigned char>(s[i + k]);
            if ((b & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        i += len;
    }
    return true;
}

bool is_v1_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 64) return false;
    if (name.front() == '.' || name.front() == '-') return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool is_v1_ai_name(std::string_view name, std::string* why) {
    if (!is_v1_name(name)) {
        if (why) *why = "AI name must be 1..64 of letters, digits, '.', '_' and '-', not starting with '-' or '.'";
        return false;
    }
    if (const char* alias = nexus::app::ai_name::windows_alias_reason(name)) {
        if (why) *why = alias;
        return false;
    }
    return true;
}

bool is_v1_provider(std::string_view provider) noexcept {
    if (provider.empty() || provider.size() > 32) return false;
    for (unsigned char c : provider) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool is_v1_machine(std::string_view machine) noexcept {
    if (machine.empty() || machine.size() > 253) return false;
    if (machine.front() == '-' || machine.front() == '.') return false;
    for (unsigned char c : machine) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool is_v1_abs_dir(std::string_view dir) noexcept {
    if (dir.empty() || dir.size() > 4096 || dir.front() != '/') return false;
    for (unsigned char c : dir) {
        if (c < 0x20 || c == 0x7f) return false;
    }
    return is_valid_utf8(dir);
}

const JsonValue* JsonValue::find(std::string_view key) const noexcept {
    if (kind != Kind::Object) return nullptr;
    for (const auto& kv : obj) {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

namespace {

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

class JsonParser {
public:
    JsonParser(std::string_view src, bool no_dups) : s_(src), no_dups_(no_dups) {}

    Status parse(JsonValue& out) {
        if (s_.size() > kMaxJsonBytes) {
            return Status::Corrupt("JSON document exceeds 8 MiB limit");
        }
        if (!is_valid_utf8(s_)) {
            return Status::Corrupt("JSON document contains invalid UTF-8");
        }
        skip_ws();
        Status st = parse_value(out, 0);
        if (!st.ok()) return st;
        skip_ws();
        if (pos_ != s_.size()) {
            return Status::Corrupt("JSON document has trailing bytes at offset " + std::to_string(pos_));
        }
        return Status::Ok();
    }

    // Where it stopped.
    std::size_t at() const { return pos_; }

private:
    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }

    bool parse_hex4(std::uint16_t& out) noexcept {
        if (pos_ + 4 > s_.size()) return false;
        std::uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const int h = hex_val(s_[pos_ + static_cast<std::size_t>(i)]);
            if (h < 0) return false;
            v = static_cast<std::uint16_t>((v << 4) | h);
        }
        pos_ += 4;
        out = v;
        return true;
    }

    Status parse_string_raw(std::string& out) {
        out.clear();
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            return Status::Corrupt("expected '\"' at offset " + std::to_string(pos_));
        }
        ++pos_;
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return Status::Ok();
            if (static_cast<unsigned char>(c) < 0x20u) {
                return Status::Corrupt("unescaped control character in JSON string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) return Status::Corrupt("unterminated escape in JSON string");
            const char esc = s_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint16_t u1 = 0;
                    if (!parse_hex4(u1)) return Status::Corrupt("invalid \\uXXXX escape");
                    if (u1 == 0) return Status::Corrupt("embedded NUL \\u0000 forbidden in JSON string");
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                            return Status::Corrupt("unpaired high UTF-16 surrogate in JSON");
                        }
                        pos_ += 2;
                        std::uint16_t u2 = 0;
                        if (!parse_hex4(u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                            return Status::Corrupt("invalid low UTF-16 surrogate in JSON");
                        }
                        const std::uint32_t cp = 0x10000u +
                            ((static_cast<std::uint32_t>(u1 - 0xD800u) << 10) |
                             static_cast<std::uint32_t>(u2 - 0xDC00u));
                        append_utf8(out, cp);
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        return Status::Corrupt("unpaired low UTF-16 surrogate in JSON");
                    } else {
                        append_utf8(out, u1);
                    }
                    break;
                }
                default:
                    return Status::Corrupt("invalid escape sequence in JSON string");
            }
        }
        return Status::Corrupt("unterminated JSON string");
    }

    Status parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return Status::Corrupt("incomplete JSON number");
        if (s_[pos_] == '0') {
            ++pos_;
            if (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                return Status::Corrupt("leading zero in JSON number");
            }
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            return Status::Corrupt("invalid JSON number");
        }
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return Status::Corrupt("missing fractional digits in JSON number");
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return Status::Corrupt("missing exponent digits in JSON number");
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string_view tok = s_.substr(start, pos_ - start);
        if (!is_float) {
            std::int64_t iv = 0;
            const auto r = std::from_chars(tok.data(), tok.data() + tok.size(), iv);
            if (r.ec == std::errc{} && r.ptr == tok.data() + tok.size()) {
                out.kind = JsonValue::Kind::Int;
                out.i = iv;
                out.d = static_cast<double>(iv);
                return Status::Ok();
            }
        }
        std::string copy(tok);
        char* endp = nullptr;
        const double dv = std::strtod(copy.c_str(), &endp);
        if (endp != copy.c_str() + copy.size() || !std::isfinite(dv)) {
            return Status::Corrupt("out-of-range JSON number");
        }
        out.kind = JsonValue::Kind::Double;
        out.d = dv;
        return Status::Ok();
    }

    Status parse_value(JsonValue& out, std::size_t depth) {
        if (depth > kMaxJsonDepth) {
            return Status::Corrupt("JSON nesting exceeds maximum depth 32");
        }
        skip_ws();
        if (pos_ >= s_.size()) return Status::Corrupt("unexpected end of JSON input");
        const char c = s_[pos_];
        if (c == '"') {
            out.kind = JsonValue::Kind::String;
            return parse_string_raw(out.s);
        }
        if (c == '{') {
            ++pos_;
            out.kind = JsonValue::Kind::Object;
            out.obj.clear();
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return Status::Ok();
            }
            std::set<std::string> seen;
            for (;;) {
                skip_ws();
                std::string key;
                Status st = parse_string_raw(key);
                if (!st.ok()) return st;
                if (no_dups_ && !seen.insert(key).second) {
                    return Status::Corrupt("duplicate JSON key \"" + key + "\"");
                }
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') {
                    return Status::Corrupt("expected ':' after key \"" + key + "\"");
                }
                ++pos_;
                JsonValue val;
                st = parse_value(val, depth + 1);
                if (!st.ok()) return st;
                auto existing = std::find_if(out.obj.begin(), out.obj.end(),
                                             [&](const auto& kv) { return kv.first == key; });
                if (existing != out.obj.end()) {
                    existing->second = std::move(val);
                } else {
                    out.obj.emplace_back(std::move(key), std::move(val));
                }
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == '}') {
                    ++pos_;
                    return Status::Ok();
                }
                return Status::Corrupt("expected ',' or '}' in JSON object");
            }
        }
        if (c == '[') {
            ++pos_;
            out.kind = JsonValue::Kind::Array;
            out.arr.clear();
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return Status::Ok();
            }
            for (;;) {
                JsonValue elem;
                Status st = parse_value(elem, depth + 1);
                if (!st.ok()) return st;
                out.arr.push_back(std::move(elem));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == ']') {
                    ++pos_;
                    return Status::Ok();
                }
                return Status::Corrupt("expected ',' or ']' in JSON array");
            }
        }
        if (s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.kind = JsonValue::Kind::Bool;
            out.b = true;
            return Status::Ok();
        }
        if (s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.kind = JsonValue::Kind::Bool;
            out.b = false;
            return Status::Ok();
        }
        if (s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.kind = JsonValue::Kind::Null;
            return Status::Ok();
        }
        return parse_number(out);
    }

    std::string_view s_;
    bool no_dups_ = false;
    std::size_t pos_ = 0;
};

void escape_json_str(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void encode_json_into(std::string& out, const JsonValue& v) {
    switch (v.kind) {
        case JsonValue::Kind::Null:
            out += "null";
            break;
        case JsonValue::Kind::Bool:
            out += v.b ? "true" : "false";
            break;
        case JsonValue::Kind::Int:
            out += std::to_string(v.i);
            break;
        case JsonValue::Kind::Double: {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.15g", v.d);
            out += buf;
            break;
        }
        case JsonValue::Kind::String:
            escape_json_str(out, v.s);
            break;
        case JsonValue::Kind::Array:
            out.push_back('[');
            for (std::size_t i = 0; i < v.arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                encode_json_into(out, v.arr[i]);
            }
            out.push_back(']');
            break;
        case JsonValue::Kind::Object: {
            std::vector<const std::pair<std::string, JsonValue>*> sorted;
            sorted.reserve(v.obj.size());
            for (const auto& kv : v.obj) sorted.push_back(&kv);
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto* a, const auto* b) { return a->first < b->first; });
            out.push_back('{');
            for (std::size_t i = 0; i < sorted.size(); ++i) {
                if (i > 0) out.push_back(',');
                escape_json_str(out, sorted[i]->first);
                out.push_back(':');
                encode_json_into(out, sorted[i]->second);
            }
            out.push_back('}');
            break;
        }
    }
}

bool one_line_254(std::string_view s) noexcept {
    if (s.size() > 254) return false;
    for (unsigned char c : s) {
        if (c < 0x20u || c == 0x7fu) return false;
    }
    return true;
}

bool is_hex40(std::string_view s) noexcept {
    if (s.size() != 40) return false;
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

bool valid_s7_card_state(std::string_view st) noexcept {
    static constexpr std::string_view kStates[] = {
        "waiting", "queued", "working", "reading", "judging",
        "ready_to_land", "landing", "landed", "held", "failed", "dropped"
    };
    for (auto v : kStates) {
        if (st == v) return true;
    }
    return false;
}

bool under_or_equal_dir(std::string_view p, std::string_view root) noexcept {
    if (root.empty()) return false;
    if (p == root) return true;
    if (p.size() > root.size() && p.substr(0, root.size()) == root && p[root.size()] == '/') {
        return true;
    }
    return false;
}

} // namespace

Status parse_json(std::string_view text, JsonValue& out, bool reject_duplicate_keys) {
    JsonParser p(text, reject_duplicate_keys);
    Status st = p.parse(out);
    if (!st.ok() && st.message.find("at offset ") == std::string::npos) st.message += " at offset " + std::to_string(p.at());
    return st;
}

std::string encode_json_canonical(const JsonValue& v) {
    std::string out;
    encode_json_into(out, v);
    return out;
}

Status parse_v1_accounts_json(std::string_view text, V1Registry& reg) {
    JsonValue doc;
    Status st = parse_json(text, doc, /*reject_duplicate_keys=*/true);
    if (!st.ok()) return Status::Corrupt("accounts.json: " + st.message);
    if (!doc.is_object()) return Status::Corrupt("accounts.json: root must be a JSON object");

    const JsonValue* ver = doc.find("version");
    if (!ver || !ver->is_int() || ver->i < 1 || ver->i > 3) {
        return Status::Corrupt("accounts.json: missing or unsupported \"version\" (expected 1..3)");
    }
    reg.accounts_version = static_cast<int>(ver->i);

    const JsonValue* list = doc.find("accounts");
    if (!list || !list->is_array()) {
        return Status::Corrupt("accounts.json: \"accounts\" must be an array");
    }
    reg.accounts.clear();
    for (const JsonValue& item : list->arr) {
        if (!item.is_object()) return Status::Corrupt("accounts.json: account entry must be an object");
        V1Account acc;
        const JsonValue* n = item.find("name");
        const JsonValue* prov = item.find("provider");
        if (!n || !n->is_string() || !prov || !prov->is_string()) {
            return Status::Corrupt("accounts.json: account requires string \"name\" and \"provider\"");
        }
        acc.name = n->s;
        acc.provider = prov->s;
        if (const JsonValue* b = item.find("billing")) {
            if (!b->is_string() || (b->s != "subscription" && b->s != "api")) {
                return Status::Corrupt("accounts.json: invalid \"billing\" for account " + acc.name);
            }
            acc.billing = (b->s == "api") ? V1Billing::Api : V1Billing::Subscription;
        }
        if (const JsonValue* lbl = item.find("label")) {
            if (!lbl->is_string()) return Status::Corrupt("accounts.json: \"label\" must be a string");
            acc.label = lbl->s;
        }
        if (const JsonValue* siu = item.find("sign_in_on_use")) {
            if (!siu->is_bool()) return Status::Corrupt("accounts.json: \"sign_in_on_use\" must be boolean");
            acc.sign_in_on_use = siu->b;
        }
        if (const JsonValue* em = item.find("email")) {
            if (!em->is_string()) return Status::Corrupt("accounts.json: \"email\" must be a string");
            acc.email = em->s;
        }
        reg.accounts.push_back(std::move(acc));
    }
    return Status::Ok();
}

Status parse_v1_ais_json(std::string_view text, V1Registry& reg) {
    JsonValue doc;
    Status st = parse_json(text, doc, /*reject_duplicate_keys=*/true);
    if (!st.ok()) return Status::Corrupt("ais.json: " + st.message);
    if (!doc.is_object()) return Status::Corrupt("ais.json: root must be a JSON object");

    const JsonValue* ver = doc.find("version");
    if (!ver || !ver->is_int() || (ver->i != 1 && ver->i != 2)) {
        return Status::Corrupt("ais.json: missing or unsupported \"version\" (expected 1 or 2)");
    }
    reg.ais_version = static_cast<int>(ver->i);

    if (const JsonValue* hr = doc.find("home_root")) {
        if (!hr->is_string()) return Status::Corrupt("ais.json: \"home_root\" must be a string");
        reg.home_root = hr->s;
    }
    if (const JsonValue* md = doc.find("memory")) {
        if (!md->is_bool()) return Status::Corrupt("ais.json: top-level \"memory\" must be boolean");
        reg.memory_default = md->b;
    }
    if (const JsonValue* ms = doc.find("max_subagents")) {
        if (!ms->is_int() || ms->i < 1 || ms->i > 1024) {
            return Status::Corrupt("ais.json: top-level \"max_subagents\" must be 1..1024");
        }
        reg.max_subagents_default = static_cast<unsigned>(ms->i);
    }
    if (const JsonValue* ko = doc.find("limit_keeps_out")) {
        if (!ko->is_array()) return Status::Corrupt("ais.json: \"limit_keeps_out\" must be an array");
        reg.limit_keeps_out.clear();
        for (const JsonValue& e : ko->arr) {
            if (!e.is_string()) return Status::Corrupt("ais.json: \"limit_keeps_out\" entry must be string");
            reg.limit_keeps_out.push_back(e.s);
        }
    }

    const JsonValue* list = doc.find("ais");
    if (!list) {
        list = doc.find("friends");
        if (list) reg.used_legacy_friends_key = true;
    }
    if (!list || !list->is_array()) {
        return Status::Corrupt("ais.json: missing \"ais\" array");
    }
    if (list->arr.size() > 256) {
        return Status::Refused("ais.json: exceeds maximum 256 AIs");
    }

    reg.ais.clear();
    for (const JsonValue& item : list->arr) {
        if (!item.is_object()) return Status::Corrupt("ais.json: AI entry must be an object");
        V1Ai ai;
        ai.limit = (reg.ais_version >= 2);
        const JsonValue* n = item.find("name");
        if (!n || !n->is_string()) return Status::Corrupt("ais.json: AI entry missing string \"name\"");
        ai.name = n->s;

        if (const JsonValue* accs = item.find("accounts")) {
            if (!accs->is_array()) return Status::Corrupt("ais.json: \"accounts\" must be an array");
            for (const JsonValue& a : accs->arr) {
                if (!a.is_string()) return Status::Corrupt("ais.json: account link must be string");
                ai.accounts.push_back(a.s);
            }
        }
        const JsonValue* def = item.find("default");
        if (!def) def = item.find("preferred");
        if (def && def->kind != JsonValue::Kind::Null) {
            if (!def->is_string()) return Status::Corrupt("ais.json: \"default\" must be string or null");
            ai.preferred = def->s;
        }
        if (const JsonValue* lim = item.find("limit")) {
            if (!lim->is_bool()) return Status::Corrupt("ais.json: \"limit\" must be boolean");
            ai.limit = lim->b;
        }
        if (const JsonValue* adm = item.find("admin")) {
            if (!adm->is_bool()) return Status::Corrupt("ais.json: \"admin\" must be boolean");
            ai.admin = adm->b;
            if (ai.admin && item.find("limit") == nullptr) ai.limit = false;
        }
        if (const JsonValue* rai = item.find("retire_at_idle")) {
            if (!rai->is_bool()) return Status::Corrupt("ais.json: \"retire_at_idle\" must be boolean");
            ai.retire_at_idle = rai->b;
        }
        if (const JsonValue* mem = item.find("memory")) {
            if (mem->is_bool()) {
                ai.memory_on = mem->b;
            } else if (mem->is_string()) {
                ai.memory_dir = mem->s;
                ai.memory_on = true;
            } else {
                return Status::Corrupt("ais.json: \"memory\" must be boolean or directory path");
            }
        }
        if (const JsonValue* crn = item.find("cairns")) {
            if (!crn->is_string()) return Status::Corrupt("ais.json: \"cairns\" must be string");
            ai.cairns_dir = crn->s;
        }
        if (const JsonValue* oh = item.find("old_homes")) {
            if (!oh->is_array()) return Status::Corrupt("ais.json: \"old_homes\" must be an array");
            for (const JsonValue& d : oh->arr) {
                if (!d.is_string()) return Status::Corrupt("ais.json: \"old_homes\" entry must be string");
                ai.old_homes.push_back(d.s);
            }
        }
        if (const JsonValue* ms = item.find("max_subagents")) {
            if (!ms->is_int() || ms->i < 1 || ms->i > 1024) {
                return Status::Corrupt("ais.json: \"max_subagents\" for " + ai.name + " must be 1..1024");
            }
            ai.max_subagents = static_cast<unsigned>(ms->i);
        }
        if (const JsonValue* insts = item.find("instances")) {
            if (!insts->is_array()) return Status::Corrupt("ais.json: \"instances\" must be an array");
            for (const JsonValue& ins : insts->arr) {
                if (!ins.is_object()) return Status::Corrupt("ais.json: instance must be an object");
                const JsonValue* iname = ins.find("name");
                const JsonValue* imach = ins.find("machine");
                const JsonValue* idir = ins.find("dir");
                if (!iname || !iname->is_string() || !imach || !imach->is_string() ||
                    !idir || !idir->is_string()) {
                    return Status::Corrupt("ais.json: instance requires string name, machine, dir");
                }
                ai.instances.push_back({iname->s, imach->s, idir->s});
            }
        }
        reg.ais.push_back(std::move(ai));
    }
    return Status::Ok();
}

std::string canonical_vault_secret_name(std::string_view account, std::string_view what) {
    std::string out = "ACCT_";
    auto append_norm = [&](std::string_view sv) {
        for (unsigned char c : sv) {
            if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>(c - 'a' + 'A'));
            else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
            else out.push_back('_');
        }
    };
    append_norm(account);
    out.push_back('_');
    append_norm(what);
    if (out.size() > 120) out.resize(120);
    return out;
}

Status check_vault_secret_names_distinct(const std::vector<V1SecretFile>& secrets) {
    std::map<std::string, std::string> first;
    for (const V1SecretFile& sec : secrets) {
        const std::string key = canonical_vault_secret_name(sec.account, sec.what);
        const std::string here = "accounts/" + sec.account + "/" + sec.what;
        const auto [it, fresh] = first.emplace(key, here);
        if (!fresh) {
            return Status::Refused(
                "v1 secrets " + it->second + " and " + here + " both map to vault key " + key +
                    ", and one would be overwritten",
                "rename one account or secret file in v1 so their folded vault names are distinct");
        }
    }
    return Status::Ok();
}

Status validate_v1_registry(const V1Registry& reg, std::string_view home_dir) {
    std::map<std::string, const V1Account*> acc_map;
    std::map<std::string, std::string> acc_folded_to_name;
    for (const V1Account& a : reg.accounts) {
        if (!is_v1_name(a.name)) {
            return Status::Refused("accounts.json: invalid account name \"" + a.name + "\"");
        }
        if (!is_v1_provider(a.provider)) {
            return Status::Refused("accounts.json: invalid provider \"" + a.provider + "\"");
        }
        if (!one_line_254(a.label) || !one_line_254(a.email)) {
            return Status::Refused("accounts.json: label/email exceeds 254 bytes or contains control chars");
        }
        if (!acc_map.emplace(a.name, &a).second) {
            return Status::Refused("accounts.json: duplicate account \"" + a.name + "\"");
        }
        const std::string folded_name = canonical_vault_secret_name(a.name, "verified-claude.json");
        if (const auto [it, inserted] = acc_folded_to_name.emplace(folded_name, a.name); !inserted) {
            return Status::Refused("accounts.json: account \"" + a.name +
                                   "\" collides with \"" + it->second +
                                   "\" when case, '.', '-' and '_' are folded");
        }
    }

    if (!reg.home_root.empty()) {
        if (!is_v1_abs_dir(reg.home_root) || reg.home_root == "/") {
            return Status::Refused("ais.json: invalid home_root \"" + reg.home_root + "\"");
        }
        if (!home_dir.empty()) {
            if (reg.home_root == home_dir) return Status::Refused("ais.json: home_root cannot be HOME or inside ~/.nexus");
            for (const std::string_view own : wall::kNexusDirs) {
                if (under_or_equal_dir(reg.home_root, std::string(home_dir) + "/" + std::string(own))) {
                    return Status::Refused("ais.json: home_root cannot be HOME or inside ~/" + std::string(own));
                }
            }
        }
    }

    for (const std::string& ko : reg.limit_keeps_out) {
        if (!is_v1_abs_dir(ko) || ko == "/") {
            return Status::Refused("ais.json: invalid limit_keeps_out path \"" + ko + "\"");
        }
    }

    std::set<std::string> ai_names;
    for (const V1Ai& ai : reg.ais) {
        if (std::string why; !is_v1_ai_name(ai.name, &why)) {
            return Status::Refused("ais.json: invalid AI name \"" + ai.name + "\": " + why);
        }
        if (!ai_names.insert(ai.name).second) {
            return Status::Refused("ais.json: duplicate AI \"" + ai.name + "\"");
        }
        if (ai.admin && ai.limit) {
            return Status::Refused("ais.json: AI \"" + ai.name + "\" has both admin=true and limit=true");
        }
        std::set<std::string> links;
        for (const std::string& link : ai.accounts) {
            auto it = acc_map.find(link);
            if (it == acc_map.end()) {
                return Status::Refused("ais.json: AI \"" + ai.name + "\" links unknown account \"" + link + "\"");
            }
            if (!links.insert(link).second) {
                return Status::Refused("ais.json: AI \"" + ai.name + "\" links account \"" + link + "\" twice");
            }
            if (it->second->billing == V1Billing::Api) {
                if (ai.admin || !ai.limit) {
                    return Status::Refused("ais.json: AI \"" + ai.name +
                                           "\" links API-billed account \"" + link +
                                           "\" so limit must be true and admin must be false");
                }
            }
        }
        if (!ai.preferred.empty() && links.find(ai.preferred) == links.end()) {
            return Status::Refused("ais.json: AI \"" + ai.name + "\" default \"" + ai.preferred +
                                   "\" is not in its accounts");
        }
        if (!ai.memory_dir.empty() && (!is_v1_abs_dir(ai.memory_dir) || ai.memory_dir == "/")) {
            return Status::Refused("ais.json: AI \"" + ai.name + "\" has invalid memory path");
        }
        if (!ai.cairns_dir.empty() && (!is_v1_abs_dir(ai.cairns_dir) || ai.cairns_dir == "/")) {
            return Status::Refused("ais.json: AI \"" + ai.name + "\" has invalid cairns path");
        }
        for (const std::string& oh : ai.old_homes) {
            if (!is_v1_abs_dir(oh) || oh == "/") {
                return Status::Refused("ais.json: AI \"" + ai.name + "\" has invalid old_homes path");
            }
        }
        std::set<std::string> inst_names;
        for (const V1Instance& ins : ai.instances) {
            if (!is_v1_name(ins.name) || !inst_names.insert(ins.name).second) {
                return Status::Refused("ais.json: AI \"" + ai.name + "\" has invalid/duplicate instance");
            }
            if (!is_v1_machine(ins.machine) || !is_v1_abs_dir(ins.dir)) {
                return Status::Refused("ais.json: AI \"" + ai.name + "\" instance \"" + ins.name +
                                       "\" has invalid machine or dir");
            }
        }
    }
    return Status::Ok();
}

Status parse_v1_credentials_json(std::string_view text, std::string& canonical_out) {
    if (text.size() > 1024u * 1024u) {
        return Status::Refused("credentials.json exceeds 1 MiB limit");
    }
    JsonValue doc;
    Status st = parse_json(text, doc, /*reject_duplicate_keys=*/true);
    if (!st.ok()) return Status::Corrupt("credentials.json: " + st.message);
    if (!doc.is_object()) {
        return Status::Corrupt("credentials.json: root must be a single JSON object");
    }
    canonical_out = encode_json_canonical(doc);
    return Status::Ok();
}

Status parse_v1_ui_layer(std::string_view json_text, std::string_view history_jsonl,
                         V1ClientHomeState& out) {
    if (!json_text.empty()) {
        JsonValue doc;
        Status st = parse_json(json_text, doc, /*reject_duplicate_keys=*/true);
        if (!st.ok()) return Status::Corrupt("ui-layer.json: " + st.message);
        if (!doc.is_object()) return Status::Corrupt("ui-layer.json: root must be a JSON object");

        for (const auto& [k, v] : doc.obj) {
            (void)v;
            if (k == "security" || k == "wall" || k == "vault" || k == "client_lock" ||
                k.rfind("security.", 0) == 0 || k.rfind("wall.", 0) == 0 ||
                k.rfind("vault.", 0) == 0 || k.rfind("lock.", 0) == 0) {
                return Status::Refused("ui-layer.json: locked security setting \"" + k + "\" may not be overridden");
            }
        }
        out.ui_layer_present = true;
        out.ui_layer_key_count = doc.obj.size();
        out.ui_layer_canonical_json = encode_json_canonical(doc);
    }

    out.ui_layer_history_lines.clear();
    std::size_t pos = 0;
    while (pos < history_jsonl.size()) {
        const auto nl = history_jsonl.find('\n', pos);
        if (nl == std::string_view::npos) {
            break; // ignore torn trailing JSONL line without newline
        }
        const std::string_view line = history_jsonl.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty()) continue;
        JsonValue entry;
        Status st = parse_json(line, entry, /*reject_duplicate_keys=*/false);
        if (!st.ok() || !entry.is_object()) {
            return Status::Corrupt("ui-layer-history.jsonl: malformed JSON record");
        }
        out.ui_layer_history_lines.push_back(encode_json_canonical(entry));
    }
    return Status::Ok();
}

Status parse_v1_tab_layout_json(std::string_view text, V1ClientHomeState& out) {
    JsonValue doc;
    Status st = parse_json(text, doc, /*reject_duplicate_keys=*/true);
    if (!st.ok() || !doc.is_object()) {
        return Status::Corrupt("tab-layout.json: invalid JSON layout");
    }
    out.layout_present = true;
    out.layout_selected.clear();
    out.layout_tabs.clear();
    if (const JsonValue* sel = doc.find("selected")) {
        if (!sel->is_string()) return Status::Corrupt("tab-layout.json: \"selected\" must be string");
        out.layout_selected = sel->s;
    }
    if (const JsonValue* tabs = doc.find("tabs")) {
        if (!tabs->is_array()) return Status::Corrupt("tab-layout.json: \"tabs\" must be array");
        for (const JsonValue& t : tabs->arr) {
            if (!t.is_object()) return Status::Corrupt("tab-layout.json: tab entry must be object");
            const JsonValue* k = t.find("key");
            if (!k || !k->is_string() || k->s.empty()) {
                return Status::Corrupt("tab-layout.json: tab missing string \"key\"");
            }
            V1LayoutTab lt;
            lt.key = k->s;
            if (const JsonValue* g = t.find("group")) {
                if (!g->is_string()) return Status::Corrupt("tab-layout.json: \"group\" must be string");
                lt.group = g->s;
            }
            if (const JsonValue* d = t.find("detail")) {
                if (!d->is_string()) return Status::Corrupt("tab-layout.json: \"detail\" must be string");
                lt.detail = d->s;
            }
            out.layout_tabs.push_back(std::move(lt));
        }
    }
    return Status::Ok();
}

Status parse_v1_sprint_bundle_json(std::string_view text, V1SprintState& out) {
    JsonValue doc;
    Status st = parse_json(text, doc, /*reject_duplicate_keys=*/true);
    if (!st.ok() || !doc.is_object()) {
        return Status::Corrupt("sprint/state.json: " + (st.ok() ? std::string("root must be object") : st.message));
    }
    out = V1SprintState{};
    out.present = true;

    if (const JsonValue* meta = doc.find("meta")) {
        if (!meta->is_object()) return Status::Corrupt("sprint/state.json: \"meta\" must be object");
        out.meta_json = encode_json_canonical(*meta);
    } else {
        out.meta_json = "{}";
    }

    if (const JsonValue* streams = doc.find("streams")) {
        if (!streams->is_array()) return Status::Corrupt("sprint/state.json: \"streams\" must be array");
        for (const JsonValue& s : streams->arr) {
            if (!s.is_object()) return Status::Corrupt("sprint/state.json: stream must be object");
            const JsonValue* id = s.find("id");
            const JsonValue* repo = s.find("repo");
            const JsonValue* base = s.find("base_branch");
            const JsonValue* status = s.find("status");
            if (!id || !id->is_string() || !is_v1_name(id->s) ||
                !repo || !repo->is_string() || repo->s.empty()) {
                return Status::Corrupt("sprint/state.json: stream requires valid id and repo");
            }
            V1SprintStream ss;
            ss.id = id->s;
            ss.repo = repo->s;
            ss.base_branch = (base && base->is_string()) ? base->s : "v2";
            ss.status = (status && status->is_string()) ? status->s : "active";
            ss.canonical_json = encode_json_canonical(s);
            out.streams.push_back(std::move(ss));
        }
    }

    if (const JsonValue* cards = doc.find("cards")) {
        if (!cards->is_array()) return Status::Corrupt("sprint/state.json: \"cards\" must be array");
        for (const JsonValue& c : cards->arr) {
            if (!c.is_object()) return Status::Corrupt("sprint/state.json: card must be object");
            const JsonValue* id = c.find("id");
            const JsonValue* stream = c.find("stream_id");
            const JsonValue* state = c.find("state");
            if (!id || !id->is_string() || !is_v1_name(id->s) ||
                !stream || !stream->is_string() || !is_v1_name(stream->s) ||
                !state || !state->is_string() || !valid_s7_card_state(state->s)) {
                return Status::Corrupt("sprint/state.json: card has invalid id, stream_id, or S7 state");
            }
            V1SprintCard sc;
            sc.id = id->s;
            sc.stream_id = stream->s;
            sc.state = state->s;
            if (const JsonValue* ai = c.find("assigned_ai"); ai && ai->is_string()) sc.assigned_ai = ai->s;
            if (const JsonValue* bsha = c.find("base_sha"); bsha && bsha->is_string() && !bsha->s.empty()) {
                if (!is_hex40(bsha->s)) {
                    return Status::Corrupt("sprint/state.json: card " + sc.id + " base_sha is not 40-hex");
                }
                sc.base_sha = bsha->s;
            }
            if (const JsonValue* hsha = c.find("head_sha"); hsha && hsha->is_string() && !hsha->s.empty()) {
                if (!is_hex40(hsha->s)) {
                    return Status::Corrupt("sprint/state.json: card " + sc.id + " head_sha is not 40-hex");
                }
                sc.head_sha = hsha->s;
            }
            if (sc.state == "landed" && sc.head_sha.empty()) {
                return Status::Corrupt("sprint/state.json: landed card " + sc.id + " missing 40-hex head_sha");
            }
            sc.canonical_json = encode_json_canonical(c);
            out.cards.push_back(std::move(sc));
        }
    }

    auto read_generic = [&](const char* field, std::vector<V1SprintRecord>& dst) -> Status {
        const JsonValue* arr = doc.find(field);
        if (!arr) return Status::Ok();
        if (!arr->is_array()) return Status::Corrupt(std::string("sprint/state.json: ") + field + " must be array");
        for (const JsonValue& r : arr->arr) {
            if (!r.is_object()) return Status::Corrupt(std::string("sprint/state.json: ") + field + " item must be object");
            const JsonValue* id = r.find("id");
            if (!id || !id->is_string() || id->s.empty()) {
                return Status::Corrupt(std::string("sprint/state.json: ") + field + " item missing string id");
            }
            dst.push_back({id->s, encode_json_canonical(r)});
        }
        return Status::Ok();
    };
    if (!(st = read_generic("consumers", out.consumers)).ok()) return st;
    if (!(st = read_generic("rows", out.rows)).ok()) return st;
    if (!(st = read_generic("judges", out.judges)).ok()) return st;

    return Status::Ok();
}

std::string designated_login_seed_recipient(
    std::string_view account,
    const std::vector<std::string>& ai_names,
    const std::vector<std::string>& primary_accounts,
    const std::vector<std::vector<std::string>>& linked_accounts) {
    if (account.empty()) return {};
    auto lower_ascii = [](std::string_view s) {
        std::string out(s);
        for (char& c : out) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return out;
    };
    const std::string acc_low = lower_ascii(account);
    std::string winner;
    const std::size_t n = std::min(ai_names.size(), primary_accounts.size());
    for (std::size_t j = 0; j < n; ++j) {
        if (primary_accounts[j] != account || ai_names[j].empty()) continue;
        if (winner.empty()) winner = ai_names[j];
        if (lower_ascii(ai_names[j]) == acc_low) {
            return ai_names[j];
        }
    }
    for (std::size_t j = 0; winner.empty() && j < std::min(ai_names.size(), linked_accounts.size()); ++j) {
        const auto& own = linked_accounts[j];
        if (std::find(own.begin(), own.end(), account) != own.end()) winner = ai_names[j];
    }
    return winner;
}

} // namespace nexus::app::migration
