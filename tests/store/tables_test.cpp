// Unit tests of the server's tables (src/store/tables.h), on MemFs: no time, no sockets, no files. Each group is one
// ctest entry. The crash group crashes at every mutating call of a run that compacts several times and checks, after
// every crash, what models/store/Tables.tla says: every acknowledged step is there, nothing is there twice, the log is
// read exactly once in order; and the same run with each planted fault (TablesOptions::Fault) must fail that check.

#include "store/tables.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace nexus::store;

namespace {

int failures = 0;

#define CHECK(cond)                                                                                                   \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);                             \
            ++failures;                                                                                               \
        }                                                                                                             \
    } while (0)

const std::string kDir = "store";

std::unique_ptr<Tables> open(MemFs& fs, TablesOptions o = {}, Status* status = nullptr) {
    std::unique_ptr<Tables> t;
    Status s = fs.make_dir(kDir);
    if (s.is_ok()) s = Tables::open(fs, kDir, o, t);
    if (status) *status = s;
    return s.is_ok() ? std::move(t) : nullptr;
}

TableChange put(std::string table, std::string key, std::string value) {
    return {TableChange::Kind::Put, std::move(table), std::move(key), std::move(value)};
}
TableChange drop(std::string table, std::string key) { return {TableChange::Kind::Drop, std::move(table), std::move(key), {}}; }

TablesStep step(std::string op, std::vector<TableChange> changes, std::vector<LogEntry> log = {}) {
    TablesStep s;
    s.op = op;
    s.receipt = "receipt of " + op;
    s.changes = std::move(changes);
    s.log = std::move(log);
    return s;
}

std::vector<LogEntry> all_log(const Tables& t) {
    std::vector<LogEntry> out;
    Status s = t.read_log(0, [&](const LogEntry& e) {
        out.push_back(e);
        return true;
    });
    CHECK(s.is_ok());
    return out;
}

void test_basic() {
    MemFs fs;
    auto t = open(fs);
    CHECK(t);
    CHECK(t->commit(step("a", {put("cards", "1/c1", "{\"state\":\"ready\"}"), put("rows", "1/r1", "{}")})).is_ok());
    CHECK(*t->get("cards", "1/c1") == "{\"state\":\"ready\"}");
    CHECK(t->commit(step("b", {put("cards", "1/c1", "{\"state\":\"working\"}"), drop("rows", "1/r1")})).is_ok());
    CHECK(*t->get("cards", "1/c1") == "{\"state\":\"working\"}");
    CHECK(t->get("rows", "1/r1") == nullptr);
    CHECK(t->table("rows") == nullptr);
    // Refusals change nothing.
    CHECK(t->commit(step("", {put("cards", "x", "{}")})).code() == Status::Code::Refused);
    CHECK(t->commit(step("c", {put("cards", "x", "{}"), put("cards", "x", "{}")})).code() == Status::Code::Refused);
    CHECK(t->commit(step("c", {drop("cards", "absent")})).code() == Status::Code::Refused);
    CHECK(t->commit(step("c", {put("", "x", "{}")})).code() == Status::Code::Refused);
    CHECK(t->get("cards", "x") == nullptr);
    CHECK(t->receipt("c") == nullptr);
    t.reset();
    t = open(fs);
    CHECK(t && *t->get("cards", "1/c1") == "{\"state\":\"working\"}" && t->get("rows", "1/r1") == nullptr);
}

void test_ops() {
    MemFs fs;
    auto t = open(fs);
    CHECK(t->commit(step("op1", {put("cards", "c", "1")})).is_ok());
    // The same operation again: refused, its first receipt kept, nothing changed.
    Status s = t->commit(step("op1", {put("cards", "c", "2")}));
    CHECK(s.code() == Status::Code::Refused);
    CHECK(*t->get("cards", "c") == "1");
    CHECK(t->receipt("op1") && *t->receipt("op1") == "receipt of op1");
    t.reset();
    t = open(fs);
    CHECK(t->commit(step("op1", {put("cards", "c", "3")})).code() == Status::Code::Refused);
    CHECK(*t->get("cards", "c") == "1");
    TablesStep f = step("op2", {put("cards", "c", "4")});
    f.forget_ops = true;
    CHECK(t->commit(f).is_ok());
    CHECK(t->receipt("op1") == nullptr && t->receipt("op2") != nullptr && t->ops() == 1);
    t.reset();
    t = open(fs);
    CHECK(t->receipt("op1") == nullptr && t->receipt("op2") != nullptr);
}

void test_log() {
    MemFs fs;
    TablesOptions o;
    o.compact_bytes = 64;   // a compaction every few steps
    auto t = open(fs, o);
    std::vector<LogEntry> want;
    for (std::uint64_t i = 1; i <= 40; ++i) {
        LogEntry e{i * 3, "{\"event\":" + std::to_string(i) + "}"};
        want.push_back(e);
        CHECK(t->commit(step("op" + std::to_string(i), {put("t", "k" + std::to_string(i % 5), "v")}, {e})).is_ok());
    }
    CHECK(all_log(*t) == want);
    CHECK(t->commit(step("low", {}, {LogEntry{120, "x"}})).code() == Status::Code::Refused);
    t.reset();
    t = open(fs, o);
    CHECK(all_log(*t) == want);
    CHECK(t->log_last() == 120);
    std::vector<LogEntry> tail;
    CHECK(t->read_log(100, [&](const LogEntry& e) { tail.push_back(e); return true; }).is_ok());
    CHECK(tail.size() == 7 && tail.front().seq == 102);
}

void test_archive() {
    MemFs fs;
    auto t = open(fs);
    std::vector<TableChange> docs = {put("cards", "1/c1", "{}"), put("cards", "1/c2", "{\"a\":1}")};
    CHECK(t->write_archive("cards-1", docs).is_ok());
    CHECK(t->write_archive("cards-1", docs).code() == Status::Code::Refused);
    CHECK(t->write_archive("../x", docs).code() == Status::Code::Refused);
    std::vector<TableChange> back;
    CHECK(t->read_archive("cards-1", [&](const TableChange& d) { back.push_back(d); return true; }).is_ok());
    CHECK(back == docs);
    // A piece at a time; an unfinished one is gone at open, a finished one is there.
    Tables::SegmentWriter w;
    CHECK(t->begin_archive("events-1", w).is_ok());
    for (int i = 0; i < 1000; ++i) CHECK(w.add_document(put("events", std::to_string(i), std::string(100, 'x'))).is_ok());
    CHECK(t->finish(w).is_ok());
    Tables::SegmentWriter u;
    CHECK(t->begin_archive("never", u).is_ok());
    CHECK(u.add_document(put("t", "k", "v")).is_ok());
    t.reset();
    t = open(fs);
    CHECK(t->archives() == (std::vector<std::string>{"cards-1", "events-1"}));
    CHECK(!fs.has(kDir + "/tables-tmp.never"));
    std::size_t n = 0;
    CHECK(t->read_archive("events-1", [&](const TableChange&) { ++n; return true; }).is_ok());
    CHECK(n == 1000);
}

void test_log_import() {
    MemFs fs;
    auto t = open(fs);
    Tables::SegmentWriter w;
    CHECK(t->begin_log_segment(w).is_ok());
    CHECK(w.add_entry({5, "a"}).is_ok());
    CHECK(w.add_entry({5, "b"}).code() == Status::Code::Refused);
    CHECK(w.add_entry({9, "c"}).is_ok());
    CHECK(t->finish(w).is_ok());
    CHECK(t->log_last() == 9);
    CHECK(t->commit(step("x", {}, {LogEntry{9, "d"}})).code() == Status::Code::Refused);
    CHECK(t->commit(step("x", {}, {LogEntry{10, "d"}})).is_ok());
    // Entries wait for a segment now: no log segment may be written until a compaction.
    Tables::SegmentWriter v;
    CHECK(t->begin_log_segment(v).code() == Status::Code::Refused);
    t.reset();
    t = open(fs);
    CHECK(all_log(*t) == (std::vector<LogEntry>{{5, "a"}, {9, "c"}, {10, "d"}}));
}

// The run the crash group crashes: steps that put, drop and log, with compactions between.
struct Run {
    std::vector<TablesStep> steps;
};

Run make_run() {
    Run r;
    for (std::uint64_t i = 1; i <= 24; ++i) {
        std::vector<TableChange> ch = {put("t", "k" + std::to_string(i % 4), "v" + std::to_string(i))};
        if (i % 6 == 0) ch.push_back(drop("t", "k" + std::to_string((i + 1) % 4)));
        r.steps.push_back(step("op" + std::to_string(i), ch, {LogEntry{i * 2, "e" + std::to_string(i)}}));
    }
    return r;
}

// The state after the first n steps that commit (a drop of an absent document is refused, so it is skipped as the
// code skips it: the model's Step requires its drops to be there).
struct Expect {
    std::map<std::string, Table> tables;
    std::vector<LogEntry> log;
    std::vector<std::string> ops;
};

bool apply_expect(Expect& e, const TablesStep& s) {
    for (const TableChange& c : s.changes)
        if (c.kind == TableChange::Kind::Drop && (!e.tables.count(c.table) || !e.tables[c.table].count(c.key)))
            return false;
    for (const TableChange& c : s.changes) {
        if (c.kind == TableChange::Kind::Put) e.tables[c.table][c.key] = c.value;
        else {
            e.tables[c.table].erase(c.key);
            if (e.tables[c.table].empty()) e.tables.erase(c.table);
        }
    }
    for (const LogEntry& l : s.log) e.log.push_back(l);
    e.ops.push_back(s.op);
    return true;
}

// One crash at mutating call `k` of the run; true when what is there after reopening is a prefix of the run at least
// as long as what was acknowledged, read exactly once. With `retry`, each step whose commit failed is sent again after
// the reopen (a caller that lost the reply), and the result must still apply each operation once.
bool crash_run(std::uint64_t k, TablesOptions::Fault fault, bool all, bool retry) {
    MemFs fs;
    TablesOptions o;
    o.compact_bytes = 96;
    o.fault = fault;
    auto t = open(fs, o);
    if (!t) return false;
    const Run run = make_run();
    fs.fail_at(k);
    std::size_t acked = 0;
    std::size_t tried = 0;
    for (const TablesStep& s : run.steps) {
        ++tried;
        Status st = t->commit(s);
        if (st.code() == Status::Code::Refused) continue;
        if (!st.is_ok()) break;
        acked = tried;
    }
    t.reset();
    fs.crash(fs.plan_all(all));
    fs.fail_at(0);
    Status s;
    t = open(fs, o, &s);
    if (!t) {
        if (fault == TablesOptions::Fault::None)
            std::fprintf(stderr, "crash at call %llu (all %d): open: %s\n", (unsigned long long)k, all, s.message().c_str());
        return false;
    }
    if (retry) {
        for (std::size_t i = acked; i < run.steps.size(); ++i) {
            Status r = t->commit(run.steps[i]);
            if (!r.is_ok() && r.code() != Status::Code::Refused) return false;
        }
    }
    // What is there must be the fold of some prefix of the run, no shorter than what was acknowledged.
    const std::vector<LogEntry> log = all_log(*t);
    Expect e;
    for (std::size_t n = 0; n <= run.steps.size(); ++n) {
        if (n > 0) apply_expect(e, run.steps[n - 1]);
        if (n < (retry ? run.steps.size() : acked)) continue;
        bool ops_ok = true;
        for (const std::string& op : e.ops) ops_ok = ops_ok && t->receipt(op) != nullptr;
        if (t->tables() == e.tables && log == e.log && ops_ok && t->ops() == e.ops.size()) return true;
    }
    if (fault == TablesOptions::Fault::None)
        std::fprintf(stderr, "crash at call %llu (all %d retry %d): acked %zu, log %zu entries, ops %zu: no prefix\n",
                     (unsigned long long)k, all, retry, acked, log.size(), t->ops());
    return false;
}

void test_crash() {
    for (bool all : {false, true}) {
        for (bool retry : {false, true}) {
            for (std::uint64_t k = 1; k <= 400; ++k) CHECK(crash_run(k, TablesOptions::Fault::None, all, retry));
        }
    }
}

// Each planted fault must be caught by the same check at some crash point: the test is red when the fault is planted.
// An operation sent again with a plan made since (what a caller that lost the reply does) changes nothing.
bool applied_once(TablesOptions::Fault fault) {
    MemFs fs;
    TablesOptions o;
    o.fault = fault;
    auto t = open(fs, o);
    t->commit(step("op", {put("t", "k", "first")}));
    t->commit(step("op", {put("t", "k", "second")}));
    t.reset();
    t = open(fs, o);
    return *t->get("t", "k") == "first";
}

void test_faults() {
    CHECK(applied_once(TablesOptions::Fault::None));
    CHECK(!applied_once(TablesOptions::Fault::ApplyTwice));
    for (TablesOptions::Fault f : {TablesOptions::Fault::SnapshotFirst, TablesOptions::Fault::KeepOverlap,
                                   TablesOptions::Fault::NamedFirst}) {
        bool caught = false;
        for (std::uint64_t k = 1; k <= 400 && !caught; ++k)
            for (bool all : {false, true})
                for (bool retry : {false, true}) caught = caught || !crash_run(k, f, all, retry);
        CHECK(caught);
    }
}

struct Group {
    const char* name;
    void (*run)();
};
const Group kGroups[] = {
    {"basic", test_basic}, {"ops", test_ops},       {"log", test_log},       {"archive", test_archive},
    {"log_import", test_log_import}, {"crash", test_crash}, {"faults", test_faults},
};

} // namespace

int main(int argc, char** argv) {
    bool ran = false;
    for (const Group& g : kGroups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "tables_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "tables_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("tables_test: ok\n");
    return 0;
}
