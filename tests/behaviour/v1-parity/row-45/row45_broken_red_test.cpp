// v1 parity, PORTS row 45 (v1.0.21, PR #987): a broken session's cursor goes red at once, the recovery owed
// underneath; what the recovery starts, and work that runs, shows busy (models/Supervisor.tla BrokenNeverBusy).
// Drives v2's home for the row, app/sync/session_cursor.cpp, with tests/fixtures/v1-parity/row-45:
//   states.tsv  compute_activity / compute_cursor_state / cursor_look for each state;
//   walks.tsv   SessionCursorEngine steps, checked at the engine and in the window's replica (ServerSync -> WindowSync).
// Usage: v1_parity_row45 <fixture dir>. Exit 0 when every case matches v1; 1 with each mismatch named otherwise.
#include "session_cursor.h"
#include "sync.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;
using sync_ns::Activity;
using sync_ns::CursorLook;
using sync_ns::CursorState;
using sync_ns::LinkPhase;

namespace {

int g_cases = 0;
std::vector<std::string> g_failures;

void expect(bool ok, const std::string& what) {
    ++g_cases;
    if (!ok) g_failures.push_back(what);
}

std::vector<std::vector<std::string>> read_tsv(const std::string& path, std::size_t columns) {
    std::ifstream in(path);
    if (!in) {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        std::exit(2);
    }
    std::vector<std::vector<std::string>> rows;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string col;
        while (std::getline(ss, col, '\t')) cols.push_back(col);
        if (cols.size() != columns) {
            std::fprintf(stderr, "%s: %zu columns, want %zu: %s\n", path.c_str(), cols.size(), columns, line.c_str());
            std::exit(2);
        }
        rows.push_back(std::move(cols));
    }
    return rows;
}

sync_ns::SessionActivityInputs inputs_of(const std::string& flags, std::uint64_t session, const std::string& ai) {
    sync_ns::SessionActivityInputs in;
    in.session_id = session;
    in.ai = ai;
    if (flags == "-") return in;
    std::stringstream ss(flags);
    std::string f;
    while (std::getline(ss, f, ',')) {
        if (f == "open_turn") in.open_turn = true;
        else if (f == "driver_starting") in.driver_starting = true;
        else if (f == "recovery_owed") in.recovery_owed = true;
        else if (f == "harness_busy") in.harness_busy = true;
        else if (f.rfind("child_agents=", 0) == 0) in.child_agents = static_cast<std::uint32_t>(std::stoul(f.substr(13)));
        else if (f == "queued_prompts") in.queued_prompts = true;
        else if (f == "queued_continuations") in.queued_continuations = true;
        else if (f == "held") in.held = true;
        else if (f == "crashed") in.crashed = true;
        else if (f == "turn_errored") in.turn_errored = true;
        else if (f == "model_limit_pending") in.model_limit_pending = true;
        else if (f == "credits_out") in.credits_out = true;
        else {
            std::fprintf(stderr, "unknown flag %s\n", f.c_str());
            std::exit(2);
        }
    }
    return in;
}

std::string cursor_name(CursorState s) { return sync_ns::cursor_state_name(s); }
std::string look_name(CursorLook l) { return sync_ns::cursor_look_name(l); }
std::string v1_activity(Activity a) {
    switch (a) {
        case Activity::Idle: return "Idle";
        case Activity::Busy: return "Busy";
        case Activity::Working: return "Working";
        case Activity::Down: return "Down";
    }
    return "?";
}
// Fixture cursor names are v1's capitalised ones; v2's cursor_state_name may be lower case.
std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void states(const std::string& dir) {
    const sync_ns::PendingWaitLedger ledger;
    for (const auto& r : read_tsv(dir + "/states.tsv", 7)) {
        const std::string& name = r[0];
        const auto in = inputs_of(r[2], 1, "ivy");
        const Activity act = sync_ns::compute_activity(in, ledger);
        const CursorState cur = sync_ns::compute_cursor_state(LinkPhase::Connected, 0, in, ledger);
        const CursorLook look = sync_ns::cursor_look(cur);
        expect(v1_activity(act) == r[3], "states " + name + " [" + r[1] + "] {" + r[2] + "}: activity " +
                                               v1_activity(act) + ", v1 " + r[3] + " (" + r[6] + ")");
        expect(lower(cursor_name(cur)) == lower(r[4]),
               "states " + name + " [" + r[1] + "]: cursor " + cursor_name(cur) + ", v1 " + r[4]);
        expect(lower(look_name(look)) == lower(r[5]),
               "states " + name + " [" + r[1] + "]: look " + look_name(look) + ", v1 " + r[5]);
        // The row's done check, said once more as an invariant: broken with no work running is never busy or working.
        const bool broken = in.crashed || in.turn_errored;
        const bool work_runs = in.open_turn || in.harness_busy || in.driver_starting || in.child_agents > 0 ||
                               in.queued_prompts || in.queued_continuations;
        if (broken && !work_runs)
            expect(act != Activity::Busy && act != Activity::Working,
                   "states " + name + ": broken with no work running reads " + v1_activity(act));
    }
}

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win) {
    for (int i = 0; i < 6; ++i) {
        (void)win.tick();
        (void)srv.tick();
        (void)win.tick();
    }
}

void walks(const std::string& dir) {
    std::map<std::string, std::vector<std::vector<std::string>>> by_walk;
    std::vector<std::string> order;
    for (auto& r : read_tsv(dir + "/walks.tsv", 6)) {
        if (!by_walk.count(r[0])) order.push_back(r[0]);
        by_walk[r[0]].push_back(std::move(r));
    }
    for (const auto& walk : order) {
        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        if (!store_ns::Store::open(fs, "row45-" + walk, store_ns::OpenOptions{}, store).is_ok()) {
            expect(false, "walk " + walk + ": store did not open");
            continue;
        }
        sync_ns::MemoryChannelPair channels;
        sync_ns::ServerSync srv(*store, channels.server_side());
        sync_ns::WindowSync win(channels.window_side());
        sync_ns::SessionCursorEngine engine(*store);
        const bool ready = srv.start().is_ok() && engine.open(false).is_ok() &&
                           engine.register_session("ivy", 7, true).is_ok();
        expect(ready, "walk " + walk + ": engine did not start");
        if (!ready) continue;
        for (const auto& r : by_walk[walk]) {
            const std::string at = "walk " + walk + " step " + r[1] + " {" + r[2] + "}";
            const bool set = engine.set_session_state(inputs_of(r[2], 7, "ivy")).is_ok();
            expect(set, at + ": set_session_state refused");
            pump(srv, win);
            const Activity act = engine.activity_for(7);
            const CursorLook look = sync_ns::cursor_look(engine.cursor_for(7, LinkPhase::Connected, 0));
            const CursorLook shown = sync_ns::cursor_look(sync_ns::replicated_cursor_of(win, 7, LinkPhase::Connected, 0));
            const auto rec = engine.record_for(7);
            expect(v1_activity(act) == r[3],
                   at + ": engine activity " + v1_activity(act) + ", v1 " + r[3] + " (" + r[5] + ")");
            expect(rec && v1_activity(rec->activity) == r[3],
                   at + ": cursor record " + (rec ? v1_activity(rec->activity) : std::string("missing")) + ", v1 " + r[3]);
            expect(lower(look_name(look)) == lower(r[4]), at + ": engine look " + look_name(look) + ", v1 " + r[4]);
            expect(lower(look_name(shown)) == lower(r[4]), at + ": window look " + look_name(shown) + ", v1 " + r[4]);
        }
        srv.stop();
        (void)store->close();
    }
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
#ifdef NEXUS_ROW45_FIXTURE_DIR
    std::string dir = NEXUS_ROW45_FIXTURE_DIR;
#else
    std::string dir;
#endif
    if (argc > 1) dir = argv[1];
    if (dir.empty()) {
        std::fprintf(stderr, "usage: %s <tests/fixtures/v1-parity/row-45>\n", argv[0]);
        return 2;
    }
    states(dir);
    walks(dir);
    for (const auto& f : g_failures) std::fprintf(stderr, "MISMATCH %s\n", f.c_str());
    std::printf("v1 parity row 45: %d checks, %zu mismatched\n", g_cases, g_failures.size());
    parity_line("v1_parity_row45", static_cast<long long>(g_cases) - static_cast<long long>(g_failures.size()), static_cast<long long>(g_failures.size()));
    return g_failures.empty() ? 0 : 1;
}
