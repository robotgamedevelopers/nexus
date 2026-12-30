// PORTS row 54 acceptance (v1.0.21, PR #1043): housekeeping runs at most once across swaps; the image swapped to adopts
// the run going by its status. Drives v2's housekeeping home (app/jobs) with v1's expected behaviour from
// tests/fixtures/v1-parity/row-54 (see its README for the main 01058c7a source lines of every case).
//
// Part A drives what v2 has today (verify_housekeep_adopt). Part B needs v1's status line, adoptable schedule and
// wording, reached through row54_port.h; each of its cases is reported missing until the port lands. The done check
// ("a swap during housekeeping shows one pass, adopted, not two") is the swap walk at the end. No clock, processes,
// sockets or sleeps: every time and pid is the fixture's.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../common/v1_check.h"
#include "row54_port.h"

#ifndef ROW54_FIXTURE_DIR
#define ROW54_FIXTURE_DIR "tests/fixtures/v1-parity/row-54"
#endif

namespace {

using Row = std::vector<std::string>;

std::string unescape(const std::string& s) {
    if (s == "-") return {};
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char c = s[++i];
            out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<Row> rows(const std::string& dir, const char* name, std::size_t columns) {
    std::vector<Row> out;
    std::ifstream in(dir + "/" + name);
    SETUP(static_cast<bool>(in), std::string(name) + ": fixture file missing under " + dir);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        Row r;
        std::size_t start = 0;
        for (;;) {
            const std::size_t tab = line.find('\t', start);
            r.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
            if (tab == std::string::npos) break;
            start = tab + 1;
        }
        SETUP(r.size() == columns, std::string(name) + ": bad row: " + line);
        out.push_back(r);
    }
    return out;
}

std::int64_t num(const std::string& s) { return s == "-" || s.empty() ? 0 : static_cast<std::int64_t>(std::stoll(s)); }

void expect(bool ok, const std::string& what, const std::string& got = {}, const std::string& want = {}) {
    CHECK_V1(ok, what + (ok ? std::string() : "\n    got  " + got + "\n    want " + want));
}

void missing(const std::string& what) {
    CHECK_V1(false, what + ": missing in v2 (row54_port.h: NEXUS_APP_JOBS_HK_ADOPT unset)");
}

// Part A: the adoption decision, as Server::houseAdopt made it, through v2's verify_housekeep_adopt.
void adoption_decision(const std::string& dir) {
    for (const Row& r : rows(dir, "adopt.tsv", 10)) {
        const std::string& name = r[0];
        v1p::Case c("adopt/" + name);
        const row54::Run run{num(r[1]), num(r[2]), r[3]};
        std::string why;
        const bool adopted = nexus::app::jobs::verify_housekeep_adopt({run.pid, run.started, run.reason}, r[4] == "1",
                                                                      r[5] == "1", num(r[6]), why);
        expect(adopted == (r[7] == "adopt"), "adopt.tsv " + name + ": decision", adopted ? "adopt" : "refuse (" + why + ")",
               r[7]);
        if (r[8] != "-") expect(why == r[8], "adopt.tsv " + name + ": refusal wording", why, r[8]);
        if (r[9] == "-" || r[7] != "adopt") continue;
        if (!row54::ported()) { missing("adopt.tsv " + name + ": adopted log line"); continue; }
        const std::string line = row54::adopted_line(run);
        expect(line == r[9], "adopt.tsv " + name + ": adopted log line", line, r[9]);
    }
}

// Part B: the status a run writes and the image swapped to reads.
void status_line(const std::string& dir) {
    for (const Row& r : rows(dir, "status.tsv", 8)) {
        const std::string what = "status.tsv " + r[0];
        v1p::Case c("status/" + r[0]);
        if (!row54::ported()) { missing(what); continue; }
        const std::string text = unescape(r[6]);
        if (r[1] == "text") {
            const std::string got = row54::running_text({num(r[2]), num(r[3]), r[4]}, r[5] == "1");
            expect(got == text, what, got, text);
            continue;
        }
        row54::Run got;
        const bool some = row54::running_from(text, got);
        expect(some == (r[7] == "some"), what + ": names a run", some ? "some" : "none", r[7]);
        if (some && r[7] == "some")
            expect(got.pid == num(r[2]) && got.started == num(r[3]) && got.reason == r[4], what + ": the run",
                   std::to_string(got.pid) + " " + std::to_string(got.started) + " " + got.reason,
                   r[2] + " " + r[3] + " " + r[4]);
    }
}

void settings(const std::string& dir) {
    for (const Row& r : rows(dir, "settings.tsv", 2)) {
        const std::string what = "settings.tsv " + r[0];
        v1p::Case c("settings/" + r[0]);
        if (!row54::ported()) { missing(what); continue; }
        const std::int64_t got = row54::setting(r[0]);
        expect(got == num(r[1]), what, std::to_string(got), r[1]);
    }
}

std::map<std::string, row54::Space> spaces(const std::string& dir) {
    std::map<std::string, row54::Space> out;
    for (const Row& r : rows(dir, "spaces.tsv", 4)) out[r[0]] = {r[1], num(r[2]), num(r[3])};
    return out;
}

void schedule(const std::string& dir) {
    const auto sp = spaces(dir);
    std::unique_ptr<row54::Schedule> s;
    for (const Row& r : rows(dir, "schedule.tsv", 7)) {
        const std::string what = "schedule.tsv " + r[0] + "#" + r[1] + " " + r[2];
        v1p::Case c("schedule/" + r[0]);
        if (!row54::ported()) { missing(what); continue; }
        const std::string& op = r[2];
        if (op == "new") {
            s = row54::make_schedule(num(r[3]));
        } else if (!s) {
            SETUP(false, what + ": no schedule");
        } else if (op == "due") {
            const std::string got = s->due(num(r[3]), sp.at(r[4]));
            const std::string want = r[6] == "none" ? std::string() : r[6];
            expect(got == want, what, got.empty() ? "none" : got, r[6]);
        } else if (op == "adopt") {
            s->adopt({num(r[3]), num(r[4]), r[5]});
        } else if (op == "ended") {
            s->ended();
        } else if (op == "running") {
            expect(s->running() == (r[6] == "1"), what, s->running() ? "1" : "0", r[6]);
        } else if (op == "looked") {
            s->looked(num(r[3]));
        } else if (op == "wait") {
            const std::int64_t got = s->wait_seconds(num(r[3]));
            expect(got == num(r[6]), what, std::to_string(got), r[6]);
        } else if (op == "busy") {
            const std::string got = row54::busy_refusal(num(r[3]));
            expect(got == r[6], what, got, r[6]);
        } else {
            SETUP(false, what + ": unknown op");
        }
    }
}

// The row's done check: a swap during a pressure run shows one pass, adopted, not two. The image before starts the run
// and writes its status; the image swapped to reads it, verifies its child, adopts, and starts nothing beside it.
void swap_walk(const std::string& dir) {
    const auto sp = spaces(dir);
    const std::int64_t before = 1796482200, swap = 1796482800;
    const std::string reason = "pressure: /Volumes/work has 8.0 GiB free of 1800.0 GiB";
    v1p::Case c("swap-walk");
    if (!row54::ported()) { missing("swap walk: one pass across a swap"); return; }
    int passes = 0;
    auto first = row54::make_schedule(before - 3600);
    const std::string due = first->due(before, sp.at("full"));
    expect(due == reason, "swap walk: the image before starts a pressure run", due, reason);
    first->adopt({4242, before, due});   // its own start, as Schedule::started would record it
    ++passes;
    const std::string status = row54::running_text({4242, before, due}, false);
    auto second = row54::make_schedule(swap);   // the image swapped to: a schedule of its own, from now
    row54::Run named;
    expect(row54::running_from(status, named), "swap walk: the status names the run");
    std::string why;
    const bool ours = nexus::app::jobs::verify_housekeep_adopt({named.pid, named.started, named.reason}, true, true,
                                                               before, why);
    expect(ours, "swap walk: the run is this process's child", why, "adopted");
    if (ours) second->adopt(named);
    for (std::int64_t t = swap; t <= swap + 6 * 3600; t += 300)
        if (!second->due(t, sp.at("full")).empty()) ++passes;
    expect(passes == 1, "swap walk: one pass, adopted, not two", std::to_string(passes), "1");
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row54");
    // Housekeeping does not run at most once across swaps (row 3.12).
    static const char kWhy[] = "housekeeping does not run at most once across swaps";
    const std::map<std::string, std::string> kExpectedFail = {
        {"adopt/adopt-exact", kWhy},
        {"adopt/adopt-timer-exact", kWhy},
        {"adopt/adopt-start-plus-2", kWhy},
        {"adopt/adopt-start-plus-5", kWhy},
        {"adopt/adopt-start-minus-5", kWhy},
        {"adopt/refuse-start-unknown", kWhy},
        {"status/status-pressure", kWhy},
        {"status/status-pressure-dry", kWhy},
        {"status/status-timer", kWhy},
        {"status/parse-pressure", kWhy},
        {"status/parse-dry-run-reason-plain", kWhy},
        {"status/parse-timer", kWhy},
        {"status/parse-no-final-newline", kWhy},
        {"status/parse-older-run-names-no-process", kWhy},
        {"status/parse-truncated", kWhy},
        {"status/parse-ended-run", kWhy},
        {"status/parse-empty", kWhy},
        {"status/parse-process-line-without-header", kWhy},
        {"status/parse-pid-zero", kWhy},
        {"status/parse-started-zero", kWhy},
        {"status/parse-wrong-keyword", kWhy},
        {"status/parse-pid-not-a-number", kWhy},
        {"settings/every_seconds", kWhy},
        {"settings/first_seconds", kWhy},
        {"settings/pressure_check_seconds", kWhy},
        {"settings/pressure_repeat_seconds", kWhy},
        {"settings/low_free_percent", kWhy},
        {"settings/low_free_bytes", kWhy},
        {"schedule/fresh-no-adoption", kWhy},
        {"schedule/pressure-adopted", kWhy},
        {"schedule/timer-adopted", kWhy},
        {"swap-walk", kWhy},
    };
    v1p::expected_fail(kExpectedFail);
    const std::string dir = argc > 1 ? argv[1] : ROW54_FIXTURE_DIR;
    adoption_decision(dir);
    status_line(dir);
    settings(dir);
    schedule(dir);
    swap_walk(dir);
    if (!row54::ported())
        std::fprintf(stderr, "row-54: v2 lacks the status line, adoptable schedule and wording (Part B): see README\n");
    return v1p::finish();
}
