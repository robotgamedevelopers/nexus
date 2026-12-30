// v1 parity, PORTS row 30: the UI comes from the server (v1.0.70-1.0.72, #1701, #1703, #1707).
//
// Drives v2's homes for the row with tests/fixtures/v1-parity/row-30 (v1's behaviour as data, cited there):
//   A10 app/sync (ServerSync, WindowSync over MemoryChannelPair): the bundle's stamp, the server's carry per link, the
//       window's decision, and one link with a HIDDEN window (only the link is ticked: no frame, no view poll).
//   A13 scripts/views (ViewsHost): a refused bundle keeps the last good live; policy checked while hidden (#1707).
//
// Each case is a check of its own (common/v1_check.h): it passes, fails (with what differed) or is MISSING (v2 has no
// surface to drive yet, and why; a failed check). Exit 0 only when every case passes. Expected on v2 at 2542e007f: V passes; S, L, W, P are MISSING; H1, H2, H6, H7 FAIL (the
// link carries no bundle) while H3, H4, H5 pass (they expect nothing carried).
//
// The port contract. When the A10 port lands it adds app/sync/ui_bundle.h, v1's src/sync/ui_bundle.h in v2's
// namespace and style, which this test then binds to (the #if below):
//   std::string ui_bundle_stamp(std::string_view bytes);
//   struct UiBundle { std::string stamp; std::string bytes; };  using UiBundleRef = std::shared_ptr<const UiBundle>;
//   UiBundleRef make_ui_bundle(std::string bytes);
//   struct UiBundleLink { bool takes; std::string hello; bool sent; bool carries(const std::string& server); };
//   class UiBundleWindow { enum class Step { InSync, Refused, Kept, Check };
//       void connected(const std::string&); Step got(const std::string& server, const std::string& local);
//       void checked(const std::string& server, bool taken); base(); refused(); };
//   const char* step_name(UiBundleWindow::Step);           // "in-sync" "refused" "kept" "check"
// and the link's seams (v1's ClientLink::Options::uiBundleStamp / uiBundleArrived, Sessions::setUiBundle):
//   ServerSync::set_ui_bundle(UiBundleRef);                 // the server's applied bundle (null: none)
//   WindowOptions::ui_bundle_stamp  : std::function<std::string()>   // asked before each hello
//   WindowOptions::ui_bundle_arrived: std::function<void(const UiBundleRef&)>  // on the link's thread (tick)
// If the port names them otherwise, change only the bindings in this file; the fixture is v1's behaviour.
//
// Usage: v1_parity_row30 <fixture dir>. No clock, no socket, no network; files only under the fixture dir (read).

#include "sync.h"
#include "store.h"
#include "fs.h"
#include "views_host.h"
#include "../common/v1_check.h"

#if __has_include("ui_bundle.h")
#include "ui_bundle.h"
#define ROW30_HAVE_A10_BUNDLE 1
#else
#define ROW30_HAVE_A10_BUNDLE 0
#endif

#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;
namespace views = nexus::views;

namespace {

std::string g_dir;

void pass(const std::string& c) { v1p::Case k(c); CHECK_V1(true, c); }
void fail(const std::string& c, const std::string& why) { v1p::Case k(c); CHECK_V1(false, why); }
void missing(const std::string& c, const std::string& why) { v1p::Case k(c); CHECK_V1(false, "MISSING: " + why); }

std::string read_file(const std::string& path, bool* ok = nullptr) {
    std::ifstream in(path, std::ios::binary);
    if (ok) *ok = bool(in);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string bundle_bytes(const std::string& name) { return read_file(g_dir + "/bundles/" + name + ".bin"); }

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); } else cur += c;
    }
    out.push_back(cur);
    return out;
}

std::string dash(const std::string& s) { return s == "-" ? std::string() : s; }

// Rows of a TSV, comments (#) skipped; every row must have `cols` fields.
std::vector<std::vector<std::string>> rows(const std::string& file, std::size_t cols) {
    bool ok = false;
    const std::string text = read_file(g_dir + "/" + file, &ok);
    std::vector<std::vector<std::string>> out;
    SETUP(ok, file + ": fixture file missing");
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto f = split(line, '\t');
        SETUP(f.size() == cols, file + ": malformed row: " + line);
        out.push_back(std::move(f));
    }
    return out;
}

// Rows grouped by their first column, in order.
std::vector<std::pair<std::string, std::vector<std::vector<std::string>>>> walks(
        const std::vector<std::vector<std::string>>& rs) {
    std::vector<std::pair<std::string, std::vector<std::vector<std::string>>>> out;
    for (const auto& r : rs) {
        if (out.empty() || out.back().first != r[0]) out.push_back({r[0], {}});
        out.back().second.push_back(r);
    }
    return out;
}

const char* kNoA10 = "v2 has no UI bundle in A10 (no app/sync/ui_bundle.h: no stamp, no Hello field, no per-link carry)";

// ---- S: the stamp --------------------------------------------------------------------------------------------------
void stamps() {
    for (const auto& r : rows("stamps.tsv", 3)) {
#if ROW30_HAVE_A10_BUNDLE
        bool ok = false;
        const std::string bytes = read_file(g_dir + "/" + r[1], &ok);
        const std::string got = sync_ns::ui_bundle_stamp(bytes);
        if (!ok) fail(r[0], "bundle file missing");
        else if (got != dash(r[2])) fail(r[0], "stamp " + got + ", want " + r[2]);
        else pass(r[0]);
#else
        missing(r[0], kNoA10);
#endif
    }
}

// ---- L: the server's carry per link --------------------------------------------------------------------------------
void link_carries() {
    for (const auto& r : rows("link_carries.tsv", 5)) {
#if ROW30_HAVE_A10_BUNDLE
        sync_ns::UiBundleLink link;
        link.takes = r[1] == "1";
        link.hello = dash(r[2]);
        const auto servers = split(r[3], ','), want = split(r[4], ',');
        std::string got;
        for (std::size_t i = 0; i < servers.size(); ++i) got += (i ? "," : "") + std::string(link.carries(dash(servers[i])) ? "1" : "0");
        if (got != r[4] || want.size() != servers.size()) fail(r[0], "carries " + got + ", want " + r[4]);
        else pass(r[0]);
#else
        missing(r[0], kNoA10);
#endif
    }
}

// ---- W: the window's decision --------------------------------------------------------------------------------------
void window_steps() {
    for (const auto& w : walks(rows("window_steps.tsv", 7))) {
#if ROW30_HAVE_A10_BUNDLE
        sync_ns::UiBundleWindow win;
        std::string why;
        int n = 0;
        for (const auto& r : w.second) {
            ++n;
            std::string step = ".";
            if (r[1] == "connected") win.connected(dash(r[2]));
            else if (r[1] == "got") step = sync_ns::step_name(win.got(dash(r[2]), dash(r[3])));
            else if (r[1] == "checked-taken") win.checked(dash(r[2]), true);
            else if (r[1] == "checked-refused") win.checked(dash(r[2]), false);
            if (step != r[4] || win.base() != dash(r[5]) || win.refused() != dash(r[6])) {
                why = "step " + std::to_string(n) + " (" + r[1] + "): got " + step + " base '" + win.base() +
                      "' refused '" + win.refused() + "', want " + r[4] + " '" + dash(r[5]) + "' '" + dash(r[6]) + "'";
                break;
            }
        }
        if (why.empty()) pass(w.first); else fail(w.first, why);
#else
        missing(w.first, kNoA10);
#endif
    }
}

// ---- V: A13 reload, a refused bundle keeps the last good live (exists in v2) ---------------------------------------
const char* kModule = "scripts/views/fixture_row30.star";

void views_reload() {
    for (const auto& w : walks(rows("views_reload.tsv", 5))) {
        views::ViewsHost host;
        std::string why;
        int n = 0;
        for (const auto& r : w.second) {
            ++n;
            const auto rep = host.load_from_sources({views::ModuleSource{kModule, bundle_bytes(r[1])}},
                                                    views::EvalLimits{}, false);
            const bool want_ok = r[2] == "1";
            const auto gen = std::stoull(r[3]), rej = std::stoull(r[4]);
            if (rep.ok != want_ok || host.live_generation() != gen || host.rejected_reloads() != rej) {
                why = "load " + std::to_string(n) + " (" + r[1] + "): ok " + (rep.ok ? "1" : "0") + " generation " +
                      std::to_string(host.live_generation()) + " rejected " + std::to_string(host.rejected_reloads()) +
                      ", want " + r[2] + " " + r[3] + " " + r[4] + (rep.error.empty() ? "" : " (" + rep.error + ")");
                break;
            }
            // Last good live: the module answers with the last bundle that loaded.
            const auto call = host.call(kModule, "answer");
            if (rep.ok && (!call.ok || call.result_json.find(r[1] == "good-view" ? "row30-good" : "row30-deployed") == std::string::npos)) {
                why = "load " + std::to_string(n) + ": live answer " + call.result_json + " " + call.error;
                break;
            }
            if (!rep.ok && (!call.ok || call.result_json.find("row30-good") == std::string::npos)) {
                why = "load " + std::to_string(n) + ": last good not live after refusal: " + call.result_json + " " + call.error;
                break;
            }
        }
        if (why.empty()) pass(w.first); else fail(w.first, why);
    }
}

// ---- H: one link, a hidden window ----------------------------------------------------------------------------------
store_ns::Bytes bytes_of(const std::string& s) { return store_ns::Bytes(s.begin(), s.end()); }

struct HiddenRun {
    std::vector<int> carried;     // per settle: the link's state carried a bundle
    std::string window_file;      // the window's applied bundle after the last settle
    std::vector<std::string> log; // client log lines
    std::string error;
};

// The window's taker, v1's takeServerBundle with v2's validator (ViewsHost): decide, check, write or refuse, log.
#if ROW30_HAVE_A10_BUNDLE
struct Taker {
    std::string file;   // the window's applied bundle (its policy.bundle.json)
    sync_ns::UiBundleWindow decision;
    std::vector<std::string>* log = nullptr;
    void take(const sync_ns::UiBundleRef& b) {
        using Step = sync_ns::UiBundleWindow::Step;
        const Step step = decision.got(b->stamp, sync_ns::ui_bundle_stamp(file));
        if (step != Step::Check) return;
        views::ViewsHost check;
        const auto rep = check.load_from_sources({views::ModuleSource{kModule, b->bytes}}, views::EvalLimits{}, false);
        decision.checked(b->stamp, rep.ok);
        if (rep.ok) {
            file = b->bytes;
            log->push_back("nexus: client policy: took the server's UI bundle " + b->stamp);
        } else {
            log->push_back("nexus: client policy: the server's UI bundle " + b->stamp + " was not taken: " + rep.error +
                           ". This window keeps its own rules.");
        }
    }
};
#endif

HiddenRun run_hidden(bool takes, const std::string& window_file, const std::vector<std::string>& server_bundles) {
    HiddenRun out;
    out.window_file = window_file;
    (void)takes;
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    SETUP(store_ns::Store::open(fs, "row30", store_ns::OpenOptions{}, store).is_ok(), "store did not open");
    SETUP(store->transact([&](store_ns::Transaction& tx) { return tx.put("row30", "seed", bytes_of("x")); }).is_ok(),
          "seed write failed");
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    SETUP(srv.start().is_ok(), "server did not start");
    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-row30";
#if ROW30_HAVE_A10_BUNDLE
    Taker taker;
    taker.file = window_file;
    taker.log = &out.log;
    int arrivals = 0;
    if (takes) {
        wopt.ui_bundle_stamp = [&] {
            const std::string s = sync_ns::ui_bundle_stamp(taker.file);
            taker.decision.connected(s);
            return s;
        };
        wopt.ui_bundle_arrived = [&](const sync_ns::UiBundleRef& b) { ++arrivals; taker.take(b); };
    }
#endif
    sync_ns::WindowSync win(channels.window_side(), wopt);
    int tick = 0;
    for (const auto& name : server_bundles) {
#if ROW30_HAVE_A10_BUNDLE
        srv.set_ui_bundle(name == "none" ? sync_ns::UiBundleRef() : sync_ns::make_ui_bundle(bundle_bytes(name)));
        const int before = arrivals;
#endif
        // A deploy also commits something, so the link has a state change to carry it on.
        SETUP(store->transact([&](store_ns::Transaction& tx) {
                  return tx.put("row30", "deploy", bytes_of(std::to_string(++tick)));
              }).is_ok(),
              "deploy write failed");
        // Hidden: only the link turns (the window's link thread and the server). No frame, no view poll.
        for (int i = 0; i < 8; ++i) {
            if (!win.tick().is_ok() || !srv.tick().is_ok() || !win.tick().is_ok()) {
                out.error = "link tick failed: " + win.last_error().message;
                return out;
            }
        }
#if ROW30_HAVE_A10_BUNDLE
        out.carried.push_back(arrivals > before ? 1 : 0);
#else
        out.carried.push_back(0);   // v2 today: ServerSync has no bundle and the window's state carries none
#endif
    }
#if ROW30_HAVE_A10_BUNDLE
    out.window_file = taker.file;
#endif
    if (!win.ready()) out.error = "the link never became ready";
    return out;
}

bool log_matches(const std::vector<std::string>& got, const std::string& want_field) {
    const auto want = want_field == "-" ? std::vector<std::string>{} : split(want_field, '|');
    if (got.size() != want.size()) return false;
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto at = want[i].find("{why}");
        if (at == std::string::npos) { if (got[i] != want[i]) return false; continue; }
        const std::string pre = want[i].substr(0, at), post = want[i].substr(at + 5);
        if (got[i].size() < pre.size() + post.size() + 1 || got[i].compare(0, pre.size(), pre) != 0 ||
            got[i].compare(got[i].size() - post.size(), post.size(), post) != 0)
            return false;
    }
    return true;
}

void hidden_link() {
    std::map<std::string, std::string> names;   // bundle bytes -> fixture name, for messages
    for (const char* n : {"good-view", "good-view-2", "bad-view"}) names[bundle_bytes(n)] = n;
    for (const auto& r : rows("hidden_link.tsv", 7)) {
        const auto run = run_hidden(r[1] == "1", bundle_bytes(r[2]), split(r[3], ','));
        std::string carried;
        for (std::size_t i = 0; i < run.carried.size(); ++i) carried += (i ? "," : "") + std::to_string(run.carried[i]);
        const std::string file = names.count(run.window_file) ? names[run.window_file] : "(other bytes)";
        std::string why;
        if (!run.error.empty()) why = run.error;
        else if (carried != r[4]) why = "carried " + carried + ", want " + r[4];
        else if (file != r[5]) why = "window file " + file + ", want " + r[5];
        else if (!log_matches(run.log, r[6])) why = "client log differs (" + std::to_string(run.log.size()) + " lines)";
        if (why.empty()) pass(r[0]);
        else if (!ROW30_HAVE_A10_BUNDLE) fail(r[0], why + " [" + kNoA10 + "]");
        else fail(r[0], why);
    }
}

// ---- P: policy checked while hidden (#1707) ------------------------------------------------------------------------
void hidden_verdict() {
    for (const auto& w : walks(rows("hidden_verdict.tsv", 7))) {
        // ViewsHost reloads and refuses (V) but has no verdict per loaded generation, no desktop policy timer apart from
        // a frame, and no record of which events wrote a verdict: nothing to drive for #1707 until the port adds them.
        missing(w.first, "v2 scripts/views has no per-generation policy verdict or hidden policy tick (#1707); "
                         "ViewsHost only reloads and refuses");
    }
}

// ---- client log formats: checked through H; listed so a port reading this sees all three -----------------------------
void log_formats() {
    const auto rs = rows("client_log.tsv", 2);
    SETUP(rs.size() == 3, "client_log.tsv: want 3 formats");
    for (const auto& r : rs) {
        if (r[0] == "kept") missing("log-" + r[0], "no H case reaches Kept (a local apply on the window's machine during a link); "
                                                   "covered by W1 step 8 once A10 has the decision");
        else if (ROW30_HAVE_A10_BUNDLE) pass("log-" + r[0]);  // checked in H
        else missing("log-" + r[0], kNoA10);
    }
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row30");
    // The UI does not come from the server (row 4.4).
    v1p::expected_fail({
        {"S1-one-byte", "the UI does not come from the server"},
        {"S2-empty-is-none", "the UI does not come from the server"},
        {"S3-json-1", "the UI does not come from the server"},
        {"S4-json-2-differs", "the UI does not come from the server"},
        {"S5-utf8-bytes", "the UI does not come from the server"},
        {"S6-good-view", "the UI does not come from the server"},
        {"S7-good-view-2", "the UI does not come from the server"},
        {"S8-bad-view", "the UI does not come from the server"},
        {"L1-older-window-never", "the UI does not come from the server"},
        {"L2-in-step-then-deploy-then-back", "the UI does not come from the server"},
        {"L3-server-has-none", "the UI does not come from the server"},
        {"L4-window-has-no-file", "the UI does not come from the server"},
        {"L5-server-removes-then-redeploys", "the UI does not come from the server"},
        {"W1-main-walk", "the UI does not come from the server"},
        {"W2-window-without-file", "the UI does not come from the server"},
        {"W3-in-sync-wins-over-refused", "the UI does not come from the server"},
        {"H1-hidden-old-stamp-takes", "the UI does not come from the server"},
        {"H2-hidden-bad-refused-last-good-kept", "the UI does not come from the server"},
        {"H6-deploy-back-is-carried", "the UI does not come from the server"},
        {"H7-refused-not-checked-again", "the UI does not come from the server"},
        {"P1-hidden-timer", "the UI does not come from the server"},
        {"log-taken", "the UI does not come from the server"},
        {"log-not-taken", "the UI does not come from the server"},
        {"log-kept", "the UI does not come from the server"},
    });
    SETUP(argc == 2, "usage: v1_parity_row30 <tests/fixtures/v1-parity/row-30>");
    g_dir = argv[1];
    stamps();
    link_carries();
    window_steps();
    views_reload();
    hidden_link();
    hidden_verdict();
    log_formats();
    // Every store, link and host above ends with its function, before finish().
    return v1p::finish();
}
