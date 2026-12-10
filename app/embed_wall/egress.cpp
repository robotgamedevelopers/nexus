// nexus embed, part B: the egress proxy's pure decisions (egress.h) and the per-harness host lists (embed_wall.h).
#include "egress.h"

#include "embed_wall.h"

#include <cstdio>

namespace nexus::app::embed_wall {

const char* harness_name(Harness h) {
    switch (h) {
        case Harness::claude: return "claude";
        case Harness::codex: return "codex";
        case Harness::agy: return "agy";
        case Harness::probe: return "probe";
    }
    return "unknown";
}

// The provider hosts per harness. Each list is the least that lets the harness run a turn with a token the game
// delivered: the model API and, for a harness that refreshes its own login, the token endpoint. Telemetry, update
// checks, feature flags and docs hosts are left out on purpose: they fail closed at the proxy.
//
//   claude 2.1.341  api.anthropic.com only. The token comes on a descriptor and the DLL is the single renewer, so the
//                   CLI never refreshes (its OAuth host stays with the renewer, outside the wall). With
//                   CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC=1 a recorded turn reached nothing else.
//   codex 0.153.4   chatgpt.com (the ChatGPT-login responses endpoint, /backend-api/codex), auth.openai.com (codex
//                   refreshes its own rotating token), api.openai.com (account and model listing). ab.chatgpt.com
//                   (feature flags) is left out.
//   agy 1.5.27      daily-cloudcode-pa.googleapis.com (the model API: `agy acp --help` names it as the default
//                   --cloud_code_endpoint) and cloudcode-pa.googleapis.com (the same API's production name),
//                   oauth2.googleapis.com (token refresh), www.googleapis.com (user info). play.googleapis.com
//                   (telemetry) is left out and --disable-telemetry is passed.
const std::vector<std::string>& provider_hosts(Harness h) {
    static const std::vector<std::string> claude = {"api.anthropic.com"};
    static const std::vector<std::string> codex = {"chatgpt.com", "auth.openai.com", "api.openai.com"};
    static const std::vector<std::string> agy = {"daily-cloudcode-pa.googleapis.com", "cloudcode-pa.googleapis.com",
                                                 "oauth2.googleapis.com", "www.googleapis.com"};
    static const std::vector<std::string> none;
    switch (h) {
        case Harness::claude: return claude;
        case Harness::codex: return codex;
        case Harness::agy: return agy;
        case Harness::probe: return none;
    }
    return none;
}

}  // namespace nexus::app::embed_wall

namespace nexus::app::embed_wall::egress {

namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool parse_port(std::string_view s, std::uint16_t& out) {
    if (s.empty() || s.size() > 5) return false;
    std::uint32_t v = 0;
    for (char c : s) {
        if (!is_digit(c)) return false;
        v = v * 10 + static_cast<std::uint32_t>(c - '0');
    }
    if (v == 0 || v > 65535) return false;
    out = static_cast<std::uint16_t>(v);
    return true;
}

bool all_numeric_labels(std::string_view h) {
    // "1.2.3.4" and friends: every label digits only. Such a name is an address, never a host name.
    bool any = false;
    std::size_t start = 0;
    while (start <= h.size()) {
        std::size_t dot = h.find('.', start);
        if (dot == std::string_view::npos) dot = h.size();
        std::string_view label = h.substr(start, dot - start);
        if (label.empty()) return false;
        for (char c : label) {
            if (!is_digit(c)) return false;
        }
        any = true;
        start = dot + 1;
        if (dot == h.size()) break;
    }
    return any;
}

}  // namespace

Head parse_head(std::string_view buf) {
    Head h;
    const std::size_t end = buf.find("\r\n\r\n");
    if (end == std::string_view::npos) {
        h.kind = buf.size() >= kMaxHead ? Head::Kind::too_long : Head::Kind::need_more;
        if (h.kind == Head::Kind::too_long) h.why = "request head longer than 8192 bytes";
        return h;
    }
    if (end + 4 > kMaxHead) {
        h.kind = Head::Kind::too_long;
        h.why = "request head longer than 8192 bytes";
        return h;
    }
    h.length = end + 4;
    const std::size_t eol = buf.find("\r\n");
    const std::string_view line = buf.substr(0, eol);
    for (char c : line) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u >= 0x7f) {
            h.kind = Head::Kind::malformed;
            h.why = "request line holds a control or non-ASCII byte";
            return h;
        }
    }
    const std::size_t sp1 = line.find(' ');
    if (sp1 == std::string_view::npos) {
        h.kind = Head::Kind::malformed;
        h.why = "request line has no target";
        return h;
    }
    const std::size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos || line.find(' ', sp2 + 1) != std::string_view::npos) {
        h.kind = Head::Kind::malformed;
        h.why = "request line is not METHOD TARGET VERSION";
        return h;
    }
    const std::string_view method = line.substr(0, sp1);
    const std::string_view target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string_view version = line.substr(sp2 + 1);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") {
        h.kind = Head::Kind::malformed;
        h.why = "not HTTP/1.x";
        return h;
    }
    if (method != "CONNECT") {
        h.kind = Head::Kind::not_connect;
        h.why = "only CONNECT is served (got " + std::string(method.substr(0, 16)) + ")";
        return h;
    }
    std::string_view host;
    std::string_view port;
    if (!target.empty() && target.front() == '[') {
        const std::size_t close = target.find(']');
        if (close == std::string_view::npos || close + 1 >= target.size() || target[close + 1] != ':') {
            h.kind = Head::Kind::malformed;
            h.why = "bad CONNECT target";
            return h;
        }
        host = target.substr(0, close + 1);
        port = target.substr(close + 2);
    } else {
        const std::size_t colon = target.rfind(':');
        if (colon == std::string_view::npos || colon == 0) {
            h.kind = Head::Kind::malformed;
            h.why = "CONNECT target has no port";
            return h;
        }
        host = target.substr(0, colon);
        port = target.substr(colon + 1);
        if (host.find(':') != std::string_view::npos) {
            h.kind = Head::Kind::malformed;
            h.why = "bad CONNECT target";
            return h;
        }
    }
    if (!parse_port(port, h.port)) {
        h.kind = Head::Kind::malformed;
        h.why = "bad CONNECT port";
        return h;
    }
    h.kind = Head::Kind::connect;
    h.host = std::string(host);
    return h;
}

std::string normalize_host(std::string_view host) {
    if (!host.empty() && host.back() == '.') host.remove_suffix(1);
    if (host.empty() || host.size() > 253) return {};
    std::string out;
    out.reserve(host.size());
    std::size_t label = 0;
    for (char c : host) {
        const char l = lower(c);
        if (l == '.') {
            if (label == 0) return {};
            label = 0;
        } else if ((l >= 'a' && l <= 'z') || is_digit(l) || l == '-') {
            if (++label > 63) return {};
        } else {
            return {};
        }
        out.push_back(l);
    }
    if (label == 0) return {};
    if (all_numeric_labels(out)) return {};
    return out;
}

bool host_allowed(std::string_view normalized_host, const std::vector<std::string>& allow) {
    if (normalized_host.empty()) return false;
    for (const std::string& a : allow) {
        if (a == normalized_host) return true;
    }
    return false;
}

Address Address::v4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    Address r;
    r.family = 4;
    r.bytes[0] = a;
    r.bytes[1] = b;
    r.bytes[2] = c;
    r.bytes[3] = d;
    return r;
}

Address Address::v6(const std::array<std::uint8_t, 16>& b) {
    Address r;
    r.family = 6;
    r.bytes = b;
    return r;
}

std::string Address::text() const {
    char buf[64];
    if (family == 4) {
        std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
        return buf;
    }
    std::string out;
    for (int i = 0; i < 8; ++i) {
        std::snprintf(buf, sizeof(buf), "%x", (static_cast<unsigned>(bytes[static_cast<std::size_t>(2 * i)]) << 8) |
                                                  bytes[static_cast<std::size_t>(2 * i + 1)]);
        if (i) out.push_back(':');
        out += buf;
    }
    return out;
}

bool operator==(const Address& a, const Address& b) {
    if (a.family != b.family) return false;
    const std::size_t n = a.family == 4 ? 4 : 16;
    for (std::size_t i = 0; i < n; ++i) {
        if (a.bytes[i] != b.bytes[i]) return false;
    }
    return true;
}

const char* class_name(AddressClass c) {
    switch (c) {
        case AddressClass::public_unicast: return "public";
        case AddressClass::loopback: return "loopback";
        case AddressClass::unspecified: return "unspecified";
        case AddressClass::private_net: return "private";
        case AddressClass::shared_cgnat: return "shared (CGNAT, tailnet)";
        case AddressClass::link_local: return "link-local (metadata)";
        case AddressClass::multicast: return "multicast";
        case AddressClass::reserved: return "reserved";
        case AddressClass::this_machine: return "this machine";
    }
    return "unknown";
}

namespace {

AddressClass classify_v4(const std::uint8_t* b) {
    const unsigned a0 = b[0], a1 = b[1], a2 = b[2], a3 = b[3];
    if (a0 == 0) return (a1 | a2 | a3) == 0 ? AddressClass::unspecified : AddressClass::reserved;
    if (a0 == 127) return AddressClass::loopback;
    if (a0 == 10) return AddressClass::private_net;
    if (a0 == 172 && (a1 & 0xf0) == 16) return AddressClass::private_net;
    if (a0 == 192 && a1 == 168) return AddressClass::private_net;
    if (a0 == 100 && (a1 & 0xc0) == 64) return AddressClass::shared_cgnat;
    if (a0 == 169 && a1 == 254) return AddressClass::link_local;
    if (a0 >= 224 && a0 <= 239) return AddressClass::multicast;
    if (a0 >= 240) return AddressClass::reserved;  // 240/4 and 255.255.255.255
    if (a0 == 192 && a1 == 0 && a2 == 0) return AddressClass::reserved;    // IETF protocol assignments
    if (a0 == 192 && a1 == 0 && a2 == 2) return AddressClass::reserved;    // TEST-NET-1
    if (a0 == 198 && a1 == 51 && a2 == 100) return AddressClass::reserved; // TEST-NET-2
    if (a0 == 203 && a1 == 0 && a2 == 113) return AddressClass::reserved;  // TEST-NET-3
    if (a0 == 198 && (a1 & 0xfe) == 18) return AddressClass::reserved;     // benchmarking
    if (a0 == 192 && a1 == 88 && a2 == 99) return AddressClass::reserved;  // 6to4 relay anycast
    return AddressClass::public_unicast;
}

bool own_match(const Address& a, const std::vector<Address>& own) {
    for (const Address& o : own) {
        if (o == a) return true;
        // An own address listed as IPv4-mapped IPv6 or the reverse.
        if (o.family == 6 && a.family == 4) {
            bool mapped = true;
            for (int i = 0; i < 10; ++i) mapped = mapped && o.bytes[static_cast<std::size_t>(i)] == 0;
            mapped = mapped && o.bytes[10] == 0xff && o.bytes[11] == 0xff;
            if (mapped && o.bytes[12] == a.bytes[0] && o.bytes[13] == a.bytes[1] && o.bytes[14] == a.bytes[2] &&
                o.bytes[15] == a.bytes[3]) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

AddressClass classify(const Address& a, const std::vector<Address>& own) {
    if (a.family == 4) {
        const AddressClass c = classify_v4(a.bytes.data());
        if (c == AddressClass::public_unicast && own_match(a, own)) return AddressClass::this_machine;
        return c;
    }
    const auto& b = a.bytes;
    bool first10_zero = true;
    for (int i = 0; i < 10; ++i) first10_zero = first10_zero && b[static_cast<std::size_t>(i)] == 0;
    bool first12_zero = first10_zero && b[10] == 0 && b[11] == 0;
    bool all_zero = first12_zero && b[12] == 0 && b[13] == 0 && b[14] == 0 && b[15] == 0;
    if (all_zero) return AddressClass::unspecified;
    if (first12_zero && b[12] == 0 && b[13] == 0 && b[14] == 0 && b[15] == 1) return AddressClass::loopback;
    auto inner = [&](std::size_t off) {
        Address v4 = Address::v4(b[off], b[off + 1], b[off + 2], b[off + 3]);
        return classify(v4, own);
    };
    if (first10_zero && b[10] == 0xff && b[11] == 0xff) return inner(12);  // ::ffff:a.b.c.d
    if (first12_zero) return inner(12);                                      // ::a.b.c.d (deprecated)
    if (b[0] == 0x00 && b[1] == 0x64 && b[2] == 0xff && b[3] == 0x9b) {
        bool rest = true;
        for (int i = 4; i < 12; ++i) rest = rest && b[static_cast<std::size_t>(i)] == 0;
        if (rest) return inner(12);  // NAT64 64:ff9b::/96
        return AddressClass::reserved;  // 64:ff9b:1::/48 local-use NAT64
    }
    if (b[0] == 0x20 && b[1] == 0x02) return inner(2);  // 6to4 2002::/16
    if (b[0] == 0xff) return AddressClass::multicast;
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) return AddressClass::link_local;
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0xc0) return AddressClass::reserved;  // site-local
    if ((b[0] & 0xfe) == 0xfc) return AddressClass::private_net;              // fc00::/7
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8) return AddressClass::reserved;  // docs
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00) return AddressClass::reserved;  // Teredo
    if (b[0] == 0x01 && b[1] == 0x00 && b[2] == 0 && b[3] == 0 && b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 0) {
        return AddressClass::reserved;  // discard 100::/64
    }
    if ((b[0] & 0xe0) != 0x20) return AddressClass::reserved;  // outside global unicast 2000::/3
    if (own_match(a, own)) return AddressClass::this_machine;
    return AddressClass::public_unicast;
}

Decision decide_target(std::string_view host, std::uint16_t port, const std::vector<std::string>& allow) {
    Decision d;
    const std::string n = normalize_host(host);
    std::string shown(host.substr(0, 80));
    for (char& c : shown) {
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7f) c = '?';
    }
    if (n.empty()) {
        d.reason = "CONNECT " + shown + ": not a host name (numeric targets are never allowed)";
        return d;
    }
    if (port != kProviderPort) {
        d.reason = "CONNECT " + n + ":" + std::to_string(port) + ": only port 443 is allowed";
        return d;
    }
    if (!host_allowed(n, allow)) {
        d.reason = "CONNECT " + n + ": not one of this harness's provider hosts";
        return d;
    }
    d.allowed = true;
    return d;
}

Decision decide_addresses(std::string_view host, const std::vector<Address>& resolved, const std::vector<Address>& own) {
    Decision d;
    const std::string h(host);
    if (resolved.empty()) {
        d.reason = "CONNECT " + h + ": does not resolve";
        return d;
    }
    for (const Address& a : resolved) {
        const AddressClass c = classify(a, own);
        if (c != AddressClass::public_unicast) {
            d.reason = "CONNECT " + h + ": resolves to " + a.text() + ", a " + class_name(c) +
                       " address; provider hosts are public";
            return d;
        }
    }
    d.allowed = true;
    d.pinned = resolved.front();
    return d;
}

}  // namespace nexus::app::embed_wall::egress
