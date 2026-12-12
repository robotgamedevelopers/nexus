#include "sync/dashboards.h"

#include "sync/codec.h"

namespace nexus::sync {

namespace {

bool control(unsigned char c) {
    return c < 0x20 || c == 0x7f;
}

bool startsWith(std::string_view s, std::string_view prefix) {
    return s.substr(0, prefix.size()) == prefix;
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
    else return "the dashboard " + d.name + "'s address " + d.url + " is not http:// or https://";
    if (rest.empty() || rest.front() == '/' || rest.front() == ':')
        return "the dashboard " + d.name + "'s address " + d.url + " has no host";
    if (url.size() > kDashboardUrlMax)
        return "the dashboard " + d.name + "'s address is longer than " + std::to_string(kDashboardUrlMax) + " bytes";
    for (unsigned char c : url)
        if (control(c) || c == ' ' || c >= 0x80)
            return "the dashboard " + d.name + "'s address holds a space, a control character or a non-ASCII byte";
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
