#include "config.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>

namespace nexus::config {
namespace {

bool is_lower_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alnum(char c) { return is_alpha(c) || is_digit(c); }

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string to_upper_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string trim_ascii(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool contains_any(std::string_view s, std::string_view chars) {
    return s.find_first_of(chars) != std::string_view::npos;
}

std::vector<std::string> split_char(std::string_view s, char delim) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        const size_t next = s.find(delim, pos);
        if (next == std::string_view::npos) {
            out.emplace_back(s.substr(pos));
            break;
        }
        out.emplace_back(s.substr(pos, next - pos));
        pos = next + 1;
    }
    return out;
}

std::string join_strings(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.append(sep);
        out += items[i];
    }
    return out;
}

// Civil calendar math (Howard Hinnant, public domain): exact UTC seconds without TZ races.
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= (m <= 2) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153U * (m + (m > 2 ? static_cast<unsigned>(-3) : 9U)) + 2U) / 5U + d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civil_from_days(int64_t z, int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    const unsigned mp = (5U * doy + 2U) / 153U;
    d = doy - (153U * mp + 2U) / 5U + 1U;
    m = mp + (mp < 10U ? 3U : static_cast<unsigned>(-9));
    y += (m <= 2U) ? 1 : 0;
}

unsigned days_in_month(int64_t y, unsigned m) {
    static constexpr unsigned mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) return 29;
    return mdays[m - 1];
}

bool parse_uint_exact(std::string_view s, unsigned& out) {
    if (s.empty()) return false;
    unsigned v = 0;
    for (char c : s) {
        if (!is_digit(c)) return false;
        v = v * 10U + static_cast<unsigned>(c - '0');
    }
    out = v;
    return true;
}

bool is_role_word(std::string_view s) { return s == "bench" || s == "runner" || s == "services"; }
bool is_tier_word(std::string_view s) { return s == "flash" || s == "pro" || s == "heavy" || s == "frontier"; }
bool is_api_word(std::string_view s) { return s == "openai" || s == "anthropic"; }
bool is_harness_word(std::string_view s) { return s == "opencode" || s == "claude" || s == "codex"; }
bool is_provider_word(std::string_view s) { return s == "latitude" || s == "aws"; }
bool is_market_word(std::string_view s) { return s == "on-demand" || s == "spot"; }
bool is_price_from_word(std::string_view s) { return s == "provider" || s == "recalled"; }

bool is_price_text(std::string_view s) {
    if (s.empty()) return false;
    const size_t dot = s.find('.');
    const std::string_view whole = (dot == std::string_view::npos) ? s : s.substr(0, dot);
    if (whole.empty() || whole.size() > 6) return false;
    for (char c : whole) {
        if (!is_digit(c)) return false;
    }
    if (dot != std::string_view::npos) {
        const std::string_view frac = s.substr(dot + 1);
        if (frac.empty() || frac.size() > 4) return false;
        for (char c : frac) {
            if (!is_digit(c)) return false;
        }
    }
    return true;
}

bool is_scope_target(std::string_view s) {
    constexpr std::string_view prefix = "https://github.com/";
    if (s.size() <= prefix.size() || s.substr(0, prefix.size()) != prefix) return false;
    const std::string_view rest = s.substr(prefix.size());
    const size_t slash = rest.find('/');
    auto valid_part = [](std::string_view p) {
        if (p.empty()) return false;
        for (char c : p) {
            if (!is_alnum(c) && c != '.' && c != '_' && c != '-') return false;
        }
        return true;
    };
    if (slash == std::string_view::npos) return valid_part(rest);
    const std::string_view owner = rest.substr(0, slash);
    const std::string_view repo = rest.substr(slash + 1);
    if (repo.find('/') != std::string_view::npos) return false;
    return valid_part(owner) && valid_part(repo);
}

bool is_scope_label(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (!is_alnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool is_scope_set(std::string_view s) {
    if (s.size() < 2 || s.size() > 32) return false;
    if (s[0] < 'a' || s[0] > 'z') return false;
    if (!is_lower_alnum(s.back())) return false;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        if (!is_lower_alnum(s[i]) && s[i] != '-') return false;
    }
    return true;
}

bool is_scope_group(std::string_view s) {
    if (s.empty()) return true;
    if (s[0] != '/' || s.size() < 2) return false;
    return is_scope_label(s.substr(1));
}

bool is_admin_account(std::string_view s) {
    if (s.empty() || s.size() > 20 || s[0] < 'a' || s[0] > 'z') return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_lower_alnum(s[i]) && s[i] != '-') return false;
    }
    return true;
}

bool is_admin_workflow(std::string_view s) {
    if (s.size() >= 5 && s.substr(s.size() - 4) == ".yml") {
        return is_scope_label(s.substr(0, s.size() - 4));
    }
    if (s.size() >= 6 && s.substr(s.size() - 5) == ".yaml") {
        return is_scope_label(s.substr(0, s.size() - 5));
    }
    return false;
}

bool is_dns_label(std::string_view s) {
    if (s.empty() || s.size() > 63) return false;
    if (!is_lower_alnum(s.front()) || !is_lower_alnum(s.back())) return false;
    for (char c : s) {
        if (!is_lower_alnum(c) && c != '-') return false;
    }
    return true;
}

bool is_plain_address(std::string_view s) {
    if (s.empty() || s.size() > 253) return false;
    if (!is_alnum(s[0]) && s[0] != '[') return false;
    for (size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (!is_alnum(c) && c != '.' && c != ':' && c != '%' && c != '[' && c != ']' && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

bool is_plain_user(std::string_view s) {
    if (s.empty()) return false;
    size_t end = s.size();
    if (s.back() == '$') {
        if (s.size() == 1) return false;
        --end;
    }
    if (end > 64) return false;
    if (!is_alnum(s[0]) && s[0] != '_') return false;
    for (size_t i = 1; i < end; ++i) {
        const char c = s[i];
        if (!is_alnum(c) && c != '_' && c != '.' && c != '-') return false;
    }
    return true;
}

bool is_plain_word_64(std::string_view s) {
    if (s.empty() || s.size() > 64) return false;
    if (!is_alnum(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (!is_alnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

struct PlainFactSpec {
    std::string_view kind;
    std::string_view field;
    bool (*shape)(std::string_view);
    std::string_view what;
};

constexpr PlainFactSpec kPlainFacts[] = {
    {"machine", "address", is_plain_address, "a host name or an IP address"},
    {"machine", "user", is_plain_user, "a login name"},
    {"machine", "os", is_plain_word_64, "one word"},
    {"machine", "arch", is_plain_word_64, "one word"},
    {"service", "seat", is_plain_word_64, "a seat's name"},
};

std::vector<std::string> unplain_facts(std::string_view kind_name, const Row& r) {
    std::vector<std::string> p;
    for (const auto& pf : kPlainFacts) {
        if (pf.kind != kind_name) continue;
        auto it = r.f.find(std::string(pf.field));
        if (it != r.f.end() && !it->second.empty() && !pf.shape(it->second)) {
            p.push_back(std::string(kind_name) + " " + r.name + ": --" + std::string(pf.field) + " " +
                        json_quote(it->second, false) + " is not " + std::string(pf.what));
        }
    }
    return p;
}

// Public IP / DNS canonicalization.
bool ipv4_in_cidr(const uint8_t ip[4], uint8_t a, uint8_t b, uint8_t c, uint8_t d, int prefix) {
    const uint32_t addr = (static_cast<uint32_t>(ip[0]) << 24) | (static_cast<uint32_t>(ip[1]) << 16) |
                          (static_cast<uint32_t>(ip[2]) << 8) | static_cast<uint32_t>(ip[3]);
    const uint32_t net = (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) |
                         (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d);
    const uint32_t mask = (prefix == 0) ? 0U : (0xFFFFFFFFU << (32 - prefix));
    return (addr & mask) == (net & mask);
}

bool ipv6_in_cidr(const uint8_t ip[16], const uint8_t net[16], int prefix) {
    int full = prefix / 8;
    int rem = prefix % 8;
    for (int i = 0; i < full; ++i) {
        if (ip[i] != net[i]) return false;
    }
    if (rem > 0) {
        const uint8_t mask = static_cast<uint8_t>(0xFFU << (8 - rem));
        if ((ip[full] & mask) != (net[full] & mask)) return false;
    }
    return true;
}

Status canonical_public(std::string_view fname, std::string_view raw, std::string& out) {
    const std::string s(raw);
    if (raw.find('%') != std::string_view::npos) {
        struct in6_addr addr6 {};
        const std::string without_zone = s.substr(0, raw.find('%'));
        if (::inet_pton(AF_INET6, without_zone.c_str(), &addr6) == 1) {
            return Status::Refused("--" + std::string(fname) + " " + json_quote(raw, false) +
                                   ": want an address without a zone");
        }
    }
    struct in_addr addr4 {};
    if (::inet_pton(AF_INET, s.c_str(), &addr4) == 1) {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(&addr4);
        const char* bad_cidr = nullptr;
        const char* bad_what = nullptr;
        if (ipv4_in_cidr(b, 100, 64, 0, 0, 10)) { bad_cidr = "100.64.0.0/10"; bad_what = "the tailnet's CGNAT range"; }
        else if (ipv4_in_cidr(b, 10, 0, 0, 0, 8)) { bad_cidr = "10.0.0.0/8"; bad_what = "a private range"; }
        else if (ipv4_in_cidr(b, 172, 16, 0, 0, 12)) { bad_cidr = "172.16.0.0/12"; bad_what = "a private range"; }
        else if (ipv4_in_cidr(b, 192, 168, 0, 0, 16)) { bad_cidr = "192.168.0.0/16"; bad_what = "a private range"; }
        else if (ipv4_in_cidr(b, 127, 0, 0, 0, 8)) { bad_cidr = "127.0.0.0/8"; bad_what = "the loopback range"; }
        else if (ipv4_in_cidr(b, 169, 254, 0, 0, 16)) { bad_cidr = "169.254.0.0/16"; bad_what = "the link-local range"; }
        else if (ipv4_in_cidr(b, 0, 0, 0, 0, 8)) { bad_cidr = "0.0.0.0/8"; bad_what = "the unspecified range"; }
        if (bad_cidr != nullptr) {
            return Status::Refused("--" + std::string(fname) + " " + json_quote(raw, false) + ": not public: in " +
                                   bad_cidr + ", " + bad_what + "; want the address the internet reaches the machine at");
        }
        char buf[INET_ADDRSTRLEN];
        if (::inet_ntop(AF_INET, &addr4, buf, sizeof(buf)) != nullptr) {
            out = buf;
            return Status::Ok();
        }
    }
    struct in6_addr addr6 {};
    if (::inet_pton(AF_INET6, s.c_str(), &addr6) == 1) {
        const uint8_t* b = addr6.s6_addr;
        bool is_v4_mapped = true;
        for (int i = 0; i < 10; ++i) {
            if (b[i] != 0) { is_v4_mapped = false; break; }
        }
        if (is_v4_mapped && b[10] == 0xFF && b[11] == 0xFF) {
            const uint8_t* v4 = b + 12;
            const char* bad_cidr = nullptr;
            const char* bad_what = nullptr;
            if (ipv4_in_cidr(v4, 100, 64, 0, 0, 10)) { bad_cidr = "100.64.0.0/10"; bad_what = "the tailnet's CGNAT range"; }
            else if (ipv4_in_cidr(v4, 10, 0, 0, 0, 8)) { bad_cidr = "10.0.0.0/8"; bad_what = "a private range"; }
            else if (ipv4_in_cidr(v4, 172, 16, 0, 0, 12)) { bad_cidr = "172.16.0.0/12"; bad_what = "a private range"; }
            else if (ipv4_in_cidr(v4, 192, 168, 0, 0, 16)) { bad_cidr = "192.168.0.0/16"; bad_what = "a private range"; }
            else if (ipv4_in_cidr(v4, 127, 0, 0, 0, 8)) { bad_cidr = "127.0.0.0/8"; bad_what = "the loopback range"; }
            else if (ipv4_in_cidr(v4, 169, 254, 0, 0, 16)) { bad_cidr = "169.254.0.0/16"; bad_what = "the link-local range"; }
            else if (ipv4_in_cidr(v4, 0, 0, 0, 0, 8)) { bad_cidr = "0.0.0.0/8"; bad_what = "the unspecified range"; }
            if (bad_cidr != nullptr) {
                return Status::Refused("--" + std::string(fname) + " " + json_quote(raw, false) + ": not public: in " +
                                       bad_cidr + ", " + bad_what + "; want the address the internet reaches the machine at");
            }
        } else {
            static constexpr uint8_t fc00[16] = {0xfc, 0};
            static constexpr uint8_t loopback6[16] = {0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1};
            static constexpr uint8_t fe80[16] = {0xfe, 0x80, 0};
            static constexpr uint8_t unspec6[16] = {0};
            const char* bad_cidr = nullptr;
            const char* bad_what = nullptr;
            if (ipv6_in_cidr(b, fc00, 7)) { bad_cidr = "fc00::/7"; bad_what = "a private range (unique local)"; }
            else if (ipv6_in_cidr(b, loopback6, 128)) { bad_cidr = "::1/128"; bad_what = "the loopback address"; }
            else if (ipv6_in_cidr(b, fe80, 10)) { bad_cidr = "fe80::/10"; bad_what = "the link-local range"; }
            else if (ipv6_in_cidr(b, unspec6, 128)) { bad_cidr = "::/128"; bad_what = "the unspecified address"; }
            if (bad_cidr != nullptr) {
                return Status::Refused("--" + std::string(fname) + " " + json_quote(raw, false) + ": not public: in " +
                                       bad_cidr + ", " + bad_what + "; want the address the internet reaches the machine at");
            }
        }
        char buf[INET6_ADDRSTRLEN];
        if (::inet_ntop(AF_INET6, &addr6, buf, sizeof(buf)) != nullptr) {
            out = buf;
            return Status::Ok();
        }
    }
    const auto labels = split_char(raw, '.');
    bool ok = raw.size() <= 253 && !labels.empty();
    if (ok) {
        bool all_digits = true;
        for (char c : labels.back()) {
            if (!is_digit(c)) { all_digits = false; break; }
        }
        if (all_digits) ok = false;
        for (const auto& l : labels) {
            if (!is_dns_label(l)) { ok = false; break; }
        }
    }
    if (!ok) {
        return Status::Refused("--" + std::string(fname) + " " + json_quote(raw, false) +
                               ": want an IP address or a DNS name of lower-case labels (RFC 1123)");
    }
    out = s;
    return Status::Ok();
}

Status canonical_env(std::string_view fname, std::string_view raw, std::string& out) {
    if (raw.empty()) {
        out = "{}";
        return Status::Ok();
    }
    Json j;
    std::string err;
    if (raw.front() != '{' || !json_parse(raw, j, err) || j.kind != JsonKind::Object) {
        return Status::Refused("--" + std::string(fname) +
                               ": want a JSON object of NAME to value strings: '{\"NAME\":\"value\"}'");
    }
    std::map<std::string, std::string> m;
    for (const auto& kv : j.obj) {
        if (kv.second.kind != JsonKind::String) {
            return Status::Refused("--" + std::string(fname) +
                                   ": want a JSON object of NAME to value strings: '{\"NAME\":\"value\"}'");
        }
        m[kv.first] = kv.second.str;
    }
    for (const auto& kv : m) {
        if (!is_env_name(kv.first)) {
            return Status::Refused("--" + std::string(fname) + " name " + json_quote(kv.first, false) +
                                   ": want letters, digits and underscores, not starting with a digit (^[A-Za-z_][A-Za-z0-9_]*$)");
        }
    }
    out = json_marshal_string_map(m);
    return Status::Ok();
}

Status canonical_scopes(std::string_view fname, std::string_view raw, std::string& out) {
    std::vector<RunnerScope> ws;
    std::string err;
    if (!parse_scopes(raw, ws, err)) {
        return Status::Refused("--" + std::string(fname) + " " + err);
    }
    std::vector<std::string> parts;
    for (const auto& w : ws) {
        if (!w.set.empty() && fname != "runner_scopes") {
            return Status::Refused("--" + std::string(fname) + " " + w.url + w.suffix() +
                                   ": a set (@<set>) is runner_scopes' only");
        }
        std::string s = w.url + "=" + std::to_string(w.count);
        if (!w.labels.empty()) s += ":" + join_strings(w.labels, "+");
        s += w.suffix();
        parts.push_back(std::move(s));
    }
    out = join_strings(parts, ",");
    return Status::Ok();
}

Status canonical_admins(std::string_view fname, std::string_view raw, std::string& out) {
    std::vector<AdminRunner> ws;
    std::string err;
    if (!parse_admins(raw, ws, err)) {
        return Status::Refused("--" + std::string(fname) + " " + err);
    }
    std::vector<std::string> parts;
    for (const auto& w : ws) {
        parts.push_back(w.url + "=" + w.account + ":" + join_strings(w.labels, "+") + "@" + w.file);
    }
    out = join_strings(parts, ",");
    return Status::Ok();
}

bool valid_http_url(std::string_view raw) {
    if (contains_any(raw, " \t\r\n?#")) return false;
    std::string_view rest;
    if (raw.size() >= 8 && raw.substr(0, 8) == "https://") {
        rest = raw.substr(8);
    } else if (raw.size() >= 7 && raw.substr(0, 7) == "http://") {
        rest = raw.substr(7);
    } else {
        return false;
    }
    const size_t slash = rest.find('/');
    const std::string_view authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string_view::npos) return false;
    for (char c : raw) {
        if (static_cast<unsigned char>(c) < 0x20U) return false;
    }
    return true;
}

std::string field_val(const Row& r, std::string_view key) {
    auto it = r.f.find(std::string(key));
    return (it == r.f.end()) ? "" : it->second;
}

Status check_admins(const Row& r) {
    std::vector<AdminRunner> admins;
    std::string err;
    if (!parse_admins(field_val(r, "windows_admin_runners"), admins, err)) {
        return Status::Ok();
    }
    std::vector<std::string> p;
    const std::string user = field_val(r, "user");
    for (const auto& a : admins) {
        if (to_lower_ascii(a.account) == to_lower_ascii(user)) {
            p.push_back("machine " + r.name + ": admin runner account " + a.account +
                        " is the machine's user; give the runner its own account");
        }
    }
    for (const auto& c : admin_clashes({r}, "")) {
        p.push_back(c.msg);
    }
    if (!p.empty()) return Status::Refused(join_strings(p, "; "));
    return Status::Ok();
}

Status check_machine(const Row& r) {
    std::vector<std::string> p = unplain_facts("machine", r);
    Status s = check_admins(r);
    if (!s.ok()) p.push_back(s.msg);
    if (!p.empty()) return Status::Refused(join_strings(p, "; "));
    return Status::Ok();
}

Status check_service(const Row& r) {
    std::vector<std::string> p = unplain_facts("service", r);
    std::vector<std::string> argv;
    Json j;
    std::string err;
    if (json_parse(field_val(r, "argv"), j, err) && j.kind == JsonKind::Array) {
        for (const auto& el : j.arr) {
            if (el.kind == JsonKind::String) argv.push_back(el.str);
        }
    }
    const std::string every_s = field_val(r, "every");
    const long every = std::strtol(every_s.c_str(), nullptr, 10);
    const auto clk = fetch_on_clock(argv);
    if (!clk.first.empty() && (!clk.second.empty() || every > 0)) {
        const std::string how = !clk.second.empty() ? clk.second : ("--every " + every_s);
        p.push_back("service " + r.name + " fetches on a clock (" + clk.first + " with " + how +
                    "); fetch on an event (a push) or once per job, never on a clock: drop " + how +
                    " and run it from the job or the hook that needs it");
    }
    const std::string keepalive = field_val(r, "keepalive");
    if (every_s != "0" && keepalive == "true") {
        p.push_back("service " + r.name + " has --every " + every_s +
                    " and --keepalive true; a service runs every n seconds or is kept alive, so set one: --every 0 or --keepalive false");
    } else if (every_s == "0" && keepalive != "true") {
        p.push_back("service " + r.name +
                    " has neither --every nor --keepalive; want --every <seconds> or --keepalive true");
    }
    if (!field_val(r, "keys").empty() && field_val(r, "seat").empty()) {
        p.push_back("service " + r.name + " names secrets (--keys " + field_val(r, "keys") +
                    ") and no --seat to open them from");
    }
    if (!p.empty()) return Status::Refused(join_strings(p, "; "));
    return Status::Ok();
}

Status check_friend(const Row& r) {
    std::vector<std::string> p;
    auto wit = r.f.find("width");
    if (wit != r.f.end() && wit->second == "0") {
        p.push_back("friend " + r.name +
                    " has --width 0; a friend works at least one card at once: --width 1 or more");
    }
    auto tit = r.f.find("tiers");
    if (tit != r.f.end() && tit->second.empty()) {
        p.push_back("friend " + r.name + " has no --tiers; want a comma list of flash, pro, heavy, frontier");
    }
    if (!p.empty()) return Status::Refused(join_strings(p, "; "));
    return Status::Ok();
}

Status check_rented(const Row& r) {
    std::vector<std::string> p;
    for (const char* f : {"purpose", "rented_by", "rented_at"}) {
        if (field_val(r, f).empty()) {
            p.push_back("rented " + r.name + " has no --" + f + "; give --" + f + " <value>");
        }
    }
    const std::string ret = field_val(r, "return_by");
    const std::string rat = field_val(r, "rented_at");
    if (!ret.empty() && ret < rat) {
        p.push_back("rented " + r.name + ": --return_by " + ret + " is before --rented_at " + rat +
                    "; give a later --return_by");
    }
    const std::string price = field_val(r, "price");
    const std::string pfrom = field_val(r, "price_from");
    if (price.empty() != pfrom.empty()) {
        p.push_back("rented " + r.name +
                    ": --price and --price_from go together; give --price <usd-per-hour> --price_from provider|recalled (provider: read from the provider; recalled: not read), or neither");
    }
    const std::string prov = field_val(r, "provider");
    const std::string mkt = field_val(r, "market");
    if (!mkt.empty() && prov != "aws") {
        p.push_back("rented " + r.name + ": --market is an aws box's, and its --provider is " + prov +
                    "; set --market ''");
    }
    if (mkt.empty() && prov == "aws") {
        p.push_back("rented " + r.name + " is at aws and has no --market; give --market on-demand|spot");
    }
    if (!field_val(r, "spot_request").empty() && mkt != "spot") {
        p.push_back("rented " + r.name + ": --spot_request is a spot box's, and its --market is " +
                    json_quote(mkt, false) + "; set --market spot or --spot_request ''");
    }
    if (!p.empty()) return Status::Refused(join_strings(p, "; "));
    return Status::Ok();
}

const std::map<std::string, Kind>& kind_table() {
    static const std::map<std::string, Kind>* kKinds = new std::map<std::string, Kind>{
        {"machine",
         {"machine",
          "machines",
          {
              {"address", "text", false, "", false, false, false, nullptr, "", ""},
              {"public", "public", false, "", true, false, false, nullptr, "", ""},
              {"user", "text", true, "", false, false, false, nullptr, "", ""},
              {"os", "text", false, "", false, false, false, nullptr, "", ""},
              {"arch", "text", false, "", false, false, false, nullptr, "", ""},
              {"cores", "int", false, "", true, false, false, nullptr, "", ""},
              {"roles", "list", false, "bench", false, false, false, is_role_word, "^(bench|runner|services)$", ""},
              {"routes", "list", false, "", false, false, false, is_name_pattern, "^[a-z0-9][a-z0-9-]*$", ""},
              {"runners", "int", false, "", false, false, false, nullptr, "", ""},
              {"runner_scopes", "scopes", false, "", false, false, false, nullptr, "", ""},
              {"windows_runners", "scopes", false, "", false, false, false, nullptr, "", ""},
              {"windows_admin_runners", "admins", false, "", false, false, false, nullptr, "", ""},
              {"runner_env", "env", false, "{}", false, false, false, nullptr, "", ""},
              {"note", "text", false, "", false, true, true, nullptr, "", ""},
          },
          {},
          "",
          check_machine}},
        {"service",
         {"service",
          "services",
          {
              {"machine", "ref", true, "", false, false, false, nullptr, "", ""},
              {"argv", "argv", true, "", false, false, false, nullptr, "", ""},
              {"seat", "text", false, "", false, false, false, nullptr, "", ""},
              {"keys", "list", false, "", false, false, false, is_env_name, "^[A-Za-z_][A-Za-z0-9_]*$", ""},
              {"every", "int", false, "", false, false, false, nullptr, "", ""},
              {"keepalive", "bool", false, "", false, false, false, nullptr, "", ""},
              {"enabled", "bool", false, "true", false, false, false, nullptr, "", ""},
              {"env", "env", false, "{}", false, false, false, nullptr, "", ""},
              {"log", "path", false, "", false, false, false, nullptr, "", ""},
          },
          {},
          "",
          check_service}},
        {"harness",
         {"harness",
          "harnesses",
          {{"display_name", "text", true, "", false, false, true, nullptr, "", ""}},
          {},
          "",
          nullptr}},
        {"friend",
         {"friend",
          "friends",
          {
              {"harness", "text", true, "", false, false, false, nullptr, "", ""},
              {"model", "text", false, "", false, false, false, nullptr, "", ""},
              {"pronouns", "text", false, "", true, false, false, nullptr, "", ""},
              {"note", "text", false, "", false, true, true, nullptr, "", ""},
              {"enabled", "bool", false, "true", false, false, false, nullptr, "", ""},
          },
          {
              {"width", "int", false, "", false, false, false, nullptr, "", ""},
              {"tiers", "list", false, "", false, false, false, is_tier_word, "^(flash|pro|heavy|frontier)$",
               "<flash,frontier,heavy,pro>"},
          },
          "--width (at least 1) and --tiers write the width and tiers columns nova-sprint reads, and nothing shows them; each is kept only until nova-sprint reads widths and tiers from its own store, and is removed in the release that drops the columns.\n",
          check_friend}},
        {"provider",
         {"provider",
          "providers",
          {
              {"url", "url", true, "", false, false, false, nullptr, "", ""},
              {"api", "word", true, "", false, false, false, is_api_word, "openai|anthropic", ""},
              {"key", "secret", false, "", false, false, false, nullptr, "", ""},
              {"models_url", "url", false, "", false, false, false, nullptr, "", ""},
              {"balance_url", "url", false, "", false, false, false, nullptr, "", ""},
              {"concurrency", "int", false, "", false, false, false, nullptr, "", ""},
              {"note", "text", false, "", false, true, true, nullptr, "", ""},
              {"enabled", "bool", false, "true", false, false, false, nullptr, "", ""},
          },
          {},
          "",
          nullptr}},
        {"model",
         {"model",
          "models",
          {
              {"harness", "word", false, "opencode", false, false, false, is_harness_word, "opencode|claude|codex", ""},
              {"price_in", "int", false, "", true, false, false, nullptr, "", "<micro-usd-per-mtok|default>"},
              {"price_out", "int", false, "", true, false, false, nullptr, "", "<micro-usd-per-mtok|default>"},
              {"price_cache_read", "int", false, "", true, false, false, nullptr, "", "<micro-usd-per-mtok|default>"},
              {"machine", "ref", false, "", false, false, false, nullptr, "", ""},
              {"note", "text", false, "", false, true, true, nullptr, "", ""},
              {"enabled", "bool", false, "true", false, false, false, nullptr, "", ""},
          },
          {},
          "",
          nullptr}},
        {"rented",
         {"rented",
          "rented",
          {
              {"provider", "word", true, "", false, false, false, is_provider_word, "latitude|aws", ""},
              {"provider_id", "text", false, "", false, false, false, nullptr, "", ""},
              {"market", "word", false, "", false, false, false, is_market_word, "on-demand|spot", ""},
              {"spot_request", "text", false, "", false, false, false, nullptr, "", ""},
              {"address", "text", false, "", false, false, false, nullptr, "", ""},
              {"user", "text", false, "", false, false, false, nullptr, "", ""},
              {"price", "price", false, "", false, false, false, nullptr, "", ""},
              {"price_from", "word", false, "", false, false, false, is_price_from_word, "provider|recalled", ""},
              {"purpose", "text", true, "", false, true, true, nullptr, "", ""},
              {"rented_by", "text", true, "", false, false, false, nullptr, "", ""},
              {"rented_at", "time", true, "", false, false, false, nullptr, "", ""},
              {"return_by", "time", false, "", false, false, false, nullptr, "", ""},
          },
          {},
          "",
          check_rented}},
    };
    return *kKinds;
}

std::string placeholder_for(const Field& f) {
    if (!f.hint.empty()) return f.hint;
    if (f.typ == "word") return "<" + f.word_desc + ">";
    static const std::map<std::string, std::string> ph = {
        {"int", "<n>"},
        {"bool", "<true|false>"},
        {"list", "<a,b>"},
        {"argv", "<json-array>"},
        {"env", "<json-object>"},
        {"path", "<path>"},
        {"ref", "<machine>"},
        {"public", "<addr>"},
        {"scopes", "<url=n[:label+label],...>"},
        {"admins", "<url=account:label[+label]@workflow,...>"},
        {"price", "<usd-per-hour>"},
        {"time", "<rfc3339>"},
        {"url", "<url>"},
        {"secret", "<secret-name>"},
    };
    auto it = ph.find(f.typ);
    return (it == ph.end()) ? "<text>" : it->second;
}

std::string registry_verb(const Kind& k) { return "nexus_registry " + k.name + " list"; }

const std::vector<std::pair<std::string, std::string>>& verb_help_table() {
    static const std::vector<std::pair<std::string, std::string>> kHelp = {
        {"friend watch",
         "nova-config friend watch [--output <path>]\nPrints the friend directory as one JSON line now and after each committed friend or harness write, until the store fails; --output replaces that file atomically instead.\n"},
        {"history",
         "nova-config history [<kind> [<name>]] [--since <duration|RFC3339>] [--max <n>] [--json]\nPrints the writes, newest first, --max of them (default 20, 0 for all; more=true says rows were left out); --since is a duration back from now (90m, 24h, 7d) or an RFC 3339 time.\n"},
        {"inventory",
         "nova-config inventory [--list | --host <name>]\nPrints Ansible's dynamic inventory as JSON; the groups are all, bench, runner and services.\n"},
        {"schema",
         "nova-config schema\nPrints schema.sql: apply it with: nova-config schema | PGPASSWORD=\"$NOVA_PG_PASSWORD\" psql \"$NOVA_PG_DSN\"\n"},
        {"help", "nova-config help [<verb>]\n"},
    };
    return kHelp;
}

bool parse_duration_go(std::string_view s, int64_t& out_ns) {
    if (s.empty()) return false;
    size_t i = 0;
    bool neg = false;
    if (s[i] == '-' || s[i] == '+') {
        neg = (s[i] == '-');
        ++i;
    }
    if (i >= s.size()) return false;
    double total_ns = 0.0;
    while (i < s.size()) {
        if (!is_digit(s[i]) && s[i] != '.') return false;
        const size_t num_start = i;
        bool seen_dot = false;
        while (i < s.size() && (is_digit(s[i]) || (s[i] == '.' && !seen_dot))) {
            if (s[i] == '.') seen_dot = true;
            ++i;
        }
        const std::string num_str(s.substr(num_start, i - num_start));
        if (num_str == ".") return false;
        const double val = std::strtod(num_str.c_str(), nullptr);
        if (i >= s.size()) return false;
        size_t ustart = i;
        while (i < s.size() && !is_digit(s[i]) && s[i] != '.') ++i;
        const std::string_view unit = s.substr(ustart, i - ustart);
        double mult = 0.0;
        if (unit == "ns") mult = 1.0;
        else if (unit == "us" || unit == "\xc2\xb5s" || unit == "\xce\xbcs") mult = 1e3;
        else if (unit == "ms") mult = 1e6;
        else if (unit == "s") mult = 1e9;
        else if (unit == "m") mult = 60.0 * 1e9;
        else if (unit == "h") mult = 3600.0 * 1e9;
        else return false;
        total_ns += val * mult;
    }
    if (neg) total_ns = -total_ns;
    out_ns = static_cast<int64_t>(total_ns);
    return true;
}

std::string utf8_prefix_runes(std::string_view s, size_t max_runes) {
    size_t count = 0;
    size_t i = 0;
    while (i < s.size() && count < max_runes) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        size_t adv = 1;
        if ((b & 0xE0U) == 0xC0U) adv = 2;
        else if ((b & 0xF0U) == 0xE0U) adv = 3;
        else if ((b & 0xF8U) == 0xF0U) adv = 4;
        if (i + adv > s.size()) adv = 1;
        i += adv;
        ++count;
    }
    if (i < s.size()) {
        return std::string(s.substr(0, i)) + "...";
    }
    return std::string(s);
}

}  // namespace

std::string Status::format_usage() const {
    std::string line = "nova-config";
    std::string run = "nova-config help";
    if (!verb.empty()) {
        line += " " + verb;
        run = "nova-config " + verb + " -h";
    }
    line += ": " + msg;
    if (!hint.empty()) line += "; " + hint;
    return line + "; run: " + run;
}

bool parse_rfc3339(std::string_view s, Timestamp& out) {
    // YYYY-MM-DDTHH:MM:SS[.frac](Z|+HH:MM|-HH:MM)
    if (s.size() < 20) return false;
    if (s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':') return false;
    unsigned y = 0, m = 0, d = 0, hh = 0, mm = 0, ss = 0;
    if (!parse_uint_exact(s.substr(0, 4), y) || !parse_uint_exact(s.substr(5, 2), m) ||
        !parse_uint_exact(s.substr(8, 2), d) || !parse_uint_exact(s.substr(11, 2), hh) ||
        !parse_uint_exact(s.substr(14, 2), mm) || !parse_uint_exact(s.substr(17, 2), ss)) {
        return false;
    }
    if (m < 1 || m > 12 || d < 1 || d > days_in_month(static_cast<int64_t>(y), m)) return false;
    if (hh > 23 || mm > 59 || ss > 59) return false;
    size_t pos = 19;
    int32_t nsec = 0;
    if (pos < s.size() && s[pos] == '.') {
        ++pos;
        const size_t fstart = pos;
        while (pos < s.size() && is_digit(s[pos])) ++pos;
        const size_t flen = pos - fstart;
        if (flen == 0 || flen > 9) return false;
        unsigned frac = 0;
        if (!parse_uint_exact(s.substr(fstart, flen), frac)) return false;
        for (size_t k = flen; k < 9; ++k) frac *= 10U;
        nsec = static_cast<int32_t>(frac);
    }
    if (pos >= s.size()) return false;
    int64_t tz_offset = 0;
    if (s[pos] == 'Z') {
        if (pos + 1 != s.size()) return false;
    } else if (s[pos] == '+' || s[pos] == '-') {
        const int sign = (s[pos] == '+') ? 1 : -1;
        if (pos + 6 != s.size() || s[pos + 3] != ':') return false;
        unsigned th = 0, tm = 0;
        if (!parse_uint_exact(s.substr(pos + 1, 2), th) || !parse_uint_exact(s.substr(pos + 4, 2), tm)) {
            return false;
        }
        if (th > 23 || tm > 59) return false;
        tz_offset = sign * (static_cast<int64_t>(th) * 3600 + static_cast<int64_t>(tm) * 60);
    } else {
        return false;
    }
    const int64_t days = days_from_civil(static_cast<int64_t>(y), m, d);
    out.sec = days * 86400 + static_cast<int64_t>(hh) * 3600 + static_cast<int64_t>(mm) * 60 +
              static_cast<int64_t>(ss) - tz_offset;
    out.nsec = nsec;
    return true;
}

std::string format_rfc3339(Timestamp t, bool nano) {
    int64_t days = t.sec / 86400;
    int64_t rem = t.sec % 86400;
    if (rem < 0) {
        rem += 86400;
        --days;
    }
    int64_t y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(days, y, m, d);
    const unsigned hh = static_cast<unsigned>(rem / 3600);
    const unsigned mm = static_cast<unsigned>((rem % 3600) / 60);
    const unsigned ss = static_cast<unsigned>(rem % 60);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04lld-%02u-%02uT%02u:%02u:%02u",
                  static_cast<long long>(y), m, d, hh, mm, ss);
    std::string out(buf);
    if (nano && t.nsec > 0) {
        char nbuf[16];
        std::snprintf(nbuf, sizeof(nbuf), ".%09d", t.nsec);
        std::string f(nbuf);
        while (!f.empty() && f.back() == '0') f.pop_back();
        if (f.size() > 1) out += f;
    }
    out.push_back('Z');
    return out;
}

bool parse_since(std::string_view s, Timestamp now, Timestamp& out, std::string& err) {
    if (parse_rfc3339(s, out)) return true;
    bool is_days = false;
    std::string dur(s);
    if (!dur.empty() && dur.back() == 'd') {
        is_days = true;
        dur.back() = 'h';
    }
    int64_t ns = 0;
    if (!parse_duration_go(dur, ns)) {
        err = "--since " + json_quote(s, false) +
              ": want a duration such as 90m, 24h or 7d, or an RFC 3339 time";
        return false;
    }
    if (is_days) ns *= 24;
    if (ns <= 0) {
        err = "--since " + json_quote(s, false) +
              ": want a duration such as 90m, 24h or 7d, or an RFC 3339 time";
        return false;
    }
    const int64_t now_ns = now.sec * 1000000000LL + now.nsec;
    const int64_t res_ns = now_ns - ns;
    out.sec = res_ns / 1000000000LL;
    out.nsec = static_cast<int32_t>(res_ns % 1000000000LL);
    if (out.nsec < 0) {
        out.nsec += 1000000000;
        --out.sec;
    }
    return true;
}

Timestamp wall_now() {
    const auto now = std::chrono::system_clock::now();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    Timestamp t;
    t.sec = ns / 1000000000LL;
    t.nsec = static_cast<int32_t>(ns % 1000000000LL);
    if (t.nsec < 0) {
        t.nsec += 1000000000;
        --t.sec;
    }
    return t;
}

bool is_name_pattern(std::string_view s) {
    if (s.empty() || !is_lower_alnum(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_lower_alnum(s[i]) && s[i] != '-') return false;
    }
    return true;
}

bool is_env_name(std::string_view s) {
    if (s.empty() || (!is_alpha(s[0]) && s[0] != '_')) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_alnum(s[i]) && s[i] != '_') return false;
    }
    return true;
}

bool is_model_name(std::string_view s) {
    const size_t slash = s.find('/');
    if (slash == std::string_view::npos) return false;
    if (!is_name_pattern(s.substr(0, slash))) return false;
    const std::string_view rest = s.substr(slash + 1);
    if (rest.empty()) return false;
    for (const auto& part : split_char(rest, '/')) {
        if (part.empty()) return false;
        for (char c : part) {
            if (!is_alnum(c) && c != '_' && c != '.' && c != ':' && c != '-') return false;
        }
    }
    return true;
}

bool is_job_scope(std::string_view s) {
    const size_t dot = s.find('.');
    if (dot == std::string_view::npos || dot == 0) return false;
    for (size_t i = 0; i < dot; ++i) {
        if (!is_digit(s[i])) return false;
    }
    const std::string_view rest = s.substr(dot + 1);
    if (rest.empty() || rest.size() > 128 || !is_alnum(rest[0])) return false;
    for (size_t i = 1; i < rest.size(); ++i) {
        const char c = rest[i];
        if (!is_alnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool is_job_name(std::string_view s) {
    if (s.empty() || s.size() > 48 || !is_lower_alnum(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_lower_alnum(s[i]) && s[i] != '_' && s[i] != '-') return false;
    }
    return true;
}

bool is_job_id(std::string_view s) {
    if (s.empty() || s.size() > 64 || !is_alnum(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_alnum(s[i]) && s[i] != '_' && s[i] != '-') return false;
    }
    return true;
}

const Kind* find_kind(std::string_view name) {
    const auto& kt = kind_table();
    auto it = kt.find(std::string(name));
    return (it == kt.end()) ? nullptr : &it->second;
}

const std::vector<std::string>& kind_order() {
    static const std::vector<std::string> kOrder = {
        "machine", "service", "friend", "harness", "provider", "model", "rented"};
    return kOrder;
}

const std::vector<std::string>& kind_ops() {
    static const std::vector<std::string> kOps = {"list", "show", "add", "set", "remove"};
    return kOps;
}

Status Field::canonical(std::string_view raw_in, std::string& out) const {
    const std::string raw = trim_ascii(raw_in);
    if (typ == "int") {
        if (nullable && raw == "default") {
            out.clear();
            return Status::Ok();
        }
        if (raw.empty()) {
            return Status::Refused("--" + name + " " + json_quote(raw, false) + ": want a non-negative integer");
        }
        size_t i = 0;
        if (raw[0] == '+') i = 1;
        if (i >= raw.size()) {
            return Status::Refused("--" + name + " " + json_quote(raw, false) + ": want a non-negative integer");
        }
        int64_t val = 0;
        for (; i < raw.size(); ++i) {
            if (!is_digit(raw[i])) {
                return Status::Refused("--" + name + " " + json_quote(raw, false) + ": want a non-negative integer");
            }
            val = val * 10 + (raw[i] - '0');
            if (val > 2147483647LL) {
                return Status::Refused("--" + name + " " + json_quote(raw, false) + ": want a non-negative integer");
            }
        }
        out = std::to_string(val);
        return Status::Ok();
    }
    if (typ == "bool") {
        if (raw == "1" || raw == "t" || raw == "T" || raw == "TRUE" || raw == "true" || raw == "True") {
            out = "true";
            return Status::Ok();
        }
        if (raw == "0" || raw == "f" || raw == "F" || raw == "FALSE" || raw == "false" || raw == "False") {
            out = "false";
            return Status::Ok();
        }
        return Status::Refused("--" + name + " " + json_quote(raw, false) + ": want true or false");
    }
    if (typ == "list") {
        std::vector<std::string> words;
        size_t pos = 0;
        while (pos < raw.size()) {
            while (pos < raw.size() && (raw[pos] == ',' || raw[pos] == ' ' || raw[pos] == '\t')) ++pos;
            if (pos >= raw.size()) break;
            const size_t start = pos;
            while (pos < raw.size() && raw[pos] != ',' && raw[pos] != ' ' && raw[pos] != '\t') ++pos;
            words.push_back(raw.substr(start, pos - start));
        }
        std::sort(words.begin(), words.end());
        words.erase(std::unique(words.begin(), words.end()), words.end());
        for (const auto& w : words) {
            if (word_fn != nullptr && !word_fn(w)) {
                return Status::Refused("--" + name + " " + json_quote(w, false) +
                                       ": want a comma list of words matching " + word_desc);
            }
        }
        out = join_strings(words, ",");
        return Status::Ok();
    }
    if (typ == "argv") {
        Json j;
        std::string err;
        if (raw.empty() || raw[0] != '[' || !json_parse(raw, j, err) || j.kind != JsonKind::Array || j.arr.empty()) {
            return Status::Refused("--" + name +
                                   ": want the command as a JSON array of strings, the program first: '[\"/path/prog\",\"--flag\",\"v\"]'");
        }
        std::vector<std::string> words;
        words.reserve(j.arr.size());
        for (const auto& el : j.arr) {
            if (el.kind != JsonKind::String) {
                return Status::Refused("--" + name +
                                       ": want the command as a JSON array of strings, the program first: '[\"/path/prog\",\"--flag\",\"v\"]'");
            }
            words.push_back(el.str);
        }
        if (words[0].empty()) {
            return Status::Refused("--" + name +
                                   ": want the command as a JSON array of strings, the program first: '[\"/path/prog\",\"--flag\",\"v\"]'");
        }
        out = json_marshal_string_array(words);
        return Status::Ok();
    }
    if (typ == "env") {
        return canonical_env(name, raw, out);
    }
    if (typ == "path") {
        if (!raw.empty() && raw[0] != '/' && raw.substr(0, 2) != "~/") {
            return Status::Refused("--" + name + " " + json_quote(raw, false) +
                                   ": want an absolute path or one starting ~/");
        }
    } else if (typ == "ref") {
        if (!raw.empty() && !is_name_pattern(raw)) {
            return Status::Refused("--" + name + " " + json_quote(raw, false) + ": want the name of a machine row");
        }
    } else if (typ == "public") {
        if (!raw.empty()) return canonical_public(name, raw, out);
    } else if (typ == "scopes") {
        return canonical_scopes(name, raw, out);
    } else if (typ == "admins") {
        return canonical_admins(name, raw, out);
    } else if (typ == "word") {
        if ((raw.empty() && !def.empty()) || (!raw.empty() && word_fn != nullptr && !word_fn(raw))) {
            std::string q = raw.empty() ? "" : (" " + json_quote(raw, false));
            return Status::Refused("--" + name + q + ": want one of " + word_desc);
        }
    } else if (typ == "url") {
        if (!raw.empty() && !valid_http_url(raw)) {
            return Status::Refused("--" + name +
                                   ": want an http or https URL with a host and no user, query or fragment, such as https://api.example.com");
        }
    } else if (typ == "secret") {
        if (!raw.empty() && !is_env_name(raw)) {
            return Status::Refused("--" + name +
                                   ": want the name of the secret that holds it (letters, digits and underscores, not starting with a digit), never its value");
        }
    } else if (typ == "price") {
        if (!raw.empty() && !is_price_text(raw)) {
            return Status::Refused("--" + name + " " + json_quote(raw, false) +
                                   ": want US dollars per hour, such as 4.06");
        }
    } else if (typ == "time") {
        if (!raw.empty()) {
            Timestamp t;
            if (!parse_rfc3339(raw, t)) {
                return Status::Refused("--" + name + " " + json_quote(raw, false) +
                                       ": want an RFC 3339 time, such as 2026-11-13T04:00:00Z");
            }
            out = format_rfc3339(t, false);
            return Status::Ok();
        }
    }
    if (contains_any(raw, "\r\n")) {
        return Status::Refused("--" + name + ": want one line");
    }
    if (raw.empty() && required) {
        return Status::Refused("--" + name + ": want a value");
    }
    out = raw;
    return Status::Ok();
}

std::string Field::zero() const {
    if (nullable) return "";
    if (!def.empty()) return def;
    if (typ == "int") return "0";
    if (typ == "bool") return "false";
    return "";
}

Field Kind::find_field(std::string_view fname) const {
    for (const auto& f : fields) {
        if (f.name == fname) return f;
    }
    return Field{std::string(fname), "text", false, "", false, false, false, nullptr, "", ""};
}

std::vector<std::string> Kind::names() const {
    std::vector<std::string> out;
    out.reserve(fields.size());
    for (const auto& f : fields) out.push_back(f.name);
    return out;
}

std::string Kind::fields_line() const {
    const std::string nm = (name == "model") ? "name (<provider>/<model id>)" : "name";
    std::vector<std::string> all = {nm};
    for (const auto& f : fields) all.push_back(f.name);
    return name + " fields: " + join_strings(all, ", ");
}

std::string Kind::op_line(std::string_view op) const {
    const std::string head = "nova-config " + name + " " + std::string(op);
    constexpr const char* kWriteLine = "[--actor <name>] [--reason <line>] [--dry-run]";
    if (op == "list") return head + " [--json]";
    if (op == "show") return head + " <name> [--json]";
    if (op == "remove") return head + " <name> " + kWriteLine;
    std::string fl;
    auto append_fields = [&](const std::vector<Field>& list) {
        for (const auto& f : list) {
            std::string s = "--" + f.name + " " + placeholder_for(f);
            if (!f.required || op == "set") s = "[" + s + "]";
            fl += " " + s;
        }
    };
    append_fields(fields);
    append_fields(extra);
    return head + " <name>" + fl + " " + kWriteLine;
}

Status Kind::merge(const Row& cur, const std::map<std::string, std::string>& raw, Row& out) const {
    Row next = cur;
    std::vector<std::string> problems;
    auto process = [&](const std::vector<Field>& list) {
        for (const auto& f : list) {
            auto it = raw.find(f.name);
            if (it != raw.end()) {
                std::string canon;
                Status s = f.canonical(it->second, canon);
                if (!s.ok()) {
                    problems.push_back(s.msg);
                } else {
                    next.f[f.name] = canon;
                }
            }
        }
    };
    process(fields);
    process(extra);
    if (check != nullptr) {
        Status s = check(next);
        if (!s.ok()) {
            if (problems.empty()) return s;
            problems.push_back(s.msg);
        }
    }
    if (!problems.empty()) {
        return Status::Usage("", "", join_strings(problems, "; "));
    }
    out = std::move(next);
    return Status::Ok();
}

Status Kind::new_row(const std::string& rname, const std::map<std::string, std::string>& raw, Row& out) const {
    Row empty;
    empty.name = rname;
    for (const auto& f : fields) empty.f[f.name] = f.zero();
    Status s = merge(empty, raw, out);
    const bool valid_name = (rname.size() <= 128) &&
                            ((name == "model") ? is_model_name(rname) : is_name_pattern(rname));
    if (!valid_name) {
        const std::string want = (name == "model")
                                     ? "want <provider>/<model id>: a provider's name, a slash, then the model id as its harness names it (letters, digits, and . _ : - with / between parts)"
                                     : "want lower-case letters, digits and dashes, starting with a letter or digit";
        std::string msg = "name " + json_quote(rname, false) + ": " + want;
        if (!s.ok()) msg += "; " + s.msg;
        return Status::Usage("", "", msg);
    }
    return s;
}

std::string RunnerScope::dir() const {
    constexpr std::string_view p = "https://github.com/";
    std::string body = (url.rfind(p, 0) == 0) ? url.substr(p.size()) : url;
    for (char& c : body) {
        if (c == '/') c = '-';
    }
    if (!set.empty()) body += "-" + set;
    return to_lower_ascii(body);
}

std::string RunnerScope::suffix() const {
    if (set.empty()) return "";
    std::string s = "@" + set;
    if (!group.empty()) s += "/" + group;
    return s;
}

Json RunnerScope::to_json() const {
    Json lbl = Json::make_array();
    for (const auto& l : labels) lbl.arr.push_back(Json::make_string(l));
    std::vector<std::pair<std::string, Json>> fields = {
        {"url", Json::make_string(url)},
        {"count", Json::make_int(count)},
        {"labels", std::move(lbl)},
    };
    if (!set.empty()) fields.emplace_back("set", Json::make_string(set));
    if (!group.empty()) fields.emplace_back("group", Json::make_string(group));
    return Json::make_object(std::move(fields));
}

bool parse_scopes(std::string_view raw, std::vector<RunnerScope>& out, std::string& err) {
    out.clear();
    size_t pos = 0;
    while (pos < raw.size()) {
        while (pos < raw.size() && (raw[pos] == ',' || std::isspace(static_cast<unsigned char>(raw[pos])))) ++pos;
        if (pos >= raw.size()) break;
        const size_t start = pos;
        while (pos < raw.size() && raw[pos] != ',' && !std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
        const std::string_view e = raw.substr(start, pos - start);

        const size_t at_pos = e.find('@');
        const bool at = (at_pos != std::string_view::npos);
        const std::string_view body = at ? e.substr(0, at_pos) : e;
        const std::string_view set_part = at ? e.substr(at_pos + 1) : std::string_view{};

        const bool https = (body.size() >= 8 && body.substr(0, 8) == "https://");
        const std::string_view rest = https ? body.substr(8) : body;
        const size_t colon_pos = rest.find(':');
        const bool colon = (colon_pos != std::string_view::npos);
        const std::string_view target = colon ? rest.substr(0, colon_pos) : rest;
        const std::string_view labels = colon ? rest.substr(colon_pos + 1) : std::string_view{};

        const size_t eq_pos = target.find('=');
        const bool eq = (eq_pos != std::string_view::npos);
        std::string_view u = eq ? target.substr(0, eq_pos) : target;
        if (!u.empty() && u.back() == '/') u.remove_suffix(1);
        const std::string_view n = eq ? target.substr(eq_pos + 1) : std::string_view{};

        RunnerScope w;
        w.url = "https://" + std::string(u);
        unsigned cnt = 0;
        if (!https || !eq || !is_scope_target(w.url) || !parse_uint_exact(n, cnt) || cnt < 1 || cnt > 99) {
            err = json_quote(e, false) +
                  ": want <url>=<count>[:<label>+<label>][@<set>[/<group>]], the url https://github.com/<owner>[/<repo>], the count 1 to 99";
            return false;
        }
        w.count = static_cast<int>(cnt);
        if (colon) {
            w.labels = split_char(labels, '+');
        }
        for (const auto& l : w.labels) {
            if (!is_scope_label(l)) {
                err = json_quote(e, false) + ": label " + json_quote(l, false) +
                      ": want letters, digits, dot, dash and underscore";
                return false;
            }
        }
        const size_t slash_set = set_part.find('/');
        if (slash_set == std::string_view::npos) {
            w.set = std::string(set_part);
        } else {
            w.set = std::string(set_part.substr(0, slash_set));
            w.group = std::string(set_part.substr(slash_set + 1));
        }
        const std::string_view set_tail = (slash_set == std::string_view::npos)
                                              ? std::string_view{}
                                              : set_part.substr(slash_set);
        const size_t url_slashes = static_cast<size_t>(std::count(w.url.begin(), w.url.end(), '/'));
        if (at && (!is_scope_set(w.set) || w.set.rfind("win", 0) == 0 || !is_scope_group(set_tail) ||
                   (!w.group.empty() && url_slashes == 4))) {
            err = json_quote(e, false) +
                  ": want @<set>[/<group>], the set 2 to 32 lower-case letters, digits and dashes, from a letter to a letter or digit, never win...; the group letters, digits, dot, dash and underscore, an organization's only";
            return false;
        }
        std::sort(w.labels.begin(), w.labels.end());
        w.labels.erase(std::unique(w.labels.begin(), w.labels.end()), w.labels.end());
        for (const auto& o : out) {
            if (o.dir() == w.dir()) {
                err = o.url + o.suffix() + " and " + w.url + w.suffix() + " are named twice (runners " + w.dir() +
                      "-<i>); give each url once, a second set its own @<set>";
                return false;
            }
        }
        out.push_back(std::move(w));
    }
    std::sort(out.begin(), out.end(), [](const RunnerScope& a, const RunnerScope& b) {
        return (a.url + " " + a.set) < (b.url + " " + b.set);
    });
    return true;
}

std::string AdminRunner::dir() const {
    constexpr std::string_view p = "https://github.com/";
    std::string body = (url.rfind(p, 0) == 0) ? url.substr(p.size()) : url;
    for (char& c : body) {
        if (c == '/') c = '-';
    }
    return body + "-" + account;
}

Json AdminRunner::to_json() const {
    Json lbl = Json::make_array();
    for (const auto& l : labels) lbl.arr.push_back(Json::make_string(l));
    return Json::make_object({
        {"url", Json::make_string(url)},
        {"account", Json::make_string(account)},
        {"labels", std::move(lbl)},
        {"secret", Json::make_string(secret)},
        {"workflow", Json::make_string(workflow)},
    });
}

bool parse_admins(std::string_view raw, std::vector<AdminRunner>& out, std::string& err) {
    out.clear();
    static const std::set<std::string> kBuiltin = {
        "administrator", "guest", "defaultaccount", "wdagutilityaccount"};
    static const std::set<std::string> kReserved = {"self-hosted", "windows", "x64", "linux", "macos"};

    size_t pos = 0;
    while (pos < raw.size()) {
        while (pos < raw.size() && (raw[pos] == ',' || std::isspace(static_cast<unsigned char>(raw[pos])))) ++pos;
        if (pos >= raw.size()) break;
        const size_t start = pos;
        while (pos < raw.size() && raw[pos] != ',' && !std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
        const std::string_view e = raw.substr(start, pos - start);

        const bool https = (e.size() >= 8 && e.substr(0, 8) == "https://");
        const std::string_view rest = https ? e.substr(8) : e;
        const size_t eq_pos = rest.find('=');
        const bool eq = (eq_pos != std::string_view::npos);
        std::string_view u = eq ? rest.substr(0, eq_pos) : rest;
        if (!u.empty() && u.back() == '/') u.remove_suffix(1);
        const std::string_view tail1 = eq ? rest.substr(eq_pos + 1) : std::string_view{};

        const size_t colon_pos = tail1.find(':');
        const bool colon = (colon_pos != std::string_view::npos);
        const std::string_view account = colon ? tail1.substr(0, colon_pos) : tail1;
        const std::string_view tail2 = colon ? tail1.substr(colon_pos + 1) : std::string_view{};

        const size_t at_pos = tail2.find('@');
        const std::string_view labels = (at_pos == std::string_view::npos) ? tail2 : tail2.substr(0, at_pos);
        const std::string_view file = (at_pos == std::string_view::npos) ? std::string_view{} : tail2.substr(at_pos + 1);

        AdminRunner w;
        w.url = "https://" + std::string(u);
        w.account = std::string(account);
        w.labels = split_char(labels, '+');
        w.file = std::string(file);
        const size_t url_slashes = static_cast<size_t>(std::count(w.url.begin(), w.url.end(), '/'));
        if (!https || !eq || !colon || !is_scope_target(w.url) || url_slashes != 4 ||
            !is_admin_account(account) || !is_admin_workflow(file)) {
            err = json_quote(e, false) +
                  ": want <url>=<account>:<label>[+<label>]@<workflow>, the url https://github.com/<owner>/<repo> (a repository, never an organization), the account a lower-case letter then at most 19 lower-case letters, digits and dashes, the workflow a file name in .github/workflows (<name>.yml)";
            return false;
        }
        w.workflow = w.url.substr(19) + "/.github/workflows/" + w.file + "@refs/heads/main";
        if (kBuiltin.count(w.account)) {
            err = json_quote(e, false) + ": account " + w.account +
                  " is a Windows built-in account; give the runner its own account";
            return false;
        }
        for (const auto& l : w.labels) {
            if (!is_scope_label(l)) {
                err = json_quote(e, false) + ": label " + json_quote(l, false) +
                      ": want letters, digits, dot, dash and underscore";
                return false;
            }
            if (kReserved.count(to_lower_ascii(l))) {
                err = json_quote(e, false) + ": label " + json_quote(l, false) +
                      " is one GitHub gives runners (self-hosted, windows, x64, linux, macos); give a label of the runner's own";
                return false;
            }
        }
        std::sort(w.labels.begin(), w.labels.end());
        w.labels.erase(std::unique(w.labels.begin(), w.labels.end()), w.labels.end());
        for (const auto& o : out) {
            if (o.account == w.account) {
                err = "account " + w.account + " is named twice; give each account one runner";
                return false;
            }
        }
        for (const auto& o : out) {
            if (to_lower_ascii(o.dir()) == to_lower_ascii(w.dir())) {
                err = o.url + "=" + o.account + " and " + w.url + "=" + w.account +
                      " would share the runner directory " + w.dir() + "; give one of them another account";
                return false;
            }
        }
        std::string acct_upper = to_upper_ascii(w.account);
        for (char& c : acct_upper) {
            if (c == '-') c = '_';
        }
        w.secret = "NOVA_WINRUNNER_" + acct_upper + "_PASSWORD";
        out.push_back(std::move(w));
    }
    std::sort(out.begin(), out.end(), [](const AdminRunner& a, const AdminRunner& b) {
        if (a.url != b.url) return a.url < b.url;
        return a.account < b.account;
    });
    return true;
}

std::vector<AdminClash> admin_clashes(const std::vector<Row>& rows, std::string_view only) {
    std::vector<AdminClash> out;
    for (const auto& r : rows) {
        std::vector<AdminRunner> admins;
        std::string err;
        (void)parse_admins(field_val(r, "windows_admin_runners"), admins, err);
        for (const auto& a : admins) {
            const size_t last_sl = a.url.rfind('/');
            const std::string owner = (last_sl == std::string::npos) ? "" : a.url.substr(0, last_sl);
            for (const auto& o : rows) {
                if (!only.empty() && r.name != only && o.name != only) continue;
                const bool self = (o.name == r.name);
                const std::string on = self ? "" : (" on machine " + o.name);
                std::map<std::string, std::string> taken;
                bool reached = false;
                for (const char* f : {"windows_runners", "runner_scopes"}) {
                    std::vector<RunnerScope> ws;
                    (void)parse_scopes(field_val(o, f), ws, err);
                    for (const auto& w : ws) {
                        if (!self && to_lower_ascii(w.url) != to_lower_ascii(a.url) &&
                            to_lower_ascii(w.url) != to_lower_ascii(owner)) {
                            continue;
                        }
                        reached = true;
                        for (const auto& l : w.labels) {
                            taken[to_lower_ascii(l)] = std::string(f) + " of " + w.url + on;
                        }
                        if (std::strcmp(f, "runner_scopes") == 0) {
                            std::vector<std::string> labels = split_char(field_val(o, "roles"), ',');
                            labels.push_back(field_val(o, "os"));
                            labels.push_back(field_val(o, "arch"));
                            for (const auto& l : labels) {
                                if (!l.empty()) {
                                    taken[to_lower_ascii(l)] =
                                        "a role, os or arch label of the runner_scopes runners" + on;
                                }
                            }
                        }
                    }
                }
                if (self) {
                    taken[to_lower_ascii(o.name)] = "the machine's name";
                } else if (reached) {
                    taken[to_lower_ascii(o.name)] =
                        "the name of machine " + o.name + ", a label of its runners of " + a.url;
                }
                std::vector<AdminRunner> others;
                (void)parse_admins(field_val(o, "windows_admin_runners"), others, err);
                for (const auto& b : others) {
                    if (to_lower_ascii(b.url) == to_lower_ascii(a.url) && !(self && b.account == a.account)) {
                        for (const auto& l : b.labels) {
                            taken[to_lower_ascii(l)] =
                                "a label of the admin runner " + b.account + " of " + b.url + on;
                        }
                    }
                }
                for (const auto& l : a.labels) {
                    auto it = taken.find(to_lower_ascii(l));
                    if (it != taken.end()) {
                        out.push_back({r.name, "machine " + r.name + ": admin runner label " + l + " is also " +
                                                   it->second + "; give the admin runner a label of its own"});
                    }
                }
            }
        }
    }
    return out;
}

std::pair<std::string, std::string> fetch_on_clock(const std::vector<std::string>& argv) {
    static const std::map<std::string, std::string_view> kClockFetch = {
        {"rsync", "fetcher"}, {"curl", "fetcher"}, {"wget", "fetcher"}, {"mirror-refresh", "fetcher"},
        {"fetch", "git"}, {"pull", "git"}, {"clone", "git"},
        {"--loop", "loop"}, {"--every", "loop"}, {"watch", "loop"}, {"while", "loop"},
        {"until", "loop"}, {"--interval", "loop"},
    };
    std::string fetcher, loop;
    bool git = false;
    for (const auto& w : argv) {
        size_t pos = 0;
        while (pos < w.size()) {
            while (pos < w.size() && (std::isspace(static_cast<unsigned char>(w[pos])) ||
                                      contains_any(std::string_view(&w[pos], 1), ";&|()"))) {
                ++pos;
            }
            if (pos >= w.size()) break;
            const size_t start = pos;
            while (pos < w.size() && !std::isspace(static_cast<unsigned char>(w[pos])) &&
                   !contains_any(std::string_view(&w[pos], 1), ";&|()")) {
                ++pos;
            }
            std::string_view tok(w.data() + start, pos - start);
            const size_t eq = tok.find('=');
            if (eq != std::string_view::npos) tok = tok.substr(0, eq);
            const size_t sl = tok.rfind('/');
            if (sl != std::string_view::npos) tok = tok.substr(sl + 1);
            auto it = kClockFetch.find(std::string(tok));
            if (it != kClockFetch.end()) {
                if (it->second == "fetcher" && fetcher.empty()) fetcher = std::string(tok);
                else if (it->second == "git" && git && fetcher.empty()) fetcher = "git " + std::string(tok);
                else if (it->second == "loop" && loop.empty()) loop = std::string(tok);
            }
            if (tok == "git") git = true;
        }
    }
    return {fetcher, loop};
}

std::string rent_handles(const Row& r) {
    std::vector<std::string> h;
    const std::string pid = field_val(r, "provider_id");
    if (!pid.empty()) h.push_back("box " + pid);
    const std::string sr = field_val(r, "spot_request");
    if (!sr.empty()) h.push_back("spot request " + sr);
    return join_strings(h, " and ");
}

Status handle_fixed(const Row& cur, const Row& after) {
    const std::string held = rent_handles(cur);
    if (held.empty()) return Status::Ok();
    std::vector<std::string> p;
    for (const char* f : {"provider", "market"}) {
        if (field_val(after, f) != field_val(cur, f)) {
            p.push_back(std::string("--") + f + " stays " + value_token(field_val(cur, f)));
        }
    }
    for (const char* f : {"provider_id", "spot_request"}) {
        const std::string was = field_val(cur, f);
        const std::string now = field_val(after, f);
        if (!was.empty() && !now.empty() && now != was) {
            p.push_back(std::string("--") + f + " " + was + " is cleared (--" + f +
                        " '') once it is gone at the provider, never replaced");
        }
    }
    if (p.empty()) return Status::Ok();
    return Status::Refused("rented " + cur.name + " holds " + held + " at " + field_val(cur, "provider") +
                           ", which may bill: " + join_strings(p, "; ") + "; return it; run: nova-fleet rented");
}

std::string templated_field(std::string_view kind_name, const Row& r) {
    for (const auto& pf : kPlainFacts) {
        if (pf.kind != kind_name) continue;
        const std::string v = field_val(r, pf.field);
        if (v.empty()) continue;
        bool bad = (v.find("{{") != std::string::npos) || (v.find("{%") != std::string::npos) ||
                   (v.find("{#") != std::string::npos);
        if (pf.field != "os" && pf.field != "arch") {
            for (unsigned char c : v) {
                if (c < 0x20U || c == 0x7FU || std::isspace(c)) {
                    bad = true;
                    break;
                }
            }
        }
        if (bad) return std::string(pf.field);
    }
    return "";
}

Status check_related(Store& st, const Kind& k, std::string_view op, std::string_view name, const Row& after) {
    auto speaks_for = [](std::string_view h) -> std::string_view {
        if (h == "claude") return "anthropic";
        if (h == "opencode" || h == "codex") return "openai";
        return "";
    };
    auto spoken_by = [](std::string_view api) -> std::pair<std::string, std::string> {
        if (api == "anthropic") return {"claude", "claude"};
        if (api == "openai") return {"opencode or codex", "opencode"};
        return {"", ""};
    };
    auto row_names = [](const std::vector<Row>& rows) -> std::string {
        if (rows.empty()) return "(none)";
        std::vector<std::string> ns;
        for (const auto& r : rows) ns.push_back(r.name);
        return join_strings(ns, ",");
    };

    if (k.name == "model" && op != "remove") {
        std::vector<Row> providers;
        Status s = st.list(*find_kind("provider"), providers);
        if (!s.ok()) return s;
        const size_t sl = name.find('/');
        const std::string_view p = (sl == std::string_view::npos) ? name : name.substr(0, sl);
        const Row* prov = nullptr;
        for (const auto& pr : providers) {
            if (pr.name == p) { prov = &pr; break; }
        }
        if (prov == nullptr) {
            return Status::Refused("model " + std::string(name) + ": no provider " + std::string(p) +
                                   "; the providers are " + row_names(providers) +
                                   "; run: nova-config provider add " + std::string(p) +
                                   " --url <url> --api <openai|anthropic> --actor <you>");
        }
        const std::string h = field_val(after, "harness");
        const std::string api = field_val(*prov, "api");
        if (speaks_for(h) != api) {
            const auto ok = spoken_by(api);
            return Status::Refused("model " + std::string(name) + ": harness " + h + " speaks " +
                                   std::string(speaks_for(h)) + " and provider " + std::string(p) + " speaks " +
                                   api + "; give --harness " + ok.first + "; run: nova-config model " +
                                   std::string(op) + " " + std::string(name) + " --harness " + ok.second +
                                   " --actor <you>");
        }
        const std::string m = field_val(after, "machine");
        if (!m.empty()) {
            std::vector<Row> machines;
            s = st.list(*find_kind("machine"), machines);
            if (!s.ok()) return s;
            bool has_m = false;
            for (const auto& mr : machines) {
                if (mr.name == m) { has_m = true; break; }
            }
            if (!has_m) {
                return Status::Refused("model " + std::string(name) + ": no machine " + m +
                                       "; the machines are " + row_names(machines) +
                                       "; run: nova-config machine add " + m + " --user <user>");
            }
        }
        return Status::Ok();
    }
    if ((k.name != "provider" && (k.name != "machine" || op != "remove")) || op == "add") {
        return Status::Ok();
    }
    std::vector<Row> models;
    Status s = st.list(*find_kind("model"), models);
    if (!s.ok()) return s;
    std::vector<Row> named;
    const std::string prefix = std::string(name) + "/";
    for (const auto& m : models) {
        if (k.name == "machine" && field_val(m, "machine") == name) {
            named.push_back(m);
        } else if (k.name == "provider" && m.name.rfind(prefix, 0) == 0 &&
                   (op == "remove" || speaks_for(field_val(m, "harness")) != field_val(after, "api"))) {
            named.push_back(m);
        }
    }
    if (named.empty()) return Status::Ok();
    if (k.name == "machine") {
        return Status::Refused("machine " + std::string(name) + " still serves models " + row_names(named) +
                               "; clear their machine first; run: nova-config model set " + named[0].name +
                               " --machine '' --actor <you>");
    }
    if (op == "remove") {
        return Status::Refused("provider " + std::string(name) + " is still named by models " + row_names(named) +
                               "; remove them first; run: nova-config model remove " + named[0].name +
                               " --actor <you>");
    }
    const std::string api(speaks_for(field_val(named[0], "harness")));
    return Status::Refused("provider " + std::string(name) + " keeps api " + api + " while models " +
                           row_names(named) + " run on it with a harness that speaks " + api +
                           "; remove them first; run: nova-config model remove " + named[0].name + " --actor <you>");
}

std::string one_line(std::string_view s) {
    std::string out;
    bool in_ws = true;
    for (unsigned char c : s) {
        if (std::isspace(c)) {
            if (!in_ws && !out.empty()) {
                out.push_back(' ');
                in_ws = true;
            }
        } else {
            out.push_back(static_cast<char>(c));
            in_ws = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string escape_text(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20U || c == 0x7FU) {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    return escape_odd_runes(out);
}

std::string value_token(std::string_view s) {
    if (s.empty()) return "-";
    if (s != "-") {
        bool bare = true;
        for (size_t i = 0; i < s.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '"' || c < 0x20U || c == 0x7FU || std::isspace(c)) {
                bare = false;
                break;
            }
            if (c == 0xEFU && i + 2 < s.size() &&
                static_cast<unsigned char>(s[i + 1]) == 0xBFU &&
                static_cast<unsigned char>(s[i + 2]) == 0xBDU) {
                bare = false;
                break;
            }
            if (c == 0xE2U && i + 2 < s.size()) {
                const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
                const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
                if ((b1 == 0x80U && b2 >= 0xA8U && b2 <= 0xAEU) ||
                    (b1 == 0x81U && b2 >= 0xA6U && b2 <= 0xA9U)) {
                    bare = false;
                    break;
                }
            }
        }
        if (bare) return std::string(s);
    }
    return json_quote(s, true);
}

std::string json_field_value(const Field& f, std::string_view v) {
    if (f.typ == "int") return v.empty() ? "null" : std::string(v);
    if (f.typ == "bool") return std::string(v);
    if (f.typ == "argv") {
        Json j;
        std::string err;
        if (json_parse(v, j, err) && j.kind == JsonKind::Array) {
            bool all_str = true;
            for (const auto& e : j.arr) {
                if (e.kind != JsonKind::String) { all_str = false; break; }
            }
            if (all_str) return json_dump(j, true, true);
        }
    }
    if (f.typ == "env") {
        Json j;
        std::string err;
        if (json_parse(v, j, err) && j.kind == JsonKind::Object) {
            bool all_str = true;
            for (const auto& kv : j.obj) {
                if (kv.second.kind != JsonKind::String) { all_str = false; break; }
            }
            if (all_str) return json_dump(j, true, true);
        }
    }
    return json_quote(v, true);
}

std::string field_line_value(const Field& f, std::string_view v) {
    if (!v.empty() && (f.free || f.typ == "argv" || f.typ == "env")) {
        return json_field_value(f, v);
    }
    return value_token(v);
}

std::string row_line(const Kind& k, const Row& r, bool cut) {
    std::string line = to_upper_ascii(k.name) + " name=" + value_token(r.name);
    for (const auto& f : k.fields) {
        std::string v = field_val(r, f.name);
        if (cut && f.cut) v = utf8_prefix_runes(v, 60);
        line += " " + f.name + "=" + field_line_value(f, v);
    }
    return line;
}

void print_rows(std::string& out, const Kind& k, std::string_view verb, const std::vector<Row>& rows,
                const std::vector<std::string>& services, bool has_services, bool as_json) {
    (void)has_services;
    const bool is_list = (verb.size() >= 5 && verb.substr(verb.size() - 5) == " list");
    std::vector<std::string> items;
    for (const auto& r : rows) {
        if (!as_json) {
            std::string line = row_line(k, r, is_list);
            if (!is_list) {
                line += " created=" + value_token(r.created) + " updated=" + value_token(r.updated);
                if (k.name == "machine") line += " services=" + value_token(join_strings(services, ","));
            }
            out += line + "\n";
            continue;
        }
        std::vector<std::string> pairs;
        pairs.push_back("\"name\":" + json_quote(r.name, true));
        for (const auto& f : k.fields) {
            pairs.push_back(json_quote(f.name, true) + ":" + json_field_value(f, field_val(r, f.name)));
        }
        if (!is_list) {
            pairs.push_back("\"created\":" + json_quote(r.created, true));
            pairs.push_back("\"updated\":" + json_quote(r.updated, true));
            if (k.name == "machine") {
                pairs.push_back("\"services\":" + json_marshal_string_array(services));
            }
        }
        items.push_back("{\"kind\":" + json_quote(k.name, true) + ",\"fields\":{" + join_strings(pairs, ",") + "}}");
    }
    if (as_json) {
        std::string facts = "{}";
        if (is_list) {
            if (rows.empty()) {
                facts = "{\"kind\":" + json_quote(k.name, true) + ",\"rows\":0,\"registry\":" +
                        json_quote(registry_verb(k), true) + "}";
            } else {
                facts = "{\"kind\":" + json_quote(k.name, true) + ",\"rows\":" + std::to_string(rows.size()) + "}";
            }
        }
        out += "{\"result\":{\"verb\":" + json_quote(verb, true) + ",\"status\":\"ok\",\"exit\":0},\"facts\":" +
               facts + ",\"items\":[" + join_strings(items, ",") + "]}\n";
    } else if (is_list) {
        out += "CONFIG LIST kind=" + k.name + " rows=" + std::to_string(rows.size()) + "\n";
        if (rows.empty()) {
            out += "none in nexus's own records; the fleet's registry is read with " + registry_verb(k) + "\n";
        }
    }
}

std::vector<std::string> change_lines(const Kind& k, std::string_view op,
                                      const std::map<std::string, std::string>& before,
                                      const std::map<std::string, std::string>& after) {
    std::vector<std::string> names = k.names();
    auto add_unknown = [&](const std::map<std::string, std::string>& m) {
        for (const auto& kv : m) {
            if (kv.first != "reason" &&
                std::find(names.begin(), names.end(), kv.first) == names.end()) {
                names.push_back(kv.first);
            }
        }
    };
    add_unknown(before);
    add_unknown(after);

    auto val = [&](const Field& f, const std::map<std::string, std::string>& m) -> std::string {
        auto it = m.find(f.name);
        if (it == m.end()) return "null";
        return json_field_value(f, it->second);
    };
    std::vector<std::string> out;
    for (const auto& n : names) {
        const Field f = k.find_field(n);
        const auto bit = before.find(n);
        const auto ait = after.find(n);
        const bool had = (bit != before.end());
        const bool has = (ait != after.end());
        if (op == "set") {
            if (had == has && (!had || bit->second == ait->second)) continue;
            out.push_back("  " + n + ": " + val(f, before) + " -> " + val(f, after));
        } else if (op == "add" && has) {
            out.push_back("  " + n + ": " + val(f, after));
        } else if (op == "remove" && had) {
            out.push_back("  " + n + ": " + val(f, before));
        }
    }
    std::string r;
    if (auto it = before.find("reason"); it != before.end()) r += it->second;
    if (auto it = after.find("reason"); it != after.end()) r += it->second;
    if (!r.empty()) out.push_back("  reason: " + json_quote(r, true));
    return out;
}

std::string plan_lines(const Kind& k, std::string_view op, std::string_view name, std::string_view actor,
                       std::string_view reason, const std::map<std::string, std::string>& before,
                       const std::map<std::string, std::string>& after) {
    auto b = before;
    auto a = after;
    if (!reason.empty()) {
        if (!after.empty() || op != "remove") a["reason"] = std::string(reason);
        else b["reason"] = std::string(reason);
    }
    const std::string head = "CONFIG DRY-RUN op=" + std::string(op) + " kind=" + k.name + " name=" +
                             value_token(name) + " actor=" + value_token(actor) + " wrote=nothing";
    auto lines = change_lines(k, op, b, a);
    lines.insert(lines.begin(), head);
    return join_strings(lines, "\n");
}

bool help_text(const std::vector<std::string>& path, std::string& out) {
    const std::string joined = join_strings(path, " ");
    for (const auto& h : verb_help_table()) {
        if (h.first == joined) {
            out = "usage: " + h.second;
            return true;
        }
    }
    if (path.empty()) return false;
    const Kind* k = find_kind(path[0]);
    if (k == nullptr) return false;
    std::vector<std::string> lines;
    if (path.size() == 1) {
        for (const auto& op : kind_ops()) lines.push_back(k->op_line(op));
    } else if (path.size() == 2 &&
               std::find(kind_ops().begin(), kind_ops().end(), path[1]) != kind_ops().end()) {
        lines.push_back(k->op_line(path[1]));
    } else {
        return false;
    }
    out = "usage: " + join_strings(lines, "\n       ") + "\n" + k->fields_line() + "\n" + k->note;
    return true;
}

const std::string& root_usage() {
    static const std::string* kUsage = []() {
        std::string b =
            "nova-config: a fleet's machines, services, friends, model providers, models and rented boxes, kept as rows in PostgreSQL.\n\n";
        for (const auto& n : kind_order()) {
            const Kind* k = find_kind(n);
            for (const auto& op : kind_ops()) {
                b += "  " + k->op_line(op) + "\n";
            }
        }
        for (const auto& h : verb_help_table()) {
            const size_t nl = h.second.find('\n');
            b += "  " + h.second.substr(0, nl) + "\n";
        }
        b += "\n";
        for (const auto& n : kind_order()) {
            b += find_kind(n)->fields_line() + "\n";
        }
        b +=
            "A model's harness speaks its provider's api (claude: anthropic; opencode, codex: openai).\n"
            "Every verb takes -h or --help. Use inventory as an Ansible script: #!/bin/sh, then: exec nova-config inventory \"$@\".\n"
            "Make a store current with: nova-config schema | PGPASSWORD=\"$NOVA_PG_PASSWORD\" psql \"$NOVA_PG_DSN\"\n"
            "Store: --pg <dsn> or NOVA_PG_DSN (postgres://user@host:port/db, no password; the password is read from\n"
            "NOVA_PG_PASSWORD). Exit codes: 0 done, 1 refused, 2 could not run.\n";
        return new std::string(std::move(b));
    }();
    return *kUsage;
}

Status unknown_verb(std::string_view text) {
    std::vector<std::string> vs = kind_order();
    vs.push_back("history");
    vs.push_back("inventory");
    vs.push_back("schema");
    vs.push_back("help");
    return Status::Usage("", "the verbs are " + join_strings(vs, ", "),
                         "unknown verb " + json_quote(text, false));
}

}  // namespace nexus::config
