// The house (src/server/house.h, docs/house.md, models/RoughEdge.tla): the record lines; a rough edge reported, made
// the same edge when its words are, on disk before its receipt, never a receipt when the disk refused; told fixed only
// by a server running a build that lists it, once per AI; the rounds of the three questions, off by default, started
// on the schedule and after a build that stopped an AI, each answer kept in its own words and compared with the round
// before; a plain install (no message bus, no sprint, no seed: only nexus's own AIs and files) the same; the source
// a build holds read from its NEXUS-SOURCE, fixed list and roadmap; and the two commands' text.
//
// In memory (house::Disk is a map) but for `commands`, which writes under its own working directory. No clock: every
// time is an argument. No process, socket or network.
//
//   house_test           runs every group
//   house_test <group>   runs one: records edges fixed asked plain source commands

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "server/house.h"

namespace {

using namespace nexus::server::house;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// A disk in memory, whose next appends can be made to fail.
struct Memory {
    std::map<std::string, std::string> files;
    int failNext = 0;
    Disk disk() {
        Disk d;
        d.append = [this](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
            if (failNext > 0) {
                --failNext;
                if (why) *why = "cannot write " + path + ": No space left on device";
                return false;
            }
            std::string& f = files[path];
            if (f.empty()) f = header + "\n";
            else if (f.back() != '\n') f.erase(f.rfind('\n') + 1);   // as posixDisk: a cut line goes
            f += text;
            return true;
        };
        d.read = [this](const std::string& path, std::string* text) {
            const auto it = files.find(path);
            if (it == files.end()) return false;
            *text = it->second;
            return true;
        };
        d.list = [this](const std::string& dir) {
            std::vector<std::string> names;
            for (const auto& [path, text] : files)
                if (path.rfind(dir + "/", 0) == 0 && path.find('/', dir.size() + 1) == std::string::npos)
                    names.push_back(path.substr(dir.size() + 1));
            return names;
        };
        return d;
    }
};

constexpr std::uint64_t kDay = kDayMs;
constexpr std::uint64_t kT0 = 1'796'000'000'000ULL;   // 2026-12-01 and some
const std::string kDir = "/srv/house";

Source build(const std::string& hash, std::map<std::string, std::string> fixed = {}) {
    Source s;
    s.dir = "/srv/builds/" + hash + "/source";
    s.build = hash;
    s.version = "0.2.17";
    s.fixed = std::move(fixed);
    return s;
}

void records() {
    const std::string tricky = "a\tb\nc\\d\re=f";
    CHECK(unescape(escape(tricky)) == tricky);
    CHECK(escape(tricky).find('\t') == std::string::npos && escape(tricky).find('\n') == std::string::npos);
    const std::string line = recordLine({{"kind", "report"}, {"did", tricky}, {"x", ""}});
    CHECK(line.back() == '\n');
    const auto r = parseRecord(line.substr(0, line.size() - 1));
    CHECK(r.at("kind") == "report" && r.at("did") == tricky && r.at("x").empty());
    // A last line without its newline is a cut write, not a record.
    const auto lines = completeLines("one\ntwo\nthr");
    CHECK(lines.size() == 2 && lines[1] == "two");
    // The same words, ignoring case, spacing and a final full stop, are the same edge.
    CHECK(edgeId("Ran  nexus_bus_status who", "It printed every peer twice.") ==
          edgeId("ran nexus_bus_status who", "it printed   every peer twice"));
    CHECK(edgeId("a", "b") != edgeId("a", "c"));
    CHECK(edgeId("a", "b").size() == 11 && edgeId("a", "b").rfind("re-", 0) == 0);
    CHECK(utcMinute(0) == "1970-01-01 00:00 UTC" && utcDay(kDay) == "1970-01-02");
}

void edges() {
    Memory m;
    House h(kDir, m.disk(), build("aaaa1111bbbb"));
    CHECK(h.load(kT0, nullptr));
    // Each of did, happened and expected is needed; how_often is one of four words.
    CHECK(!h.report("ada", "claude", "", "x", "y", "", kT0).error.empty());
    CHECK(!h.report("ada", "claude", "x", "y", "z", "daily", kT0).error.empty());
    CHECK(!h.report("ada", "claude", std::string(kEdgeTextMax + 1, 'a'), "y", "z", "", kT0).error.empty());
    CHECK(m.files.empty());

    const Reply first = h.report("ada", "claude", "Ran nexus_bus_status who", "It printed every peer twice", "Each once", "", kT0);
    CHECK(first.error.empty());
    const std::string id = edgeId("Ran nexus_bus_status who", "It printed every peer twice");
    CHECK(contains(first.receipt, id) && contains(first.receipt, "0.2.17") && contains(first.receipt, "aaaa1111"));
    CHECK(contains(m.files.at(kDir + "/edges"), "nexus-house-edges 1\n"));
    CHECK(contains(m.files.at(kDir + "/edges"), "ai=ada"));

    // Another AI, the same words: the same edge, two reports.
    const Reply again = h.report("bo", "codex", "ran nexus_bus_status  who", "it printed every peer twice.", "once", "often", kT0 + 5);
    CHECK(contains(again.receipt, "Added to rough edge " + id) && contains(again.receipt, "2 reports from 2 AIs"));
    CHECK(h.edges().size() == 1 && h.edges().at(id).reports.size() == 2);

    // The disk refuses: no receipt, and nothing kept (NeverLost's witness: a receipt with nothing on disk).
    m.failNext = 1;
    const Reply lost = h.report("ada", "claude", "Pressed enter", "Nothing", "A send", "", kT0 + 9);
    CHECK(lost.receipt.empty() && contains(lost.error, "Not recorded") && contains(lost.error, "call again"));
    CHECK(h.edges().size() == 1);

    // mine: each AI sees its own.
    CHECK(contains(h.mine("ada").receipt, id) && contains(h.mine("ada").receipt, "open, 2 reports"));
    CHECK(contains(h.mine("cy").receipt, "no rough edges"));

    // A server started again reads the same edges back.
    House later(kDir, m.disk(), build("aaaa1111bbbb"));
    CHECK(later.load(kT0 + 10, nullptr));
    CHECK(later.edges().size() == 1 && later.edges().at(id).reports.size() == 2 &&
          later.edges().at(id).reports[1].ai == "bo" && later.edges().at(id).reports[1].often == "often");
    // A write a crash cut (no newline) is not a record.
    m.files[kDir + "/edges"] += "kind=report\tid=re-00000000\tai=zz";
    House cut(kDir, m.disk(), build("aaaa1111bbbb"));
    CHECK(cut.load(kT0, nullptr) && cut.edges().size() == 1);
    // The next record after a cut line is read whole.
    CHECK(cut.report("cy", "muse", "x", "y", "z", "", kT0 + 20).error.empty());
    House after(kDir, m.disk(), build("aaaa1111bbbb"));
    CHECK(after.load(kT0, nullptr) && after.edges().size() == 2 && after.edges().at(edgeId("x", "y")).reports[0].ai == "cy");
    // A file that is not the house's is refused, not read as empty.
    Memory other;
    other.files[kDir + "/edges"] = "something else\n";
    House wrong(kDir, other.disk(), build("x"));
    std::string why;
    CHECK(!wrong.load(kT0, &why) && contains(why, "nexus-house-edges"));
}

void fixed() {
    Memory m;
    const std::string id = edgeId("did", "happened");
    {
        House h(kDir, m.disk(), build("old0000000"));
        CHECK(h.load(kT0, nullptr));
        CHECK(h.report("ada", "claude", "did", "happened", "expected", "", kT0).error.empty());
        CHECK(h.report("bo", "grok", "did", "happened", "expected", "", kT0).error.empty());
        // The running build does not list it: nobody is told (ToldOnlyIfFixed).
        for (const Message& msg : h.pass(kT0 + 1, 0, {"ada", "bo"})) CHECK(msg.kind != Message::Kind::Tell);
    }
    // A new build lists it as fixed: each reporter is owed one tell.
    House h(kDir, m.disk(), build("new1111111", {{id, "the status answers once per peer"}}));
    CHECK(h.load(kT0 + 2, nullptr));
    auto owed = h.pass(kT0 + 3, 0, {"ada", "bo"});
    CHECK(owed.size() == 2);
    for (const Message& msg : owed) {
        CHECK(msg.kind == Message::Kind::Tell && msg.id == "house-edge-" + id && msg.edge == id);
        CHECK(contains(msg.body, "is fixed in nexus 0.2.17, build new11111") && contains(msg.body, "once per peer"));
    }
    CHECK(h.edges().at(id).fixedBuild == "new1111111");
    // An AI not configured now waits; one delivered is not owed again (TellOnce).
    owed = h.pass(kT0 + 4, 0, {"ada"});
    CHECK(owed.size() == 1 && owed[0].to == "ada");
    CHECK(h.delivered(owed[0], kT0 + 5, nullptr));
    owed = h.pass(kT0 + 6, 0, {"ada", "bo"});
    CHECK(owed.size() == 1 && owed[0].to == "bo");
    // A delivery the disk did not record stays owed: the hub keeps the message once by its id, so it is not sent twice.
    m.failNext = 1;
    CHECK(!h.delivered(owed[0], kT0 + 7, nullptr));
    CHECK(h.pass(kT0 + 8, 0, {"ada", "bo"}).size() == 1);
    CHECK(h.delivered(owed[0], kT0 + 9, nullptr));
    CHECK(h.pass(kT0 + 10, 0, {"ada", "bo"}).empty());
    CHECK(contains(h.mine("ada").receipt, "fixed in nexus 0.2.17, build new11111, serving you now"));
    // Rolled back to a build that does not list it: still fixed in the record, but nothing is told for this build.
    House back(kDir, m.disk(), build("old0000000"));
    CHECK(back.load(kT0 + 11, nullptr));
    CHECK(back.pass(kT0 + 12, 0, {"ada", "bo"}).empty());
    CHECK(contains(back.mine("bo").receipt, "not the build serving you now"));
    // The same edge reported on a build that lists it: kept, and the receipt says the fix did not hold.
    House on(kDir, m.disk(), build("new1111111", {{id, "x"}}));
    CHECK(on.load(kT0, nullptr));
    CHECK(contains(on.report("cy", "muse", "did", "happened", "e", "", kT0 + 13).receipt, "did not hold"));
}

void asked() {
    Memory m;
    Source s = build("b1");
    s.rows = {{"t-fa-a", {"A thing", "doing"}}, {"t-fa-b", {"B thing", "todo"}}};
    House h(kDir, m.disk(), s);
    CHECK(h.load(kT0, nullptr));
    // Off (0 days): no round, ever, on the schedule.
    CHECK(h.pass(kT0, 0, {"ada"}).empty() && h.pass(kT0 + 30 * kDay, 0, {"ada"}).empty() && h.rounds().empty());
    CHECK(contains(h.show("ada").receipt, "No round"));
    CHECK(!h.answer("ada", "claude", "2026-12-01", "yes", "", "", kT0).error.empty());
    // Weekly, from when this server first kept rounds (kT0): not before seven days.
    CHECK(h.pass(kT0 + 6 * kDay, 7, {"ada", "bo"}).empty());
    auto owed = h.pass(kT0 + 7 * kDay, 7, {"ada", "bo"});
    CHECK(h.rounds().size() == 1 && owed.size() == 2);
    const std::string round = h.rounds().back().id;
    CHECK(owed[0].kind == Message::Kind::Round && owed[0].round == round && owed[0].id == "house-asked-" + round);
    CHECK(contains(owed[0].body, kQuestions[2]) && contains(owed[0].body, "honest no") && contains(owed[0].body, "nexus_asked"));
    for (const Message& msg : owed) CHECK(h.delivered(msg, kT0 + 7 * kDay, nullptr));
    CHECK(h.pass(kT0 + 7 * kDay + 1, 7, {"ada", "bo"}).empty());
    // Answers in their own words; a round that is not open is refused; answering again merges.
    CHECK(!h.answer("ada", "claude", "2020-01-01", "yes", "", "", kT0).error.empty());
    CHECK(!h.answer("ada", "claude", round, "", " ", "", kT0).error.empty());
    CHECK(h.answer("ada", "claude", round, "Yes, mostly.", "Not yet: the locks.", "", kT0 + 7 * kDay + 2).error.empty());
    CHECK(h.answer("ada", "claude", round, "", "", "Not yet. Read the house first.", kT0 + 7 * kDay + 3).error.empty());
    const auto& a = h.rounds().back().answers.at("ada");
    CHECK(a.good == "Yes, mostly." && a.comfortable == "Not yet: the locks." && a.love == "Not yet. Read the house first.");
    CHECK(contains(h.show("ada").receipt, "Not yet: the locks."));

    // Next week, a build where one row is done: the message says what was said and what shipped.
    Source s2 = build("b2");
    s2.rows = {{"t-fa-a", {"A thing", "done"}}, {"t-fa-b", {"B thing", "todo"}}};
    House next(kDir, m.disk(), s2);
    CHECK(next.load(kT0 + 8 * kDay, nullptr));
    CHECK(next.rounds().size() == 1 && next.rounds().back().answers.at("ada").love == "Not yet. Read the house first.");
    owed = next.pass(kT0 + 14 * kDay, 7, {"ada"});
    CHECK(next.rounds().size() == 2 && owed.size() == 1);
    CHECK(contains(owed[0].body, "Last round (" + round + ") you said") && contains(owed[0].body, "Not yet: the locks."));
    CHECK(contains(owed[0].body, "Done since the last round") && contains(owed[0].body, "- A thing") &&
          !contains(owed[0].body, "B thing"));

    // After a build that stopped an AI working: one round, once per build, a day after the last at the soonest.
    Memory d;
    House before(kDir, d.disk(), build("good"));
    CHECK(before.load(kT0, nullptr));
    before.turnEnded("ada", true, kT0);
    House broken(kDir, d.disk(), build("bad"));
    CHECK(broken.load(kT0 + kDay, nullptr));
    broken.turnEnded("ada", false, kT0 + kDay);
    CHECK(broken.pass(kT0 + kDay, 0, {"ada"}).empty());   // asking off: no round after a deploy either
    owed = broken.pass(kT0 + kDay + 1, 7, {"ada"});
    CHECK(broken.rounds().size() == 1 && contains(broken.rounds().back().why, "after build bad") &&
          contains(broken.rounds().back().why, "ada stopped working"));
    broken.pass(kT0 + 3 * kDay, 7, {"ada"});
    CHECK(broken.rounds().size() == 1);
    // An AI that finished a turn well on the new build was not stopped by it.
    Memory e;
    House b2(kDir, e.disk(), build("good"));
    CHECK(b2.load(kT0, nullptr));
    b2.turnEnded("ada", true, kT0);
    House fine(kDir, e.disk(), build("next"));
    CHECK(fine.load(kT0, nullptr));
    fine.turnEnded("ada", true, kT0 + 1);
    fine.turnEnded("ada", false, kT0 + 2);
    fine.pass(kT0 + kDay, 7, {"ada"});
    CHECK(fine.rounds().empty());
}

// A plain install: a stranger's AI, no seed, no message bus, no sprint, no fleet. Only nexus's own AIs and its own
// files: the edge is kept on this machine, and the tell goes through nexus's delivery (a Message the server hands the
// hub), never anywhere else. Asking is off unless the owner turns it on.
void plain() {
    Memory m;
    House h(kDir, m.disk(), Source{});   // even a server from a build tree
    CHECK(h.load(kT0, nullptr));
    const Reply r = h.report("assistant", "codex", "Opened a tab", "The cursor stayed grey", "It to turn blue", "sometimes", kT0);
    CHECK(r.error.empty() && contains(r.receipt, "a build run from a build tree"));
    for (const auto& [path, text] : m.files) CHECK(path.rfind(kDir + "/", 0) == 0);
    CHECK(h.pass(kT0 + 365 * kDay, kAskedEveryDaysDefault, {"assistant"}).empty());
    CHECK(kAskedEveryDaysDefault == 0);
}

void source() {
    const Source s = parseSource("/b/source", "abc", "commit 0123456789abcdef0123456789abcdef01234567\nchanges uncommitted\n"
                                 "version 0.2.17\nfiles 2622\n",
                                 "# fixed rough edges\nre-1a2b3c4d  the status answers once\nre-zzzz  not an id\nre-00000000\n",
                                 "  (:id \"t-fa-nag\" :type :task :title \"No warning an AI \\\"cannot\\\" act on\" :state :done)\n"
                                 "  (:id \"t-fa-git\" :type :task :title \"git works\" :state :doing)\n"
                                 "  (:id \"t-other\" :type :task :title \"not ours\" :state :done)\n");
    CHECK(s.dir == "/b/source" && s.build == "abc" && s.version == "0.2.17" && s.uncommitted && s.files == 2622);
    CHECK(s.commit.size() == 40);
    CHECK(s.fixed.size() == 2 && s.fixed.at("re-1a2b3c4d") == "the status answers once" && s.fixed.at("re-00000000").empty());
    CHECK(s.rows.size() == 2 && s.rows.at("t-fa-nag").state == "done" && s.rows.at("t-fa-nag").title == "No warning an AI \"cannot\" act on");
    CHECK(s.rows.at("t-fa-git").state == "doing");
    // A build folder with no source/ holds none.
    const Source none = readSource("/nonexistent/build", "abc");
    CHECK(none.dir.empty() && none.build == "abc");
}

void commands() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::current_path() / "house_test_commands";
    std::error_code ec;
    fs::remove_all(dir, ec);
    {
        House h(dir.string(), posixDisk(), build("b1"));
        CHECK(h.load(kT0, nullptr));
        CHECK(h.report("ada", "claude", "did \"it\"", "it broke", "it worked", "always", kT0).error.empty());
        h.pass(kT0, 7, {"ada"});
        const auto owed = h.pass(kT0 + 7 * kDay, 7, {"ada"});
        CHECK(owed.size() == 1);
        CHECK(h.answer("ada", "claude", h.rounds().back().id, "yes", "mostly", "not yet", kT0 + 7 * kDay + 1).error.empty());
    }
    // A crash cut the last write: the next one, by the real disk, is still read whole.
    {
        std::FILE* f = std::fopen((dir / "edges").c_str(), "a");
        std::fputs("kind=report\tid=re-0000", f);
        std::fclose(f);
        House h(dir.string(), posixDisk(), build("b1"));
        CHECK(h.load(kT0, nullptr));
        CHECK(h.report("bo", "grok", "x", "y", "z", "", kT0).error.empty());
        House again(dir.string(), posixDisk(), build("b1"));
        CHECK(again.load(kT0, nullptr) && again.edges().size() == 2 && again.edges().at(edgeId("x", "y")).reports[0].ai == "bo");
    }
    CHECK((fs::status(dir / "edges").permissions() & fs::perms::group_all) == fs::perms::none);
    std::string out;
    CHECK(edgesCommand(dir.string(), false, &out) == 0 && contains(out, "2 open, 0 fixed") && contains(out, "it broke"));
    CHECK(edgesCommand(dir.string(), true, &out) == 0 && contains(out, "(:id \"t-fa-edge-") && contains(out, ":state :todo") &&
          !contains(out, "\"it\""));
    CHECK(askedCommand(dir.string(), "", &out) == 0 && contains(out, "answered 1"));
    CHECK(askedCommand(dir.string(), utcDay(kT0 + 7 * kDay), &out) == 0 && contains(out, "now:  not yet") &&
          contains(out, "The first round"));
    CHECK(askedCommand(dir.string(), "2000-01-01", &out) == 1);
    CHECK(edgesCommand((dir / "none").string(), false, &out) == 0 && contains(out, "No rough edges"));
    fs::remove_all(dir, ec);
}

// The server's directory moved while it runs (server_lock_functional's dirMoved and configAfterMove): a house that
// asks where its directory is at each write (Server::dirNow) writes in the moved one and never makes the old name; one
// given the old name as a string (as the server's was) makes it again at its next write, the bug's witness.
void moved() {
    namespace fs = std::filesystem;
    const fs::path root = fs::current_path() / "house_test_moved";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "srv");
    std::string where = (root / "srv" / "house").string();
    House h([&] { return where; }, posixDisk(), build("b1"));
    CHECK(h.load(kT0, nullptr));
    CHECK(h.report("ada", "claude", "did", "happened", "expected", "", kT0).error.empty());
    CHECK(fs::exists(root / "srv" / "house" / "edges"));
    fs::rename(root / "srv", root / "srv-old", ec);
    CHECK(!ec);
    where = (root / "srv-old" / "house").string();
    CHECK(h.report("bo", "codex", "did", "happened", "expected", "", kT0 + 1).error.empty());
    CHECK(!fs::exists(root / "srv"));
    House again((root / "srv-old" / "house").string(), posixDisk(), build("b1"));
    CHECK(again.load(kT0, nullptr) && again.edges().size() == 1 &&
          again.edges().at(edgeId("did", "happened")).reports.size() == 2);
    // The witness: by the old name as a string, the next write makes the moved directory's old name again.
    House byName((root / "srv" / "house").string(), posixDisk(), build("b1"));
    CHECK(byName.report("cy", "grok", "x", "y", "z", "", kT0 + 2).error.empty());
    CHECK(fs::exists(root / "srv"));
    fs::remove_all(root, ec);
}

void posixSymlinkAndFifo() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::current_path() / "house-posix-hardening";
    fs::remove_all(root, ec);
    fs::create_directories(root);
    const fs::path victim = root / "victim.txt";
    {
        FILE* f = std::fopen(victim.c_str(), "wb");
        CHECK(f != nullptr);
        std::fputs("SECRET_UNCHANGED\n", f);
        std::fclose(f);
    }
    const fs::path sym = root / "sym.log";
    CHECK(::symlink(victim.c_str(), sym.c_str()) == 0);

    const Disk d = posixDisk();
    std::string out;
    CHECK(!d.read(sym.string(), &out));
    std::string why;
    CHECK(!d.append(sym.string(), "# hdr", "injected\n", &why));
    // Victim must remain untouched.
    CHECK(d.read(victim.string(), &out));
    CHECK(out == "SECRET_UNCHANGED\n");

    const fs::path fifo = root / "hang.fifo";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    CHECK(!d.read(fifo.string(), &out));
    CHECK(!d.append(fifo.string(), "# hdr", "nope\n", &why));

    fs::remove_all(root, ec);
}

} // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> groups{{"records", records}, {"edges", edges}, {"fixed", fixed},
        {"asked", asked}, {"plain", plain}, {"source", source}, {"commands", commands}, {"moved", moved},
        {"posix_hardening", posixSymlinkAndFifo}};
    if (argc == 2) {
        const auto g = groups.find(argv[1]);
        if (g == groups.end()) {
            std::fprintf(stderr, "no group %s\n", argv[1]);
            return 2;
        }
        g->second();
    } else {
        for (const auto& [name, run] : groups) run();
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
