// nexus_ask_secret. The value never enters the tool result. Identity is the connection.
#include "app/broker/missing_tools.h"

#include <cstdint>

namespace nexus::app::broker {
namespace {

constexpr const char* kMalformedAccount =
    "refused: malformed (account must be 1 to 64 letters, digits, -, _ or ., not starting with . or -)";
constexpr const char* kMalformedWhat =
    "refused: malformed (what must be a secret file name of 1 to 64 letters, digits, -, _ or ., not starting with . or -)";
constexpr const char* kMalformedWhy =
    "refused: malformed (why must be one line of at most 200 UTF-8 bytes with no control, bidirectional or zero-width characters)";

BrokerInfraResult said(std::string text) {
    BrokerInfraResult r;
    r.ok = true;  // a refusal is still the tool's text, isError false
    r.text = std::move(text);
    r.action = "ask";
    return r;
}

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

BrokerInfraResult PortedTools::ask_secret(const CallerContext& caller, const JsonValue& args, VaultPromptHost* prompt,
                                          VaultSecretStore* store, SecretRedactor* redactor) const {
    if (!args.is_object()) return said(kMalformedAccount);
    const JsonValue* account = args.find("account");
    const JsonValue* what = args.find("what");
    const JsonValue* why = args.find("why");
    if (account == nullptr || !account->is_string() || !is_name(account->string_val)) return said(kMalformedAccount);
    if (what == nullptr || !what->is_string() || !is_name(what->string_val)) return said(kMalformedWhat);
    if (why == nullptr || !why->is_string() || !is_why(why->string_val)) return said(kMalformedWhy);
    // Part one has no secret client and must not write a vault.
    (void)caller;
    (void)prompt;
    (void)store;
    (void)redactor;
    (void)account;
    (void)what;
    return said("refused: no-client");
}

}  // namespace nexus::app::broker
