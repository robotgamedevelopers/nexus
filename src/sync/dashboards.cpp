#include "sync/dashboards.h"

#include "sync/codec.h"

#include <charconv>
#include <cctype>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

namespace nexus::sync {

namespace {

bool control(unsigned char c) {
    return c < 0x20 || c == 0x7f;
}

bool startsWith(std::string_view s, std::string_view prefix) {
    return s.substr(0, prefix.size()) == prefix;
}

// Browsers treat a decimal or 0x-prefixed hexadecimal last label as an IPv4 candidate. Require four
// unambiguous decimal octets even where the platform parser accepts leading zeros or other spellings.
bool canonicalIpv4(std::string_view host) {
    for (int i = 0; i < 4; ++i) {
        const auto dot = host.find('.');
        if ((dot == std::string_view::npos) != (i == 3)) return false;
        const auto octet = host.substr(0, dot);
        if (octet.empty() || (octet.size() > 1 && octet.front() == '0')) return false;
        unsigned value = 0;
        const auto end = octet.data() + octet.size();
        const auto parsed = std::from_chars(octet.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end || value > 255) return false;
        if (i != 3) host.remove_prefix(dot + 1);
    }
    return true;
}

// Address syntax only. inet_pton parses literals locally, without a resolver or a connection.
bool dashboardHost(std::string_view host) {
    if (host.empty()) return false;
    if (host.front() == '[' && host.back() == ']') {
        // Interface identifiers belong to one device. IPv6 zone parsing also differs between platforms.
        if (host.find('%') != std::string_view::npos) return false;
        unsigned char bytes[16];
        return inet_pton(AF_INET6, std::string(host.substr(1, host.size() - 2)).c_str(), bytes) == 1;
    }
    const auto original = host;
    if (host.back() == '.') host.remove_suffix(1);
    if (host.empty() || host.size() > 253) return false;
    const auto dot = host.rfind('.');
    const auto last = dot == std::string_view::npos ? host : host.substr(dot + 1);
    if (last.find_first_not_of("0123456789") == std::string_view::npos ||
        ((startsWith(last, "0x") || startsWith(last, "0X")) &&
         last.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string_view::npos))
        return canonicalIpv4(original);
    for (;;) {
        const auto dot = host.find('.');
        const auto label = host.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        for (unsigned char c : label)
            if (!std::isalnum(c) && c != '-' && c != '_') return false;
        if (dot == std::string_view::npos) return true;
        host.remove_prefix(dot + 1);
    }
}

std::string_view addressProblem(std::string_view rest) {
    const auto authority = rest.substr(0, rest.find_first_of("/?#"));
    if (authority.empty() || authority.front() == ':') return "has no host";
    if (authority.find('@') != std::string_view::npos) return "must not include a login";
    const auto colon = authority.rfind(':');
    const bool hasPort = colon != std::string_view::npos && authority.back() != ']';
    if (!dashboardHost(hasPort ? authority.substr(0, colon) : authority))
        return "needs a host name, IPv4 address or bracketed IPv6 address";
    if (hasPort) {
        const auto port = authority.substr(colon + 1);
        unsigned value = 0;
        const auto end = port.data() + port.size();
        const auto parsed = std::from_chars(port.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !value || value > 65535)
            return "needs a port from 1 to 65535";
    }
    for (std::size_t i = authority.size(); i < rest.size(); ++i) {
        if (rest[i] == '\\') return "must use forward slashes";
        if (rest[i] == '%' && (i + 2 >= rest.size() || !std::isxdigit(rest[i + 1]) || !std::isxdigit(rest[i + 2])))
            return "has an incomplete percent escape";
    }
    return {};
}

} // namespace

std::string dashboardProblem(const Dashboard& d) {
    if (d.id.size() > kDashboardNameMax ||
        d.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
        return "a dashboard id has at most 64 ASCII letters, digits, dots, underscores or hyphens";
    if (d.name.empty() || d.name.size() > kDashboardNameMax)
        return "a dashboard's name is 1 to " + std::to_string(kDashboardNameMax) + " bytes";
    if (!codec::tableText(d.name))
        return "the dashboard name \"" + d.name + "\" is not UTF-8";
    for (unsigned char c : d.name)
        if (control(c)) return "the dashboard name \"" + d.name + "\" holds a control character";
    const std::string_view url = d.url;
    std::string_view rest;
    if (startsWith(url, "http://")) rest = url.substr(7);
    else if (startsWith(url, "https://")) rest = url.substr(8);
    else return "the dashboard " + d.name + "'s address is not http:// or https://";
    if (url.size() > kDashboardUrlMax)
        return "the dashboard " + d.name + "'s address is longer than " + std::to_string(kDashboardUrlMax) + " bytes";
    for (unsigned char c : url)
        if (control(c) || c == ' ' || c >= 0x80)
            return "the dashboard " + d.name + "'s address holds a space, a control character or a non-ASCII byte";
    if (const auto problem = addressProblem(rest); !problem.empty())
        return "the dashboard " + d.name + "'s address " + std::string(problem);
    return {};
}

bool parseDashboardLine(std::string_view value, Dashboard* out, std::string* why) {
    // A prefix before the URL leaves the entire label intact, including spaces and words such as id=sprint.
    std::string id;
    if (startsWith(value, "id=")) {
        const auto end = value.find_first_of(" \t");
        if (end == std::string_view::npos || end == 3) {
            *why = "dashboard id=<id> needs a non-empty id, an address and a tab name";
            return false;
        }
        id = value.substr(3, end - 3);
        value.remove_prefix(end);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    }
    const std::size_t space = value.find_first_of(" \t");
    std::string_view name = space == std::string_view::npos ? std::string_view() : value.substr(space + 1);
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.remove_prefix(1);
    if (space == std::string_view::npos || name.empty()) {
        *why = "a dashboard is `dashboard <url> <name>`: optionally put id=<id> before the address";
        return false;
    }
    Dashboard d{std::string(name), std::string(value.substr(0, space)), std::move(id)};
    if (std::string problem = dashboardProblem(d); !problem.empty()) {
        *why = std::move(problem);
        return false;
    }
    *out = std::move(d);
    return true;
}

std::string boardAddress(const std::vector<Dashboard>& list, std::string* id) {
    if (id) id->clear();
    for (const Dashboard& d : list) {
        if (!dashboardProblem(d).empty()) continue;
        if (id) *id = d.profileId();
        return d.url;
    }
    return {};
}

} // namespace nexus::sync
