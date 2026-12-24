#include "dashboards.h"

#include "sync.h"

#include <algorithm>

namespace nexus::app::sync {
namespace {

bool control(unsigned char c) { return c < 0x20 || c == 0x7f; }

bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

bool space(char c) { return c == ' ' || c == '\t'; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && (space(s.front()) || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (space(s.back()) || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// Well-formed UTF-8 with no zero byte (v1 codec::tableText).
bool utf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c == 0) return false;
        std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += len;
    }
    return true;
}

const std::string& profile_id(const Dashboard& d) { return d.id.empty() ? d.name : d.id; }

bool parse_line(std::string_view value, Dashboard* out, std::string* why) {
    std::string id;
    if (starts_with(value, "id=")) {
        const auto end = value.find_first_of(" \t");
        if (end == std::string_view::npos || end == 3) {
            *why = "dashboard id=<id> needs a non-empty id, an address and a tab name";
            return false;
        }
        id = std::string(value.substr(3, end - 3));
        value = trim(value.substr(end));
    }
    const std::size_t sp = value.find_first_of(" \t");
    const std::string_view name = sp == std::string_view::npos ? std::string_view() : trim(value.substr(sp + 1));
    if (sp == std::string_view::npos || name.empty()) {
        *why = "a dashboard is `dashboard <url> <name>`: optionally put id=<id> before the address";
        return false;
    }
    Dashboard d{std::string(name), std::string(value.substr(0, sp)), std::move(id)};
    if (std::string problem = dashboard_problem(d); !problem.empty()) {
        *why = std::move(problem);
        return false;
    }
    *out = std::move(d);
    return true;
}

}  // namespace

std::string dashboard_problem(const Dashboard& d) {
    if (d.id.size() > kDashboardNameMax ||
        d.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
        return "a dashboard id has at most 64 ASCII letters, digits, dots, underscores or hyphens";
    if (d.name.empty() || d.name.size() > kDashboardNameMax) return "a dashboard's name is 1 to 64 bytes";
    if (!utf8(d.name)) return "a dashboard name is not UTF-8";
    for (const char ch : d.name) {
        if (control(static_cast<unsigned char>(ch))) return "a dashboard name holds a control character";
    }
    const std::string_view url = d.url;
    std::string_view rest;
    if (starts_with(url, "http://")) rest = url.substr(7);
    else if (starts_with(url, "https://")) rest = url.substr(8);
    else return "a dashboard's address is not http:// or https://";
    if (rest.empty() || rest.front() == '/' || rest.front() == ':') return "a dashboard's address has no host";
    if (url.size() > kDashboardUrlMax) return "a dashboard's address is longer than 2048 bytes";
    for (const char ch : url) {
        const auto c = static_cast<unsigned char>(ch);
        if (control(c) || c == ' ' || c >= 0x80) {
            return "a dashboard's address holds a space, a control character or a non-ASCII byte";
        }
    }
    return {};
}

std::vector<Dashboard> parse_config_dashboards(std::string_view text, const std::string& path,
                                               std::vector<std::string>* problems) {
    std::vector<Dashboard> out;
    std::size_t number = 0;
    const auto problem = [&](const std::string& why) {
        if (problems) problems->push_back(path + " line " + std::to_string(number) + ": " + why);
    };
    while (!text.empty()) {
        ++number;
        const std::size_t newline = text.find('\n');
        const std::string_view line = trim(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view() : text.substr(newline + 1);
        if (line.empty() || line.front() == '#') continue;
        std::size_t end = 0;
        while (end < line.size() && !space(line[end])) ++end;
        if (line.substr(0, end) != "dashboard") continue;
        const std::string_view value = trim(line.substr(end));
        Dashboard d;
        std::string why;
        if (value.empty()) {
            problem("`dashboard` has no value, so the line is not used");
            continue;
        }
        if (!parse_line(value, &d, &why)) {
            problem(why);
            continue;
        }
        if (std::any_of(out.begin(), out.end(), [&](const Dashboard& x) { return x.name == d.name; })) {
            problem("the dashboard name \"" + d.name + "\" is given twice");
            continue;
        }
        if (std::any_of(out.begin(), out.end(), [&](const Dashboard& x) { return profile_id(x) == profile_id(d); })) {
            problem("the dashboard id " + profile_id(d) + " is given twice");
            continue;
        }
        if (out.size() == kDashboardsMax) {
            problem("more than 16 dashboards");
            continue;
        }
        out.push_back(std::move(d));
    }
    return out;
}

store::Bytes encode_dashboards_record(const std::vector<Dashboard>& list) {
    store::Writer w;
    w.u8(1u);
    w.u32(static_cast<std::uint32_t>(list.size()));
    for (const Dashboard& d : list) {
        w.str(d.name);
        w.str(d.url);
        w.str(d.id);
    }
    return w.take();
}

bool decode_dashboards_record(store::ByteSpan data, std::vector<Dashboard>& out) {
    store::Reader r(data);
    if (r.u8() != 1u) return false;
    const std::uint32_t n = r.u32();
    if (!r.ok() || n > kDashboardsMax) return false;
    std::vector<Dashboard> list;
    list.reserve(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        Dashboard d;
        d.name = r.str();
        d.url = r.str();
        d.id = r.str();
        if (!r.ok() || !dashboard_problem(d).empty()) return false;
        list.push_back(std::move(d));
    }
    if (!r.ok() || !r.done()) return false;
    out = std::move(list);
    return true;
}

std::optional<std::vector<Dashboard>> read_replicated_dashboards(const WindowSync& win) {
    auto rec = win.get(kKindDashboards, kDashboardsKey);
    if (!rec.has_value()) return std::nullopt;
    std::vector<Dashboard> out;
    if (!decode_dashboards_record(rec->value, out)) return std::nullopt;
    return out;
}

}  // namespace nexus::app::sync
