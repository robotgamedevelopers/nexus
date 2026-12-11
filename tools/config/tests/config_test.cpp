#include "config.hpp"
#include "capabilities.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace nexus::config {
namespace {

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                                   \
        }                                                                                   \
    } while (false)



struct TempDir {
    std::string path;
    TempDir() {
        const char* td = std::getenv("TMPDIR");
        std::string base = (td != nullptr && td[0] != '\0') ? std::string(td) : "/tmp";
        while (base.size() > 1 && base.back() == '/') base.pop_back();
        std::string tmpl = base + "/nexus-config-test-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* mk = ::mkdtemp(buf.data());
        CHECK(mk != nullptr);
        path = mk;
    }
    ~TempDir() { remove_all(path); }
    static void remove_all(const std::string& p) {
        struct stat st {};
        if (::lstat(p.c_str(), &st) != 0) return;
        if (!S_ISDIR(st.st_mode)) {
            ::unlink(p.c_str());
            return;
        }
        DIR* d = ::opendir(p.c_str());
        if (d != nullptr) {
            std::vector<std::string> ch;
            while (struct dirent* e = ::readdir(d)) {
                if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
                ch.push_back(p + "/" + e->d_name);
            }
            ::closedir(d);
            for (const auto& c : ch) remove_all(c);
        }
        ::rmdir(p.c_str());
    }
};

std::string read_file(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    std::string out;
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            CHECK(false);
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

void write_file(const std::string& path, std::string_view data, mode_t mode = 0600) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    CHECK(fd >= 0);
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::write(fd, data.data() + sent, data.size() - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            CHECK(false);
        }
        sent += static_cast<size_t>(n);
    }
    CHECK(::close(fd) == 0);
}

bool contains(std::string_view hay, std::string_view needle) {
    return hay.find(needle) != std::string_view::npos;
}

Timestamp make_t0() {
    Timestamp t;
    CHECK(parse_rfc3339("2026-11-30T12:00:00Z", t));
    return t;
}

std::function<Timestamp()> make_clock() {
    auto n = std::make_shared<int>(0);
    const Timestamp t0 = make_t0();
    return [n, t0]() {
        ++(*n);
        Timestamp t = t0;
        t.sec += static_cast<int64_t>(*n) * 60;
        return t;
    };
}

LocalStore reopen(const std::string& dir, std::function<Timestamp()> now_fn) {
    LocalStore st;
    Status s = open_local(dir, st);
    CHECK(s.ok());
    st.now_fn = std::move(now_fn);
    return st;
}

int64_t do_write(LocalStore& st, const std::string& kind_name, const std::string& op, const std::string& name,
                 const std::map<std::string, std::string>& f) {
    Row before, after;
    if (op != "add") before = st.rows[kind_name][name];
    if (op != "remove") {
        after.name = name;
        after.f = f;
    }
    int64_t rev = 0;
    Status s = st.write(*find_kind(kind_name), op, before, after, "rowan", "", false, rev);
    CHECK(s.ok());
    return rev;
}

std::vector<int64_t> hist_ids(const std::vector<HistoryEntry>& hs) {
    std::vector<int64_t> out;
    for (const auto& h : hs) out.push_back(h.id);
    return out;
}

std::string list_on(Store& st, const std::vector<std::string>& args) {
    std::string out, diag;
    Deps d;
    d.getenv_fn = [](const std::string&) { return ""; };
    d.hostname_fn = [](std::string& h) { h = "h"; return true; };
    d.now_fn = []() { return Timestamp{0, 0}; };
    d.store = &st;
    const int rc = run_cli(args, d, out, diag);
    CHECK(rc == 0);
    return out;
}

Row machine_row(const std::map<std::string, std::string>& fields = {}) {
    Row r;
    r.name = "box";
    r.f = {{"user", "ops"}, {"roles", "bench"}, {"runners", "0"}, {"runner_env", "{}"}};
    for (const auto& kv : fields) r.f[kv.first] = kv.second;
    return r;
}

// --- Walk implementation (mirrors tools/config/local_walk_test.go & models/ConfigJournalTrace.tla) ---

bool parse_walk_entry(const HistoryEntry& h, WalkEntry& out, std::string& err) {
    if (h.actor == "legacy") {
        out = {h.id, 0};
        return true;
    }
    if (h.actor.empty() || h.actor[0] != 'a') {
        err = "actor is not the walk's: " + h.actor;
        return false;
    }
    char* endp = nullptr;
    const long long a = std::strtoll(h.actor.c_str() + 1, &endp, 10);
    if (endp == h.actor.c_str() + 1 || *endp != '\0') {
        err = "actor is not the walk's: " + h.actor;
        return false;
    }
    out = {h.id, static_cast<int64_t>(a)};
    return true;
}

bool observe_step(const std::string& dir, const std::string& op, const std::string& pc, WalkStep& out,
                  std::string& err) {
    out = WalkStep{};
    out.op = op;
    out.pc = pc;
    LocalStore st;
    Status os = open_local(dir, st);
    if (!os.ok()) {
        err = os.msg;
        return false;
    }
    for (const auto& h : st.entries_inline) {
        WalkEntry we;
        if (!parse_walk_entry(h, we, err)) return false;
        out.inline_entries.push_back(we);
    }
    out.next_id = (st.next_id != 0) ? st.next_id : (static_cast<int64_t>(st.entries_inline.size()) + 1);

    std::string raw;
    const std::string jpath = dir + "/history.jsonl";
    struct stat jst {};
    if (::stat(jpath.c_str(), &jst) == 0) {
        raw = read_file(jpath);
    }
    if (static_cast<int64_t>(raw.size()) < st.journal) {
        err = "journal smaller than committed";
        return false;
    }
    if (st.journal > 0 && raw[static_cast<size_t>(st.journal - 1)] != '\n') {
        err = "committed length not at line end";
        return false;
    }
    for (size_t i = 0; i < static_cast<size_t>(st.journal); ++i) {
        if (raw[i] == '\n') ++out.committed;
    }
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t nl = raw.find('\n', pos);
        const bool whole = (nl != std::string::npos);
        const size_t end = whole ? nl : raw.size();
        const std::string_view line(raw.data() + pos, end - pos);
        Json ej;
        std::string jerr;
        const bool parsed = whole && json_parse(line, ej, jerr) && ej.kind == JsonKind::Object;
        if (!parsed) {
            if (whole && end + 1 < raw.size()) {
                err = "broken line inside journal";
                return false;
            }
            out.journal.push_back({0, 0});
            break;
        }
        HistoryEntry he;
        if (const Json* v = ej.find_ci("ID")) he.id = v->int_val;
        if (const Json* v = ej.find_ci("Actor")) he.actor = v->str;
        WalkEntry we;
        if (!parse_walk_entry(he, we, err)) return false;
        out.journal.push_back(we);
        if (!whole) break;
        pos = nl + 1;
    }
    std::vector<HistoryEntry> hs;
    Status ls = st.load_entries(hs);
    if (!ls.ok()) {
        err = ls.msg;
        return false;
    }
    for (const auto& h : hs) {
        WalkEntry we;
        if (!parse_walk_entry(h, we, err)) return false;
        out.view.push_back(we);
    }
    return true;
}

std::string tla_entries(const std::vector<WalkEntry>& es) {
    std::string out = "<<";
    for (size_t i = 0; i < es.size(); ++i) {
        if (i > 0) out += ", ";
        out += "<<" + std::to_string(es[i].id) + ", " + std::to_string(es[i].attempt) + ">>";
    }
    out += ">>";
    return out;
}

}  // namespace

bool journal_walk(const std::string& dir, uint64_t seed, int steps, std::vector<WalkStep>& out_trace,
                  int& out_legacy, std::string& err) {
    out_trace.clear();
    std::mt19937_64 rng(seed);
    out_legacy = static_cast<int>(rng() % 3ULL);
    if (out_legacy > 0) {
        Json arr = Json::make_array();
        for (int i = 1; i <= out_legacy; ++i) {
            arr.arr.push_back(Json::make_object({
                {"ID", Json::make_int(i)},
                {"At", Json::make_string("2026-11-01T00:00:00Z")},
                {"Actor", Json::make_string("legacy")},
                {"Kind", Json::make_string("machine")},
                {"Name", Json::make_string("old")},
                {"Op", Json::make_string("add")},
                {"Before", Json::make_null()},
                {"After", Json::make_object()},
            }));
        }
        Json old = Json::make_object({
            {"Rows", Json::make_object()},
            {"Entries", std::move(arr)},
        });
        write_file(dir + "/state.json", json_dump(old, false, false), 0600);
    }

    auto record = [&](const std::string& op, const std::string& pc) -> bool {
        WalkStep ws;
        if (!observe_step(dir, op, pc, ws, err)) return false;
        out_trace.push_back(std::move(ws));
        return true;
    };
    if (!record("init", "idle")) return false;

    auto clock_fn = make_clock();
    size_t durable = 0;
    for (int attempt = 1; static_cast<int>(out_trace.size()) < steps; ++attempt) {
        static constexpr const char* kChoices[6] = {"", "", "", "truncated", "appended", "synced"};
        const std::string crash_step = kChoices[rng() % 6ULL];

        LocalStore st;
        Status os = open_local(dir, st);
        if (!os.ok()) {
            err = os.msg;
            return false;
        }
        st.now_fn = clock_fn;
        st.crash_at = [&](std::string_view step, std::string& cerr) -> bool {
            std::string op;
            if (step == "truncated") op = "Truncate";
            else if (step == "appended") op = "Append";
            else if (step == "synced") op = "Sync";
            if (!record(op, std::string(step))) {
                cerr = err;
                return false;
            }
            if (step == "truncated") {
                durable = std::min<size_t>(durable, static_cast<size_t>(out_trace.back().committed));
            } else if (step == "synced") {
                durable = out_trace.back().journal.size();
            }
            if (step == crash_step) {
                cerr = "simulated crash";
                return false;
            }
            return true;
        };
        Row r;
        r.name = "m" + std::to_string(attempt);
        int64_t rev = 0;
        Status ws = st.write(*find_kind("machine"), "add", Row{}, r, "a" + std::to_string(attempt), "", false, rev);
        if (ws.ok()) {
            if (!record("Commit", "idle")) return false;
        } else if (ws.msg == "simulated crash") {
            const std::string jpath = dir + "/history.jsonl";
            const std::string raw = read_file(jpath);
            std::vector<std::string> lines;
            size_t pos = 0;
            while (pos < raw.size()) {
                size_t nl = raw.find('\n', pos);
                if (nl == std::string::npos) {
                    lines.push_back(raw.substr(pos));
                    break;
                }
                lines.push_back(raw.substr(pos, nl - pos + 1));
                pos = nl + 1;
            }
            const size_t keep = durable + static_cast<size_t>(rng() % (lines.size() - durable + 1));
            std::string kept;
            for (size_t i = 0; i < keep; ++i) kept += lines[i];
            if (keep < lines.size() && (rng() % 2ULL) == 0) {
                kept += lines[keep].substr(0, lines[keep].size() / 2);
            }
            write_file(jpath, kept, 0600);
            if (!record("Crash", "idle")) return false;
            durable = out_trace.back().journal.size();
        } else {
            err = ws.msg;
            return false;
        }
    }
    return true;
}

bool write_trace_data(const std::string& path, const std::vector<WalkStep>& trace, int attempts, std::string& err) {
    (void)err;
    std::ostringstream oss;
    oss << "---- MODULE ConfigJournalTraceData ----\n"
        << "\\* Written by tools/config/tests/config_test.cpp (journal_walk): one record per step of the store's code.\n"
        << "EXTENDS Sequences\n"
        << "TraceMaxAttempts == " << attempts << "\n"
        << "Trace == <<\n";
    for (size_t i = 0; i < trace.size(); ++i) {
        const auto& r = trace[i];
        oss << "  [op |-> " << json_quote(r.op, false)
            << ", pc |-> " << json_quote(r.pc, false)
            << ", inline |-> " << tla_entries(r.inline_entries)
            << ", committed |-> " << r.committed
            << ", nextId |-> " << r.next_id
            << ", journal |-> " << tla_entries(r.journal)
            << ", view |-> " << tla_entries(r.view) << "]"
            << (i + 1 < trace.size() ? "," : "") << "\n";
    }
    oss << ">>\n====\n";
    write_file(path, oss.str(), 0644);
    return true;
}

namespace {

// --- Tests ---

void test_empty_list_and_history_point_at_registry() {
    LocalStore empty;
    const std::string text = list_on(empty, {"friend", "list"});
    CHECK(contains(text, "CONFIG LIST kind=friend rows=0\n"));
    CHECK(contains(text, "nexus_registry friend list"));

    const std::string js = list_on(empty, {"friend", "list", "--json"});
    CHECK(contains(js, R"("facts":{"kind":"friend","rows":0,"registry":"nexus_registry friend list"})"));

    LocalStore held;
    held.rows["harness"]["claude"] = Row{"claude", {{"display_name", "Claude"}}, "", ""};
    const std::string htext = list_on(held, {"harness", "list"});
    CHECK(contains(htext, "rows=1"));
    CHECK(!contains(htext, "nexus_registry"));

    const std::string hist_text = list_on(empty, {"history"});
    CHECK(contains(hist_text, "CONFIG HISTORY rows=0\n"));
    CHECK(contains(hist_text, "nexus_registry history"));

    const std::string hist_js = list_on(empty, {"history", "--json"});
    CHECK(contains(hist_js, R"("facts":{"rows":0,"more":false,"registry":"nexus_registry history"})"));

    LocalStore held_hist;
    held_hist.entries_inline.push_back({1, "1970-01-01T00:00:00Z", "a", "harness", "claude", "add", false, {}, false, {}});
    const std::string hht = list_on(held_hist, {"history"});
    CHECK(contains(hht, "rows=1"));
    CHECK(!contains(hht, "nexus_registry"));
}

void test_config_call_says_where_fleet_is() {
    TempDir td;
    const std::string dir = td.path + "/fleet-config";
    auto ask = [&](const std::string& body, std::string& out) -> Status {
        out.clear();
        return mcp_call({"mcp-call", dir, "emma"}, body, out);
    };
    std::string out;
    Status s = ask(R"({"action":"inventory"})", out);
    CHECK(!s.ok() && contains(s.msg, R"(nexus_registry ["inventory"])"));

    s = ask(R"({"action":"machine nonesuch"})", out);
    CHECK(!s.ok() && contains(s.msg, "<kind> list|show|add|set|remove"));

    s = ask(R"({"args":["machine","list"]})", out);
    CHECK(!s.ok() && contains(s.msg, "\"args\"") && contains(s.msg, "nexus_registry"));
}

void test_plain_facts_and_inventory_refusals() {
    const Kind* mk = find_kind("machine");
    const Kind* sk = find_kind("service");
    const Row cur = machine_row();
    for (const auto& fields : std::vector<std::map<std::string, std::string>>{
             {{"user", "glenn"}}, {{"user", "ops-1"}}, {{"user", "Administrator"}}, {{"user", "svc_build$"}},
             {{"address", "100.64.0.1"}}, {{"address", "box.tail1234.ts.net"}},
             {{"address", "fe80::1%en0"}}, {{"address", "[::1]"}},
             {{"os", "darwin"}}, {{"os", "windows"}}, {{"arch", "x86_64"}}, {{"arch", "arm64"}}}) {
        Row out;
        CHECK(mk->merge(cur, fields, out).ok());
    }
    for (const auto& fields : std::vector<std::map<std::string, std::string>>{
             {{"user", "ALL ALL=(ALL) NOPASSWD:ALL #"}},
             {{"user", "{{ lookup('pipe', 'id') }}"}},
             {{"user", "a\tb"}},
             {{"address", "{{ x }}"}},
             {{"address", "host -oProxyCommand=x"}},
             {{"os", "{% if 1 %}linux{% endif %}"}},
             {{"arch", "{# x #}arm64"}}}) {
        Row out;
        CHECK(!mk->merge(cur, fields, out).ok());
    }
    const Row svc{"bus", {{"machine", "box"}, {"argv", R"(["/bin/true"])"}, {"keepalive", "true"}, {"every", "0"}, {"env", "{}"}}, "", ""};
    {
        Row out;
        CHECK(sk->merge(svc, {{"seat", "ada"}}, out).ok());
    }
    for (const char* seat : {"{{ x }}", "ada --as rowan", "a/b"}) {
        Row out;
        CHECK(!sk->merge(svc, {{"seat", seat}}, out).ok());
    }
    for (const auto& fields : std::vector<std::map<std::string, std::string>>{
             {{"user", "{{ lookup('pipe', 'id') }}"}},
             {{"user", "ALL ALL=(ALL) NOPASSWD:ALL #"}},
             {{"address", "{% raw %}x"}},
             {{"address", std::string("10.0.0.1\0", 9)}},
             {{"os", "{# x #}linux"}},
             {{"arch", "{{ x }}"}}}) {
        Inventory inv;
        Status s = build_inventory({machine_row(fields)}, {}, "", inv);
        CHECK(!s.ok() && contains(s.msg, "machine box has a"));
    }
    {
        Row bad_svc = svc;
        bad_svc.f["seat"] = "{{ x }}";
        Inventory inv;
        Status s = build_inventory({machine_row()}, {bad_svc}, "", inv);
        CHECK(!s.ok() && contains(s.msg, "service bus has a seat"));
    }
    {
        Inventory inv;
        Status s = build_inventory({machine_row({{"address", "100.64.0.7"}, {"os", "Mac OS"}, {"arch", "arm64"}})}, {}, "", inv);
        CHECK(s.ok());
        const std::string got = json_dump(inv.hostvars.at("box"), true, false);
        const std::string want =
            R"({"ansible_host":"100.64.0.7","ansible_user":"ops","nova_arch":"arm64","nova_os":"Mac OS","nova_services":[],"runners":0})";
        CHECK(got == want);
    }
}

void test_journal_append_cut_short_legacy_filters_cursor() {
    // 1. Append leaves prior bytes untouched, state.json drops Entries.
    {
        TempDir td;
        auto clk = make_clock();
        LocalStore st = reopen(td.path, clk);
        do_write(st, "harness", "add", "claude", {{"display_name", "Claude"}});
        do_write(st, "friend", "add", "ada", {{"harness", "claude"}});
        const std::string jpath = td.path + "/history.jsonl";
        const std::string first = read_file(jpath);
        CHECK(std::count(first.begin(), first.end(), '\n') == 2);

        st = reopen(td.path, clk);
        CHECK(do_write(st, "friend", "set", "ada", {{"harness", "claude"}, {"model", "m"}}) == 3);
        const std::string second = read_file(jpath);
        CHECK(second.rfind(first, 0) == 0);
        const std::string added = second.substr(first.size());
        CHECK(std::count(added.begin(), added.end(), '\n') == 1 && added.back() == '\n');
        Json hj;
        std::string err;
        CHECK(json_parse(added, hj, err));
        CHECK(hj.find_ci("ID")->int_val == 3 && hj.find_ci("Op")->str == "set" && hj.find_ci("Name")->str == "ada");
        struct stat jst {};
        CHECK(::stat(jpath.c_str(), &jst) == 0 && (jst.st_mode & 0777) == 0600);

        Json sj;
        CHECK(json_parse(read_file(td.path + "/state.json"), sj, err));
        CHECK(sj.find("Entries") == nullptr);
        CHECK(sj.find("Journal")->int_val == static_cast<int64_t>(second.size()));
        CHECK(sj.find("NextID")->int_val == 4);
    }
    // 2. Uncommitted tail ignored and cut on next write.
    {
        TempDir td;
        auto clk = make_clock();
        LocalStore st = reopen(td.path, clk);
        do_write(st, "harness", "add", "claude", {{"display_name", "Claude"}});
        const std::string jpath = td.path + "/history.jsonl";
        const std::string committed = read_file(jpath);
        const std::string tail =
            R"({"ID":2,"At":"2026-11-30T12:59:00Z","Actor":"ghost","Kind":"friend","Name":"ghost","Op":"add","Before":null,"After":{}})"
            "\n" R"({"ID":3,"At":"2026-11-30T12:5)";
        write_file(jpath, committed + tail, 0600);

        st = reopen(td.path, clk);
        std::vector<HistoryEntry> hs;
        CHECK(st.history({}, hs).ok());
        CHECK((hist_ids(hs) == std::vector<int64_t>{1}));
        int64_t cur = -1;
        CHECK(st.friend_cursor(cur).ok() && cur == 1);
        CHECK(do_write(st, "friend", "add", "ada", {{"harness", "claude"}}) == 2);
        const std::string after = read_file(jpath);
        CHECK(after.rfind(committed, 0) == 0 && !contains(after, "ghost"));
        CHECK(std::count(after.begin(), after.end(), '\n') == 2);

        hs.clear();
        CHECK(reopen(td.path, clk).history({}, hs).ok());
        CHECK((hist_ids(hs) == std::vector<int64_t>{2, 1}) && hs[0].actor == "rowan" && hs[0].name == "ada");
    }
    // 3. Short journal refused.
    {
        TempDir td;
        LocalStore st = reopen(td.path, make_clock());
        do_write(st, "harness", "add", "claude", {{"display_name", "Claude"}});
        const std::string jpath = td.path + "/history.jsonl";
        std::string b = read_file(jpath);
        b.resize(b.size() - 5);
        write_file(jpath, b, 0600);
        std::vector<HistoryEntry> hs;
        Status s = reopen(td.path, nullptr).history({}, hs);
        CHECK(!s.ok() && contains(s.msg, "shorter than its committed length"));
    }
    // 4. Legacy inline entries kept and migrated on first write.
    {
        TempDir td;
        const std::string old_json =
            R"({"Rows":{"harness":{"claude":{"Name":"claude","F":{"display_name":"Claude"},"Created":"2026-11-01T00:00:00Z","Updated":"2026-11-01T00:00:00Z"}}},)"
            R"("Entries":[{"ID":1,"At":"2026-11-01T00:00:00Z","Actor":"glenn","Kind":"harness","Name":"claude","Op":"add","Before":null,"After":{"display_name":"Claude"}},)"
            R"({"ID":2,"At":"2026-11-02T00:00:00Z","Actor":"rowan","Kind":"friend","Name":"ada","Op":"add","Before":null,"After":{"harness":"claude"}},)"
            R"({"ID":3,"At":"2026-11-03T00:00:00Z","Actor":"rowan","Kind":"friend","Name":"ada","Op":"remove","Before":{"harness":"claude"},"After":null}]})";
        write_file(td.path + "/state.json", old_json, 0600);
        LocalStore st = reopen(td.path, make_clock());
        std::vector<HistoryEntry> hs;
        CHECK(st.history({}, hs).ok());
        CHECK((hist_ids(hs) == std::vector<int64_t>{3, 2, 1}));
        int64_t cur = 0;
        CHECK(st.friend_cursor(cur).ok() && cur == 3);
        CHECK(do_write(st, "friend", "add", "bo", {{"harness", "claude"}}) == 4);
        Json sj;
        std::string err;
        CHECK(json_parse(read_file(td.path + "/state.json"), sj, err));
        CHECK(sj.find("Entries") == nullptr);
        const std::string jr = read_file(td.path + "/history.jsonl");
        CHECK(std::count(jr.begin(), jr.end(), '\n') == 4);
        hs.clear();
        CHECK(reopen(td.path, nullptr).history({}, hs).ok());
        CHECK((hist_ids(hs) == std::vector<int64_t>{4, 3, 2, 1}) && hs[0].name == "bo");
    }
    // 5. History filters and limit.
    {
        TempDir td;
        auto clk = make_clock();
        LocalStore st = reopen(td.path, clk);
        do_write(st, "harness", "add", "claude", {{"display_name", "Claude"}});
        do_write(st, "friend", "add", "ada", {{"harness", "claude"}});
        do_write(st, "friend", "add", "bo", {{"harness", "claude"}});
        st = reopen(td.path, clk);
        do_write(st, "friend", "set", "ada", {{"harness", "claude"}, {"model", "x"}});
        do_write(st, "harness", "set", "claude", {{"display_name", "C"}});
        st = reopen(td.path, nullptr);

        Timestamp t3 = make_t0();
        t3.sec += 3 * 60;
        std::vector<HistoryEntry> hs;
        CHECK(st.history({}, hs).ok() && (hist_ids(hs) == std::vector<int64_t>{5, 4, 3, 2, 1}));
        CHECK(st.history({"friend", "", {}, false, 0}, hs).ok() && (hist_ids(hs) == std::vector<int64_t>{4, 3, 2}));
        CHECK(st.history({"friend", "ada", {}, false, 0}, hs).ok() && (hist_ids(hs) == std::vector<int64_t>{4, 2}));
        CHECK(st.history({"", "", t3, true, 0}, hs).ok() && (hist_ids(hs) == std::vector<int64_t>{5, 4, 3}));
        CHECK(st.history({"", "", {}, false, 2}, hs).ok() && (hist_ids(hs) == std::vector<int64_t>{5, 4}));
        CHECK(st.history({"friend", "", {}, false, 1}, hs).ok() && (hist_ids(hs) == std::vector<int64_t>{4}));
        CHECK(st.history({"model", "", {}, false, 0}, hs).ok() && hs.empty());
    }
    // 6. Friend watch cursor ignores non-friend/harness writes.
    {
        TempDir td;
        auto clk = make_clock();
        LocalStore st = reopen(td.path, clk);
        int64_t cur = -1;
        CHECK(st.friend_cursor(cur).ok() && cur == 0);
        do_write(st, "harness", "add", "claude", {{"display_name", "Claude"}});
        do_write(st, "friend", "add", "ada", {{"harness", "claude"}});
        do_write(st, "machine", "add", "box", {{"user", "ops"}});
        st = reopen(td.path, nullptr);
        CHECK(st.friend_cursor(cur).ok() && cur == 2);
    }
}

void test_journal_walk() {
    TempDir td;
    TempDir trace_td;
    std::vector<WalkStep> trace;
    int legacy = 0;
    std::string err;
    CHECK(journal_walk(td.path, 1, 300, trace, legacy, err));
    CHECK(!trace.empty());
    std::vector<WalkEntry> committed = trace[0].inline_entries;
    int commits = 0, crashes = 0;
    for (size_t i = 0; i < trace.size(); ++i) {
        const auto& r = trace[i];
        if (r.op == "Commit") {
            ++commits;
            committed.push_back(r.journal[static_cast<size_t>(r.committed - 1)]);
        } else if (r.op == "Crash") {
            ++crashes;
        }
        CHECK(r.view == committed);
    }
    CHECK(commits > 0 && crashes > 0);
    int attempts = 0;
    for (const auto& r : trace) {
        if (r.op == "Truncate") ++attempts;
    }
    CHECK(write_trace_data(trace_td.path + "/ConfigJournalTraceData.tla", trace, attempts, err));
}

void test_cli_verbs_exit_codes_and_schema() {
    TempDir td;
    LocalStore st;
    st.dir = td.path;
    Deps d = system_deps(&st);
    d.getenv_fn = [](const std::string&) { return ""; };
    d.now_fn = make_clock();
    d.hostname_fn = [](std::string& h) { h = "box"; return true; };

    std::string out, err;
    CHECK(run_cli({"--help"}, d, out, err) == 0 && contains(out, "nova-config: a fleet's machines"));
    out.clear(); err.clear();
    CHECK(run_cli({"help", "machine"}, d, out, err) == 0 && contains(out, "machine fields:"));
    out.clear(); err.clear();
    CHECK(run_cli({"bogus"}, d, out, err) == 2 && contains(err, "unknown verb \"bogus\""));
    out.clear(); err.clear();
    CHECK(run_cli({"machine", "list", "--bogus"}, d, out, err) == 2 && contains(err, "unknown flag --bogus"));
    out.clear(); err.clear();
    CHECK(run_cli({"machine", "show", "missing"}, d, out, err) == 1 && contains(err, "not found"));
    out.clear(); err.clear();
    CHECK(run_cli({"schema"}, d, out, err) == 0 && contains(out, "CREATE TABLE IF NOT EXISTS config.machines") &&
           contains(err, "CONFIG SCHEMA OK"));

    out.clear(); err.clear();
    CHECK(run_cli({"machine", "add", "box", "--user", "ops", "--actor", "emma", "--dry-run"}, d, out, err) == 0);
    CHECK(contains(out, "CONFIG DRY-RUN op=add kind=machine name=box actor=emma wrote=nothing"));
    CHECK(st.rows["machine"].empty());

    out.clear(); err.clear();
    CHECK(run_cli({"machine", "add", "box", "--user", "ops", "--actor", "emma"}, d, out, err) == 0);
    CHECK(contains(out, "CONFIG ADD kind=machine name=box rev=1") && contains(out, "next: nova-fleet join box"));

    out.clear(); err.clear();
    CHECK(run_cli({"machine", "set", "box", "--user", "ops", "--actor", "emma"}, d, out, err) == 0);
    CHECK(contains(out, "changed=none rev=unchanged"));

    std::string sout, serr;
    CHECK(config_main({"schema"}, "", sout, serr) == 0 && contains(sout, "CREATE SCHEMA") && serr.empty());
}

void test_field_validators_public_scopes_admins_and_clashes() {
    const Kind* mk = find_kind("machine");
    const Kind* pk = find_kind("provider");
    const Kind* rk = find_kind("rented");
    const Kind* sk = find_kind("service");

    // Public IPs & DNS
    std::string canon;
    CHECK(mk->find_field("public").canonical("8.8.8.8", canon).ok() && canon == "8.8.8.8");
    CHECK(mk->find_field("public").canonical("2001:4860:4860:0:0:0:0:8888", canon).ok() && canon == "2001:4860:4860::8888");
    CHECK(mk->find_field("public").canonical("edge.example.com", canon).ok());
    CHECK(!mk->find_field("public").canonical("100.64.0.1", canon).ok());
    CHECK(!mk->find_field("public").canonical("192.168.1.1", canon).ok());
    CHECK(!mk->find_field("public").canonical("::ffff:127.0.0.1", canon).ok());
    CHECK(!mk->find_field("public").canonical("fe80::1%eth0", canon).ok());
    CHECK(!mk->find_field("public").canonical("127.0.0.256.1", canon).ok());

    // URL & secret
    CHECK(pk->find_field("url").canonical("https://api.example.com/v1", canon).ok());
    CHECK(!pk->find_field("url").canonical("https://user:pw@api.example.com/v1", canon).ok());
    CHECK(!pk->find_field("url").canonical("https://api.example.com?k=secret", canon).ok());
    CHECK(pk->find_field("key").canonical("OPENAI_API_KEY", canon).ok());
    CHECK(!pk->find_field("key").canonical("sk-raw-secret", canon).ok());

    // Scopes & admins & clashes
    CHECK(mk->find_field("runner_scopes").canonical("https://github.com/org=2:gpu+fast@s1/grp", canon).ok());
    CHECK(!mk->find_field("windows_runners").canonical("https://github.com/org/repo=1@s1", canon).ok());
    CHECK(!mk->find_field("windows_admin_runners").canonical("https://github.com/org/repo=administrator:lbl@w.yml", canon).ok());
    CHECK(!mk->find_field("windows_admin_runners").canonical("https://github.com/org/repo=adm1:windows@w.yml", canon).ok());
    {
        Row r1 = machine_row({
            {"user", "ops"},
            {"roles", "bench,runner"},
            {"os", "linux"},
            {"arch", "x64"},
            {"runner_scopes", "https://github.com/org/repo=1"},
            {"windows_admin_runners", "https://github.com/org/repo=winadm:bench@ci.yml"},
        });
        CHECK(!admin_clashes({r1}, "").empty());
    }

    // Service fetchOnClock & every/keepalive
    {
        Row bad;
        CHECK(!sk->new_row("bad", {{"machine", "box"}, {"argv", R"(["git","pull","--loop"])"}, {"keepalive", "true"}}, bad).ok());
        CHECK(!sk->new_row("bad2", {{"machine", "box"}, {"argv", R"(["/bin/true"])"}}, bad).ok());
        CHECK(!sk->new_row("bad3", {{"machine", "box"}, {"argv", R"(["/bin/true"])"}, {"keepalive", "true"}, {"keys", "K1"}}, bad).ok());
    }

    // Rented & handleFixed & bill_of
    {
        Row cur, next;
        CHECK(rk->new_row("aws1", {
            {"provider", "aws"}, {"market", "spot"}, {"provider_id", "i-123"}, {"spot_request", "sir-1"},
            {"purpose", "bench"}, {"rented_by", "emma"}, {"rented_at", "2026-11-30T10:00:00Z"},
        }, cur).ok());
        CHECK(rk->merge(cur, {{"provider_id", "i-456"}}, next).ok());
        CHECK(!handle_fixed(cur, next).ok());
        CHECK(rk->merge(cur, {{"provider_id", ""}}, next).ok());
        CHECK(handle_fixed(cur, next).ok());

        Timestamp at;
        CHECK(parse_rfc3339("2026-11-30T12:00:00Z", at));
        const std::string report = list_rented_json(
            {{"aws1", "aws", "i-123", "spot", "", "", "", "2.50", "provider", "bench", "emma", "2026-11-30T10:00:00Z", "2026-11-30T11:00:00Z"}},
            at);
        CHECK(contains(report, R"("Cost":5)") && contains(report, R"("Past":true)"));
    }
}

void test_guard_rules_log_and_push_validation() {
    GuardRules rules;
    std::string err;
    CHECK(parse_guard_rules("# comment\nperson Alice@Example.COM\nmarker Co-Authored-By\n", rules, err));
    CHECK(rules.judge("alice@example.com", "other@example.com", "line1\nco-authored-by: x\n") == "co-authored-by: x");
    CHECK(rules.judge("bob@example.com", "other@example.com", "co-authored-by: x").empty());

    std::vector<GuardCommit> commits;
    const std::string log_sample =
        "0123456789abcdef0123456789abcdef01234567\x1f" "p1\x1f" "Alice\x1f" "alice@example.com\x1f" "Alice\x1f" "alice@example.com\x1f" "body\n\x00";
    CHECK(parse_guard_log(log_sample, commits, err) && commits.size() == 1);
    CHECK(is_guard_revision("HEAD") && is_guard_revision("0123456..HEAD") && !is_guard_revision("--all"));
    CHECK(is_git_object_id("0123456789abcdef0123456789abcdef01234567") && !is_git_object_id("HEAD"));

    TempDir td;
    const std::string rpath = td.path + "/rules";
    write_file(rpath, "person a@b.c\nmarker m1\n", 0644);
    CHECK(check_push(rpath, "refs/heads/main 0000000000000000000000000000000000000000 refs/heads/main 0123456789abcdef0123456789abcdef01234567\n", err).ok());
    CHECK(!check_push(rpath, "bad line\n", err).ok());

    CHECK(::chmod(rpath.c_str(), 0664) == 0);
    CHECK(!check_push(rpath, "", err).ok());
}

void test_capabilities_and_mcp_fleet_targets_and_watch() {
    TempDir td;
    const std::string root = td.path;
    const std::string dir = root + "/fleet-config";
    const std::string grants = root + "/tool-grants";
    write_file(grants, "emma config.harness.add\n", 0600);
    CHECK(capabilities_granted(root, "emma", "config.harness.add"));
    CHECK(!capabilities_granted(root, "emma", "config.machine.add"));
    CHECK(contains(capabilities_refusal(root, "emma", "config.machine.add"), "emma config.machine.add"));

    std::string out;
    CHECK(mcp_call({"mcp-call", dir, "emma"}, R"({"action":"harness add","name":"claude","fields":{"display_name":"Claude"}})", out).ok());
    CHECK(contains(out, "CONFIG ADD kind=harness name=claude rev=1"));

    write_file(grants, "emma config.harness.add\nemma config.machine.add\nemma config.friend.add\n", 0600);
    out.clear();
    CHECK(mcp_call({"mcp-call", dir, "emma"}, R"({"action":"machine add","name":"b2","fields":{"user":"nova","os":"linux","roles":"bench"}})", out).ok());
    out.clear();
    CHECK(mcp_call({"mcp-call", dir, "emma"}, R"({"action":"fleet targets"})", out).ok());
    CHECK(contains(out, "\"b2\":\""));

    out.clear();
    CHECK(mcp_call({"mcp-call", dir, "emma"}, R"({"action":"friend watch"})", out).ok());
    Json wj;
    std::string err;
    CHECK(json_parse(out, wj, err) && wj.find("cursor")->int_val == 1 && wj.find("changed")->boolean);
    out.clear();
    CHECK(mcp_call({"mcp-call", dir, "emma"}, R"({"action":"friend watch","after":1,"waitSeconds":0})", out).ok());
    CHECK(json_parse(out, wj, err) && !wj.find("changed")->boolean);
}

}  // namespace
}  // namespace nexus::config

int main(int argc, char** argv) {
    if (argc == 5 && std::strcmp(argv[1], "--walk") == 0) {
        const uint64_t seed = std::strtoull(argv[2], nullptr, 10);
        const int steps = std::atoi(argv[3]);
        const std::string out_path = argv[4];
        nexus::config::TempDir td;
        std::vector<nexus::config::WalkStep> trace;
        int legacy = 0;
        std::string err;
        if (!nexus::config::journal_walk(td.path, seed, steps, trace, legacy, err)) {
            std::fprintf(stderr, "walk failed: %s\n", err.c_str());
            return 1;
        }
        int attempts = 0;
        for (const auto& r : trace) {
            if (r.op == "Truncate") ++attempts;
        }
        if (!nexus::config::write_trace_data(out_path, trace, attempts, err)) {
            std::fprintf(stderr, "write trace failed: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }
    if (const char* trace_out = std::getenv("NEXUS_CONFIG_TRACE"); trace_out != nullptr && trace_out[0] != '\0') {
        const char* s_env = std::getenv("NEXUS_CONFIG_TRACE_SEED");
        const char* st_env = std::getenv("NEXUS_CONFIG_TRACE_STEPS");
        const uint64_t seed = (s_env != nullptr) ? std::strtoull(s_env, nullptr, 10) : 1ULL;
        const int steps = (st_env != nullptr) ? std::atoi(st_env) : 300;
        nexus::config::TempDir td;
        std::vector<nexus::config::WalkStep> trace;
        int legacy = 0;
        std::string err;
        if (!nexus::config::journal_walk(td.path, seed, steps, trace, legacy, err)) {
            std::fprintf(stderr, "walk failed: %s\n", err.c_str());
            return 1;
        }
        int attempts = 0;
        for (const auto& r : trace) {
            if (r.op == "Truncate") ++attempts;
        }
        if (!nexus::config::write_trace_data(trace_out, trace, attempts, err)) {
            std::fprintf(stderr, "write trace failed: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }

    nexus::config::test_empty_list_and_history_point_at_registry();
    nexus::config::test_config_call_says_where_fleet_is();
    nexus::config::test_plain_facts_and_inventory_refusals();
    nexus::config::test_journal_append_cut_short_legacy_filters_cursor();
    nexus::config::test_journal_walk();
    nexus::config::test_cli_verbs_exit_codes_and_schema();
    nexus::config::test_field_validators_public_scopes_admins_and_clashes();
    nexus::config::test_guard_rules_log_and_push_validation();
    nexus::config::test_capabilities_and_mcp_fleet_targets_and_watch();
    std::cout << "ALL_CONFIG_TESTS_PASSED\n";
    return 0;
}
