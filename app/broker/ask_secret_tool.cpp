#include "app/broker/ask_secret_tool.h"

namespace nexus::app::broker {

// drivers/rpc/nexus_rpc/tools.json's own words.
const char* const kAskSecretDescription =
    "Ask the person, in the nexus window's secret dialog, to paste a secret for an account this AI is linked to (for a "
    "claude account, what is \"oauth-token\"). Writes ask-secret and waits for the person's answer, returning \"stored\" "
    "once the file is saved or \"refused: <reason>\" (\"no-client\", \"busy\", \"cancelled\", \"timeout\" or \"malformed\"); "
    "the secret value never crosses this tool.";

namespace {

constexpr const char* kMalformedAccount =
    "refused: malformed (account must be 1 to 64 letters, digits, -, _ or ., not starting with . or -)";
constexpr const char* kMalformedWhat =
    "refused: malformed (what must be a secret file name of 1 to 64 letters, digits, -, _ or ., not starting with . or -)";
constexpr const char* kMalformedWhy =
    "refused: malformed (why must be one line of at most 200 UTF-8 bytes with no control, bidirectional or zero-width characters)";

bool is_name(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9') || c0 == '_')) return false;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')
            continue;
        return false;
    }
    return true;
}

bool is_why(const std::string& s) {
    if (s.size() > 200) return false;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto u = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        int need = 0;
        if (u < 0x80) { cp = u; need = 1; }
        else if ((u & 0xE0) == 0xC0) { cp = u & 0x1F; need = 2; }
        else if ((u & 0xF0) == 0xE0) { cp = u & 0x0F; need = 3; }
        else if ((u & 0xF8) == 0xF0) { cp = u & 0x07; need = 4; }
        else return false;
        if (i + static_cast<std::size_t>(need) > s.size()) return false;
        for (int n = 1; n < need; ++n) {
            unsigned char c = static_cast<unsigned char>(s[i + static_cast<std::size_t>(n)]);
            if ((c & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (c & 0x3F);
        }
        if (need == 2 && (u < 0xC2 || cp < 0x80)) return false;
        if (need == 3 && cp < 0x800) return false;
        if (need == 4 && cp < 0x10000) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += static_cast<std::size_t>(need);
        if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || cp == 0x061C || cp == 0x200E || cp == 0x200F ||
            (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069) || (cp >= 0x200B && cp <= 0x200D) ||
            cp == 0x2060 || cp == 0xFEFF || cp == 0x2028 || cp == 0x2029)
            return false;
    }
    return true;
}

}  // namespace

bool read_ask_secret(const JsonValue& args, AskSecretRequest& out, std::string& refusal) {
    const auto text = [&](const char* name) -> const std::string* {
        const JsonValue* v = args.is_object() ? args.find(name) : nullptr;
        return v != nullptr && v->is_string() ? &v->string_val : nullptr;
    };
    const std::string *account = text("account"), *what = text("what"), *why = text("why");
    if (account == nullptr || !is_name(*account)) return refusal = kMalformedAccount, false;
    if (what == nullptr || !is_name(*what)) return refusal = kMalformedWhat, false;
    if (why == nullptr || !is_why(*why)) return refusal = kMalformedWhy, false;
    out = {*account, *what, *why};
    return true;
}

bool read_ask_vault_secret(const JsonValue& args, std::string& name, std::string& refusal) {
    for (const auto& [field, value] : args.object_val) {
        if (field != "action" && field != "name") return refusal = "refused: malformed (unknown field " + field + ")", false;
    }
    const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    const JsonValue* v = args.find("name");
    bool good = v != nullptr && v->is_string() && !v->string_val.empty() && v->string_val.size() <= 128 && letter(v->string_val[0]);
    for (std::size_t i = 1; good && i < v->string_val.size(); ++i) {
        good = letter(v->string_val[i]) || (v->string_val[i] >= '0' && v->string_val[i] <= '9');
    }
    if (!good) return refusal = "refused: malformed (name must be 1 to 128 letters, digits or _, not starting with a digit)", false;
    name = v->string_val;
    return true;
}

}  // namespace nexus::app::broker
