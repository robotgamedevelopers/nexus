// v1 parity, PORTS row 42 (v1.0.72, #1894): per-dashboard CSS, script and panel fitting, selected by an optional stable
// Dashboard.id across tab renames; dashboard scripts locked to the client profile.
//
// Drives v2's homes for the row with v1's behaviour as data (tests/fixtures/v1-parity/row-42/, README there cites the v1
// source lines of every case):
//   - scripts/views (ViewsHost): the Starlark entry points in the Entry constants below, and the nexus_ui layer op (theme.star);
//   - app/migration: parse_v1_server_config, which must carry a #1894 `dashboard id=<id> <url> <name>` line across.
//
// Every case runs and prints PASS or FAIL with what v2 answered; the exit status is 1 if any case failed. Expected to fail
// on v2 at 2542e007f: the entry points do not exist yet, theme.star refuses `dashboards` as an unknown root key rather
// than as locked to the client profile, and the migration parser takes `id=sprint` for the address.
//
// The port names where each piece lives in v2. If it chooses other names, change the Entry constants only: the fixtures are v1's
// contract and stay as they are.
//
// Run: row42_dashboard_profiles_test --root <repo>

#include "v1_parsers.h"
#include "v1_types.h"
#include "views_host.h"
#include "../common/v1_check.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

namespace views = nexus::views;
namespace mig = nexus::app::migration;
using views::detail::JsonArray;
using views::detail::JsonObject;
using views::detail::JsonValue;

// The v2 entry points the port provides (module, function). Arguments and answers are JSON, as ViewsHost::call passes.
struct Entry {
    const char* module;
    const char* fn;
};
// (path, lines) -> {"dashboards": [{name, url, id, profile_id}], "errors": [string]}
constexpr Entry kParseLines{"scripts/views/workspace.star", "parse_dashboard_lines"};
// (dashboards [{name, url, id}]) -> [{name, url, profile_id}], the tabs a window admits, in order
constexpr Entry kTabs{"scripts/views/workspace.star", "dashboard_tabs"};
// (profiles, profile_id) -> {style, script, fit_selector, origin}; an unlisted id: all empty
constexpr Entry kLook{"scripts/views/workspace.star", "dashboard_look"};
// () -> the shipped client profile's dashboards map
constexpr Entry kShipped{"scripts/views/workspace.star", "shipped_dashboard_profiles"};
// (dashboards) -> {url, profile_id}: the first showable dashboard, both empty for none
constexpr Entry kBoardAddress{"scripts/views/workspace.star", "board_address"};
// (profile JSON text) -> {"ok": true, "dashboards": {name: look}} or {"ok": false, "error": string}
constexpr Entry kReadProfiles{"scripts/views/workspace.star", "read_dashboard_profiles"};
// (look, fit {top, gap, below}) -> the style sheet text
constexpr Entry kPageStyle{"scripts/views/workspace.star", "dashboard_page_style"};
// (look, configured_url, document_url) -> bool
constexpr Entry kApplies{"scripts/views/workspace.star", "dashboard_look_applies"};

// One case per fixture row: <file>/<id>, a space in the id written as '-'.
void report(bool ok, const std::string& file, const std::string& id, const std::string& detail = {}) {
    std::string name = file + "/" + id;
    for (char& c : name)
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') c = '-';
    v1p::Case kase(name);
    if (CHECK_V1(ok, detail)) std::cout << "PASS " << file << " " << id << "\n";
}

JsonValue readFixture(const std::string& root, const std::string& name) {
    const std::string path = root + "/tests/fixtures/v1-parity/row-42/" + name;
    std::ifstream in(path, std::ios::binary);
    SETUP(static_cast<bool>(in), "cannot read fixture " + path);
    std::ostringstream ss;
    ss << in.rdbuf();
    JsonValue v;
    std::string err;
    if (!views::detail::parse_json(ss.str(), v, err)) SETUP(false, "fixture " + path + " is not JSON: " + err);
    return v;
}

const JsonValue& at(const JsonValue& v, const std::string& key) {
    static const JsonValue kNull;
    const JsonObject* o = v.as_object();
    if (!o) return kNull;
    const auto it = o->find(key);
    return it == o->end() ? kNull : it->second;
}

std::string str(const JsonValue& v, const std::string& key) { return at(v, key).as_string_or(""); }

const JsonArray& arr(const JsonValue& v, const std::string& key) {
    static const JsonArray kEmpty;
    const JsonArray* a = at(v, key).as_array();
    return a ? *a : kEmpty;
}

std::string dump(const JsonValue& v) { return views::detail::json_dump(v); }

JsonValue array(std::vector<JsonValue> items) { return JsonValue(JsonArray(std::move(items))); }

// A call into v2: the answer parsed, or why there is none.
bool call(const views::ViewsHost& host, Entry e, const JsonValue& args, JsonValue& out, std::string& why) {
    const views::CallOutcome r = host.call(e.module, e.fn, dump(args));
    if (!r.ok) {
        why = std::string(e.module) + " " + e.fn + ": " + r.error;
        return false;
    }
    std::string err;
    if (!views::detail::parse_json(r.result_json, out, err)) {
        why = std::string(e.fn) + " answered non-JSON: " + r.result_json;
        return false;
    }
    return true;
}

// A look as v1 holds it (DashboardStyle): the four strings, absent meaning empty.
bool sameLook(const JsonValue& want, const JsonValue& got) {
    for (const char* k : {"style", "script", "fit_selector", "origin"})
        if (str(want, k) != str(got, k)) return false;
    return true;
}

bool hasText(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// ---- config lines (src/sync/dashboards.cpp, src/server/home.cpp) ----

void configLines(const views::ViewsHost& host, const JsonValue& fx) {
    for (const JsonValue& c : arr(fx, "cases")) {
        JsonValue got;
        std::string why;
        if (!call(host, kParseLines, array({at(c, "path"), at(c, "lines")}), got, why)) {
            report(false, "config_lines", str(c, "id"), why);
            continue;
        }
        const JsonArray& want = arr(c, "dashboards");
        const JsonArray& have = arr(got, "dashboards");
        bool ok = want.size() == have.size();
        for (std::size_t i = 0; ok && i < want.size(); ++i)
            for (const char* k : {"name", "url", "id", "profile_id"})
                ok = ok && str(want[i], k) == str(have[i], k);
        ok = ok && arr(c, "errors") == arr(got, "errors");
        report(ok, "config_lines", str(c, "id"), "want " + dump(c) + " got " + dump(got));
    }
}

// ---- tab admission and profile selection (src/frame_host.cpp, src/window_app.h, src/sync/dashboards.cpp) ----

void profiles(const views::ViewsHost& host, const JsonValue& fx) {
    {
        JsonValue got;
        std::string why;
        const bool ok = call(host, kShipped, array({}), got, why);
        bool same = ok;
        const JsonObject* want = at(fx, "shipped_profiles").as_object();
        const JsonObject* have = got.as_object();
        same = same && want && have && want->size() == have->size();
        if (same)
            for (const auto& [k, v] : *want) same = same && have->count(k) && sameLook(v, have->at(k));
        report(same, "profiles", "shipped-profile-is-sprint-by-id", ok ? "got " + dump(got) : why);
    }
    for (const JsonValue& c : arr(fx, "tab_cases")) {
        const std::string id = str(c, "id");
        const JsonValue& table = at(fx, str(c, "profiles") == "docs" ? "docs_profiles" : "shipped_profiles");
        JsonValue tabs;
        std::string why;
        if (!call(host, kTabs, array({at(c, "dashboards")}), tabs, why)) {
            report(false, "profiles", id, why);
            continue;
        }
        const JsonArray& want = arr(c, "tabs");
        const JsonArray* have = tabs.as_array();
        bool ok = have && have->size() == want.size();
        std::string detail = "tabs " + dump(tabs);
        for (std::size_t i = 0; ok && i < want.size(); ++i) {
            ok = str(want[i], "name") == str((*have)[i], "name") &&
                 str(want[i], "profile_id") == str((*have)[i], "profile_id");
            JsonValue look;
            if (ok && !call(host, kLook, array({table, JsonValue(str(want[i], "profile_id"))}), look, why)) {
                ok = false;
                detail = why;
            } else if (ok && !sameLook(at(want[i], "look"), look)) {
                ok = false;
                detail = str(want[i], "name") + " look " + dump(look);
            }
        }
        report(ok, "profiles", id, detail);
    }
    for (const JsonValue& c : arr(fx, "board_address_cases")) {
        JsonValue got;
        std::string why;
        const bool ok = call(host, kBoardAddress, array({at(c, "dashboards")}), got, why) &&
                        str(got, "url") == str(c, "url") && str(got, "profile_id") == str(c, "profile_id");
        report(ok, "profiles", "board-address-" + str(c, "id"), why.empty() ? "got " + dump(got) : why);
    }
}

// ---- client-profile validation (src/window_app.cpp readSurface, policy/native/src/lib.rs) ----

void profileValidation(const views::ViewsHost& host, const JsonValue& fx) {
    for (const JsonValue& c : arr(fx, "cases")) {
        JsonValue got;
        std::string why;
        if (!call(host, kReadProfiles, array({at(c, "text")}), got, why)) {
            report(false, "profile_validation", str(c, "id"), why);
            continue;
        }
        const bool wantOk = at(c, "ok").as_bool_or(false);
        bool ok = at(got, "ok").as_bool_or(!wantOk) == wantOk;
        if (ok && wantOk) {
            const JsonObject* want = at(c, "looks").as_object();
            const JsonObject* have = at(got, "dashboards").as_object();
            ok = want && (want->empty() ? (!have || have->empty()) : (have && have->size() == want->size()));
            if (ok && have)
                for (const auto& [k, v] : *want) ok = ok && have->count(k) && sameLook(v, have->at(k));
        } else if (ok) {
            // The window's wording; a repeated name may also be refused at profile import, with v1's import wording.
            const std::string e = str(got, "error");
            ok = e == str(c, "error") || (!str(c, "error_at_profile_import").empty() && e == str(c, "error_at_profile_import"));
        }
        report(ok, "profile_validation", str(c, "id"), "want " + dump(c) + " got " + dump(got));
    }
}

// ---- page style (src/sprint.cpp dashboardPageStyle) ----

void pageStyle(const views::ViewsHost& host, const JsonValue& fx) {
    for (const JsonValue& c : arr(fx, "exact")) {
        JsonValue got;
        std::string why;
        const bool ok = call(host, kPageStyle, array({at(c, "look"), at(c, "fit")}), got, why) &&
                        got.is_string() && *got.as_string() == str(c, "css");
        report(ok, "page_style", str(c, "id"), why.empty() ? "want " + dump(at(c, "css")) + " got " + dump(got) : why);
    }
    for (const JsonValue& c : arr(fx, "fragments")) {
        JsonValue got;
        std::string why;
        bool ok = call(host, kPageStyle, array({at(c, "look"), at(c, "fit")}), got, why) && got.is_string();
        const std::string css = got.as_string_or("");
        for (const JsonValue& p : arr(c, "has")) ok = ok && hasText(css, p.as_string_or(""));
        for (const JsonValue& p : arr(c, "lacks")) ok = ok && !hasText(css, p.as_string_or(""));
        report(ok, "page_style", str(c, "id"), why.empty() ? "got " + dump(got) : why);
    }
}

// ---- which document takes the look (src/board.cpp documentCommitted) ----

void lookApplies(const views::ViewsHost& host, const JsonValue& fx) {
    for (const JsonValue& c : arr(fx, "cases")) {
        JsonValue got;
        std::string why;
        const bool ok = call(host, kApplies, array({at(c, "look"), at(c, "configured"), at(c, "document")}), got, why) &&
                        got.is_bool() && got.as_bool_or(false) == at(c, "applies").as_bool_or(false);
        report(ok, "look_applies", str(c, "id"), why.empty() ? "got " + dump(got) : why);
    }
}

// ---- nexus_ui cannot touch dashboards (policy/native/src/ui_layer.rs) ----

void uiLock(views::ViewsHost& host, const JsonValue& fx) {
    for (const JsonValue& c : arr(fx, "cases")) {
        const std::string op = str(c, "op");
        const std::string key = str(c, "key");
        const views::LayerOpOutcome r = host.apply_ui_layer_op(op, key, at(c, "value"), "emma", "row 42 parity");
        bool ok = !r.ok;
        for (const JsonValue& part : arr(fx, "must_contain")) ok = ok && hasText(r.error, part.as_string_or(""));
        report(ok, "ui_lock", op + " " + key, r.ok ? "accepted" : "refused as: " + r.error);
    }
}

// ---- v1 config carried by v2's migration (app/migration/v1_parsers.cpp) ----

template <class T, class = void>
struct HasId : std::false_type {};
template <class T>
struct HasId<T, std::void_t<decltype(std::declval<const T&>().id)>> : std::true_type {};

template <class D>
std::string idOf(const D& d) {
    if constexpr (HasId<D>::value) return std::string(d.id);
    else return "<V1Dashboard has no id>";
}

void migration(const JsonValue& fx) {
    for (const JsonValue& c : arr(fx, "cases")) {
        mig::V1ServerSettings s;
        const mig::Status st = mig::parse_v1_server_config(str(c, "text"), s);
        const JsonArray& want = arr(c, "dashboards");
        bool ok = st.ok() && s.dashboards.size() == want.size();
        std::string got = st.ok() ? "" : "refused: " + st.message;
        for (const auto& d : s.dashboards) got += "{" + d.name + " | " + d.url + " | " + idOf(d) + "} ";
        for (std::size_t i = 0; ok && i < want.size(); ++i)
            ok = s.dashboards[i].name == str(want[i], "name") && s.dashboards[i].url == str(want[i], "url") &&
                 idOf(s.dashboards[i]) == str(want[i], "id");
        report(ok, "migration", str(c, "id"), "got " + got);
    }
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row42_dashboard_profiles");
    // Per-dashboard profiles are not v1s (row 4.16).
    static const char kWhy[] = "per-dashboard profiles are not v1s";
    const std::map<std::string, std::string> kExpectedFail = {
        {"config_lines/id-prefix-keeps-label", kWhy},
        {"config_lines/url-first-line-no-id", kWhy},
        {"config_lines/id-word-after-url-is-part-of-name", kWhy},
        {"config_lines/name-keeps-inner-spaces", kWhy},
        {"config_lines/tabs-separate-fields", kWhy},
        {"config_lines/id-charset-allowed", kWhy},
        {"config_lines/id-64-bytes-ok", kWhy},
        {"config_lines/id-65-bytes-refused", kWhy},
        {"config_lines/empty-id-refused", kWhy},
        {"config_lines/id-alone-refused", kWhy},
        {"config_lines/slash-in-id-refused", kWhy},
        {"config_lines/id-and-url-without-name-refused", kWhy},
        {"config_lines/url-without-name-refused", kWhy},
        {"config_lines/non-web-address-refused", kWhy},
        {"config_lines/duplicate-effective-id-refused", kWhy},
        {"config_lines/duplicate-name-refused-even-with-ids", kWhy},
        {"config_lines/good-lines-stand-beside-bad", kWhy},
        {"profiles/shipped-profile-is-sprint-by-id", kWhy},
        {"profiles/id-selects-sprint", kWhy},
        {"profiles/rename-keeps-profile-and-copy-gets-no-tab", kWhy},
        {"profiles/name-without-id-is-the-key-case-sensitive", kWhy},
        {"profiles/named-custom-entry", kWhy},
        {"profiles/bad-address-and-repeated-name-get-no-tab", kWhy},
        {"profiles/board-address-first-showable", kWhy},
        {"profiles/board-address-first-with-id", kWhy},
        {"profiles/board-address-none", kWhy},
        {"profile_validation/full-entry-ok", kWhy},
        {"profile_validation/empty-strings-do-nothing", kWhy},
        {"profile_validation/no-dashboards-key-ok", kWhy},
        {"profile_validation/non-string-script", kWhy},
        {"profile_validation/unknown-field", kWhy},
        {"profile_validation/repeated-name", kWhy},
        {"profile_validation/origin-with-path", kWhy},
        {"profile_validation/origin-trailing-slash", kWhy},
        {"profile_validation/origin-not-web", kWhy},
        {"profile_validation/origin-with-userinfo", kWhy},
        {"profile_validation/origin-no-host", kWhy},
        {"profile_validation/dashboards-not-object", kWhy},
        {"profile_validation/entry-not-object", kWhy},
        {"profile_validation/empty-name", kWhy},
        {"profile_validation/name-65-bytes", kWhy},
        {"page_style/no-profile-adds-nothing", kWhy},
        {"page_style/custom-style-and-fit", kWhy},
        {"page_style/unmeasured-fit-adds-only-style", kWhy},
        {"page_style/fit-without-style-margin-grows-to-gap", kWhy},
        {"page_style/fit-at-zero", kWhy},
        {"page_style/style-without-fit-selector", kWhy},
        {"page_style/sprint-stretches-open-cost-breakdown", kWhy},
        {"page_style/sprint-unmeasured-has-no-fit", kWhy},
        {"page_style/custom-never-gets-sprint-rules", kWhy},
        {"look_applies/same-address", kWhy},
        {"look_applies/document-fragment-ignored", kWhy},
        {"look_applies/configured-fragment-ignored", kWhy},
        {"look_applies/configured-normalized", kWhy},
        {"look_applies/navigated-away", kWhy},
        {"look_applies/redirected-elsewhere", kWhy},
        {"look_applies/origin-pin-matches", kWhy},
        {"look_applies/origin-pin-mismatch", kWhy},
        {"look_applies/origin-pin-default-port-omitted", kWhy},
        {"look_applies/non-web-configured", kWhy},
    };
    v1p::expected_fail(kExpectedFail);
    std::string root = ".";
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--root") root = argv[i + 1];

    {
    views::ViewsHost host;
    const views::CompileReport rep = host.load_from_directory(root, true);
    SETUP(rep.ok, "cannot load v2's views: " + rep.error);
    configLines(host, readFixture(root, "config_lines.json"));
    profiles(host, readFixture(root, "profiles.json"));
    profileValidation(host, readFixture(root, "profile_validation.json"));
    pageStyle(host, readFixture(root, "page_style.json"));
    lookApplies(host, readFixture(root, "look_applies.json"));
    uiLock(host, readFixture(root, "ui_lock.json"));
    migration(readFixture(root, "migration.json"));
    }  // the views host is torn down here, before finish()

    return v1p::finish();
}
