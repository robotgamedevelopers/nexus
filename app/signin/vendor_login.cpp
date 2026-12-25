#include "vendor_login.h"

#include "json_peek.h"
#include "signin.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace nexus::app::signin {

namespace {

std::string_view host_of(std::string_view provider) {
    if (provider == "codex") return "auth.openai.com";
    if (provider == "antigravity") return "accounts.google.com";
    if (provider == "grok") return "accounts.x.ai";
    if (provider == "muse") return "auth.meta.com";
    return {};
}

bool blank(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool upper_or_digit(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
bool alnum_dash(char c) { return upper_or_digit(c) || (c >= 'a' && c <= 'z') || c == '-'; }
char lowered(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool link_byte(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u > 0x20 && u != 0x7f && c != '<' && c != '>' && c != '"' && c != '\'';
}

// `text` at `at` starts with `word`, letters taken in either case.
bool says(std::string_view text, std::size_t at, std::string_view word) {
    if (at + word.size() > text.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (lowered(text[at + i]) != word[i]) return false;
    }
    return true;
}

// (?i)(?:paste|enter)[^\r\n]{0,100}code, on one line (enroll.py's prompt).
bool asks_for_code(std::string_view text) {
    for (std::size_t at = 0; at < text.size(); ++at) {
        if (!says(text, at, "paste") && !says(text, at, "enter")) continue;
        for (std::size_t i = at + 5; i < text.size() && i <= at + 105; ++i) {
            if (says(text, i, "code")) return true;
            if (text[i] == '\r' || text[i] == '\n') break;
        }
    }
    return false;
}

// A device code as Grok and Muse print it: XXXX-XXXX, standing alone.
std::string_view paired_code(std::string_view text) {
    for (std::size_t at = 0; at + 9 <= text.size(); ++at) {
        if (at > 0 && alnum_dash(text[at - 1])) continue;
        bool ok = text[at + 4] == '-' && (at + 9 == text.size() || !alnum_dash(text[at + 9]));
        for (std::size_t i = 0; ok && i < 9; ++i) ok = i == 4 || upper_or_digit(text[at + i]);
        if (ok) return text.substr(at, 9);
    }
    return {};
}

// Codex's one-time code: the first word on the line after "one-time code" (enroll.py CODEX_CODE).
std::string_view codex_code(std::string_view text) {
    constexpr std::string_view kAsk = "one-time code";
    for (std::size_t at = text.find(kAsk); at != std::string_view::npos; at = text.find(kAsk, at + 1)) {
        std::size_t i = at + kAsk.size();
        while (i < text.size() && text[i] != '\r' && text[i] != '\n') ++i;
        if (i == text.size()) return {};
        while (i < text.size() && blank(text[i])) ++i;
        const std::size_t from = i;
        while (i < text.size() && alnum_dash(text[i])) ++i;
        const std::string_view word = text.substr(from, i - from);
        // One to four groups of 2 to 16 capitals and digits, dashes between.
        std::size_t groups = 0;
        std::size_t start = 0;
        bool ok = !word.empty();
        while (ok && start <= word.size()) {
            const std::size_t dash = std::min(word.find('-', start), word.size());
            const std::string_view group = word.substr(start, dash - start);
            ok = group.size() >= 2 && group.size() <= 16 && std::all_of(group.begin(), group.end(), upper_or_digit) &&
                 ++groups <= 4;
            start = dash + 1;
        }
        if (ok) return word;
    }
    return {};
}


std::string percent_encoded(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (alnum_dash(c) || c == '_' || c == '.' || c == '~') {
            out += c;
        } else {
            out += '%';
            out += kHex[u >> 4];
            out += kHex[u & 15];
        }
    }
    return out;
}

// An ISO 8601 time with its zone ("2026-12-24T19:00:00.5Z", "...+01:00"), in milliseconds since 1970; nothing for any
// other text, one with no zone too.
std::optional<std::int64_t> iso_ms(std::string_view t) {
    const auto num = [&](std::size_t at, std::size_t n) -> int {
        int v = 0;
        if (at + n > t.size()) return -1;
        for (std::size_t i = 0; i < n; ++i) {
            if (t[at + i] < '0' || t[at + i] > '9') return -1;
            v = v * 10 + (t[at + i] - '0');
        }
        return v;
    };
    if (t.size() < 20 || t[4] != '-' || t[7] != '-' || (t[10] != 'T' && t[10] != ' ') || t[13] != ':' || t[16] != ':') {
        return std::nullopt;
    }
    const int year = num(0, 4), month = num(5, 2), day = num(8, 2), h = num(11, 2), m = num(14, 2), s = num(17, 2);
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > 31 || h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) {
        return std::nullopt;
    }
    std::size_t at = 19;
    if (t[at] == '.') {
        const std::size_t from = ++at;
        while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
        if (at == from) return std::nullopt;
    }
    int offset = 0;
    if (at + 1 == t.size() && t[at] == 'Z') {
        offset = 0;
    } else if (at + 6 == t.size() && (t[at] == '+' || t[at] == '-') && t[at + 3] == ':') {
        const int oh = num(at + 1, 2), om = num(at + 4, 2);
        if (oh < 0 || oh > 23 || om < 0 || om > 59) return std::nullopt;
        offset = (oh * 60 + om) * (t[at] == '-' ? -1 : 1);
    } else {
        return std::nullopt;
    }
    // Days since 1970-01-01 (Howard Hinnant's days_from_civil).
    const std::int64_t y = month <= 2 ? year - 1 : year;
    const std::int64_t era = y / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const std::int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return ((days * 24 + h) * 60 + m - offset) * 60000 + s * 1000;
}

bool blank_string(std::optional<std::string_view> value) {
    const auto inner = peek::plain_string(value);
    return inner && std::all_of(inner->begin(), inner->end(), blank);
}

// Grok: the one device grant of xAI's own issuer and Grok's own client, with a refresh token or still running.
bool grok_login_whole(std::string_view store, std::uint64_t now_ms) {
    constexpr std::string_view kIssuer = "https://auth.x.ai";
    constexpr std::string_view kClient = "b1a00492-073a-47ea-816f-4c329264a828";
    const std::string scope = std::string(kIssuer) + "::" + std::string(kClient);
    std::size_t count = 0;
    std::string_view grant;
    if (!peek::members(store, [&](std::string_view k, std::string_view v) {
            ++count;
            if (k == scope) grant = v;
        }) || count != 1 || grant.empty()) {
        return false;
    }
    std::vector<std::string_view> seen;
    bool twice = false;
    if (!peek::members(grant, [&](std::string_view k, std::string_view) {
            twice = twice || std::find(seen.begin(), seen.end(), k) != seen.end();
            seen.push_back(k);
        }) || twice) {
        return false;
    }
    const auto field = [&](std::string_view name) { return peek::member(grant, name); };
    const auto user = field("user_id");
    if (!peek::is_text(field("auth_mode"), "oidc") || !peek::is_text(field("oidc_issuer"), kIssuer) ||
        !peek::is_text(field("oidc_client_id"), kClient) || !user || user->front() != '"' ||
        !peek::some_string(field("key")) || blank_string(field("key"))) {
        return false;
    }
    const auto created_text = peek::plain_string(field("create_time"));
    const auto created = created_text ? iso_ms(*created_text) : std::nullopt;
    if (!created) return false;
    std::int64_t expires = *created + std::int64_t{30} * 24 * 60 * 60 * 1000;    // Grok's own when the issuer names none
    if (const auto e = field("expires_at"); e && *e != "null") {
        const auto text = peek::plain_string(e);
        const auto at = text ? iso_ms(*text) : std::nullopt;
        if (!at) return false;
        expires = *at;
    }
    const auto refresh = field("refresh_token");
    if (refresh && *refresh != "null" && refresh->front() != '"') return false;
    return (peek::some_string(refresh) && !blank_string(refresh)) || expires > static_cast<std::int64_t>(now_ms);
}

// The bytes of a base64url text, "=" optional; nothing for any other text. The caller wipes them.
bool base64url(std::string_view text, std::string& out) {
    while (!text.empty() && text.back() == '=') text.remove_suffix(1);
    if (text.size() % 4 == 1) return false;
    out.clear();
    out.reserve(text.size() * 3 / 4 + 3);
    std::uint32_t bits = 0;
    int have = 0;
    for (const char c : text) {
        int v = -1;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '-') v = 62;
        else if (c == '_') v = 63;
        if (v < 0) return false;
        bits = (bits << 6) | static_cast<std::uint32_t>(v);
        have += 6;
        if (have >= 8) {
            have -= 8;
            out += static_cast<char>((bits >> have) & 0xff);
        }
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The terminal

void strip_terminal(std::string_view s, std::string& out) {
    out.clear();
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\x1b' || i + 1 >= s.size()) {
            out += s[i];
            continue;
        }
        std::size_t j = i + 2;
        bool whole = false;
        if (s[i + 1] == '[') {
            while (j < s.size() && s[j] >= '0' && s[j] <= '?') ++j;
            while (j < s.size() && s[j] >= ' ' && s[j] <= '/') ++j;
            whole = j < s.size() && s[j] >= '@' && s[j] <= '~';
        } else if (s[i + 1] == ']') {
            while (j < s.size() && s[j] != '\x07' && s[j] != '\x1b') ++j;
            whole = j < s.size() && (s[j] == '\x07' || (j + 1 < s.size() && s[j + 1] == '\\'));
            if (whole && s[j] == '\x1b') ++j;
        }
        if (whole) i = j;
        else out += s[i];
    }
}

std::string vendor_link(std::string_view provider, bool device, std::string_view text) {
    const std::string_view host = host_of(provider);
    if (host.empty()) return {};
    constexpr std::string_view kStart = "https://";
    for (std::size_t at = text.find(kStart); at != std::string_view::npos;) {
        std::size_t end = at + kStart.size();
        while (end < text.size() && link_byte(text[end])) ++end;
        std::string_view link = text.substr(at, end - at);
        while (!link.empty() && std::string_view(".,;)").find(link.back()) != std::string_view::npos) link.remove_suffix(1);
        at = text.find(kStart, end);
        if (link.size() > kSignInUrlBytes || !isQueryBytes(link) || link.find('\\') != std::string_view::npos) continue;
        if (urlHost(link) != host) continue;
        const std::string_view rest = link.substr(kStart.size() + host.size());
        if (rest.empty() || rest.front() != '/') continue;
        const std::string_view path = rest.substr(0, rest.find_first_of("?#"));
        if (provider == "codex" && path != (device ? "/codex/device" : "/oauth/authorize")) continue;
        return std::string(link);
    }
    return {};
}

std::string vendor_device_page(std::string_view link, std::string_view code) {
    if (link.empty() || code.empty()) return {};
    link = link.substr(0, link.find('#'));
    const std::size_t q = link.find('?');
    std::string out;
    out.reserve(link.size() + code.size() * 3 + 16);     // never grown: no copy of the address is left behind
    out += link.substr(0, q);
    out += '?';
    std::string_view query = q == std::string_view::npos ? std::string_view() : link.substr(q + 1);
    while (!query.empty()) {
        const std::size_t end = std::min(query.find('&'), query.size());
        const std::string_view pair = query.substr(0, end);
        // A name written with escapes is no name of these pages: only the plain one is the code's.
        if (!pair.empty() && pair.substr(0, pair.find('=')) != "user_code") {
            out += pair;
            out += '&';
        }
        query.remove_prefix(std::min(end + 1, query.size()));
    }
    out += "user_code=";
    out += percent_encoded(code);
    return out;
}

VendorTerminal::VendorTerminal(std::string provider, bool device) : provider_(std::move(provider)), device_(device) {
    // Never grown past this, so that no copy of what they held is left behind.
    tail_.reserve(2 * kKept);
    shown_.reserve(2 * kKept);
}

VendorTerminal::~VendorTerminal() {
    wipeBytes(tail_);
    wipeBytes(shown_);
}

void VendorTerminal::feed(std::string_view bytes) {
    while (!bytes.empty()) {
        const std::string_view piece = bytes.substr(0, kKept);
        bytes.remove_prefix(piece.size());
        if (tail_.size() + piece.size() > 2 * kKept) {
            const std::size_t cut = tail_.size() - kKept;
            std::copy(tail_.begin() + static_cast<std::ptrdiff_t>(cut), tail_.end(), tail_.begin());
            std::fill(tail_.end() - static_cast<std::ptrdiff_t>(cut), tail_.end(), '\0');
            tail_.resize(kKept);
        }
        tail_.append(piece);
        look();
    }
}

void VendorTerminal::look() {
    std::fill(shown_.begin(), shown_.end(), '\0');
    strip_terminal(tail_, shown_);
    // What stands before the last blank: a word still being printed is not read yet.
    std::string_view whole = shown_;
    while (!whole.empty() && !blank(whole.back())) whole.remove_suffix(1);
    if (std::string link = vendor_link(provider_, device_, whole); !link.empty()) {
        link_ = SecretValue(link);
        wipeBytes(link);
    }
    if (provider_ == "antigravity") {
        asks_ = asks_ || asks_for_code(shown_);
    } else if (provider_ == "codex") {
        if (const auto code = device_ ? codex_code(whole) : std::string_view(); !code.empty()) code_ = SecretValue(code);
    } else if (const auto code = paired_code(whole); !code.empty()) {
        code_ = SecretValue(code);
    }
}

void VendorTerminal::answered() {
    asks_ = false;
    std::fill(tail_.begin(), tail_.end(), '\0');
    std::fill(shown_.begin(), shown_.end(), '\0');
    tail_.clear();
    shown_.clear();
}

int VendorTerminal::failed_status(int exit) const {
    if (provider_ == "antigravity") {
        if (exit == 0) return login_status::kNotKept;
        return tail_.find("invalid_grant") != std::string::npos ? login_status::kCodeRejected : login_status::kVendorFailed;
    }
    if (provider_ == "codex" && device_ && tail_.find("device code login is not enabled") != std::string::npos) {
        return login_status::kAskedAgain;
    }
    return login_status::kFailed;
}

// ---------------------------------------------------------------------------------------------------------------------
// The login on the disk

std::optional<LoginFile> vendor_login_file(std::string_view provider) {
    if (provider == "codex") return LoginFile{{".codex"}, "auth.json", 077};
    if (provider == "grok") return LoginFile{{".grok"}, "auth.json", 077};
    if (provider == "muse") return LoginFile{{".config", "muse"}, "auth.json", 077};
    if (provider == "antigravity") return LoginFile{{".gemini", "antigravity-cli"}, "antigravity-oauth-token", 022};
    return std::nullopt;
}

bool vendor_login_whole(std::string_view provider, std::string_view raw, std::uint64_t now_ms) {
    const auto doc = peek::document(raw);
    if (!doc || doc->front() != '{') return false;
    if (provider == "codex") {
        const auto tokens = peek::member(*doc, "tokens");
        const auto key = peek::member(*doc, "OPENAI_API_KEY");
        return tokens && peek::is_text(peek::member(*doc, "auth_mode"), "chatgpt") &&
               (!key || *key == "null" || *key == "\"\"" || *key == "false") &&
               peek::some_string(peek::member(*tokens, "id_token")) &&
               peek::some_string(peek::member(*tokens, "access_token")) &&
               peek::some_string(peek::member(*tokens, "refresh_token"));
    }
    if (provider == "grok") return grok_login_whole(*doc, now_ms);
    if (provider == "muse") {
        const auto providers = peek::member(*doc, "providers");
        const auto meta = providers ? peek::member(*providers, "meta") : std::nullopt;
        return meta && peek::is_text(peek::member(*meta, "mechanism"), "oauth") &&
               peek::some_string(peek::member(*meta, "access_token"));
    }
    if (provider == "antigravity") {
        const auto token = peek::member(*doc, "token");
        return peek::some_string(peek::member(token ? *token : *doc, "access_token"));
    }
    return false;
}

bool same_address(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lowered(x) == lowered(y); });
}

int codex_personal_login(std::string_view raw, std::string_view email) {
    const auto doc = peek::document(raw);
    const auto tokens = doc ? peek::member(*doc, "tokens") : std::nullopt;
    const auto id = tokens ? peek::plain_string(peek::member(*tokens, "id_token")) : std::nullopt;
    if (!id) return login_status::kNoIdentity;
    const std::size_t first = id->find('.');
    if (first == std::string_view::npos) return login_status::kNoIdentity;
    const std::string_view rest = id->substr(first + 1);
    std::string claims;
    int out = login_status::kNoIdentity;
    if (base64url(rest.substr(0, rest.find('.')), claims)) {
        const auto body = peek::document(claims);
        const auto auth = body ? peek::member(*body, "https://api.openai.com/auth") : std::nullopt;
        const auto workspace = auth ? peek::plain_string(peek::member(*auth, "chatgpt_account_id")) : std::nullopt;
        const auto account = peek::plain_string(peek::member(*tokens, "account_id"));
        if (workspace && !workspace->empty() && account && *workspace == *account) {
            auto named = peek::member(*body, "email");
            if (!named || *named == "null") {
                const auto profile = peek::member(*body, "https://api.openai.com/profile");
                named = profile ? peek::member(*profile, "email") : std::nullopt;
            }
            const auto address = peek::plain_string(named);
            std::string plan(peek::plain_string(peek::member(*auth, "chatgpt_plan_type")).value_or(std::string_view()));
            for (char& c : plan) c = lowered(c);
            static constexpr std::array<std::string_view, 5> kPaid{"go", "plus", "pro", "prolite", "promax"};
            if (!address || !same_address(*address, email)) out = login_status::kOtherEmail;
            else if (std::find(kPaid.begin(), kPaid.end(), plan) != kPaid.end()) out = login_status::kOk;
            else out = plan == "free" ? login_status::kFreePlan : login_status::kNotPersonal;
        }
    }
    wipeBytes(claims);
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Claude

namespace {

bool claude_token(std::optional<std::string_view> value) {
    const auto t = peek::plain_string(value);
    return t && !t->empty() && t->size() < 32768 && isQueryBytes(*t);
}

}  // namespace

std::optional<ClaudeGrant> claude_grant(std::string_view file, std::uint64_t now_ms) {
    const auto doc = peek::document(file);
    const auto grant = doc ? peek::member(*doc, "claudeAiOauth") : std::nullopt;
    if (!grant || !claude_token(peek::member(*grant, "accessToken")) || !claude_token(peek::member(*grant, "refreshToken"))) {
        return std::nullopt;
    }
    const auto expires = peek::member(*grant, "expiresAt");
    if (!expires || (expires->front() != '-' && (expires->front() < '0' || expires->front() > '9'))) return std::nullopt;
    const double at = std::strtod(std::string(*expires).c_str(), nullptr);
    if (!std::isfinite(at) || at <= static_cast<double>(now_ms) || at > 9e15) return std::nullopt;
    // The scopes: a list of texts, inference among them.
    const auto scopes = peek::member(*grant, "scopes");
    if (!scopes || scopes->front() != '[') return std::nullopt;
    std::string_view rest = scopes->substr(1, scopes->size() - 2);
    bool inference = false;
    while (!rest.empty()) {
        while (!rest.empty() && (blank(rest.front()) || rest.front() == ',')) rest.remove_prefix(1);
        if (rest.empty()) break;
        const std::size_t end = rest.front() == '"' ? rest.find('"', 1) : std::string_view::npos;
        if (end == std::string_view::npos) return std::nullopt;
        inference = inference || rest.substr(1, end - 1) == "user:inference";
        rest.remove_prefix(end + 1);
    }
    if (!inference) return std::nullopt;
    return ClaudeGrant{*grant, static_cast<std::uint64_t>(at)};
}

std::string claude_status_email(std::string_view status) {
    const auto doc = peek::document(status);
    if (!doc) return {};
    const auto logged = peek::member(*doc, "loggedIn");
    if (!logged || *logged != "true" || !peek::is_text(peek::member(*doc, "authMethod"), "claude.ai") ||
        !peek::is_text(peek::member(*doc, "apiProvider"), "firstParty")) {
        return {};
    }
    const auto email = peek::plain_string(peek::member(*doc, "email"));
    if (!email || email->empty() || email->size() > 254) return {};
    for (const char c : *email) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 33 || u == 127) return {};
    }
    return std::string(*email);
}

SecretValue claude_login_record(std::string_view email, std::string_view grant, std::uint64_t obtained_at_ms) {
    // The email holds no quote, backslash or control byte (claude_status_email).
    std::string out;
    out.reserve(email.size() + grant.size() + 128);
    out += R"({"version":1,"email":")";
    out += email;
    out += R"(","credential":)";
    out += grant;
    out += R"(,"obtainedAt":)";
    out += std::to_string(obtained_at_ms);
    out += '}';
    SecretValue record{std::string_view(out)};
    wipeBytes(out);
    return record;
}

}  // namespace nexus::app::signin
