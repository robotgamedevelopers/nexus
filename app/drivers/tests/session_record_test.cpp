// How a session is kept (session_record.h): a change writes what changed, an old store is moved over, a rollback to an
// older build loses nothing, and what is broken is set aside and never guessed at. A store in memory, no real time.
#include "sessions.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using Item = SessionSnapshot::TranscriptItem;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr);    \
            std::exit(1);                                                              \
        }                                                                              \
    } while (false)

Item entry(const std::string& text, std::uint64_t turn = 1) {
    Item i;
    i.kind = Item::Kind::AiText;
    i.turn = turn;
    i.text = text;
    return i;
}

struct Bench {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    Bench() { reopen_store(); }
    void reopen_store() {
        mgr.reset();
        store.reset();
        CHECK(st::Store::open(mem, "record", st::OpenOptions{}, store).is_ok());
    }
    void manage() {
        mgr.reset();
        CHECK(DriverSessionManager::open(*store, host, "guid", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
    }
    void create() {
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/fixture";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const TranscriptList<Item>& items() const { return mgr->session("7")->transcript; }
    // A store of a build before this one: the session with its transcript in its record.
    void old_store(const std::vector<Item>& entries) {
        SessionSnapshot s;
        s.config.session_id = "7";
        s.config.ai_name = "emma";
        s.config.harness = Harness::Mock;
        s.config.binary = "/bin/fixture";
        s.transcript = entries;
        CHECK(store->transact([&](st::Transaction& tx) {
            return tx.put(std::string(DriverSessionManager::kSessionKind), "7", encode_session_record(s), st::SchemaVersion{1, 1, 1});
        }).is_ok());
    }
    std::size_t bytes_of_last_commit() const {
        std::size_t n = 0;
        for (const auto& h : store->history({}, {}, store->seq() - 1)) n += h.value.size();
        return n;
    }
};

void test_deferred_command_survives_recovery_and_a_second_open() {
    Bench b;
    SessionSnapshot s;
    s.config.session_id = "7";
    s.config.ai_name = "emma";
    s.config.harness = Harness::Mock;
    s.config.binary = "/bin/fixture";
    s.open_turn = 1;
    s.next_turn = 2;
    s.durable_live = true;
    const std::string text = "/goal finish the report";
    s.transcript.push_back({Item::Kind::UserPrompt, 1, text, false});
    auto& held = s.deferred_person_prompt.emplace();
    held.text = text;
    held.shown = true;
    held.command = true;
    // Identical words typed as ordinary text must not become a command.
    s.queue.emplace_back().text = text;
    CHECK(SessionRecords(*b.store).commit(s).is_ok());
    for (int pass = 0; pass < 2; ++pass) {
        b.reopen_store();
        b.manage();
        const auto* restored = b.mgr->session("7");
        CHECK(restored && !restored->deferred_person_prompt && restored->queue.size() == 2);
        const auto& first = restored->queue.front();
        CHECK(first.command && first.shown && first.text == text && first.give == 0);
        CHECK(!restored->queue.back().command && restored->queue.back().text == text);
        CHECK(b.items().size() == 1 && !b.items()[0].peer && b.items()[0].text == text);
    }
}

void test_a_change_writes_what_changed() {
    Bench b;
    std::vector<Item> many;
    for (int i = 0; i < 2000; ++i) many.push_back(entry(std::string(500, 'w')));
    b.old_store(many);
    b.manage();
    CHECK(b.items().size() == 2000);
    CHECK(b.mgr->append_mid_turn_notice("7", "a line").is_ok());
    const auto one = b.bytes_of_last_commit();
    CHECK(one < 4000);      // of a megabyte
    std::uint64_t turn = 0;
    CHECK(b.mgr->submit_prompt("7", "go on", &turn).is_ok() && b.bytes_of_last_commit() < 4000);
    proto::Done done;
    done.turn = turn;
    done.outcome = proto::Outcome::Ok;
    b.host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(b.mgr->poll_session("7", 0, 1000).is_ok() && b.bytes_of_last_commit() < 4000);
    b.reopen_store();
    b.manage();
    CHECK(b.items().size() == 2002 && b.items()[2000].text == "a line" && b.items()[2001].text == "go on");
}

void test_an_old_store_opens_and_is_moved_over() {
    Bench b;
    Item marked = entry("three", 2);
    marked.kind = Item::Kind::Notice;
    marked.peer = true;
    marked.at_ms = 1700000000123u;
    b.old_store({entry("one"), entry("two \"quoted\"\n"), marked});
    b.manage();
    const auto same = [&] {
        return b.items().size() == 3 && b.items()[0].text == "one" && b.items()[1].text == "two \"quoted\"\n" &&
               b.items()[2].kind == Item::Kind::Notice && b.items()[2].peer && b.items()[2].turn == 2 &&
               b.items()[2].at_ms == 1700000000123u;
    };
    CHECK(same());
    CHECK(b.store->list(kTranscriptEntryKind).size() == 3);
    bool in_record = true;
    SessionSnapshot head;
    const auto rec = b.store->get(DriverSessionManager::kSessionKind, "7");
    CHECK(rec && decode_session_record(st::ByteSpan(rec->value), head, &in_record).is_ok() && !in_record && head.transcript.empty());
    b.reopen_store();
    b.manage();
    CHECK(same());
    const auto seq = b.store->seq();
    b.manage();
    CHECK(b.store->seq() == seq && same());    // moved over once
}

void test_recovering_legacy_open_turns_without_write_markers() {
    for (const bool split_record : {false, true}) {
        Bench b;
        const std::string head_kind(DriverSessionManager::kSessionKind);
        const std::string prefix =
            R"({"session_id":"7","global_id":"guid.7","ai_name":"emma","harness":"mock","binary":"/bin/fixture",)"
            R"("open_turn":1,"next_turn":2,"durable_live":true,"queue":[{"text":"later person","is_peer":false}])";
        // Write prior head bytes directly, without a marker supplied by the current encoder.
        const std::string old_head = prefix + (split_record
            ? R"(,"open_turn_is_peer":true,"turn_gives":[42],"unwritten_turn_gives":[43]})"
            : R"(,"transcript":[{"kind":"user","turn":1,"text":"old opener"}]})");
        if (split_record) {
            // The split transcript layout is the same as in the old writer.
            SessionSnapshot saved;
            saved.config.session_id = "7";
            saved.config.ai_name = "emma";
            saved.config.harness = Harness::Mock;
            saved.transcript.push_back({Item::Kind::Bus, 1, "old opener", true});
            CHECK(SessionRecords(*b.store).commit(saved).is_ok());
        }
        const auto schema = split_record ? st::SchemaVersion{1, 2, 1} : st::SchemaVersion{1, 1, 1};
        CHECK(b.store->transact([&](st::Transaction& tx) {
            return tx.put(head_kind, "7", st::Bytes(old_head.begin(), old_head.end()), schema);
        }).is_ok());

        b.reopen_store();
        if (split_record) {
            const auto prior = b.store->get(head_kind, "7");
            const auto prior_log = b.store->get(kTranscriptLogKind, "7");
            CHECK(prior && prior_log);
            b.mem.fail_next_write();
            CHECK(!DriverSessionManager::open(*b.store, b.host, "guid", "/srv", b.mgr).is_ok());
            CHECK(!b.mgr && b.host.spawned_specs().empty());
            b.mem.clear_faults();
            b.reopen_store();
            const auto after = b.store->get(head_kind, "7");
            const auto after_log = b.store->get(kTranscriptLogKind, "7");
            CHECK(after && after->value == prior->value && after->version == prior->version);
            CHECK(after_log && after_log->value == prior_log->value && after_log->version == prior_log->version);
        }
        for (int pass = 0; pass < 2; ++pass) {
            b.manage();
            const auto* restored = b.mgr->session("7");
            CHECK(restored && restored->open_turn == 0 && !restored->durable_live && restored->return_owed == 1);
            CHECK(restored->queue.size() == 2);
            CHECK(restored->queue.front().is_wake &&
                  restored->queue.front().text == "The session was interrupted. Please continue");
            CHECK(restored->queue.back().text == "later person" && !restored->queue.back().is_peer);
            CHECK(b.items().size() == 1 && b.items()[0].text == "old opener");
            CHECK(b.items()[0].kind == (split_record ? Item::Kind::Bus : Item::Kind::UserPrompt));
            CHECK(b.host.spawned_specs().empty());
            if (split_record) {
                CHECK(b.mgr->cut_gives("7") == std::vector<std::uint64_t>{42});
                CHECK(b.mgr->unwritten_cut_gives("7") == std::vector<std::uint64_t>{43});
            }
            b.reopen_store();
        }
    }
}

// A rollback: an older build reads the session with no transcript, adds its own, and this one joins the two.
void test_an_older_build_in_between() {
    Bench b;
    b.manage();
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "before").is_ok());
    b.mgr.reset();
    SessionSnapshot old;
    const auto rec = b.store->get(DriverSessionManager::kSessionKind, "7");
    CHECK(rec && decode_session_record(st::ByteSpan(rec->value), old).is_ok() && old.transcript.empty());
    CHECK(old.config.ai_name == "emma" && old.global_id == "guid.7");
    b.old_store({entry("during")});
    b.manage();
    CHECK(b.items().size() == 2 && b.items()[0].text == "before" && b.items()[1].text == "during");
    b.manage();
    CHECK(b.items().size() == 2);
}

void test_a_fresh_conversation() {
    Bench b;
    b.manage();
    b.create();
    for (int i = 0; i < 5; ++i) CHECK(b.mgr->append_mid_turn_notice("7", "line " + std::to_string(i)).is_ok());
    CHECK(b.mgr->clear_session_context("7").is_ok() && b.items().empty());
    CHECK(b.store->list(kTranscriptEntryKind).empty());
    CHECK(b.mgr->append_mid_turn_notice("7", "anew").is_ok());
    b.reopen_store();
    b.manage();
    CHECK(b.items().size() == 1 && b.items()[0].text == "anew");
}

void test_what_is_broken_is_set_aside() {
    Bench b;
    b.manage();
    b.create();
    for (int i = 0; i < 3; ++i) CHECK(b.mgr->append_mid_turn_notice("7", "line").is_ok());
    b.mgr.reset();
    const auto entries = b.store->list(kTranscriptEntryKind);
    CHECK(entries.size() == 3);
    CHECK(b.store->transact([&](st::Transaction& tx) { return tx.erase(kTranscriptEntryKind, entries[1].key); }).is_ok());
    b.manage();
    CHECK(b.mgr->session("7") == nullptr && b.mgr->corrupt_sessions().size() == 1);
    CHECK(b.mgr->corrupt_sessions()[0].error.find("2 of 3 entries") != std::string::npos);
    CHECK(b.store->list(kTranscriptEntryKind).size() == 2);     // kept, for whoever mends it
    b.manage();
    CHECK(b.store->list(kTranscriptEntryKind).size() == 2);
    // A session made anew under the id, as the engine makes a primary one at once, is not mixed up with it, and takes
    // nothing of it away: what could be read is still there.
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "anew").is_ok());
    const auto kept = [&] {
        std::size_t n = 0;
        for (const auto& e : b.store->list(kTranscriptEntryKind)) n += e.key == entries[0].key || e.key == entries[2].key;
        return n;
    };
    CHECK(kept() == 2 && b.store->list(kTranscriptAsideKind).size() == 1);
    for (int i = 0; i < 2; ++i) {
        b.reopen_store();
        b.manage();
        CHECK(b.items().size() == 1 && b.items()[0].text == "anew" && kept() == 2);
    }
}

// One set aside before it said anything: its number is not given again, for the sweep goes by it.
void test_an_empty_one_set_aside() {
    Bench b;
    b.manage();
    b.create();
    b.mgr.reset();
    CHECK(b.store->transact([](st::Transaction& tx) {
        return tx.put(std::string(DriverSessionManager::kSessionKind), "7", st::Bytes{'{', '}'});
    }).is_ok());
    b.manage();
    CHECK(b.mgr->corrupt_sessions().size() == 1);
    b.manage();
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "anew").is_ok());
    for (int i = 0; i < 2; ++i) {
        b.manage();
        CHECK(b.items().size() == 1 && b.items()[0].text == "anew");
    }
}

// A commit that fails keeps nothing: a write the disk refused, a value too large, a transaction refused. What comes after
// one that was refused keeps everything.
void test_writes_that_are_not_kept() {
    Bench b;
    b.manage();
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "one").is_ok());
    CHECK(!b.mgr->append_mid_turn_notice("7", std::string(65u << 20, 'x')).is_ok());
    const auto after = b.items().size();
    if (after == 2) CHECK(!b.mgr->append_mid_turn_notice("7", "two").is_ok());      // it is held, and still too large
    b.reopen_store();
    b.manage();
    CHECK(b.items().size() == 1 && b.items()[0].text == "one");

    b.mem.fail_next_write(4);
    CHECK(!b.mgr->append_mid_turn_notice("7", "lost").is_ok());
    b.mem.clear_faults();
    b.reopen_store();
    b.manage();
    CHECK(b.items().size() == 1 && b.items()[0].text == "one");

    // The records alone: entries refused with their transaction, twice, then kept with what came since.
    SessionRecords records(*b.store);
    SessionSnapshot snap;
    bool move_over = false;
    CHECK(records.load(*b.store->get(DriverSessionManager::kSessionKind, "7"), snap, move_over).is_ok());
    const auto refuse = [](st::Transaction&) { return Status::refused("not now"); };
    snap.transcript.push_back(entry("two"));
    CHECK(!records.commit(snap, refuse).is_ok());
    snap.transcript.append_text(0, "!");
    CHECK(!records.commit(snap, refuse).is_ok());
    snap.transcript.push_back(entry("three"));
    CHECK(records.commit(snap).is_ok());
    snap.transcript.resize(1);      // and one that is cut back after a refusal, as a turn's end is
    CHECK(!records.commit(snap, refuse).is_ok());
    snap.transcript.push_back(entry("four"));
    CHECK(records.commit(snap).is_ok());
    b.manage();
    CHECK(b.items().size() == 2 && b.items()[0].text == "one!" && b.items()[1].text == "four");
    CHECK(b.store->list(kTranscriptEntryKind).size() == 2);
}

// No transaction has more of the transcripts than a piece, however much changed and in however many sessions: the store
// takes only so much in one (Journal::kMaxPayloadBytes).
void test_no_transaction_is_a_whole_conversation() {
    Bench b;
    SessionRecords records(*b.store, 2000);
    std::vector<SessionSnapshot> many(20);
    std::vector<const SessionSnapshot*> all;
    for (std::size_t s = 0; s < many.size(); ++s) {
        many[s].config.session_id = std::to_string(s + 1);
        many[s].config.ai_name = "emma";
        for (int i = 0; i < 3; ++i) many[s].transcript.push_back(entry(std::string(500, 'w')));   // under a piece
        all.push_back(&many[s]);
    }
    b.store->set_max_payload_for_test(28000);
    CHECK(records.commit(all).is_ok());                              // 40 KB of them together
    for (int i = 0; i < 100; ++i) many[0].transcript.push_back(entry(std::to_string(i) + std::string(500, 'v')));
    CHECK(records.commit(many[0]).is_ok());                          // 50 KB more in one
    many[0].transcript.erase(many[0].transcript.begin() + 1);        // and one gone near its beginning
    CHECK(records.commit(many[0]).is_ok());
    const auto refuse = [](st::Transaction&) { return Status::refused("not now"); };
    SessionSnapshot lost = many[0];
    lost.transcript.erase(lost.transcript.begin());
    CHECK(!records.commit(lost, refuse).is_ok());                    // its pieces are nobody's
    b.store->set_max_payload_for_test(0x7FFFFFFFu);
    b.reopen_store();
    SessionRecords again(*b.store);
    for (const auto& s : many) {
        SessionSnapshot read;
        bool move_over = false;
        CHECK(again.load(*b.store->get(DriverSessionManager::kSessionKind, s.config.session_id), read, move_over).is_ok());
        CHECK(encode_session_record(read) == encode_session_record(s));
    }
    CHECK(again.sweep().is_ok() && b.store->list(kTranscriptEntryKind).size() == 102 + 19 * 3);
}

// After a rollback an older build found the session corrupt and set it aside, its log left where it was.
void test_set_aside_by_an_older_build() {
    Bench b;
    b.manage();
    b.create();
    for (int i = 0; i < 3; ++i) CHECK(b.mgr->append_mid_turn_notice("7", "line").is_ok());
    for (int round = 1; round <= 2; ++round) {
        b.mgr.reset();
        CHECK(b.store->transact([](st::Transaction& tx) { return tx.erase(std::string(DriverSessionManager::kSessionKind), "7"); }).is_ok());
        b.manage();
        CHECK(b.store->list(kTranscriptAsideKind).size() == static_cast<std::size_t>(round));
        b.create();
        CHECK(b.mgr->append_mid_turn_notice("7", "anew").is_ok());
        b.reopen_store();
        b.manage();
        CHECK(b.items().size() == 1 && b.items()[0].text == "anew");
        CHECK(b.store->list(kTranscriptEntryKind).size() == static_cast<std::size_t>(3 + round));
    }
}

// One session's log that cannot be read (a later build's, or cut short) sets that session aside and stops nothing.
void test_an_unreadable_log_stops_nothing() {
    Bench b;
    b.manage();
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "line").is_ok());
    b.mgr.reset();
    CHECK(b.store->transact([](st::Transaction& tx) { return tx.put(kTranscriptLogKind, "7", st::Bytes{9, 9, 9}); }).is_ok());
    b.manage();
    CHECK(b.mgr->session("7") == nullptr && b.mgr->corrupt_sessions().size() == 1);
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "anew").is_ok());
    b.reopen_store();
    b.manage();
    CHECK(b.items().size() == 1 && b.items()[0].text == "anew");
    CHECK(b.store->list(kTranscriptEntryKind).size() == 2);     // the old one's too: which were its is not known
}

void test_an_id_with_a_slash() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "slash", st::OpenOptions{}, store).is_ok());
    SessionRecords records(*store);
    SessionSnapshot a, other;
    a.config.session_id = "a";
    a.config.ai_name = other.config.ai_name = "emma";
    other.config.session_id = "a/0000000000000001";
    a.transcript.push_back(entry("one"));
    a.transcript.push_back(entry("two"));
    other.transcript.push_back(entry("not a's"));
    CHECK(records.commit({&a, &other}).is_ok());
    SessionRecords again(*store);
    CHECK(again.sweep().is_ok() && store->list(kTranscriptEntryKind).size() == 3);
    for (const SessionSnapshot* s : {&a, &other}) {
        SessionSnapshot read;
        bool move_over = false;
        CHECK(again.load(*store->get(DriverSessionManager::kSessionKind, s->config.session_id), read, move_over).is_ok());
        CHECK(read.transcript.size() == s->transcript.size() && read.transcript[0].text == s->transcript[0].text);
    }
}

void test_nobodys_entries_go() {
    Bench b;
    b.manage();
    b.create();
    CHECK(b.mgr->append_mid_turn_notice("7", "line").is_ok());
    const std::string mine = b.store->list(kTranscriptEntryKind)[0].key;
    b.mgr.reset();
    CHECK(b.store->transact([&](st::Transaction& tx) {
        const st::Bytes junk{'{', '}'};
        for (const char* key : {"7/0000000000000009/0000000000000001", "9/0000000000000001/0000000000000001"}) {
            if (Status s = tx.put(kTranscriptEntryKind, key, junk); !s.is_ok()) return s;
        }
        return tx.put(kTranscriptEntryKind, mine.substr(0, mine.size() - 1) + "8", junk);     // past the count
    }).is_ok());
    b.manage();
    const auto left = b.store->list(kTranscriptEntryKind);
    CHECK(left.size() == 1 && left[0].key == mine && b.items().size() == 1);
}

// Every entry is kept with when it was first stored, by the server's clock, as v1's Hub::storeCommit does, and keeps that
// time whatever comes after. One an old record has no time for has none made up.
void test_each_entry_keeps_its_time() {
    Bench b;
    Item imported = entry("imported");
    imported.at_ms = 1700000000123u;
    b.old_store({entry("untimed"), imported});
    b.manage();
    std::uint64_t turn = 0;
    CHECK(b.mgr->submit_prompt("7", "go", &turn, false, 1800000005000u).is_ok());
    const auto say = [&](const proto::DriverMessage& m, std::uint64_t now_ms) {
        b.host.enqueue_stdout_all(proto::encode_driver_message(m));
        CHECK(b.mgr->poll_session("7", 0, now_ms).is_ok());
    };
    say(proto::Text{turn, "Half a "}, 1800000006000u);
    CHECK(b.mgr->append_mid_turn_notice("7", "a note").is_ok());
    say(proto::Text{turn, "reply."}, 1800000007000u);
    say(proto::Done{turn, proto::Outcome::Ok, {}, {}}, 1800000008000u);
    const auto times = [&] {
        std::vector<std::uint64_t> all;
        for (const auto& i : b.items()) all.push_back(i.at_ms);
        return all;
    };
    const std::vector<std::uint64_t> said{0, 1700000000123u, 1800000005000u, 1800000006000u, 1800000006000u, 1800000008000u};
    CHECK(times() == said);
    b.reopen_store();
    b.manage();     // no clock yet
    CHECK(times() == said);
    CHECK(b.mgr->append_mid_turn_notice("7", "before the clock").is_ok() && b.items().back().at_ms == 0);
    CHECK(b.mgr->submit_prompt("7", "again", nullptr, false, 1800000009000u).is_ok());
    const auto later = times();     // what was cut goes on first: the prompt may wait
    CHECK(later.size() >= 7 && later[6] == 1800000009000u && std::equal(said.begin(), said.end(), later.begin()));
    CHECK(std::count(later.begin(), later.end(), std::uint64_t{0}) == 1);
    // The whole in one record, as a build before the log had it, and read from there.
    const auto whole = whole_session_record(*b.store, "7");
    SessionSnapshot read;
    CHECK(whole && decode_session_record(st::ByteSpan(whole->value), read).is_ok() && read.transcript.size() == later.size());
    for (std::size_t i = 0; i < later.size(); ++i) CHECK(read.transcript[i].at_ms == later[i]);
    b.reopen_store();
    b.manage();
    const auto read_again = times();    // and what the start says of the cut turn
    CHECK(read_again.size() >= later.size() && std::equal(later.begin(), later.end(), read_again.begin()));

    TranscriptList<Item> list{entry("1")};
    list.time_new_entries(5);
    list.append_text(0, "+");
    list.set_text(0, "other");
    list.push_back(entry("2"));
    list.insert(list.begin(), entry("0"));
    const TranscriptList<Item> copy = list;
    copy.time_new_entries(9);
    CHECK(copy[0].at_ms == 9 && copy[1].at_ms == 5 && copy[2].at_ms == 9 && copy.same() == 0);
}

void test_the_list() {
    TranscriptList<Item> a{entry("1"), entry("2"), entry("3")};
    CHECK(a.same() == 0 && a.stored_as() == 0);
    a.stored(9);
    a.push_back(entry("4"));
    CHECK(a.same() == 3 && a.stored_as() == 9);
    a.append_text(1, "b");
    CHECK(a.same() == 1 && a[1].text == "2b");
    a.stored(10);
    a.insert(a.begin() + 2, entry("x"));
    CHECK(a.same() == 2 && a.size() == 5);
    a.stored(11);
    TranscriptList<Item> copy = a;
    TranscriptList<Item> moved = std::move(a);
    CHECK(moved.same() == 5 && copy.stored_as() == 11 && a.empty() && a.same() == 0 && a.stored_as() == 0);
    moved.resize(1);
    moved.push_back(entry("y"));
    CHECK(moved.same() == 1 && copy.same() == 5);
}

}  // namespace

int main() {
    test_deferred_command_survives_recovery_and_a_second_open();
    test_each_entry_keeps_its_time();
    test_the_list();
    test_a_change_writes_what_changed();
    test_an_old_store_opens_and_is_moved_over();
    test_recovering_legacy_open_turns_without_write_markers();
    test_an_older_build_in_between();
    test_a_fresh_conversation();
    test_an_empty_one_set_aside();
    test_writes_that_are_not_kept();
    test_no_transaction_is_a_whole_conversation();
    test_set_aside_by_an_older_build();
    test_an_unreadable_log_stops_nothing();
    test_an_id_with_a_slash();
    test_what_is_broken_is_set_aside();
    test_nobodys_entries_go();
    std::puts("session record: ok");
    return 0;
}
