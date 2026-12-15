// nexus application, layer A7: nexus_rough_edge and its store (app/broker/rough_edge.h), ported from v1
// src/server/house.cpp. Fake disk and fixed clock values throughout; one platform_disk round trip in a temp folder.
#include "app/broker/mcp_server.h"
#include "app/broker/rough_edge.h"
#include "app/broker/sha256.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdlib>
#if !defined(_WIN32)
#include <stdlib.h>
#include <unistd.h>
#endif
#include <map>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::broker;
namespace re = nexus::app::broker::rough_edge;

constexpr std::uint64_t kT0 = 1796083200000ULL;  // 2026-12-01 00:00 UTC
constexpr std::uint64_t kDay = 24ULL * 60 * 60 * 1000;

struct FakeDisk {
    std::map<std::string, std::string> files;
    std::map<std::string, std::string> unreadable;  // path -> why its read fails
    bool fail = false;
    int writes = 0;

    re::Disk disk() {
        re::Disk d;
        d.read = [this](const std::string& path, std::string* text, std::string* why) {
            if (const auto u = unreadable.find(path); u != unreadable.end()) {
                if (why) *why = u->second;
                return re::ReadResult::Error;
            }
            const auto it = files.find(path);
            if (it == files.end()) return re::ReadResult::Absent;
            *text = it->second;
            return re::ReadResult::Ok;
        };
        // v1's append: header on a fresh file, a crash-cut last line dropped first.
        d.append = [this](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
            if (fail) {
                if (why) *why = "disk full";
                return false;
            }
            ++writes;
            std::string& f = files[path];
            const std::size_t nl = f.rfind('\n');
            f = nl == std::string::npos ? std::string() : f.substr(0, nl + 1);
            if (f.empty()) f = header + "\n";
            f += text;
            return true;
        };
        return d;
    }
};

re::RunningBuild build(const std::string& hash, const std::string& version,
                       std::map<std::string, std::string> fixed = {}) {
    re::RunningBuild b;
    b.build = hash;
    b.version = version;
    b.fixed = std::move(fixed);
    return b;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The same SHA-256 and the same ids as v1: "abc" (FIPS 180-2 B.1) and an edge id computed by hand with Python's
// hashlib over the normalised words, so docs/rough-edges-fixed.txt ids written for v1 servers still match.
void test_ids_match_v1() {
    CHECK(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(re::edge_id("called bus status", "it printed every peer twice") == "re-2dfc801d");
    CHECK(re::edge_id("  Called   BUS status ", "It printed every peer twice.") == "re-2dfc801d");
    CHECK(re::edge_id("called bus status", "it printed every peer once") != "re-2dfc801d");
}

void test_fixed_list_parse() {
    const auto f = re::parse_fixed_list(
        "# header\n# re-1a2b3c4d  example in a comment\nre-8ef092a8  who says why a driver is down\n"
        "re-XYZ  not an id\nre-2df00a28\tsummary renders\nre-1234567  short\n");
    CHECK(f.size() == 2);
    CHECK(f.count("re-8ef092a8") && f.at("re-8ef092a8") == "who says why a driver is down");
    CHECK(f.count("re-2df00a28") && f.at("re-2df00a28") == "summary renders");
}

// NeverLost: no receipt without the record on disk; a failed write keeps nothing.
void test_report_receipt_only_after_disk() {
    FakeDisk fd;
    re::Store s("/srv/house", fd.disk(), build("3f2a1b9c00", "1.0.73"));
    fd.fail = true;
    re::Reply r = s.report("emma", "claude", "did a", "happened b", "expected c", "", kT0);
    CHECK(r.receipt.empty());
    CHECK(has(r.error, "Not recorded: disk full"));
    CHECK(s.edges().empty());
    CHECK(fd.files.empty());
    CHECK(has(s.trouble(), "disk full"));

    fd.fail = false;
    r = s.report("emma", "claude", "did a", "happened b", "expected c", "", kT0);
    CHECK(r.error.empty());
    const std::string id = re::edge_id("did a", "happened b");
    CHECK(has(r.receipt, "Rough edge " + id + " recorded at 2026-12-01 00:00 UTC, on nexus 1.0.73, build 3f2a1b9c."));
    CHECK(fd.files.count("/srv/house/edges"));
    const std::string& file = fd.files["/srv/house/edges"];
    CHECK(file.rfind("nexus-house-edges 1\n", 0) == 0);
    CHECK(has(file, "kind=report\tid=" + id + "\tai=emma\tharness=claude\tbuild=3f2a1b9c00\tversion=1.0.73"));
    CHECK(has(file, "often=once"));
}

void test_report_validation() {
    FakeDisk fd;
    re::Store s("/h", fd.disk(), build("b1", "1"));
    CHECK(has(s.report("emma", "", "d", "h", "e", "daily", kT0).error, "how_often is once, sometimes, often or always"));
    CHECK(has(s.report("emma", "", "  ", "h", "e", "", kT0).error, "Say did"));
    CHECK(has(s.report("emma", "", "d", "h", "", "", kT0).error, "Say expected"));
    CHECK(has(s.report("emma", "", std::string(4097, 'x'), "h", "e", "", kT0).error, "past 4096 bytes"));
    CHECK(has(s.report("emma", "", std::string("a\0b", 3), "h", "e", "", kT0).error, "holds a NUL"));
    CHECK(fd.writes == 0);
}

// The same words, from another AI, are one more report of the same edge.
void test_same_edge_added() {
    FakeDisk fd;
    re::Store s("/h", fd.disk(), build("b1", "1"));
    (void)s.report("emma", "claude", "Ran who", "Peers twice", "once", "", kT0);
    const re::Reply r = s.report("ivy", "codex", "ran WHO", "peers   twice.", "once each", "often", kT0 + kDay);
    CHECK(has(r.receipt, "Added to rough edge " + re::edge_id("ran who", "peers twice") +
                             ", first reported on 2026-12-01 by emma: 2 reports from 2 AIs now."));
    CHECK(s.edges().size() == 1);
}

// A report survives a restart: a new store over the same disk lists it; a v1 file with a cut last line loads, and
// the cut line is dropped at the next write rather than made the head of it.
void test_restart_and_v1_file() {
    FakeDisk fd;
    {
        re::Store s("/h", fd.disk(), build("b1", "1"));
        (void)s.report("emma", "claude", "d1", "h1", "e1", "", kT0);
    }
    fd.files["/h/edges"] += "kind=report\tid=re-deadbeef\tai=cut";  // a v1 append a crash cut
    re::Store s2("/h", fd.disk(), build("b1", "1"));
    std::string why;
    CHECK(s2.load(&why));
    CHECK(s2.edges().size() == 1);
    const re::Reply m = s2.mine("emma");
    CHECK(has(m.receipt, "1 rough edge you reported:"));
    CHECK(has(m.receipt, re::edge_id("d1", "h1") + "  2026-12-01  open, 1 report"));
    (void)s2.report("emma", "claude", "d2", "h2", "e2", "", kT0);
    CHECK(!has(fd.files["/h/edges"], "ai=cut"));
    re::Store s3("/h", fd.disk(), build("b1", "1"));
    CHECK(s3.load(&why));
    CHECK(s3.edges().size() == 2);

    fd.files["/x/edges"] = "something else\n";
    re::Store bad("/x", fd.disk(), build("b1", "1"));
    CHECK(!bad.load(&why));
    CHECK(has(why, "not this server's house file"));

    CHECK(has(re::Store("/none", fd.disk(), build("b1", "1")).mine("emma").receipt, "You have reported no rough edges"));
}

// A file that is there but cannot be read (or is not a house file) is never written over: every write is refused,
// whether the store was loaded or not, and the records already in it stay.
void test_unreadable_file_never_written() {
    FakeDisk fd;
    {
        re::Store s("/h", fd.disk(), build("b1", "1"));
        (void)s.report("emma", "claude", "d1", "h1", "e1", "", kT0);
    }
    const std::string before = fd.files["/h/edges"];
    fd.unreadable["/h/edges"] = "cannot read /h/edges: Input/output error";
    {
        re::Store s("/h", fd.disk(), build("b1", "1", {{re::edge_id("d1", "h1"), "x"}}));
        std::string why;
        CHECK(!s.load(&why));
        CHECK(has(why, "Input/output error"));
        const re::Reply r = s.report("emma", "claude", "d2", "h2", "e2", "", kT0);
        CHECK(r.receipt.empty());
        CHECK(r.error == "Not recorded: cannot read /h/edges: Input/output error. Nothing was kept; call again.");
        CHECK(s.pass(kT0, {"emma"}).empty());
    }
    {
        re::Store s("/h", fd.disk(), build("b1", "1"));  // never loaded: the first use loads, and refuses
        CHECK(!s.report("emma", "claude", "d2", "h2", "e2", "", kT0).error.empty());
    }
    CHECK(fd.files["/h/edges"] == before);
    fd.unreadable.clear();
    fd.files["/x/edges"] = "not a house file\nkind=report\n";
    re::Store bad("/x", fd.disk(), build("b1", "1"));
    std::string why;
    CHECK(!bad.load(&why));
    CHECK(!bad.report("emma", "claude", "d", "h", "e", "", kT0).error.empty());
    CHECK(fd.files["/x/edges"] == "not a house file\nkind=report\n");
}

// ToldOnlyIfFixed, TellOnce and Told, across a crash between the bus taking a tell and its record.
void test_tells() {
    FakeDisk fd;
    const std::string id = re::edge_id("d", "h");
    {
        re::Store s("/h", fd.disk(), build("old0000000", "1.0.72"));
        (void)s.report("emma", "claude", "d", "h", "e", "", kT0);
        (void)s.report("ivy", "codex", "d", "h", "e", "", kT0);
        (void)s.report("emma", "claude", "d", "h", "e", "", kT0);  // emma twice: told once
        CHECK(s.pass(kT0, {"emma", "ivy"}).empty());              // the running build does not list it
    }
    // A build that lists the edge starts.
    re::Store s("/h", fd.disk(), build("fix1234567", "1.0.74", {{id, "who prints each peer once"}}));
    std::string why;
    CHECK(s.load(&why));
    std::vector<re::Tell> owed = s.pass(kT0 + kDay, {"emma"});  // ivy is not configured now: hers waits
    CHECK(owed.size() == 1);
    CHECK(owed[0].to == "emma");
    CHECK(owed[0].upstream_id() == "house-edge-" + id + "-emma");
    CHECK(has(owed[0].body, "The rough edge you reported on 2026-12-01 (" + id + ": \"h\") is fixed in nexus 1.0.74, "
                            "build fix12345, which is serving you now: who prints each peer once."));
    CHECK(s.edges().at(id).fixed_build == "fix1234567");
    CHECK(has(s.mine("emma").receipt, "fixed in nexus 1.0.74, build fix12345, serving you now (the message telling you"));

    // The bus takes emma's tell, then the record fails (the server dies before it is durable).
    std::map<std::string, int> bus;  // upstream id -> times taken
    const auto send = [&](const re::Tell& t) {
        return ++bus[t.upstream_id()] == 1 ? re::Store::Sent::Taken : re::Store::Sent::AlreadyTaken;
    };
    fd.fail = true;
    CHECK(s.deliver_owed(kT0 + kDay, {"emma"}, send) == 0);
    fd.fail = false;
    // Restart: owed again; the bus says it has it already; recorded once, the message given once.
    re::Store s2("/h", fd.disk(), build("fix1234567", "1.0.74", {{id, "who prints each peer once"}}));
    CHECK(s2.load(&why));
    CHECK(s2.deliver_owed(kT0 + kDay, {"emma", "ivy"}, send) == 2);
    CHECK(bus["house-edge-" + id + "-emma"] == 2);  // offered twice, the bus kept it once (AlreadyTaken the second)
    CHECK(bus["house-edge-" + id + "-ivy"] == 1);
    CHECK(s2.pass(kT0 + 2 * kDay, {"emma", "ivy"}).empty());
    CHECK(!has(s2.mine("emma").receipt, "on its way"));

    // NotYet (the AI cannot take it now): still owed next pass.
    FakeDisk fd2;
    re::Store s3("/h", fd2.disk(), build("fix1234567", "1.0.74", {{id, "x"}}));
    (void)s3.report("emma", "claude", "d", "h", "e", "", kT0);
    CHECK(s3.deliver_owed(kT0, {"emma"}, [](const re::Tell&) { return re::Store::Sent::NotYet; }) == 0);
    CHECK(s3.pass(kT0, {"emma"}).size() == 1);

    // After a restart on a build that no longer lists it: nothing owed; mine says which build fixed it.
    re::Store s4("/h", fd.disk(), build("next000000", "1.0.75"));
    CHECK(s4.load(&why));
    CHECK(s4.pass(kT0, {"emma", "ivy"}).empty());
    CHECK(has(s4.mine("ivy").receipt, "fixed in nexus 1.0.74, build fix12345, which is not the build serving you now"));

    // A build run from a build tree (no hash) tells nobody, even if it lists the edge.
    re::Store tree("/h2", fd2.disk(), build("", "", {{id, "x"}}));
    (void)tree.report("emma", "claude", "d", "h", "e", "", kT0);
    CHECK(tree.pass(kT0, {"emma"}).empty());
}

// Reporting an edge the running build lists as fixed: still recorded, and the receipt says the fix did not hold.
void test_report_on_fixed_build() {
    FakeDisk fd;
    const std::string id = re::edge_id("d", "h");
    re::Store s("/h", fd.disk(), build("fix1234567", "1.0.74", {{id, "fixed it"}}));
    const re::Reply r = s.report("emma", "claude", "d", "h", "e", "", kT0);
    CHECK(has(r.receipt, "lists it as fixed (fixed it). Your report tells the builders the fix did not hold."));
}

std::string call(McpServer& srv, const CallerContext& who, int id, const std::string& args, bool& is_err) {
    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_rough_edge\",\"arguments\":" + args +
                            "}}";
    const std::string reply = srv.handle_json(who, rpc);
    JsonValue doc;
    std::string why;
    is_err = true;
    if (!parse_json(reply, doc, why)) return reply;
    const JsonValue* res = doc.find("result");
    if (!res) return reply;
    res->get_bool("isError", is_err);
    const JsonValue* content = res->find("content");
    std::string txt;
    if (content && content->is_array() && !content->array_val.empty()) content->array_val[0].get_string("text", txt);
    return txt;
}

// The tool over MCP: listed, report and mine bound to the server's caller, harness from the server, secrets scrubbed.
void test_broker_tool() {
    FakeDisk fd;
    re::Store store("/h", fd.disk(), build("3f2a1b9c00", "1.0.73"));
    DefaultSecretRedactor red;
    red.register_secret("TOPSECRET-VALUE-1234567890");
    BrokerConfig cfg;
    cfg.rough_edges = &store;
    cfg.harness_of = [](const CallerContext& c) { return c.ai_name == "emma" ? std::string("claude") : std::string(); };
    cfg.wall_clock_ms = [] { return kT0; };
    cfg.redactor_override = &red;
    McpServer srv(std::move(cfg));
    CallerContext emma{"emma", "glenn", "robotgamedevelopers", false, "sess-1", false, {}, {}, ""};

    const std::string list = srv.handle_json(emma, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    CHECK(has(list, "\"nexus_rough_edge\""));
    CHECK(has(list, "how_often"));

    bool err = false;
    std::string t = call(srv, emma, 2, R"({"did":"ran x","happened":"token TOPSECRET-VALUE-1234567890 shown","expected":"y"})", err);
    CHECK(!err);
    CHECK(has(t, "recorded at 2026-12-01 00:00 UTC, on nexus 1.0.73, build 3f2a1b9c."));
    CHECK(!has(fd.files["/h/edges"], "TOPSECRET-VALUE-1234567890"));
    CHECK(has(fd.files["/h/edges"], "ai=emma\tharness=claude"));

    t = call(srv, emma, 3, R"({"action":"mine"})", err);
    CHECK(!err);
    CHECK(has(t, "1 rough edge you reported:"));

    // Identity is the server's: an "ai" argument is refused before the tool runs.
    (void)call(srv, emma, 4, R"({"action":"mine","ai":"ivy"})", err);
    CHECK(err);
    // v1's driver words and order (drivers/claude/src/house.ts houseFields).
    t = call(srv, emma, 5, R"({"action":"delete"})", err);
    CHECK(err && t == "Unknown action \"delete\": use report or mine.");
    t = call(srv, emma, 6, R"({"x":1,"action":"delete"})", err);
    CHECK(err && t == "Unknown field \"x\".");
    t = call(srv, emma, 7, R"({"did":"a","happened":"b","expected":"c","how_often":"daily"})", err);
    CHECK(err && t == "how_often is once, sometimes, often or always.");
    t = call(srv, emma, 9, R"({"action":5})", err);
    CHECK(err && t == "Unknown action \"5\": use report or mine.");
    t = call(srv, emma, 10, R"({"did":"a","happened":"b"})", err);
    CHECK(err && t == "A report needs did, happened and expected.");
    t = call(srv, emma, 11, R"({"did":7,"happened":"b","expected":"c"})", err);
    CHECK(err && t == "did is text.");
    t = call(srv, emma, 12, "{\"did\":\"" + std::string(4097, 'x') + "\",\"happened\":\"b\",\"expected\":\"c\"}", err);
    CHECK(err && t == "did is 4097 bytes; at most 4096.");
    // A NUL is refused before any scrub sees it (the redactor would turn it into a space).
    t = call(srv, emma, 13, R"({"did":"a\u0000b","happened":"b","expected":"c"})", err);
    CHECK(err && t == "did is past 4096 bytes, or holds a NUL; say it shorter.");
    // The id is v1's, over the words as given, even when a secret in them is scrubbed from what is kept.
    t = call(srv, emma, 14, R"({"did":"ran z","happened":"TOPSECRET-VALUE-1234567890 again","expected":"y"})", err);
    CHECK(!err && has(t, re::edge_id("ran z", "TOPSECRET-VALUE-1234567890 again")));
    CHECK(!has(fd.files["/h/edges"], "TOPSECRET-VALUE-1234567890"));

    BrokerConfig none;
    McpServer bare(std::move(none));
    t = call(bare, emma, 8, R"({"action":"mine"})", err);
    CHECK(err && t == "This server keeps no house (its log says why).");
}

void test_platform_disk_round_trip() {
    const char* tmp = std::getenv("TMPDIR");
    std::string root = std::string(tmp && *tmp ? tmp : "/tmp") + "/nexus-rough-edge-test-XXXXXX";
#if !defined(_WIN32)
    std::vector<char> buf(root.begin(), root.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) {
        CHECK(false);
        return;
    }
    root = buf.data();
    {
        re::Store s(root + "/house", re::platform_disk(), build("b1", "1"));
        CHECK(s.report("emma", "claude", "d", "h", "e", "always", kT0).error.empty());
    }
    re::Store s2(root + "/house", re::platform_disk(), build("b1", "1"));
    std::string why;
    CHECK(s2.load(&why));
    CHECK(s2.edges().size() == 1);
    // A read error (here: edges is a directory) is not "absent": nothing is written over it.
    CHECK(nexus::core::platform::durable_make_directory(root + "/house2").ok());
    CHECK(nexus::core::platform::durable_make_directory(root + "/house2/edges").ok());
    re::Store s3(root + "/house2", re::platform_disk(), build("b1", "1"));
    CHECK(!s3.load(&why));
    CHECK(!s3.report("emma", "claude", "d", "h", "e", "", kT0).error.empty());
    CHECK(nexus::core::platform::directory_exists(root + "/house2/edges"));
    CHECK(nexus::core::platform::remove_tree(root).ok());
#endif
}

}  // namespace

int main() {
    test_ids_match_v1();
    test_fixed_list_parse();
    test_report_receipt_only_after_disk();
    test_report_validation();
    test_same_edge_added();
    test_restart_and_v1_file();
    test_unreadable_file_never_written();
    test_tells();
    test_report_on_fixed_build();
    test_broker_tool();
    test_platform_disk_round_trip();
    return check::finish("app_rough_edge_test");
}
