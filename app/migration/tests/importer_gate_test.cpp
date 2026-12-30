// The importer's gate (row 5.3, importer_gate.h): what the import held back from v2 while v1 might still be running is
// released only once v1 is confirmed stopped, in one transaction, and only once.
//
//   bus_prompt        v1's busPrompt rule: a native and an outside message's header are another AI's; the person's
//                     text, a header with no id and a text that only mentions one are not
//   refused_running   while v1's store lock is held (taken here on a second open of <v1>/store), the release is
//                     refused "v1 is still running" and every gated and live record is as it was
//   refused_other     refused, nothing changed: --to not a complete import (an empty directory, v1's own directory), a
//                     v1 with no store directory, and the v2 store held open (a running v2 engine); v1's lock is let go
//                     after each (it can be taken again)
//   release           v1 stopped: the counts; both wakes are bus.wake records with the bytes they were held with and
//                     none is left gated; birch's record has v1's open turn and, in its queue, the word to go on and
//                     the waiting prompts (alder's message as peer), shown, then the person's queued prompt, not
//                     shown; the request that turn was continuing is not sent again, the message written in it is; the
//                     goal clear is owed as v2 owes one; alder's queue is the person's queued prompt, not shown; the
//                     held message is Queued in the bus and its v1 entry kept, which says whose it is; no import.v1_pending record is left
//   as_v1_starts      a request still to be continued goes with v1's words; an AI working with no turn open is owed the
//                     word, and told to go on; an archived session is given nothing, and its held mail stays Held
//   said_once         a word to go on that v1 had queued, or v2 for a turn of its own before the release, is said once, as
//                     the server's and not the person's; to an AI the person stopped, not at all
//   by_their_entries  each prompt that waits shown already names its own entry, with the same words said twice too: what a
//                     fresh conversation is told before it ends there
//   at_a_limit        a request a limit cut is not sent again to the model or the account that refused it
//   wrong_directory   a copy of the v1 directory that was imported is refused
//   second_release    a second release changes nothing and counts 0
//   uncertain_release the release's commit is in place but its last directory sync failed: told as not known, with "do not
//                     start v1", never as refused (both servers would then do what v1 owed); run again it is Ok
//   refused_stale     v1 ran on after the import (a record more in its log, its notes rewritten, or its log gone): the
//                     release is refused, nothing changed, v1's lock let go; a new import of the same v1 is released
//   v1_untouched      v1's tree is byte for byte as it began, through every step
//
// No real time (now_ms is an argument), no network; everything lives under the test's own working directory.
#include "../importer.h"
#include "../importer_gate.h"
#include "../importer_v1_state.h"
#include "importer_test_fs.h"
#include "importer_v1_fixture.h"

#include "../../bus/types.h"
#include "../../drivers/fresh_summary.h"
#include "../../drivers/session_record.h"
#include "../../drivers/sessions.h"
#include "../../store/fs.h"
#include "../../store/store.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace store = nexus::app::store;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "gate-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        char buf[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), buf) != nullptr) path = buf;
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string tree_hash(const std::string& root) {
    std::vector<std::string> lines;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        struct stat st{};
        const std::string p = it->path().string();
        if (::lstat(p.c_str(), &st) != 0) continue;
        std::string line = p + " " + std::to_string(st.st_mode) + " " + std::to_string(st.st_size) + " " +
                           std::to_string(static_cast<long long>(st.st_mtime));
        if (S_ISREG(st.st_mode)) line += " " + sha256_hex_str(slurp(p));
        if (S_ISLNK(st.st_mode)) line += " " + fs::read_symlink(p, ec).string();
        lines.push_back(line);
    }
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const auto& l : lines) all += l + "\n";
    return all;
}

// Every record the gate reads or writes, as (kind, key) -> bytes.
std::map<std::string, std::string> dump(const store::Store& st) {
    const std::vector<std::string> kinds{kV1GatedWakeKind, kV1PendingKind, kV1GatedMailKind, "bus.wake", "bus.msg", "bus.meta",
                                         std::string(drivers::DriverSessionManager::kSessionKind)};
    std::map<std::string, std::string> out;
    for (const std::string& kind : kinds) {
        for (const auto& rec : st.list(kind)) {
            out[rec.kind + "\t" + rec.key] = std::string(rec.value.begin(), rec.value.end());
        }
    }
    return out;
}

// The same, read with the store's own reader from --to.
std::map<std::string, std::string> records_of(const std::string& to) {
    std::map<std::string, std::string> out;
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    if (!store::Store::open(*os, to + "/store", opts, st).is_ok()) {
        check(false, "the v2 store opens to read");
        return out;
    }
    return dump(*st);
}

// v1's store lock as v1.0.80's server holds it while it runs: an exclusive flock on <v1>/store, on its own open.
struct V1Running {
    int fd = -1;
    explicit V1Running(const std::string& v1) {
        fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
        check(fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0, "the stand-in for v1 takes its store lock");
    }
    ~V1Running() {
        if (fd >= 0) ::close(fd);
    }
};

bool lock_is_free(const std::string& v1) {
    const int fd = ::open((v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY);
    const bool free = fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0;
    if (fd >= 0) ::close(fd);
    return free;
}

Status import(const std::string& from, const std::string& to) {
    ImportOptions o;
    o.from = from;
    o.home_dir = from + "-home";
    fs::create_directories(o.home_dir);
    o.client_dir = o.home_dir + "-window";
    fs::create_directories(o.client_dir);
    o.to = to;
    ImportReport rep;
    return run_import(o, rep);
}

Status release(const std::string& from, const std::string& to, GateReport& rep) {
    GateOptions g;
    g.from = from;
    g.to = to;
    return release_v1_gate(g, rep);
}

void bus_prompt() {
    check(v1_bus_prompt(fixture_bus_entry().bus_prompt), "a native message's prompt is another AI's");
    check(v1_bus_prompt("Message from rowan-code on the message bus (id 1700000000-42)\nSent: x"),
          "an outside message's prompt is another AI's");
    check(!v1_bus_prompt("Plan the garden."), "the person's text is not");
    check(!v1_bus_prompt("Nexus message from birch\nno id"), "a header with no id is not");
    check(!v1_bus_prompt("Message from birch (id 7)"), "an outside header not on the message bus is not");
    check(!v1_bus_prompt("I read: Nexus message from birch (id nx-2-0)"), "a text that only mentions one is not");
}

void gate() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_for_gate(v1);
    const std::string v1_before = tree_hash(v1);
    {
        const Status st = import(v1, to);
        check(st.ok(), "the import succeeds: " + st.message);
    }
    const auto imported = records_of(to);
    std::map<std::string, store::Bytes> whole_imported;  // each session with its transcript in it, before the release
    {
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> v2;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        opts.read_only = true;
        check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the import's store opens");
        for (const char* id : {"1", "2"}) {
            if (const auto rec = drivers::whole_session_record(*v2, id)) whole_imported[id] = rec->value;
        }
    }
    check(imported.count(std::string(kV1GatedWakeKind) + "\t" + kTimerId) == 1 &&
              imported.count(std::string(kV1PendingKind) + "\t2") == 1,
          "the import held the timer and birch's owed work back");

    // refused_running
    {
        V1Running running(v1);
        GateReport rep;
        const Status st = release(v1, to, rep);
        check(st.code == StatusCode::Refused && st.message.find("v1 is still running") != std::string::npos,
              "while v1 holds its store lock the release is refused: " + st.message);
        check(rep.wakes == 0 && rep.sessions == 0 && rep.held_messages == 0, "and counts nothing");
        check(records_of(to) == imported, "and nothing in the v2 store changed");
    }

    // refused_other
    {
        GateReport rep;
        fs::create_directories(t.path + "/empty");
        Status st = release(v1, t.path + "/empty", rep);
        check(st.code == StatusCode::Refused && st.message.find("not a complete import") != std::string::npos,
              "an empty --to is refused: " + st.message);
        st = release(v1, v1, rep);
        check(st.code == StatusCode::Refused && st.message.find("not a complete import") != std::string::npos,
              "v1's own directory as --to is refused: " + st.message);
        fs::create_directories(t.path + "/v1-no-store");
        st = release(t.path + "/v1-no-store", to, rep);
        check(st.code == StatusCode::Refused && st.message.find("cannot be confirmed stopped") != std::string::npos,
              "a v1 with no store directory is refused: " + st.message);
        {
            auto os = store::make_os_fs();
            std::unique_ptr<store::Store> engine;
            store::OpenOptions opts;
            opts.create_if_missing = false;
            check(store::Store::open(*os, to + "/store", opts, engine).is_ok(), "a stand-in engine opens the store");
            st = release(v1, to, rep);
            check(st.code == StatusCode::Refused && st.message.find("v2 store does not open") != std::string::npos,
                  "while a v2 engine holds the store the release is refused: " + st.message);
        }
        check(lock_is_free(v1), "the gate let v1's lock go after refusing");
        check(records_of(to) == imported, "nothing in the v2 store changed");
    }
    check(tree_hash(v1) == v1_before, "v1 is untouched by the refused releases");

    // release
    GateReport rep;
    {
        const Status st = release(v1, to, rep);
        check(st.ok(), "with v1 stopped the release succeeds: " + st.message);
    }
    check(lock_is_free(v1), "the gate let v1's lock go after the release");
    check(rep.wakes == 2, "two wakes released (" + std::to_string(rep.wakes) + ")");
    check(rep.sessions == 2, "two sessions given what v1 owed (" + std::to_string(rep.sessions) + ")");
    check(rep.open_turns == 1, "birch's open turn handed on");
    check(rep.shown_prompts == 3,
          "the message of the cut turn and two waiting prompts (" + std::to_string(rep.shown_prompts) + ")");
    check(rep.person_prompts == 2, "alder's and birch's queued prompts (" + std::to_string(rep.person_prompts) + ")");
    check(rep.held_messages == 1, "the held message put into the bus");
    for (const std::string& n : rep.notices) std::printf("the release says: %s\n", n.c_str());
    check(rep.notices.size() == 1 && rep.notices[0].find("NO DEFINITION: alder, birch") == 0, "that this v1 names no profile is said");

    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens after the release");
    if (!st) return;
    check(st->list(kV1GatedWakeKind).empty(), "no wake is left gated");
    check(st->list(kV1PendingKind).empty(), "no import.v1_pending record is left");
    for (const char* id : {kTimerId, kWakeId}) {
        store::Record rec;
        check(st->get_into("bus.wake", id, rec) &&
                  std::string(rec.value.begin(), rec.value.end()) ==
                      imported.at(std::string(kV1GatedWakeKind) + "\t" + id),
              std::string("the wake ") + id + " is in the live bus with the bytes it was held with");
    }

    const auto snap_of = [&](const char* id, drivers::SessionSnapshot& s) {
        const auto rec = drivers::whole_session_record(*st, id);
        return rec && drivers::decode_session_record(store::ByteSpan(rec->value), s).is_ok();
    };
    drivers::SessionSnapshot birch, birch_imported, alder;
    check(snap_of("2", birch), "birch's record decodes");
    {
        const store::Bytes& b = whole_imported.at("2");
        check(drivers::decode_session_record(store::ByteSpan(b), birch_imported).is_ok(),
              "the imported record decodes");
    }
    check(birch.open_turn == 0 && birch.next_turn >= 3 && birch.return_owed == 1 && !birch.driver_down &&
              birch.last_return_notice.find("RETURNED: nexus-server restarted") == 0,
          "birch's open turn is cut, and the word of it owed, as v2's own restart does");
    check(birch.transcript.size() == birch_imported.transcript.size(), "birch's transcript is as imported");
    check(birch.goal_clear_owed && birch.goal.empty(), "the goal the person's stop ended is cleared before their next prompt");
    const std::vector<std::pair<std::string, std::pair<bool, bool>>> want{
        {fixture_turn_mail_entry().bus_prompt + std::string(kV1ReplayNote), {true, true}},
        {fixture_waiting_peer_prompt(), {true, true}},
        {"And the shed roof.", {false, true}},
        {"Then the hedge.", {false, false}},
    };
    check(!birch.queue.empty() && birch.queue.front().text == kV1InterruptedPrompt && birch.queue.front().is_wake &&
              !birch.queue.front().is_peer,
          "birch, cut in a turn, is told to go on, ahead of what waits");
    if (!birch.queue.empty()) birch.queue.pop_front();
    check(birch.queue.size() == want.size(), "birch's queue then holds four prompts (" +
                                                 std::to_string(birch.queue.size()) + ")");
    for (std::size_t i = 0; i < std::min(want.size(), birch.queue.size()); ++i) {
        const auto& q = birch.queue[i];
        check(q.text == want[i].first && q.is_peer == want[i].second.first && q.shown == want[i].second.second &&
                  !q.is_wake,
              "birch's queue " + std::to_string(i) + " is " + want[i].first.substr(0, 24) + ", peer " +
                  (want[i].second.first ? "yes" : "no") + ", shown " + (want[i].second.second ? "yes" : "no"));
    }
    check(snap_of("1", alder), "alder's record decodes");
    check(alder.open_turn == 0 && alder.queue.size() == 1 && alder.queue[0].text == "And the gate?" &&
              !alder.queue[0].shown && !alder.queue[0].is_peer,
          "alder's queued prompt is first in its queue, not shown");
    drivers::SessionSnapshot alder_imported;
    {
        const store::Bytes& b = whole_imported.at("1");
        check(drivers::decode_session_record(store::ByteSpan(b), alder_imported).is_ok() &&
                  alder.transcript.size() == alder_imported.transcript.size() &&
                  std::count_if(alder.transcript.begin(), alder.transcript.end(),
                                [](const auto& x) { return x.text == fixture_held_entry().text && x.source == kHeldMessageId; }) == 1,
              "alder's transcript is as imported, with the held mail's entry, which says whose it is");
    }

    bus::BusMessage held;
    store::Record mrec;
    check(st->get_into("bus.msg", kHeldMessageId, mrec) &&
              bus::decode_message(std::string(mrec.value.begin(), mrec.value.end()), held).ok,
          "the held message is there");
    check(held.stage == bus::MessageStage::Queued && held.delivered_at_ms == 0 && held.hold_reason.empty() &&
              held.to_session == 1 && held.prompt == fixture_held_entry().bus_prompt,
          "the held message is Queued in the bus, which gives it as any other");
    check(st->list(kV1GatedMailKind).empty(), "and held back no more");
    bus::BusMessage given;
    check(st->get_into("bus.msg", kBirchMessageId, mrec) &&
              bus::decode_message(std::string(mrec.value.begin(), mrec.value.end()), given).ok &&
              given.delivered_at_ms == kT0 + 4000,
          "a message v1 had given keeps its own time");
    const auto released = dump(*st);
    check(st->close().is_ok(), "the store closes");
    st.reset();

    // second_release
    GateReport again;
    {
        const Status s2 = release(v1, to, again);
        check(s2.ok(), "a second release is Ok: " + s2.message);
    }
    check(again.wakes == 0 && again.sessions == 0 && again.open_turns == 0 && again.shown_prompts == 0 &&
              again.person_prompts == 0 && again.held_messages == 0 && again.notices.size() == 1 &&
              again.notices[0] == rep.notices[0],
          "and counts nothing, and says again who has no definition");
    check(records_of(to) == released, "and changes nothing");

    check(tree_hash(v1) == v1_before, "v1 is byte for byte as it began");
}

void as_v1_starts() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState from = fixture_store_for_gate();
    from.sessions[2].driver.open_turn = 0;  // birch's request is still to be continued
    from.sessions[1].driver.working = true;
    from.sessions[3].queue.push_back("Count them again.");
    from.sessions[3].driver.waiting.push_back("And the pots.");
    V1Entry late = fixture_entry(5, "nexus/birch\nSeeds\n\nThe seeds came.", kT0 - 80'000'000ull);
    const std::string late_id = "nx-2-11111111111111111111111111111111";
    late.bus_prompt = "Nexus message from birch (id " + late_id + ")\nSent: 2026-09-20T13:47:00Z\n\nSeeds";
    from.sessions[3].transcript.push_back(late);
    from.raw_applied["nexus:held:3:" + late_id] = 1;
    make_v1_from(v1, from);
    ImportOptions o;
    o.from = v1;
    o.home_dir = v1 + "-home";
    fs::create_directories(o.home_dir);
    o.client_dir = o.home_dir + "-window";
    fs::create_directories(o.client_dir);
    o.to = to;
    ImportReport irep;
    check(run_import(o, irep).ok(), "the import succeeds");
    check(std::any_of(irep.notices.begin(), irep.notices.end(),
                      [](const auto& n) { return n.second.find("session 3 of alder (\"old-work\") is archived with 2 prompts") == 0; }),
          "the archived session's prompts are a notice");
    {
        auto files = store::make_os_fs();
        std::unique_ptr<store::Store> imported;
        store::OpenOptions ro;
        ro.create_if_missing = false;
        ro.read_only = true;
        check(store::Store::open(*files, to + "/store", ro, imported).is_ok(), "the v2 store opens");
        const auto rec = imported ? drivers::whole_session_record(*imported, "3") : std::nullopt;
        drivers::SessionSnapshot third;
        check(rec && drivers::decode_session_record(store::ByteSpan(rec->value), third).is_ok() && !third.transcript.empty() &&
                  third.transcript.back().text == "Not sent: these prompts were waiting when this session was archived; send again any "
                                                  "you still want:\n\xe2\x80\xa2 And the pots.\n\xe2\x80\xa2 Count them again.",
              "and their words are in the conversation, as v1 lists them when it is opened again");
    }
    GateReport rep;
    const Status st = release(v1, to, rep);
    check(st.ok() && rep.interrupted == 1 && rep.open_turns == 0, "the release succeeds: " + st.message);
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    if (!store::Store::open(*os, to + "/store", opts, v2).is_ok()) {
        check(false, "the v2 store opens");
        return;
    }
    const auto snap = [&](const std::string& id) {
        store::Record rec;
        drivers::SessionSnapshot s;
        check(v2->get_into(std::string(drivers::DriverSessionManager::kSessionKind), id, rec) &&
                  drivers::decode_session_record(store::ByteSpan(rec.value), s).is_ok(),
              "session " + id + " decodes");
        return s;
    };
    const auto birch = snap("2");
    check(!birch.queue.empty() && birch.queue.front().text == std::string(kV1ContinueNote) + "Carry on with the fence." &&
              birch.queue.front().shown,
          "the request to be continued goes first, with v1's words");
    check(std::none_of(birch.queue.begin(), birch.queue.end(),
                       [](const auto& q) { return q.text.find(kV1ReplayNote) != std::string::npos; }),
          "with no turn cut, no message is given again");
    check(snap("1").return_owed == 1 && snap("1").last_return_notice.rfind("RETURNED: ", 0) == 0,
          "alder, working when v1 stopped, is owed the word of it, and the word is there");
    const auto alder = snap("1");
    check(alder.queue.size() == 2 && alder.queue[0].text == kV1InterruptedPrompt && alder.queue[0].is_wake &&
              alder.queue[1].text == "And the gate?",
          "and it is told to go on, ahead of the person's prompt");
    check(std::none_of(birch.queue.begin(), birch.queue.end(), [](const auto& q) { return q.is_wake; }),
          "birch, with a request to continue, is not told so as well");
    check(snap("3").queue.empty(), "the archived session is given nothing");
    store::Record rec;
    bus::BusMessage m;
    check(v2->get_into("bus.msg", late_id, rec) &&
              bus::decode_message(std::string(rec.value.begin(), rec.value.end()), m).ok &&
              m.stage == bus::MessageStage::Held && m.delivered_at_ms == 0,
          "and the mail v1 held for it is Held, never said to be delivered");
}

// Fails the directory sync after the n-th floor of the store's log is renamed into place: that commit's outcome is not
// known (store/journal.cpp publish_floor).
class LostFloorSyncFs final : public testing::ShimFs {
public:
    LostFloorSyncFs(store::Fs& inner, int nth) : ShimFs(inner), nth_(nth) {}
    int floors = 0;

protected:
    store::Status before(const char* op, const std::string& path, bool) override {
        const std::string name = op;
        if (name == "rename_to" && path.size() >= 10 && path.compare(path.size() - 10, 10, "/log.floor") == 0) {
            armed_ = ++floors == nth_;
        } else if (name == "sync_dir" && armed_) {
            armed_ = false;
            return store::Status::failed("the made-up disk did not sync " + path);
        }
        return store::Status::ok();
    }

private:
    int nth_;
    bool armed_ = false;
};

// Goals: the request of a goal's turn, and the goal commands among what waits, go as the harness's own commands, as they are; what
// nexus says of a continuation is not put before one. A goal nexus gives again goes on, and one that went with its conversation is said.
void goals_go_on() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState from = fixture_store_for_gate();
    V1Session& b = from.sessions[2];
    b.driver.open_turn = 0;
    b.driver.continuation_prompt = "/goal Mend the fence.";
    b.driver.goal_turn = true;
    b.driver.waiting = {fixture_waiting_peer_prompt(), "/goal Then the roof.", "And the shed roof.", "/goal Then the roof."};
    b.driver.waiting_goals = {3};    // and not the same words before it
    b.queue = {"Then the hedge.", "/goal Last, the gate."};
    b.driver.queued_goals = {1};
    b.info.goal = "Mend the fence.";     // Claude holds it, in a conversation this v1 has no files of
    from.sessions[1].info.goal = "Paint every fence.";
    from.sessions[1].info.goal_next_ms = kT0 + kHourMs;
    make_v1_from(v1, from);
    ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = v1 + "-home";
    o.client_dir = v1 + "-home-window";
    fs::create_directories(o.home_dir);
    fs::create_directories(o.client_dir);
    ImportReport irep;
    const Status in = run_import(o, irep);
    check(in.ok() && std::any_of(irep.notices.begin(), irep.notices.end(), [](const auto& n) {
              return n.second.find("session 2 of birch: its goal was held by a conversation that does not go on: its words stand in the tab's prompt, not sent") !=
                         std::string::npos &&
                     n.second.find("fence") == std::string::npos;
          }),
          "the import says whose goal is to be set again, and not what it is: " + in.message);
    GateReport rep;
    const Status st = release(v1, to, rep);
    check(st.ok(), "the release succeeds: " + st.message);
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
    if (!v2) return;
    drivers::SessionSnapshot alder, birch;
    for (auto [id, snap] : {std::pair{"1", &alder}, std::pair{"2", &birch}}) {
        const auto rec = drivers::whole_session_record(*v2, id);
        check(rec && drivers::decode_session_record(store::ByteSpan(rec->value), *snap).is_ok(), std::string("session ") + id + " decodes");
    }
    check(alder.goal == "Paint every fence." && alder.goal_next_ms == kT0 + kHourMs, "alder's goal is given again when v1 would have");
    check(birch.goal.empty() && !birch.goal_clear_owed, "birch's went with its conversation, and nothing is owed there");
    const std::vector<std::pair<std::string, std::pair<bool, bool>>> want{  // its words; a command; shown already
        {"/goal Mend the fence.", {true, true}},    {fixture_waiting_peer_prompt(), {false, true}},
        {"/goal Then the roof.", {false, true}},    {"And the shed roof.", {false, true}},
        {"/goal Then the roof.", {true, true}},
        {"Then the hedge.", {false, false}},        {"/goal Last, the gate.", {true, false}},
    };
    check(birch.queue.size() == want.size(), "all seven are in birch's queue (" + std::to_string(birch.queue.size()) + ")");
    for (std::size_t i = 0; i < std::min(want.size(), birch.queue.size()); ++i) {
        const auto& q = birch.queue[i];
        check(q.text == want[i].first && q.command == want[i].second.first && q.shown == want[i].second.second && !q.is_wake,
              "birch's queue " + std::to_string(i) + ": " + q.text.substr(0, 40));
    }
}

// What a limit cut waits in v2 as it did in v1, and is not sent again to what refused it: at a model's limit for the person, at an
// account's for another of the AI's, and at one the person named for the person. On another account it goes on, as in v1.
void at_a_limit() {
    using Waits = drivers::SessionSnapshot::Limit::Waits;
    struct Case {
        const char* what;
        bool model, automatic, goal;
        std::vector<std::string> refused;
        Waits waits;
    };
    const Case cases[] = {
        {"a model's limit", true, true, false, {"acct-north"}, Waits::Left},
        {"a model's limit in a goal's turn", true, true, true, {"acct-north"}, Waits::Left},
        {"an account's limit", false, true, false, {"acct-west", "acct-north"}, Waits::Account},
        {"the limit of an account the person named", false, false, false, {"acct-north"}, Waits::Left},
        {"an account chosen after another's limit", false, true, false, {"acct-west"}, Waits::No},
    };
    for (const Case& c : cases) {
        TempDir t;
        const std::string v1 = t.path + "/v1", to = t.path + "/v2", asked = c.goal ? "/goal Go on." : "Go on.";
        V1StoreState from = fixture_store_for_gate();
        V1Session& b = from.sessions[2];
        b.info.auto_account = c.automatic;
        b.driver.open_turn = 0;
        b.driver.turn_mail.clear();
        b.driver.continuation_prompt = asked;
        b.driver.goal_turn = c.goal;
        b.driver.exhausted_accounts = c.refused;
        b.driver.model_limit_pending = c.model;
        b.driver.waiting = {"And the shed roof."};
        b.queue.clear();
        make_v1_from(v1, from);
        ImportOptions o;
        o.from = v1;
        o.to = to;
        o.home_dir = v1 + "-home";
        fs::create_directories(o.home_dir);
        ImportReport irep;
        GateReport rep;
        const Status in = run_import(o, irep), out = in.ok() ? release(v1, to, rep) : in;
        check(out.ok(), std::string(c.what) + ": imported and released: " + out.message);
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> v2;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
        if (!v2) return;
        drivers::SessionSnapshot s;
        const auto rec = drivers::whole_session_record(*v2, "2");
        check(rec && drivers::decode_session_record(store::ByteSpan(rec->value), s).is_ok(), "birch's record decodes");
        const bool held = c.waits != Waits::No;
        check(s.limit.waits == c.waits && s.limit.request == held && s.limit.of_model == c.model, std::string(c.what) + ": waits as it did");
        check(s.limit.tried == (c.waits == Waits::Account ? c.refused : std::vector<std::string>{}), std::string(c.what) + ": the accounts tried");
        check(s.queue.size() == 2 && s.queue[0].unfinished == held && s.queue[0].shown && s.queue[0].command == c.goal &&
                  s.queue[0].text == (held ? asked : std::string(kV1ContinueNote) + asked) && s.queue[1].text == "And the shed roof.",
              std::string(c.what) + ": the request is first, once, and what waited is behind it");
    }
}

void by_their_entries() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState from = fixture_store_for_gate();
    V1Session& b = from.sessions[2];
    b.driver.open_turn = 0;
    b.driver.turn_mail.clear();
    b.transcript = {fixture_entry(0, "Check the fence.", kT0 + 500), fixture_entry(1, "It stands.", kT0 + 600),
                    fixture_entry(0, "Go on.", kT0 + 700), fixture_waiting_peer_entry(), fixture_entry(0, "Go on.", kT0 + 5500),
                    fixture_entry(0, "Go on.", kT0 + 5600)};
    b.driver.continuation_prompt = "Go on.";
    b.driver.waiting = {fixture_waiting_peer_prompt(), "Go on.", "Go on."};
    b.queue.clear();
    make_v1_from(v1, from);
    ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = v1 + "-home";
    fs::create_directories(o.home_dir);
    ImportReport irep;
    check(run_import(o, irep).ok(), "one that waits with the same words said again imports");
    GateReport rep;
    check(release(v1, to, rep).ok(), "and is released");
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> v2;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
    if (!v2) return;
    drivers::SessionSnapshot s;
    const auto rec = drivers::whole_session_record(*v2, "2");
    check(rec && drivers::decode_session_record(store::ByteSpan(rec->value), s).is_ok(), "birch's record decodes");
    check(s.transcript.size() == 7 && s.queue.size() == 4, "six entries and the log's one, and four that wait (" +
                                                               std::to_string(s.transcript.size()) + ", " + std::to_string(s.queue.size()) + ")");
    if (s.transcript.size() < 6 || s.queue.size() != 4) return;
    for (std::size_t i = 0; i < 4; ++i) {   // each by the entry it stands at, the third and those after it
        const auto& q = s.queue[i];
        const std::vector<drivers::SessionSnapshot::TranscriptItem> before(s.transcript.begin(), s.transcript.begin() + 2 + static_cast<std::ptrdiff_t>(i));
        check(drivers::fresh_session_summary("birch", s.transcript, q.text, q.is_peer, q.shown, q.source) ==
                  drivers::fresh_session_summary("birch", before, q.text, q.is_peer, false),
              "a fresh conversation is told what came before waiting prompt " + std::to_string(i) + ", and nothing of it or after it");
    }
}

// A session of no AI, with a turn open, prompts and ended work in it and a message held for it: none of it is taken along, so the
// release, with v1 stopped already, does not look for a session that is not there.
void of_no_ai() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    V1StoreState from = fixture_store_for_gate();
    V1Session& nobodys = from.sessions[9] = from.sessions[2];
    nobodys.id = 9;
    nobodys.info.ai_name.clear();
    nobodys.driver.open_turn = 2;
    nobodys.driver.ended_work = {"a build"};
    nobodys.info.goal = "Find an owner.";
    nobodys.transcript.push_back(fixture_held_entry());
    from.raw_applied[std::string("nexus:held:9:") + kHeldMessageId] = 1;
    from.next_session = 10;
    make_v1_from(v1, from);
    ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = v1 + "-home";
    o.client_dir = v1 + "-home-window";
    fs::create_directories(o.home_dir);
    fs::create_directories(o.client_dir);
    ImportReport irep;
    const Status in = run_import(o, irep);
    std::string said;
    for (const auto& n : irep.notices) {
        if (n.second.find("session 9 names no AI") != std::string::npos) said = n.second;
    }
    // Birch's three entries and the held one; three prompts waiting, the queued one and the one to go on with; and of the messages the held
    // one, and birch's own that was written in the cut turn, whose receipt names session 2 and so is no news of this one.
    check(in.ok() && said.find(": 4 entries, 5 unsent prompts, 1 message, 1 open turn, 1 goal, 1 notice (") != std::string::npos,
          "the import names it with all it has: " + in.message + said);
    for (const auto& [key, value] : records_of(to)) {
        check(key.size() < 2 || key.compare(key.size() - 2, 2, "\t9") != 0, "nothing is kept for it: " + key);
    }
    GateReport rep;
    const Status st = release(v1, to, rep);
    check(st.ok() && rep.sessions == 2, "and the release goes through: " + st.message);
}

void said_once() {
    for (const bool stopped : {false, true}) {
        TempDir t;
        const std::string v1 = t.path + "/v1", to = t.path + "/v2";
        V1StoreState from = fixture_store_for_gate();
        auto& waiting = from.sessions[2].driver.waiting;
        waiting.insert(waiting.begin(), std::string(kV1InterruptedPrompt));
        if (stopped) from.raw_applied["nexus:stopped:birch"] = 1;
        make_v1_from(v1, from);
        ImportOptions o;
        o.from = v1;
        o.home_dir = v1 + "-home";
        fs::create_directories(o.home_dir);
        o.to = to;
        ImportReport irep;
        check(run_import(o, irep).ok(), "a v1 that had said to go on imports");
        auto os = store::make_os_fs();
        store::OpenOptions opts;
        opts.create_if_missing = false;
        const auto birch = [&](store::Store& st) {
            drivers::SessionSnapshot s;
            const auto rec = drivers::whole_session_record(st, "2");
            check(rec && drivers::decode_session_record(store::ByteSpan(rec->value), s).is_ok(), "birch's record decodes");
            return s;
        };
        {
            std::unique_ptr<store::Store> v2;
            check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the v2 store opens");
            if (!v2) return;
            drivers::SessionSnapshot s = birch(*v2);
            s.queue.push_back({std::string(kV1InterruptedPrompt), false, true, false});  // v2's, for a turn of its own
            check(drivers::SessionRecords(*v2).commit(s).is_ok(),
                  "v2 ran before the release");
            check(v2->close().is_ok(), "and stopped");
        }
        GateReport rep;
        const Status st = release(v1, to, rep);
        check(st.ok(), "the release succeeds: " + st.message);
        std::unique_ptr<store::Store> v2;
        check(store::Store::open(*os, to + "/store", opts, v2).is_ok(), "the released store opens");
        if (!v2) return;
        const auto s = birch(*v2);
        const auto said = std::count_if(s.queue.begin(), s.queue.end(),
                                        [](const auto& q) { return q.text == kV1InterruptedPrompt; });
        if (stopped) {
            check(std::none_of(s.queue.begin(), s.queue.end() - 1, [](const auto& q) { return q.is_wake; }) && said == 1,
                  "v1's word is not carried to an AI the person stopped; what v2 queued itself is left alone");
        } else {
            check(said == 1 && s.queue.front().text == kV1InterruptedPrompt && s.queue.front().is_wake,
                  "birch is told to go on once, first, by the server (" + std::to_string(said) + ")");
        }
    }
}

// No transaction of the release has to hold a whole transcript, nor all of them: the store takes only so much in one. Two
// long sessions, one with held mail near its beginning, are released by a store that takes less than either; and a
// release refused half way has changed nothing, and is made again.
void long_sessions() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2", other = t.path + "/other";
    V1StoreState from = fixture_store_for_gate();
    for (const std::uint64_t id : {1u, 2u}) {
        auto& entries = from.sessions[id].transcript;
        for (int i = 0; i < 600; ++i) entries.push_back(fixture_entry(1, std::to_string(i) + std::string(1000, 'w'), kT0 + 9000 + i));
    }
    make_v1_from(v1, from);
    check(import(v1, to).ok(), "the import of two long sessions succeeds");
    fs::copy(to, other, fs::copy_options::recursive | fs::copy_options::copy_symlinks);
    const auto whole = [](const std::string& dir) {
        std::map<std::string, std::string> out;
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> v2;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        if (!store::Store::open(*os, dir + "/store", opts, v2).is_ok()) {
            check(false, "the v2 store opens");
            return out;
        }
        out = dump(*v2);
        for (const char* id : {"1", "2", "3"}) {
            const auto rec = drivers::whole_session_record(*v2, id);
            check(rec.has_value(), std::string("session ") + id + " reads whole");
            if (rec) out[std::string("whole\t") + id] = std::string(rec->value.begin(), rec->value.end());
        }
        return out;
    };
    const auto before = whole(to);

    GateOptions g;
    g.from = v1;
    g.to = to;
    g.piece_bytes = 32 * 1024;
    g.opened = [](store::Store& st) { st.set_max_payload_for_test(1500); };  // a piece does not fit: refused on the way
    GateReport rep;
    Status st = release_v1_gate(g, rep);
    check(!st.ok() && st.code != StatusCode::Uncertain && rep.sessions == 0, "a store that takes no piece refuses: " + st.message);
    check(whole(to) == before, "and everything is as it was");

    g.opened = [](store::Store& s) { s.set_max_payload_for_test(200 * 1024); };  // of about 700 KiB in each session
    st = release_v1_gate(g, rep);
    check(st.ok() && rep.sessions == 2 && rep.held_messages == 1, "a store that takes less than a transcript releases: " + st.message);
    GateReport plain;
    check(release(v1, other, plain).ok() && plain.sessions == rep.sessions, "and so does one that takes everything at once");
    check(whole(to) == whole(other) && whole(to) != before, "to the same records and the same transcripts");
}

// The store the import wrote is gone (moved, half a copy): that is no import with nothing to release.
void store_gone() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_for_gate(v1);
    check(import(v1, to).ok(), "the import succeeds");
    fs::rename(to + "/store", t.path + "/kept");
    GateReport rep;
    Status st = release(v1, to, rep);
    check(st.code == StatusCode::Refused && st.message.find("/store, is not there") != std::string::npos,
          "without its store the release refuses: " + st.message);
    const auto refused = [&](const std::string& what) {
        const Status s = release(v1, to, rep);
        check(s.code == StatusCode::Refused && s.message.find("/store") != std::string::npos && rep.sessions == 0, what + ": " + s.message);
        fs::remove_all(to + "/store");
    };
    fs::create_directories(to + "/store");
    refused("an empty directory in its place refuses");
    {
        const auto os = store::make_os_fs();
        std::unique_ptr<store::Store> fresh;
        check(store::Store::open(*os, to + "/store", store::OpenOptions{}, fresh).is_ok(), "a new store is made");
    }
    refused("and a new store with nothing in it");
    check(import(v1, t.path + "/other").ok(), "the same v1 imports again");
    fs::copy(t.path + "/other/store", to + "/store", fs::copy_options::recursive);
    refused("and another import's store, though it has the same in it");
    fs::copy(t.path + "/kept", to + "/store", fs::copy_options::recursive);
    fs::path longest;
    for (const auto& e : fs::directory_iterator(to + "/store")) {
        if (e.is_regular_file() && (longest.empty() || e.file_size() > fs::file_size(longest))) longest = e.path();
    }
    check(longest.filename() == "snapshot" && fs::file_size(longest) > 64, "the import ends with a snapshot");
    fs::resize_file(longest, fs::file_size(longest) - 20);
    {
        const Status s = release(v1, to, rep);
        check(!s.ok() && rep.sessions == 0, "and one that lost its end: " + s.message);
        fs::remove_all(to + "/store");
    }
    // Damage at the log's end, which an open to write would cut off and go on.
    fs::copy(t.path + "/kept", to + "/store", fs::copy_options::recursive);
    {
        const fs::path log = to + "/store/log";
        check(fs::exists(log), "the store has a log");
        std::ofstream(log, std::ios::binary | std::ios::app) << "half a saved change";
        const auto size = fs::file_size(log);
        const Status s = release(v1, to, rep);
        check(s.code == StatusCode::Refused && rep.sessions == 0 && fs::file_size(log) == size, "one with a damaged end refuses, and is left as it is: " + s.message);
        fs::remove_all(to + "/store");
    }
    fs::rename(t.path + "/kept", to + "/store");
    st = release(v1, to, rep);
    check(st.ok() && rep.sessions == 2, "with it again, it releases: " + st.message);
}

// A file v1 had not at the import and has at the release was made since: v2 would go on without it.
void made_since() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_for_gate(v1);
    check(import(v1, to).ok(), "the import succeeds");
    GateReport rep;
    for (const char* rel : {"tool-grants", "services.json", "ssh-identities.json", "nova-registry.json"}) {
        fixture_put(v1 + "/" + rel, "{}\n");
        const Status st = release(v1, to, rep);
        check(st.code == StatusCode::Refused && st.message.find(rel) != std::string::npos, std::string(rel) + ", made since: " + st.message);
        fs::remove(v1 + "/" + rel);
    }
    const Status st = release(v1, to, rep);
    check(st.ok(), "without them it releases: " + st.message);
}

// The person used v1's window after the import: each file the import takes something from is looked at again, and what changed is
// said, whether it changed, came or went. One the import had no use for is not.
void window_used_since() {
    TempDir t;
    const std::string v1 = t.path + "/v1", window = v1 + "-client";
    make_v1_for_gate(v1);
    make_v1_window(window);
    fixture_put(window + "/config", "server localhost\n");
    int n = 0;
    const auto said = [&](const std::function<void()>& used) {
        const std::string to = t.path + "/v2-" + std::to_string(++n);
        ImportOptions o;
        o.from = v1;
        o.home_dir = v1 + "-home";
        fs::create_directories(o.home_dir);
        o.client_dir = window;
        o.to = to;
        ImportReport irep;
        const Status in = run_import(o, irep);
        check(in.ok(), "a v1 with its window imports: " + in.message);
        used();
        GateReport rep;
        const Status st = release(v1, to, rep);
        check(st.ok(), "it is said and not refused: " + st.message);
        std::string all;
        for (const std::string& line : rep.notices) {
            if (line.find("v1's window went on after the import") == 0) all += line;
        }
        return all;
    };
    check(said([] {}).empty(), "a window nobody used says nothing");
    for (const char* rel : {"composers.txt", "kept-drafts.txt", "ui-layer.json", "session-quiet.txt", "quiet.txt", "text-scale.txt", "config",
                            "tab-layout.json"}) {
        const std::string path = window + "/" + rel, was = fs::exists(path) ? slurp(path) : std::string();
        check(said([&] { fixture_put(path, was + "\n"); }).find(rel) != std::string::npos, std::string(rel) + ", changed since, is named");
        if (was.empty()) fs::remove(path);
        else fixture_put(path, was);
    }
    check(said([&] { fixture_put(window + "/tab-order.txt", "nexus tab order 1\nbirch\n"); }).empty(), "a layout stands before the order");
    fs::remove(window + "/tab-layout.json");
    check(said([&] { fixture_put(window + "/tab-order.txt", "nexus tab order 1\nalder\n"); }).find("tab-order.txt") != std::string::npos,
          "without one the order is named");
    check(said([&] { fixture_put(window + "/selected-tab.txt", "nexus selected tab 1\nai birch\n"); }).find("selected-tab.txt") != std::string::npos,
          "and the selected tab");
}

void uncertain_release() {
    bool met = false;
    // The store may publish a floor when it opens, before the release's own commit: the first one that is told as
    // uncertain is the release's.
    for (int nth = 1; nth <= 3 && !met; ++nth) {
        TempDir t;
        const std::string v1 = t.path + "/v1", to = t.path + "/v2";
        make_v1_for_gate(v1);
        check(import(v1, to).ok(), "the import succeeds");
        const auto os = store::make_os_fs();
        LostFloorSyncFs lost(*os, nth);
        GateOptions g;
        g.from = v1;
        g.to = to;
        g.store_fs = &lost;
        GateReport rep;
        const Status st = release_v1_gate(g, rep);
        if (st.code != StatusCode::Uncertain) continue;
        met = true;
        check(st.message.find("refused") == std::string::npos && st.fix.find("do not start v1") == 0,
              "it is told as not known, and v1 is not to be started: " + st.message + " / " + st.fix);
        GateReport again;
        const Status s2 = release(v1, to, again);
        check(s2.ok(), "run again, the release is Ok: " + s2.message);
        const auto after = records_of(to);
        check(after.count(std::string(kV1GatedWakeKind) + "\t" + kTimerId) == 0 &&
                  after.count(std::string("bus.wake\t") + kTimerId) == 1 &&
                  after.count(std::string(kV1PendingKind) + "\t2") == 0,
              "and what v1 owed is v2's, once");
    }
    check(met, "a release whose last sync failed was met");
}

void wrong_directory() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_for_gate(v1);
    check(import(v1, to).ok(), "the import succeeds");
    fs::copy(v1, t.path + "/copy", fs::copy_options::recursive | fs::copy_options::copy_symlinks);
    const auto before = records_of(to);
    GateReport rep;
    const Status st = release(t.path + "/copy", to, rep);
    check(st.code == StatusCode::Refused && st.message.find("is not the directory this import was made from") !=
                                                std::string::npos,
          "a copy of the imported directory is refused: " + st.message);
    check(records_of(to) == before, "and nothing changed");
}

// v1 goes on working after the import, then stops: what the import holds back may have been done by v1 since.
void refused_stale() {
    TempDir t;
    const std::string v1 = t.path + "/v1";
    make_v1_for_gate(v1);
    const auto import = [&](const std::string& to) {
        ImportOptions o;
        o.from = v1;
        o.home_dir = v1 + "-home";
        fs::create_directories(o.home_dir);
        o.client_dir = o.home_dir + "-window";
        fs::create_directories(o.client_dir);
        o.to = to;
        ImportReport rep;
        const Status st = run_import(o, rep);
        check(st.ok(), "the import into " + to + " succeeds: " + st.message);
    };
    const auto stale = [&](const std::string& to, const std::string& file, const std::string& what) {
        const auto before = records_of(to);
        GateReport rep;
        const Status st = release(v1, to, rep);
        check(st.code == StatusCode::Refused && st.message.find(file + " is not what this import read") !=
                                                    std::string::npos,
              what + ": the release is refused: " + st.message);
        check(records_of(to) == before, what + ": nothing in the v2 store changed");
        check(lock_is_free(v1), what + ": v1's lock is let go");
    };
    import(t.path + "/a");
    v1_appends_message(v1, 3);
    stale(t.path + "/a", "store/log", "a message in v1's log since");
    import(t.path + "/b");
    {
        // v1 sent the one-shot wake: it is gone from the notes.
        V1NotesState notes = fixture_notes();
        notes.wakes.pop_back();
        fixture_put(v1 + "/notes/notes", encode_v1_notes(notes));
    }
    stale(t.path + "/b", "notes/notes", "a wake v1 sent since");
    import(t.path + "/r");
    const std::string roster = slurp(v1 + "/nexus-config/ais.json");
    fixture_put(v1 + "/nexus-config/ais.json", roster + " ");
    stale(t.path + "/r", "nexus-config/ais.json", "the roster changed since");
    fixture_put(v1 + "/nexus-config/ais.json", roster);
    import(t.path + "/c");
    const std::string log = slurp(v1 + "/store/log");
    fs::remove(v1 + "/store/log");
    stale(t.path + "/c", "store/log", "v1's log gone since");
    fixture_put(v1 + "/store/log", log);
    GateReport rep;
    const Status st = release(v1, t.path + "/c", rep);
    check(st.ok() && rep.wakes == 1 && rep.held_messages == 1,
          "an import of v1 as it stopped is released, with only the wake v1 still owed: " + st.message);
}

// A store that lost saved changes on an earlier writable open after the import's snapshot (StoreAside kept the
// damaged log aside, set restart_seq past wrote.seq, and left an untold aside-note-*): release refuses even though
// truncated_tail_bytes == 0 and st->seq() >= wrote.seq.
void damaged_log_aside() {
    TempDir t;
    const std::string v1 = t.path + "/v1", to = t.path + "/v2";
    make_v1_for_gate(v1);
    check(import(v1, to).ok(), "the import succeeds");
    const auto before = records_of(to);
    const std::string log_path = to + "/store/log";
    std::uintmax_t first_end = 0;
    {
        const auto os = store::make_os_fs();
        std::unique_ptr<store::Store> st;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens to write");
        if (st != nullptr) {
            check(st->transact([](store::Transaction& tx) {
                      return tx.put("test.aside", "post-import-1", store::Bytes{'1'});
                  }).is_ok(),
                  "first post-snapshot batch is written");
            first_end = fs::file_size(log_path);
            check(st->transact([](store::Transaction& tx) {
                      return tx.put("test.aside", "post-import-2", store::Bytes{'2'});
                  }).is_ok(),
                  "second post-snapshot batch is written");
            check(st->close().is_ok(), "the v2 store closes cleanly");
        }
    }
    std::string raw = slurp(log_path);
    check(first_end > 33 && raw.size() > first_end, "post-snapshot log has two batches");
    if (first_end > 33 && raw.size() > first_end) {
        // Flip a payload byte in batch 1 (after the 32-byte TXB2 header) while leaving batch 2 and log.floor intact.
        raw[33] = static_cast<char>(static_cast<unsigned char>(raw[33]) ^ 0xFFu);
        fixture_put(log_path, raw);
    }
    // An earlier writable open (e.g., server start before --release-v1) quarantines aside-log-0 and bumps restart_seq >= wrote.seq + 3,
    // leaving a clean log and an untold aside-note-0 on disk.
    {
        const auto os = store::make_os_fs();
        std::unique_ptr<store::Store> st;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        store::RecoveryReport rep;
        check(store::Store::open(*os, to + "/store", opts, st, &rep).is_ok() && !rep.notice.empty(),
              "StoreAside keeps the damaged log aside with a recovery notice");
        if (st != nullptr) check(st->close().is_ok(), "the recovered store closes cleanly");
    }
    check(fs::exists(to + "/store/aside-log-0"), "the damaged log was set aside");
    GateReport rep;
    const Status st = release(v1, to, rep);
    check(st.code == StatusCode::Refused && st.message.find("lost saved changes") != std::string::npos &&
              rep.sessions == 0,
          "a store with an untold StoreAside notice refuses release: " + st.message);
    check(records_of(to) == before, "and nothing gated was released");
    check(lock_is_free(v1), "v1's lock is let go");
}

}  // namespace

int main() {
    bus_prompt();
    gate();
    refused_stale();
    as_v1_starts();
    said_once();
    of_no_ai();
    by_their_entries();
    at_a_limit();
    goals_go_on();
    long_sessions();
    store_gone();
    made_since();
    window_used_since();
    wrong_directory();
    uncertain_release();
    damaged_log_aside();
    if (failures != 0) {
        std::fprintf(stderr, "app_migration_importer_gate_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_migration_importer_gate_test: all checks passed\n");
    return 0;
}
