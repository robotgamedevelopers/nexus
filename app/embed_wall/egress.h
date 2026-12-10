// nexus embed, part B: the egress proxy's decisions, as pure functions over bytes (no sockets, no clock), so the unit
// tests drive every case. The proxy (egress_proxy.h) does the I/O around them.
//
// The rule: an HTTP CONNECT to host:443, where host is on the harness's allow-list exactly (case and one trailing dot
// aside), and every address the name resolves to is an ordinary public unicast address that is not this machine's.
// The proxy connects to the address it checked, so a later lookup cannot change the answer. Anything else is refused:
// a numeric target, another port, a plain (non-CONNECT) request, a malformed or oversized head.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::embed_wall::egress {

inline constexpr std::size_t kMaxHead = 8192;
inline constexpr std::uint16_t kProviderPort = 443;

struct Head {
    enum class Kind { need_more, too_long, malformed, not_connect, connect };
    Kind kind = Kind::need_more;
    std::string host;        // as sent (not yet normalised)
    std::uint16_t port = 0;
    std::size_t length = 0;  // bytes of the head, CRLFCRLF included; what follows belongs to the tunnel
    std::string why;         // for a refusal
};

// Parses an HTTP proxy request head from the start of `buf`.
Head parse_head(std::string_view buf);

// Lower case, one trailing dot removed; empty when it is not a DNS host name (letters, digits, '-', '.', labels of
// 1..63, total up to 253) or when it is a numeric address.
std::string normalize_host(std::string_view host);

bool host_allowed(std::string_view normalized_host, const std::vector<std::string>& allow);

struct Address {
    int family = 4;  // 4 or 6
    std::array<std::uint8_t, 16> bytes{};  // IPv4 in the first 4

    static Address v4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d);
    static Address v6(const std::array<std::uint8_t, 16>& b);
    std::string text() const;
};

bool operator==(const Address& a, const Address& b);

enum class AddressClass {
    public_unicast,
    loopback,
    unspecified,
    private_net,   // RFC 1918, IPv6 unique local
    shared_cgnat,  // 100.64/10: tailnets live here
    link_local,    // 169.254/16, fe80::/10: cloud metadata
    multicast,
    reserved,      // documentation, benchmarking, 240/4, broadcast, discard, site-local, Teredo and the rest
    this_machine,  // one of this machine's own interface addresses
};

const char* class_name(AddressClass c);

// IPv4-mapped, IPv4-compatible, NAT64 (64:ff9b::/96) and 6to4 addresses are judged by the IPv4 address inside them.
AddressClass classify(const Address& a, const std::vector<Address>& own);

struct Decision {
    bool allowed = false;
    std::string reason;  // why refused, naming the host and never anything else from the request
    Address pinned;      // the address to connect to, when allowed
};

// Before resolution: the target itself.
Decision decide_target(std::string_view host, std::uint16_t port, const std::vector<std::string>& allow);

// After resolution: every address must be public unicast and not this machine's; the first is pinned.
Decision decide_addresses(std::string_view host, const std::vector<Address>& resolved, const std::vector<Address>& own);

}  // namespace nexus::app::embed_wall::egress
