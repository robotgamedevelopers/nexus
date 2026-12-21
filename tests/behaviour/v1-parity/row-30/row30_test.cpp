// v1 parity, PORTS row 30: the UI comes from the server (v1.0.70-1.0.72, #1701, #1703, #1707).
//
// Drives v2's homes for the row with tests/fixtures/v1-parity/row-30 (v1's behaviour as data, cited there):
//   A10 app/sync (ServerSync, WindowSync over MemoryChannelPair): the bundle's stamp, the server's carry per link, the
//       window's decision, and one link with a HIDDEN window (only the link is ticked: no frame, no view poll).
//   A13 scripts/views (ViewsHost): a refused bundle keeps the last good live; policy checked while hidden (#1707).
//
// Usage: v1_parity_row30 <fixture dir>. No clock, no socket, no network; files only under the fixture dir (read).

#include "sync.h"
#include "store.h"
#include "fs.h"
#include "views_host.h"

#include "ui_bundle.h"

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
int g_pass = 0, g_fail = 0;

void pass(const std::string& c) { ++g_pass; std::printf("PASS %s\n", c.c_str()); }
void fail(const std::string& c, const std::string& why) { ++g_fail; std::printf("FAIL %s: %s\n", c.c_str(), why.c_str()); }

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
    if (!ok) { fail(file, "fixture file missing"); return out; }
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto f = split(line, '\t');
        if (f.size() != cols) { fail(file, "malformed row: " + line); continue; }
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


// ---- S: the stamp --------------------------------------------------------------------------------------------------
void stamps() {
    for (const auto& r : rows("stamps.tsv", 3)) {
        bool ok = false;
        const std::string bytes = read_file(g_dir + "/" + r[1], &ok);
        const std::string got = sync_ns::ui_bundle_stamp(bytes);
        if (!ok) fail(r[0], "bundle file missing");
        else if (got != dash(r[2])) fail(r[0], "stamp " + got + ", want " + r[2]);
        else pass(r[0]);
    }
}

// ---- L: the server's carry per link --------------------------------------------------------------------------------
void link_carries() {
    for (const auto& r : rows("link_carries.tsv", 5)) {
        sync_ns::UiBundleLink link;
        link.takes = r[1] == "1";
        link.hello = dash(r[2]);
        const auto servers = split(r[3], ','), want = split(r[4], ',');
        std::string got;
        for (std::size_t i = 0; i < servers.size(); ++i) got += (i ? "," : "") + std::string(link.carries(dash(servers[i])) ? "1" : "0");
        if (got != r[4] || want.size() != servers.size()) fail(r[0], "carries " + got + ", want " + r[4]);
        else pass(r[0]);
    }
}

// ---- W: the window's decision --------------------------------------------------------------------------------------
void window_steps() {
    for (const auto& w : walks(rows("window_steps.tsv", 7))) {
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
struct Taker {
    std::string file;   // the window's applied bundle (its policy.bundle.json)
    sync_ns::UiBundleWindow decision;
    std::vector<std::string>* log = nullptr;
    void take(const sync_ns::UiBundleRef& b) {
        using Step = sync_ns::UiBundleWindow::Step;
        const Step step = decision.got(b->stamp, sync_ns::ui_bundle_stamp(file));
        if (step == Step::Kept) log->push_back(sync_ns::ui_bundle_kept(b->stamp, "policy.bundle.json"));
        if (step != Step::Check) return;
        views::ViewsHost check;
        const auto rep = check.load_from_sources({views::ModuleSource{kModule, b->bytes}}, views::EvalLimits{}, false);
        decision.checked(b->stamp, rep.ok);
        if (rep.ok) {
            file = b->bytes;
            log->push_back(sync_ns::ui_bundle_taken(b->stamp));
        } else {
            log->push_back(sync_ns::ui_bundle_refused(b->stamp, rep.error));
        }
    }
};

HiddenRun run_hidden(bool takes, const std::string& window_file, const std::vector<std::string>& server_bundles) {
    HiddenRun out;
    out.window_file = window_file;
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "row30", store_ns::OpenOptions{}, store).is_ok()) {
        out.error = "store did not open";
        return out;
    }
    if (!store->transact([&](store_ns::Transaction& tx) { return tx.put("row30", "seed", bytes_of("x")); }).is_ok()) {
        out.error = "seed write failed";
        return out;
    }
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    if (!srv.start().is_ok()) { out.error = "server did not start"; return out; }
    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-row30";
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
    sync_ns::WindowSync win(channels.window_side(), wopt);
    int tick = 0;
    for (const auto& name : server_bundles) {
        if (!srv.set_ui_bundle(name == "none" ? sync_ns::UiBundleRef() :
                               sync_ns::make_ui_bundle(bundle_bytes(name))).is_ok()) {
            out.error = "server refused the bundle";
            return out;
        }
        const int before = arrivals;
        // A deploy also commits something, so the link has a state change to carry it on.
        if (!store->transact([&](store_ns::Transaction& tx) {
                return tx.put("row30", "deploy", bytes_of(std::to_string(++tick)));
            }).is_ok()) {
            out.error = "deploy write failed";
            return out;
        }
        // Hidden: only the link turns (the window's link thread and the server). No frame, no view poll.
        for (int i = 0; i < 8; ++i) {
            if (!win.tick().is_ok() || !srv.tick().is_ok() || !win.tick().is_ok()) {
                out.error = "link tick failed: " + win.last_error().message;
                return out;
            }
        }
        out.carried.push_back(arrivals > before ? 1 : 0);
    }
    out.window_file = taker.file;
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
        else fail(r[0], why);
    }
}

// ---- P: policy checked while hidden (#1707) ------------------------------------------------------------------------
void hidden_verdict() {
    for (const auto& w : walks(rows("hidden_verdict.tsv", 7))) {
        views::ViewsHost host;
        sync_ns::UiBundlePolicy policy;
        std::string why;
        int n = 0;
        for (const auto& r : w.second) {
            ++n;
            bool wrote = false;
            if (r[1] == "load") {
                policy.load(sync_ns::make_ui_bundle(bundle_bytes(r[2])));
            } else if (r[1] == "tick" || r[1] == "frame") {
                wrote = policy.tick([&](const std::string& bytes) {
                    return host.load_from_sources({views::ModuleSource{kModule, bytes}}, views::EvalLimits{}, false).ok;
                });
            } else {
                why = "unknown event " + r[1];
                break;
            }
            const auto& v = policy.verdict();
            const bool verdict_ok = r[3] == "-" ? (!v && r[4] == "-") :
                v && v->stamp == sync_ns::ui_bundle_stamp(bundle_bytes(r[3])) && v->applied == (r[4] == "true");
            bool live_ok = host.live_generation() == 0;
            if (r[5] != "-") {
                const auto answer = host.call(kModule, "answer");
                live_ok = answer.ok && answer.result_json.find(r[5] == "good-view" ? "row30-good" : "row30-deployed")
                          != std::string::npos;
            }
            if (!verdict_ok || !live_ok || wrote != (r[6] == "1")) {
                why = "event " + std::to_string(n) + " " + r[1] + ": " +
                      (!verdict_ok ? "verdict" : !live_ok ? "live answer" : "new verdict") + " differs";
                break;
            }
        }
        if (why.empty()) pass(w.first); else fail(w.first, why);
    }
}

void log_formats() {
    const auto rs = rows("client_log.tsv", 2);
    if (rs.size() != 3) fail("client_log.tsv", "want 3 formats");
    for (const auto& r : rs) {
        std::string got;
        if (r[0] == "taken") got = sync_ns::ui_bundle_taken("{stamp}");
        if (r[0] == "not-taken") got = sync_ns::ui_bundle_refused("{stamp}", "{why}");
        if (r[0] == "kept") got = sync_ns::ui_bundle_kept("{stamp}", "{file}");
        if (got == r[1]) pass("log-" + r[0]);
        else fail("log-" + r[0], got);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: v1_parity_row30 <tests/fixtures/v1-parity/row-30>\n");
        return 2;
    }
    g_dir = argv[1];
    stamps();
    link_carries();
    window_steps();
    views_reload();
    hidden_link();
    hidden_verdict();
    log_formats();
    std::printf("v1_parity_row30: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
