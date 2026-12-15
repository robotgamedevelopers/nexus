// v1 parity fixture generator for nexus_rough_edge (card rough-edge): drives main's own house code (src/server/house.cpp
// at 01058c7a) through the calls an AI makes, and writes each scenario's inputs and v1's exact replies as one JSON line
// (server.jsonl). The driver layer's refusals (the checks the Claude and RPC drivers make before anything reaches the
// server) are gen_v1_driver_cases.py's, in driver.jsonl.
//
// Build (main's source tree at 01058c7a checked out in $MAIN; offline, no clock, no disk, no network):
//   g++ -std=c++20 -O1 -I$MAIN/src gen_v1_rough_edge_fixture.cpp $MAIN/src/server/house.cpp $MAIN/src/server/sha256.cpp
//   ./a.out > server.jsonl
//
// Every name, id, build hash and time below is invented example data.
//
// A scenario is a list of steps on one server. Step kinds:
//   call      an AI calls nexus_rough_edge with `args` at `at_ms`; `text` and `is_error` are what the AI is answered.
//   restart   the server starts again (same records on disk), running `running`.
//   pass      the server's house pass at `at_ms` for the configured AIs `ais`; `messages` the tells it owes, in order.
//   delivered the hub took the tell to `to` for edge `edge` at `at_ms`.
//   disk_fail the next record write fails with `problem` (the v1 test's fake disk).
// `needs` names what a v2 test must be able to set up beyond an MCP call with a caller and a clock:
//   running-build  the running build's hash and version (empty build: "a build run from a build tree")
//   fixed-list     the edges the running build lists as fixed (docs/rough-edges-fixed.txt)
//   restart        a server started again over the same records
//   pass           the house pass and the tells it owes
//   disk-fail      a record write that fails
//   no-house       a server that keeps no house

#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "server/house.h"

namespace {

using namespace nexus::server::house;

std::string js(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                out += b;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out + "\"";
}

struct Args {
    std::optional<std::string> action, did, happened, expected, how_often;
    std::string json() const {
        std::string out = "{";
        const auto add = [&](const char* k, const std::optional<std::string>& v) {
            if (!v) return;
            if (out.size() > 1) out += ",";
            out += js(k) + ":" + js(*v);
        };
        add("action", action);
        add("did", did);
        add("happened", happened);
        add("expected", expected);
        add("how_often", how_often);
        return out + "}";
    }
};

Args report(std::string did, std::string happened, std::string expected, std::optional<std::string> often = {},
            bool explicitAction = false) {
    Args a;
    if (explicitAction) a.action = "report";
    a.did = std::move(did);
    a.happened = std::move(happened);
    a.expected = std::move(expected);
    a.how_often = std::move(often);
    return a;
}

Args mine() {
    Args a;
    a.action = "mine";
    return a;
}

struct Running {
    std::string version, build;
    std::map<std::string, std::string> fixed;
};

std::string runningJson(const Running& r) {
    std::string out = "{\"version\":" + js(r.version) + ",\"build\":" + js(r.build) + ",\"fixed\":{";
    bool first = true;
    for (const auto& [id, line] : r.fixed) {
        out += (first ? "" : ",") + js(id) + ":" + js(line);
        first = false;
    }
    return out + "}}";
}

Source source(const Running& r) {
    Source s;
    if (!r.build.empty()) s.dir = "/srv/builds/" + r.build + "/source";
    s.build = r.build;
    s.version = r.version;
    s.fixed = r.fixed;
    return s;
}

const std::string kDir = "/srv/house";

// One scenario on one in-memory server, written out as it runs.
class Scenario {
public:
    Scenario(std::string id, std::string cites, std::vector<std::string> needs, Running running, bool house = true)
        : id_(std::move(id)), cites_(std::move(cites)), needs_(std::move(needs)), running_(std::move(running)), house_(house) {
        if (house_) start();
    }

    void call(const std::string& ai, const std::string& harness, std::uint64_t at, const Args& a) {
        Reply r;
        if (!house_) {
            r.error = "This server keeps no house (its log says why).";   // src/server/server.cpp:2187-2189
        } else if (a.action.value_or("report") == "mine") {
            r = h_->mine(ai);
        } else {
            r = h_->report(ai, harness, a.did.value_or(""), a.happened.value_or(""), a.expected.value_or(""),
                           a.how_often.value_or(""), at);
        }
        const bool err = !r.error.empty();
        step("{\"kind\":\"call\",\"ai\":" + js(ai) + ",\"harness\":" + js(harness) + ",\"at_ms\":" + std::to_string(at) +
             ",\"args\":" + a.json() + ",\"text\":" + js(err ? r.error : r.receipt) + ",\"is_error\":" +
             (err ? "true" : "false") + "}");
    }

    void restart(Running running) {
        running_ = std::move(running);
        start();
        step("{\"kind\":\"restart\",\"running\":" + runningJson(running_) + "}");
    }

    std::vector<Message> pass(std::uint64_t at, const std::vector<std::string>& ais) {
        auto owed = h_->pass(at, 0, ais);
        std::string list, msgs;
        for (const auto& a : ais) list += (list.empty() ? "" : ",") + js(a);
        for (const Message& m : owed)
            if (m.kind == Message::Kind::Tell)
                msgs += (msgs.empty() ? "" : ",") + std::string("{\"to\":") + js(m.to) + ",\"id\":" + js(m.id) +
                    ",\"from\":" + js(kSender) + ",\"body\":" + js(m.body) + "}";
        step("{\"kind\":\"pass\",\"at_ms\":" + std::to_string(at) + ",\"ais\":[" + list + "],\"messages\":[" + msgs + "]}");
        return owed;
    }

    void delivered(const Message& m, std::uint64_t at) {
        h_->delivered(m, at, nullptr);
        step("{\"kind\":\"delivered\",\"at_ms\":" + std::to_string(at) + ",\"to\":" + js(m.to) + ",\"edge\":" + js(m.edge) + "}");
    }

    void diskFail(const std::string& problem) {
        failNext_ = problem;
        step("{\"kind\":\"disk_fail\",\"problem\":" + js(problem) + "}");
    }

    ~Scenario() {
        std::string needs;
        for (const auto& n : needs_) needs += (needs.empty() ? "" : ",") + js(n);
        std::printf("{\"id\":%s,\"cites\":%s,\"needs\":[%s],\"running\":%s,\"steps\":[%s]}\n", js(id_).c_str(),
                    js(cites_).c_str(), needs.c_str(), runningJson(first_).c_str(), steps_.c_str());
    }

private:
    void start() {
        if (!started_) first_ = running_;
        started_ = true;
        Disk d;
        d.append = [this](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
            if (!failNext_.empty()) {
                if (why) *why = failNext_;
                failNext_.clear();
                return false;
            }
            std::string& f = files_[path];
            if (f.empty()) f = header + "\n";
            f += text;
            return true;
        };
        d.read = [this](const std::string& path, std::string* text) {
            const auto it = files_.find(path);
            if (it == files_.end()) return false;
            *text = it->second;
            return true;
        };
        d.list = [this](const std::string& dir) {
            std::vector<std::string> names;
            for (const auto& [path, text] : files_)
                if (path.rfind(dir + "/", 0) == 0 && path.find('/', dir.size() + 1) == std::string::npos)
                    names.push_back(path.substr(dir.size() + 1));
            return names;
        };
        h_.emplace(kDir, d, source(running_));
        if (!h_->load(0, nullptr)) std::fprintf(stderr, "%s: load failed\n", id_.c_str());
    }
    void step(const std::string& s) { steps_ += (steps_.empty() ? "" : ",") + s; }

    std::string id_, cites_;
    std::vector<std::string> needs_;
    Running running_, first_;
    bool house_ = true, started_ = false;
    std::map<std::string, std::string> files_;
    std::string failNext_;
    std::optional<House> h_;
    std::string steps_;
};

// Invented times: 2026-12-03 14:05:27, 2026-12-04 09:30:59 and 2026-12-06 23:59:01 UTC.
constexpr std::uint64_t kT1 = 1796306727000ULL, kT2 = 1796376659000ULL, kT3 = 1796601541000ULL;
const Running kTree{"1.0.73", "", {}};   // the build hash unknown: v1 names it "a build run from a build tree"
const Running kBuild{"1.0.73", "5e2c1a90b7d43f18", {}};
const std::string kDid = "Ran nexus_widget list with no arguments";
const std::string kHappened = "It printed every widget twice";
const std::string kExpected = "Each widget once";

std::string repeat(const std::string& s, int n) {
    std::string out;
    for (int i = 0; i < n; ++i) out += s;
    return out;
}

} // namespace

int main() {
    // ---- report: the receipt for a new edge ----
    { Scenario s("report-new-tree-build", "house.cpp:452-492 (report), 59-62 (named), 244-276 (edgeId, utcMinute)", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected)); }
    { Scenario s("report-new-explicit-action-and-often", "house.cpp:452-492; drivers/claude/src/house.ts:356-368", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected, "sometimes", true)); }
    { Scenario s("report-new-named-build", "house.cpp:59-62, 476-479", {"running-build"}, kBuild);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected)); }
    { Scenario s("report-new-build-without-version", "house.cpp:59-62 (nexus, build <8 hex>)", {"running-build"},
                 Running{"", "77aa00ff11ee22dd", {}});
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected)); }

    // ---- report: the same edge again ----
    { Scenario s("report-same-edge-two-ais", "house.cpp:244-263 (same words: case, white space, final stop), 480-486", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("bo", "codex", kT2, report("  ran NEXUS_WIDGET   list with no arguments", "it printed every widget twice...", "once", "often"));
      s.call("cy", "grok", kT3, report(kDid + ".", kHappened + ".", "anything", "always")); }
    { Scenario s("report-same-edge-same-ai-twice", "house.cpp:480-486 (\"1 AI\")", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("ada", "claude", kT2, report(kDid, kHappened, "something else", "always")); }
    { Scenario s("report-different-words-new-edge", "house.cpp:244-263 (expected is not in the id; did and happened are)", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("ada", "claude", kT1 + 1000, report(kDid, "It printed nothing", kExpected));
      s.call("ada", "claude", kT1 + 2000, report("Ran nexus_widget list with one argument", kHappened, kExpected)); }

    // ---- report: refusals that reach the server (the driver passes any string) ----
    { Scenario s("report-blank-did", "house.cpp:460-461 (did, happened, expected in that order)", {}, kTree);
      s.call("ada", "claude", kT1, report("", "", ""));
      s.call("ada", "claude", kT1, report(" \t\n ", kHappened, kExpected));
      s.call("ada", "claude", kT1, report(kDid, "   ", kExpected));
      s.call("ada", "claude", kT1, report(kDid, kHappened, "\n"));
      s.call("ada", "claude", kT1, mine()); }
    { Scenario s("report-nul-in-text", "house.cpp:462-463, 75-79 (wholeText)", {}, kTree);
      s.call("ada", "claude", kT1, report(std::string("Ran a\0b", 7), kHappened, kExpected));
      s.call("ada", "claude", kT1, report(kDid, kHappened, std::string("x\0", 2))); }
    { Scenario s("report-at-byte-limit", "house.cpp:462 (kEdgeTextMax 4096 bytes, house.h:73)", {}, kTree);
      s.call("ada", "claude", kT1, report(std::string(4096, 'd'), repeat("\xC3\xA9", 2048), std::string(4096, 'e'))); }

    // ---- mine ----
    { Scenario s("mine-none", "house.cpp:494-513 (none)", {}, kTree);
      s.call("ada", "claude", kT1, mine()); }
    { Scenario s("mine-only-own", "house.cpp:498-500", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("bo", "codex", kT2, mine());
      s.call("ada", "claude", kT2, mine()); }
    { Scenario s("mine-two-ais-own-words-and-day", "house.cpp:498-509 (each AI's own first report: its day, its happened)", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("bo", "codex", kT2, report("ran nexus_widget list with no arguments", "IT PRINTED EVERY WIDGET TWICE.", "once"));
      s.call("bo", "codex", kT3, report("ran nexus_widget list with no arguments", "it printed every widget twice", "again"));
      s.call("ada", "claude", kT3, mine());
      s.call("bo", "codex", kT3, mine()); }
    { Scenario s("mine-several-sorted-by-id", "house.cpp:497 (std::map: id order), 512 (plural)", {}, kTree);
      s.call("ada", "claude", kT1, report("Pressed send", "Nothing was sent", "A send"));
      s.call("ada", "claude", kT1, report("Opened the board", "It was empty", "Three notes"));
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("ada", "claude", kT2, mine()); }
    { Scenario s("mine-cuts-happened", "house.cpp:32-40 (cut: one line, 160 bytes, whole character, ...), 509", {}, kTree);
      s.call("ada", "claude", kT1, report("Read a long log", "line one\nline two\tafter a tab " + std::string(124, 'x') + "\xC3\xA9\xC3\xA9 tail", "short"));
      s.call("ada", "claude", kT1, report("Read a short log", std::string(160, 'y'), "short"));
      s.call("ada", "claude", kT1, mine()); }
    { Scenario s("mine-with-report-fields", "drivers/claude/src/house.ts:352-354 (did etc. are known fields; mine ignores them)", {}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      Args a = mine();
      a.did = "ignored";
      s.call("ada", "claude", kT1, a); }

    // ---- fixed: told, and the states mine shows ----
    {
        Scenario s("fixed-told-and-states", "house.cpp:466-490, 494-513, 629-676, 696-706", {"running-build", "fixed-list", "restart", "pass"},
                   Running{"1.0.72", "0ld0b0ld0b0ld0b0", {}});
        s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
        s.call("bo", "codex", kT1 + 60000, report(kDid, kHappened, "once"));
        s.pass(kT1 + 120000, {"ada", "bo"});
        const std::string id = edgeId(kDid, kHappened);
        s.restart(Running{"1.0.73", "f1edf1edf1edf1ed", {{id, "nexus_widget list prints each widget once (#4242)"}}});
        s.call("ada", "claude", kT2, mine());
        auto owed = s.pass(kT2 + 1000, {"ada"});
        if (!owed.empty()) s.delivered(owed[0], kT2 + 2000);
        s.call("ada", "claude", kT2 + 3000, mine());
        s.call("bo", "codex", kT2 + 3000, mine());
        s.pass(kT2 + 4000, {"ada", "bo"});
        s.call("cy", "grok", kT2 + 5000, report(kDid, kHappened, "once"));
        s.restart(Running{"1.0.72", "0ld0b0ld0b0ld0b0", {}});
        s.call("ada", "claude", kT3, mine());
        s.call("cy", "grok", kT3, mine());
        s.pass(kT3 + 1000, {"ada", "bo", "cy"});
    }
    {
        const std::string id = edgeId(kDid, kHappened);
        Scenario s("fixed-without-a-line", "house.cpp:488-490, 669-674 (an empty fixed line)", {"running-build", "fixed-list", "pass"},
                   Running{"1.0.73", "f1edf1edf1edf1ed", {{id, ""}}});
        s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
        s.pass(kT1 + 1000, {"ada"});
    }
    {
        Scenario s("fixed-not-on-tree-build", "house.cpp:629-633, 663-664 (no build hash: nothing noted, nobody told)",
                   {"fixed-list", "pass"}, Running{"1.0.73", "", {{edgeId(kDid, kHappened), "listed"}}});
        s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
        s.pass(kT1 + 1000, {"ada"});
        s.call("ada", "claude", kT1 + 2000, mine());
    }

    // ---- records kept across a restart ----
    { Scenario s("restart-keeps-edges", "house.cpp:370-408 (load), 480-486", {"restart"}, kTree);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.restart(kTree);
      s.call("ada", "claude", kT2, mine());
      s.call("bo", "codex", kT2, report(kDid, kHappened, kExpected)); }

    // ---- the disk refuses, and no house ----
    { Scenario s("report-disk-refuses", "house.cpp:467-470 (Not recorded: <why>. Nothing was kept; call again.)", {"disk-fail"}, kTree);
      s.diskFail("cannot write /srv/house/edges: No space left on device");
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("ada", "claude", kT1, mine());
      s.call("ada", "claude", kT1 + 1000, report(kDid, kHappened, kExpected)); }
    { Scenario s("no-house", "server.cpp:2184-2190", {"no-house"}, kTree, false);
      s.call("ada", "claude", kT1, report(kDid, kHappened, kExpected));
      s.call("ada", "claude", kT1, mine()); }
    return 0;
}
