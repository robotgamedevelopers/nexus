// The walk whose traces RoughEdgeTrace.tla checks against models/RoughEdge.tla: server/house.h driven for real, as the
// server drives it (Server::houseCall and Server::housePass), over a disk in memory that outlives a server ending (a
// crash is the House dropped, and a start a new House over the same disk with the source of the build it runs), and a
// hub that keeps each message once by its id, as sync::Hub::receiveBus does.
//
//   house_walk SEED STEPS OUT.tla [--faulty-early | --faulty-wrongbuild | --faulty-twice]
//
// A step is one of: an AI's report of one of two edges (its words the walk's), with the disk taking it or refusing it;
// a pass, whose tells the hub takes (Deliver) and the house then records (Record); the server ending (Crash, at most
// kMaxStarts times) and a server of build b1 or b2 starting (b2's source lists edge e1 as fixed). What is on disk is
// read back by a fresh House over the disk after each step. The faulty walks are the faults the spec must reject: a
// receipt for a report the disk refused (early), a server told it lists a fix its build does not hold (wrongbuild),
// and a hub that keeps no id, so a tell delivered and not yet recorded before a crash is delivered again (twice).
#include "server/house.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::server::house;

constexpr int kMaxStarts = 3;
const std::vector<std::string> kAIs{"a1", "a2"};
const std::vector<std::string> kEdges{"e1", "e2"};
const std::string kDir = "/walk/house";

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

std::string didOf(const std::string& e) { return "did the thing of " + e; }
std::string happenedOf(const std::string& e) { return "it went wrong in " + e; }
std::string edgeOf(const std::string& id) {
    for (const std::string& e : kEdges)
        if (edgeId(didOf(e), happenedOf(e)) == id) return e;
    throw std::runtime_error("an edge the walk did not report: " + id);
}

std::string set(const std::set<std::string>& s) {
    std::string out = "{";
    for (const std::string& x : s) out += (out.size() > 1 ? ", " : "") + x;
    return out + "}";
}
std::string pair(const std::string& a, const std::string& e) { return "<<\"" + a + "\", \"" + e + "\">>"; }

struct Walk {
    std::mt19937 rng;
    std::string faulty;
    std::ostringstream trace;
    std::map<std::string, std::string> files;
    int failNext = 0;
    std::unique_ptr<House> house;
    std::string running = "down";
    int starts = 0;
    std::set<std::string> receipts, tells;                 // as TLA tuples
    std::map<std::pair<std::string, std::string>, int> delivered;
    std::set<std::string> hub;                             // the ids the hub has taken, by recipient
    std::uint64_t now = 1'796'000'000'000ULL;
    std::string last;
    bool ending = false;   // the last passes: no crash, so every tell owed is given

    Walk(unsigned seed, std::string f) : rng(seed), faulty(std::move(f)) {}

    Disk disk() {
        Disk d;
        d.append = [this](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
            if (failNext > 0) {
                --failNext;
                if (why) *why = "refused";
                return false;
            }
            std::string& f = files[path];
            if (f.empty()) f = header + "\n";
            f += text;
            return true;
        };
        d.read = [this](const std::string& path, std::string* text) {
            const auto it = files.find(path);
            if (it == files.end()) return false;
            *text = it->second;
            return true;
        };
        d.list = [](const std::string&) { return std::vector<std::string>{}; };
        return d;
    }

    Source source(const std::string& build, bool lie) {
        Source s;
        s.dir = "/walk/builds/" + build + "/source";
        s.build = build;
        s.version = "0.0.1";
        if (build == "b2" || lie) s.fixed[edgeId(didOf("e1"), happenedOf("e1"))] = "fixed";
        return s;
    }

    void start(const std::string& build) {
        house = std::make_unique<House>(kDir, disk(), source(build, faulty == "wrongbuild" && build == "b1"));
        require(house->load(now, nullptr), "the house did not load");
        running = build;
    }

    // The state as RoughEdge.tla's variables, what is on disk read back by a House of its own.
    std::string state() {
        House reader(kDir, disk(), Source{});
        require(reader.load(now, nullptr), "the disk did not read back");
        std::set<std::string> disk, recorded;
        for (const auto& [id, edge] : reader.edges()) {
            const std::string e = edgeOf(id);
            for (const House::Report& r : edge.reports) disk.insert(pair(r.ai, e));
            for (const std::string& a : edge.told) recorded.insert(pair(a, e));
        }
        std::string d;
        for (const std::string& a : kAIs)
            for (const std::string& e : kEdges)
                d += (d.empty() ? "" : " @@ ") + pair(a, e) + " :> " + std::to_string(delivered[{a, e}]);
        return "[running |-> \"" + running + "\", starts |-> " + std::to_string(starts) + ", disk |-> " + set(disk) +
               ", pend |-> {}, receipts |-> " + set(receipts) + ", delivered |-> (" + d + "), tells |-> " + set(tells) +
               ", recorded |-> " + set(recorded) + "]";
    }

    void record() {
        const std::string s = state();
        if (s == last) return;   // a step that changed nothing is no step of the spec
        trace << (last.empty() ? "  " : ",\n  ") << s;
        last = s;
    }

    void report() {
        const std::string a = kAIs[rng() % kAIs.size()], e = kEdges[rng() % kEdges.size()];
        if (rng() % 4 == 0) failNext = 1;
        const Reply r = house->report(a, "claude", didOf(e), happenedOf(e), "it to work", "", ++now);
        failNext = 0;
        if (r.error.empty() || faulty == "early") receipts.insert(pair(a, e));
        record();
    }

    void pass() {
        for (const Message& m : house->pass(++now, 0, kAIs)) {
            if (m.kind != Message::Kind::Tell) continue;
            const std::string e = edgeOf(m.edge);
            const std::string key = m.to + "/" + m.id;
            if (faulty == "twice" || hub.insert(key).second) {
                hub.insert(key);
                ++delivered[{m.to, e}];
                tells.insert("<<\"" + m.to + "\", \"" + e + "\", \"" + running + "\">>");
                record();
            }
            // A crash between the delivery and its record leaves it owed: the next server's pass finds it again.
            if (!ending && starts < kMaxStarts - 1 && rng() % 3 == 0) {
                crash();
                return;
            }
            if (rng() % 5 == 0) failNext = 1;
            house->delivered(m, ++now, nullptr);
            failNext = 0;
            record();
        }
    }

    void crash() {
        house.reset();
        running = "down";
        record();
        start(rng() % 2 ? "b2" : "b1");
        ++starts;
        record();
    }

    void step() {
        const unsigned r = rng() % 10;
        if (r < 5) report();
        else if (r < 9) pass();
        else if (starts < kMaxStarts - 1) crash();
    }

    void run(int steps) {
        start(rng() % 2 ? "b2" : "b1");
        record();
        if (faulty == "early") {
            failNext = 1;
            const Reply r = house->report("a1", "claude", didOf("e2"), happenedOf("e2"), "x", "", ++now);
            failNext = 0;
            require(!r.error.empty(), "the refused report had a receipt");
            receipts.insert(pair("a1", "e2"));
            record();
        } else if (faulty == "wrongbuild" || faulty == "twice") {
            if (faulty == "wrongbuild" && running != "b1") {
                house.reset();
                running = "down";
                record();
                start("b1");
                ++starts;
                record();
            }
            house->report("a1", "claude", didOf("e1"), happenedOf("e1"), "x", "", ++now);
            record();
            if (faulty == "twice") {
                if (running != "b2") {
                    house.reset();
                    running = "down";
                    record();
                    start("b2");
                    ++starts;
                    record();
                }
                for (const Message& m : house->pass(++now, 0, kAIs)) {
                    if (m.kind != Message::Kind::Tell) continue;
                    ++delivered[{m.to, edgeOf(m.edge)}];
                    tells.insert("<<\"" + m.to + "\", \"e1\", \"b2\">>");
                    record();
                }
                house.reset();
                running = "down";
                record();
                start("b2");
                ++starts;
                record();
            }
            pass();
        }
        for (int i = 0; i < steps; ++i) step();
        // The end: a server of b2 runs (one start is kept for it) and passes until nothing is owed.
        ending = true;
        if (running != "b2") {
            house.reset();
            running = "down";
            record();
            start("b2");
            ++starts;
            record();
        }
        for (int i = 0; i < 8; ++i) pass();
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: house_walk SEED STEPS OUT.tla [--faulty-early|--faulty-wrongbuild|--faulty-twice]\n");
        return 2;
    }
    std::string faulty;
    if (argc == 5) {
        const std::string flag = argv[4];
        if (flag == "--faulty-early") faulty = "early";
        else if (flag == "--faulty-wrongbuild") faulty = "wrongbuild";
        else if (flag == "--faulty-twice") faulty = "twice";
        else {
            std::fprintf(stderr, "house_walk: unknown flag %s\n", flag.c_str());
            return 2;
        }
    }
    try {
        Walk walk(static_cast<unsigned>(std::atoi(argv[1])), faulty);
        walk.run(std::atoi(argv[2]));
        std::ofstream out(argv[3]);
        out << "---- MODULE RoughEdgeTraceData ----\nEXTENDS Naturals, TLC\n";
        out << "\\* Written by tests/server/house_walk (seed " << argv[1] << ", steps " << argv[2]
            << (faulty.empty() ? "" : ", faulty " + faulty) << ").\n";
        out << "TraceMaxStarts == " << kMaxStarts << "\n";
        out << "Trace == <<\n" << walk.trace.str() << "\n>>\n====\n";
        out.close();
        require(out.good(), "could not write the trace");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "house_walk: %s\n", ex.what());
        return 1;
    }
}
