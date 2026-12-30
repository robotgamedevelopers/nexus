// The dashboards kind (row 5.3): the dashboard lines of v1's server config into <to>/config (importer.h).
//
// Where v1 keeps them (v1.0.80): <server>/config, one setting a line ("key value"; '#' starts a comment; src/config.cpp
// parseConfig), "dashboard" the one key given on as many lines as there are dashboards, in the order of the windows'
// tabs (src/server/home.h kServerConfigListKeys). A line is `dashboard [id=<id>] <url> <name>`
// (src/sync/dashboards.cpp parseDashboardLine), checked by dashboardProblem: an id of at most 64 ASCII letters,
// digits, dots, underscores or hyphens; a name of 1 to 64 bytes of UTF-8 with no control character; an http:// or
// https:// address with a host, at most 2048 bytes, no space, control character or non-ASCII byte; no name or profile
// id (the id, else the name) given twice; at most 16 (src/server/home.cpp readServerConfig).
//
// What is written: each line those rules take, in v1's order, as `dashboard [id=<id>] <url> <name>` in <to>/config.
// That is where v2 reads a server's dashboards (the URL list), in v1's layout and form: the engine reads
// <state_dir>/config at open (app/engine/server_dashboards.h, row t-sp-window-data part 7, #2319). v2's policy config
// (policy/rules/config.json "dashboards") holds something else, each dashboard's profile (its style and script, keyed
// by the profile id: the id=, else the name), which comes with v2's own policy, not from v1's config. Each line they refuse is not carried and is a notice ("config line <n>: <why>"), as v1
// itself would have said it.
//
// The `machine` line goes with them, first: the name this machine has in ais.json's instances (src/server/home.h
// serverMachine), without which an AI placed on it by that name would not work in its own home (app/engine/roster_settings.h).
// So does `asked-every` (how many days apart the three questions are asked, readServerConfig: at most three digits), for v2's
// nexus_asked, which is not in yet (a notice). The config's other settings are importer_left_behind.cpp's to name.
#include "importer.h"

#include "../bus/types.h"

#include "v1_json.h"
#include "v1_parsers.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "dashboards";
constexpr std::size_t kDashboardsMax = 16;
constexpr std::size_t kDashboardNameMax = 64;
constexpr std::size_t kDashboardUrlMax = 2048;

bool space(char c) { return c == ' ' || c == '\t'; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

bool control(unsigned char c) { return c < 0x20 || c == 0x7f; }

struct Dashboard {
    std::string name, url, id;
    const std::string& profile_id() const { return id.empty() ? name : id; }
};

// v1.0.80 src/sync/dashboards.cpp dashboardProblem.
std::string problem_of(const Dashboard& d) {
    if (d.id.size() > kDashboardNameMax ||
        d.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
        return "a dashboard id has at most 64 ASCII letters, digits, dots, underscores or hyphens";
    if (d.name.empty() || d.name.size() > kDashboardNameMax)
        return "a dashboard's name is 1 to " + std::to_string(kDashboardNameMax) + " bytes";
    if (!bus::utf8_valid(d.name)) return "the dashboard name \"" + d.name + "\" is not UTF-8";
    for (unsigned char c : d.name)
        if (control(c)) return "the dashboard name \"" + d.name + "\" holds a control character";
    const std::string_view url = d.url;
    std::string_view rest;
    if (url.substr(0, 7) == "http://") rest = url.substr(7);
    else if (url.substr(0, 8) == "https://") rest = url.substr(8);
    else return "the dashboard " + d.name + "'s address is not http:// or https://";
    if (rest.empty() || rest.front() == '/' || rest.front() == ':')
        return "the dashboard " + d.name + "'s address has no host";
    if (url.size() > kDashboardUrlMax)
        return "the dashboard " + d.name + "'s address is longer than " + std::to_string(kDashboardUrlMax) + " bytes";
    for (unsigned char c : url)
        if (control(c) || c == ' ' || c >= 0x80)
            return "the dashboard " + d.name + "'s address holds a space, a control character or a non-ASCII byte";
    return {};
}

// v1.0.80 src/sync/dashboards.cpp parseDashboardLine; the value is the line after "dashboard", trimmed.
bool parse_line(std::string_view value, Dashboard& out, std::string& why) {
    std::string id;
    if (value.substr(0, 3) == "id=") {
        const auto end = value.find_first_of(" \t");
        if (end == std::string_view::npos || end == 3) {
            why = "dashboard id=<id> needs a non-empty id, an address and a tab name";
            return false;
        }
        id = std::string(value.substr(3, end - 3));
        value.remove_prefix(end);
        while (!value.empty() && space(value.front())) value.remove_prefix(1);
    }
    const std::size_t sp = value.find_first_of(" \t");
    std::string_view name = sp == std::string_view::npos ? std::string_view() : value.substr(sp + 1);
    while (!name.empty() && space(name.front())) name.remove_prefix(1);
    if (sp == std::string_view::npos || name.empty()) {
        why = "a dashboard is `dashboard <url> <name>`: optionally put id=<id> before the address";
        return false;
    }
    Dashboard d{std::string(name), std::string(value.substr(0, sp)), std::move(id)};
    if (std::string p = problem_of(d); !p.empty()) {
        why = std::move(p);
        return false;
    }
    out = std::move(d);
    return true;
}

class DashboardsKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        kept_.clear();  // a run may read v1 again (a v1 still running): each read starts over
        notices_.clear();
        machine_.clear();
        asked_every_.clear();
        std::string text;
        bool exists = false;
        if (const Status st = v1.read_file("config", text, exists); !st.ok()) return st;
        if (!exists) return Status::Ok();
        std::string_view rest = text;
        std::size_t number = 0;
        std::set<std::string> seen;
        while (!rest.empty()) {
            ++number;
            const std::size_t nl = rest.find('\n');
            std::string_view line = rest.substr(0, nl);
            rest = nl == std::string_view::npos ? std::string_view() : rest.substr(nl + 1);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            line = trim(line);
            if (line.empty() || line.front() == '#') continue;
            std::size_t end = 0;
            while (end < line.size() && !space(line[end])) ++end;
            const std::string where = "config line " + std::to_string(number) + ": ";
            const std::string_view value = trim(line.substr(end));
            const std::string key(line.substr(0, end));
            if ((key == "machine" || key == "asked-every") && !value.empty() && !seen.insert(key).second) {
                notices_.push_back(where + "`" + key + "` is set again, so the line is not carried");  // v1 takes the first
                continue;
            }
            if (line.substr(0, end) == "machine") {
                if (is_v1_machine(value)) machine_ = std::string(value);
                else notices_.push_back(where + "`machine` is not a machine's name, so the line is not carried");
            }
            if (line.substr(0, end) == "asked-every") {
                if (!value.empty() && value.size() <= 3 && value.find_first_not_of("0123456789") == std::string_view::npos) {
                    asked_every_ = std::string(value);
                    if (value.find_first_not_of('0') != std::string_view::npos) {
                        const std::size_t first = value.find_first_not_of('0');
                        notices_.push_back("`asked-every` is carried in config: v2 asks the AIs the three questions every " +
                                           (value.substr(first) == "1" ? std::string("day") : std::string(value.substr(first)) + " days"));
                    }
                } else {
                    notices_.push_back(where + "`asked-every` is not a whole number of days, so the line is not carried");
                }
            }
            if (line.substr(0, end) != "dashboard") continue;
            if (value.empty()) {
                notices_.push_back(where + "`dashboard` has no value, so the line is not carried");
                continue;
            }
            Dashboard d;
            std::string why;
            if (!parse_line(value, d, why)) {
                notices_.push_back(where + why + ", so the line is not carried");
                continue;
            }
            const auto same_name = [&](const Dashboard& x) { return x.name == d.name; };
            const auto same_id = [&](const Dashboard& x) { return x.profile_id() == d.profile_id(); };
            if (std::any_of(kept_.begin(), kept_.end(), same_name)) {
                notices_.push_back(where + "the dashboard name \"" + d.name + "\" is given twice, so the line is not "
                                   "carried");
                continue;
            }
            if (std::any_of(kept_.begin(), kept_.end(), same_id)) {
                notices_.push_back(where + "the dashboard id " + d.profile_id() + " is given twice, so the line is "
                                   "not carried");
                continue;
            }
            if (kept_.size() == kDashboardsMax) {
                notices_.push_back(where + "more than " + std::to_string(kDashboardsMax) +
                                   " dashboards, so the line is not carried");
                continue;
            }
            kept_.push_back(std::move(d));
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: SHA-256 over "config\n<length>\n<bytes>" of <to>/config as written (nothing written: of "").
        // Count: the dashboards carried.
        std::string text = machine_.empty() ? std::string() : "machine " + machine_ + "\n";
        if (!asked_every_.empty()) text += "asked-every " + asked_every_ + "\n";
        for (const Dashboard& d : kept_) {
            text += "dashboard " + (d.id.empty() ? std::string() : "id=" + d.id + " ") + d.url + " " + d.name + "\n";
        }
        std::string summed;
        if (!text.empty()) {
            if (const Status st = v2.write_file("config", text); !st.ok()) return st;
            summed = "config\n" + std::to_string(text.size()) + "\n" + text;
        }
        tally_.count = kept_.size();
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    std::vector<Dashboard> kept_;
    std::string machine_;
    std::string asked_every_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_dashboards_kind() { return std::make_unique<DashboardsKind>(); }

}  // namespace nexus::app::migration
