// Red-first & green-after regression test for state.md C1:
//  1. Per-record bus storage in A2 Store (bus.meta/state + bus.msg/<id> + bus.wake/<id> + bus.board/<id>)
//     with O(1) writes per op (seeding 200 messages then 1 send writes ONLY 1 bus.msg + bus.meta).
//  2. One-time atomic legacy single-blob ("bus_state"/"primary") migration deleting legacy blob with zero message loss.
#include "app/engine/engine.h"
#include "app/engine/bus_set_aside_notice.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};
}  // namespace


namespace fs = std::filesystem;
namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

namespace {

int g_checks = 0;
int g_fails = 0;

void check(bool cond, const char* expr, int line) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

store::Bytes to_bytes(std::string_view s) {
    return store::Bytes(reinterpret_cast<const std::uint8_t*>(s.data()),
                        reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

void test_o1_per_record_writes_in_a2_store() {
    store::MemFs mem;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(mem, "bus_o1", store::OpenOptions{}, st).is_ok());

    engine::A2StoreBusBackend backend(*st);
    bus::ManualClock clock(1796000000000ULL);
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine eng(backend, clock, scanner, sink);

    CHECK(eng.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
    CHECK(eng.add_ai("emma").ok);
    CHECK(eng.add_ai("rowan").ok);
    std::uint64_t e1 = 0, r1 = 0;
    CHECK(eng.open_session("emma", e1).ok);
    CHECK(eng.open_session("rowan", r1).ok);

    for (int i = 0; i < 200; ++i) {
        bus::SendRequest req;
        req.from_session = e1;
        req.to = "rowan";
        req.subject = "msg-" + std::to_string(i);
        req.body = "payload-" + std::to_string(i);
        CHECK(eng.send(req).status.ok);
    }

    // Observe exact number of A2 Store records written on a single send after 200 messages exist!
    std::vector<store::WatchEvent> observed;
    const auto wid = st->watch(store::WatchFilter{}, [&](const store::WatchBatch& b) { for (const auto& ev : b.events) observed.push_back(ev); });
    {
        bus::SendRequest req;
        req.from_session = e1;
        req.to = "rowan";
        req.subject = "msg-200";
        req.body = "payload-200";
        CHECK(eng.send(req).status.ok);
    }
    st->unwatch(wid);

    // Must write ONLY 2 keys: bus.meta/state + 1 bus.msg/<id> (O(1), NOT 201 messages or a single giant blob!).
    std::size_t meta_writes = 0;
    std::size_t msg_writes = 0;
    std::size_t legacy_writes = 0;
    for (const auto& ev : observed) {
        if (ev.kind == "bus.meta") ++meta_writes;
        else if (ev.kind == "bus.msg") ++msg_writes;
        else if (ev.kind == "bus_state") ++legacy_writes;
    }
    CHECK(meta_writes == 1);
    CHECK(msg_writes == 1);
    CHECK(legacy_writes == 0);

    // Verify per-record layout in A2 Store and absence of legacy single blob.
    store::Record tmp;
    CHECK(st->get_into("bus.meta", "state", tmp));
    CHECK(!st->get_into("bus_state", "primary", tmp));
    CHECK(st->list("bus.msg").size() == 201);
}

void test_legacy_single_blob_atomic_migration() {
    store::MemFs mem;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(mem, "bus_mig", store::OpenOptions{}, st).is_ok());

    // Build a legacy BusState blob containing 3 messages, 1 wake, and 1 board note,
    // and write it directly into legacy ("bus_state", "primary").
    std::string legacy_blob;
    {
        bus::MemoryStoreBackend tmp_mem;
        bus::ManualClock clock(1796000000000ULL);
        bus::BuiltinSecretScanner scanner;
        bus::NullWakeSink sink;
        bus::BusEngine seed(tmp_mem, clock, scanner, sink);
        CHECK(seed.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok);
        CHECK(seed.add_ai("emma").ok);
        CHECK(seed.add_ai("rowan").ok);
        std::uint64_t e1 = 0, r1 = 0;
        CHECK(seed.open_session("emma", e1).ok);
        CHECK(seed.open_session("rowan", r1).ok);
        for (int i = 0; i < 3; ++i) {
            bus::SendRequest req;
            req.from_session = e1;
            req.to = "rowan";
            req.subject = "legacy-" + std::to_string(i);
            req.body = "body-" + std::to_string(i);
            CHECK(seed.send(req).status.ok);
        }
        bus::ScheduleRequest sreq;
        sreq.from_session = e1;
        sreq.author_ai = "emma";
        sreq.to = "rowan";
        sreq.subject = "legacy-wake";
        sreq.body = "wake-body";
        sreq.in = "5m";
        CHECK(seed.schedule(sreq).status.ok);
        bus::BoardPostRequest breq;
        breq.author_ai = "emma";
        breq.to_ai = "rowan";
        breq.text = "legacy-board-note";
        CHECK(seed.board_post(breq).status.ok);
        legacy_blob = bus::encode_state(seed.snapshot());
    }

    CHECK(st->transact([&](store::Transaction& tx) {
        return tx.put("bus_state", "primary", to_bytes(legacy_blob));
    }).is_ok());

    // Open BusEngine backed by real A2 Store -> triggers one-time atomic migration!
    {
        engine::A2StoreBusBackend backend(*st);
        bus::ManualClock clock(1796000000000ULL);
        bus::BuiltinSecretScanner scanner;
        bus::NullWakeSink sink;
        bus::BusEngine eng(backend, clock, scanner, sink);
        CHECK(eng.migrate_legacy().ok);

        const bus::BusState snap = eng.snapshot();
        CHECK(snap.messages.size() == 3);
        CHECK(snap.wakes.size() == 1);
        CHECK(snap.board.size() == 1);
        if (snap.messages.size() == 3) {
            CHECK(snap.messages[0].subject == "legacy-0");
            CHECK(snap.messages[2].subject == "legacy-2");
        }
    }

    // Verify legacy blob is deleted and per-record keys exist in A2 Store!
    store::Record rec;
    CHECK(!st->get_into("bus_state", "primary", rec));
    CHECK(st->get_into("bus.meta", "state", rec));
    CHECK(st->list("bus.msg").size() == 3);
    CHECK(st->list("bus.wake").size() == 1);
    CHECK(st->list("bus.board").size() == 1);

    // Reopen fresh BusEngine -> reads cleanly from bus.meta + per-record keys!
    {
        engine::A2StoreBusBackend backend(*st);
        bus::ManualClock clock(1796000000000ULL);
        bus::BuiltinSecretScanner scanner;
        bus::NullWakeSink sink;
        bus::BusEngine eng2(backend, clock, scanner, sink);
        const bus::BusState snap2 = eng2.snapshot();
        CHECK(snap2.messages.size() == 3);
        CHECK(snap2.wakes.size() == 1);
        CHECK(snap2.board.size() == 1);
    }
}


void test_unified_engine_open_migrates_writable_and_readonly_legacy_stores() {
    using namespace nexus::app;
    const std::string orig_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    const std::string other_guid = "0193a6f2-4c1e-7d3b-9a52-999999999999";

    auto make_legacy_blob = [&](bool make_readonly_retired) -> std::string {
        bus::MemoryStoreBackend mem;
        bus::ManualClock clk(1796000000000ULL);
        bus::BuiltinSecretScanner sc;
        bus::NullWakeSink sk;
        bus::BusEngine seed(mem, clk, sc, sk);
        CHECK(seed.init_home(orig_guid).ok);
        CHECK(seed.add_ai("emma").ok);
        CHECK(seed.add_ai("rowan").ok);
        std::uint64_t e1 = 0, r1 = 0;
        CHECK(seed.open_session("emma", e1).ok);
        CHECK(seed.open_session("rowan", r1).ok);
        for (int i = 0; i < 2; ++i) {
            bus::SendRequest req;
            req.from_session = e1;
            req.to = "rowan";
            req.subject = "eng-leg-" + std::to_string(i);
            req.body = "body-" + std::to_string(i);
            CHECK(seed.send(req).status.ok);
        }
        bus::ScheduleRequest sreq;
        sreq.from_session = e1;
        sreq.author_ai = "emma";
        sreq.to = "rowan";
        sreq.subject = "eng-wake";
        sreq.body = "wake-body";
        sreq.in = "5m";
        CHECK(seed.schedule(sreq).status.ok);
        bus::BoardPostRequest breq;
        breq.author_ai = "emma";
        breq.to_ai = "rowan";
        breq.text = "eng-board";
        CHECK(seed.board_post(breq).status.ok);
        if (make_readonly_retired) {
            CHECK(seed.retire_home().ok);
        }
        return bus::encode_state(seed.snapshot());
    };

    // Case A: Writable legacy bus_state/primary -> UnifiedServerEngine::open() migrates & deletes legacy blob.
    {
        const ScopedUniqueTempDir dir_guard("nexus_bus_per_rec_unified_rw");
        const auto dir = dir_guard.path;
        std::error_code ec;
        std::filesystem::create_directories(dir / "store", ec);

        const std::string blob = make_legacy_blob(false);
        {
            auto fs = store::make_os_fs();
            std::unique_ptr<store::Store> st;
            store::OpenOptions opts;
            opts.create_if_missing = true;
            CHECK(store::Store::open(*fs, (dir / "store").string(), opts, st).is_ok());
            CHECK(st->transact([&](store::Transaction& tx) {
                return tx.put("bus_state", "primary", to_bytes(blob));
            }).is_ok());
            (void)st->close();
        }

        engine::EngineConfig cfg;
        cfg.state_dir = dir.string();
        cfg.server_guid = other_guid;
        {
            engine::UnifiedServerEngine eng(cfg);
            CHECK(eng.open().ok());
            const bus::BusState snap = eng.bus().snapshot();
            CHECK(snap.server_guid == orig_guid);
            CHECK(!snap.read_only);
            CHECK(snap.messages.size() == 2);
            CHECK(snap.wakes.size() == 1);
            CHECK(snap.board.size() == 1);
            store::Record rec;
            CHECK(!eng.store().get_into("bus_state", "primary", rec));
            CHECK(eng.store().get_into("bus.meta", "state", rec));
            CHECK(eng.store().list("bus.msg").size() == 2);
            eng.close();
        }
        // Reopen cleanly after migration.
        {
            engine::UnifiedServerEngine eng2(cfg);
            CHECK(eng2.open().ok());
            const bus::BusState snap2 = eng2.bus().snapshot();
            CHECK(snap2.server_guid == orig_guid);
            CHECK(snap2.messages.size() == 2);
            CHECK(snap2.wakes.size() == 1);
            CHECK(snap2.board.size() == 1);
            eng2.close();
        }
        std::filesystem::remove_all(dir, ec);
    }

    // Case B: read_only / retired legacy bus_state/primary -> UnifiedServerEngine::open() MUST preserve
    // original server_guid, read_only=true, retired=true, delete legacy blob, and still refuse writes!
    {
        const ScopedUniqueTempDir dir_guard("nexus_bus_per_rec_unified_ro");
        const auto dir = dir_guard.path;
        std::error_code ec;
        std::filesystem::create_directories(dir / "store", ec);

        const std::string blob = make_legacy_blob(true);
        {
            auto fs = store::make_os_fs();
            std::unique_ptr<store::Store> st;
            store::OpenOptions opts;
            opts.create_if_missing = true;
            CHECK(store::Store::open(*fs, (dir / "store").string(), opts, st).is_ok());
            CHECK(st->transact([&](store::Transaction& tx) {
                return tx.put("bus_state", "primary", to_bytes(blob));
            }).is_ok());
            (void)st->close();
        }

        engine::EngineConfig cfg;
        cfg.state_dir = dir.string();
        cfg.server_guid = other_guid;
        {
            engine::UnifiedServerEngine eng(cfg);
            CHECK(eng.open().ok());
            const bus::BusState snap = eng.bus().snapshot();
            CHECK(snap.server_guid == orig_guid);
            CHECK(snap.read_only);
            CHECK(snap.retired);
            CHECK(snap.messages.size() == 2);
            store::Record rec;
            CHECK(!eng.store().get_into("bus_state", "primary", rec));
            CHECK(eng.store().get_into("bus.meta", "state", rec));
            bus::SendRequest req;
            req.from_ai = "emma";
            req.to = "rowan";
            req.subject = "blocked";
            req.body = "must refuse";
            const auto rc = eng.bus().send(req);
            CHECK(!rc.status.ok && rc.status.code == "read_only");
            eng.close();
        }
        std::filesystem::remove_all(dir, ec);
    }
}

}  // namespace

void test_quarantine_survives_engine_reopen() {
    const ScopedUniqueTempDir dir_guard("nexus_bus_quarantine_engine");
    const auto dir = dir_guard.path;
    engine::EngineConfig cfg;
    cfg.state_dir = dir.string();

    {
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        const auto st = eng.store().transact([&](store::Transaction& tx) {
            return tx.put("bus.msg", "bad1", to_bytes("bad"));
        });
        CHECK(st.is_ok());
        CHECK(eng.bus().add_ai("mallory").ok);
        CHECK(eng.bus().snapshot().quarantined.size() == 1);
        eng.close();
    }
    {
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        const auto snap = eng.bus().snapshot();
        CHECK(snap.quarantined.size() == 1 && snap.quarantined[0].key == "bad1");
        bus::BusMessage m;
        m.seq = 77;
        m.id = "come1";
        m.from_ai = "emma";
        m.to_ai = "aurora";
        m.subject = "back";
        m.body = "revived";
        const std::string enc = bus::encode_message(m);
        const auto st = eng.store().transact([&](store::Transaction& tx) {
            return tx.put("bus.quarantine", "msg/come1", to_bytes(enc));
        });
        CHECK(st.is_ok());
        eng.close();
    }
    {
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        const auto snap = eng.bus().snapshot();
        CHECK(std::any_of(snap.messages.begin(), snap.messages.end(),
                          [](const bus::BusMessage& m) { return m.id == "come1"; }));
        CHECK(eng.bus().add_ai("zoe").ok);
        store::Record rec;
        CHECK(!eng.store().get_into("bus.quarantine", "msg/come1", rec));
        CHECK(eng.store().get_into("bus.msg", "come1", rec));
        eng.close();
    }
}

// Row 3.5: records a commit moves into bus.quarantine are told to the person once, in the conversation they
// read (a notice in the driver session's transcript), with the words from scripts/views/bus_notices.star.
void test_set_aside_notice_reaches_the_conversation() {
    namespace drivers = nexus::app::drivers;
    const ScopedUniqueTempDir dir_guard("nexus_bus_set_aside_notice");
    engine::EngineConfig cfg;
    cfg.state_dir = dir_guard.path.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open(false).ok());
    CHECK(eng.starlark_last_error().empty());

    drivers::SessionConfig told;
    told.session_id = "41";
    told.ai_name = "emma";
    CHECK(eng.drivers().create_or_update_session(told).is_ok());
    // A session the bus has archived (a closed tab) is not told.
    std::uint64_t closed_sid = 0;
    CHECK(eng.bus().add_ai("zoe").ok && eng.bus().open_session("zoe", closed_sid).ok);
    CHECK(eng.bus().archive_session(closed_sid).ok);
    drivers::SessionConfig closed;
    closed.session_id = std::to_string(closed_sid);
    closed.ai_name = "zoe";
    CHECK(eng.drivers().create_or_update_session(closed).is_ok());

    const auto notices = [&](const std::string& sid) {
        const auto* snap = eng.drivers().session(sid);
        std::vector<std::string> out;
        if (snap == nullptr) return out;
        for (const auto& item : snap->transcript) {
            if (item.kind == drivers::SessionSnapshot::TranscriptItem::Kind::Notice) out.push_back(item.text);
        }
        return out;
    };
    CHECK(eng.announce_bus_set_aside() == 0);
    CHECK(notices("41").empty());

    // One damaged message and one written by a newer build, moved by one commit.
    bus::BusMessage m;
    m.seq = 90;
    m.id = "newer1";
    m.from_ai = "emma";
    m.to_ai = "zoe";
    m.subject = "from a newer build";
    std::string newer = bus::encode_message(m);
    CHECK(newer.rfind("NXBUS\t2\n", 0) == 0);
    newer.replace(6, 1, "3");
    CHECK(eng.store().transact([&](store::Transaction& tx) {
        if (const auto s = tx.put("bus.msg", "bad1", to_bytes("bad")); !s.is_ok()) return s;
        return tx.put("bus.msg", "newer1", to_bytes(newer));
    }).is_ok());
    CHECK(eng.bus().settle_set_aside().ok);
    CHECK(eng.announce_bus_set_aside() == 1);
    const auto said = notices("41");
    CHECK(said.size() == 1);
    if (!said.empty()) {
        CHECK(said[0].find("1 message written by a newer build of nexus") != std::string::npos);
        CHECK(said[0].find("1 message that could not be read") != std::string::npos);
        CHECK(said[0].find("bad1") == std::string::npos && said[0].find("newer1") == std::string::npos);
    }
    CHECK(notices(std::to_string(closed_sid)).empty());

    // Told once: later commits and ticks say nothing more, and nothing grows in the meta record.
    CHECK(eng.bus().add_ai("mallory").ok);
    CHECK(eng.announce_bus_set_aside() == 0);
    (void)eng.tick_bus();
    CHECK(notices("41").size() == 1);
    CHECK(eng.bus().snapshot().session_notices.empty());
    eng.close();
}

// The owed notice survives a restart between the move and the notice, both with a session waiting (the
// server stops before its tick) and with none yet (the wait for a first session spans a restart): exactly one
// notice either way, and none on a later start.
void test_set_aside_notice_survives_restart() {
    namespace drivers = nexus::app::drivers;
    const ScopedUniqueTempDir dir_guard("nexus_bus_set_aside_restart");
    engine::EngineConfig cfg;
    cfg.state_dir = dir_guard.path.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    const auto notices = [](engine::UnifiedServerEngine& eng, const std::string& sid) {
        std::size_t n = 0;
        if (const auto* snap = eng.drivers().session(sid)) {
            for (const auto& item : snap->transcript) {
                if (item.kind == drivers::SessionSnapshot::TranscriptItem::Kind::Notice) ++n;
            }
        }
        return n;
    };
    const auto plant_and_move = [](engine::UnifiedServerEngine& eng, const char* key) {
        CHECK(eng.store().transact([&](store::Transaction& tx) {
            return tx.put("bus.msg", key, to_bytes("bad"));
        }).is_ok());
        CHECK(eng.bus().settle_set_aside().ok);
        store::Record owed;
        CHECK(eng.store().get_into("bus.aside_owed", std::string("msg/") + key, owed));
    };
    {
        // No conversation yet: the move is made, the notice waits, the server stops.
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        plant_and_move(eng, "bad1");
        CHECK(eng.announce_bus_set_aside() == 0);
        eng.close();
    }
    {
        // Started again: a first session opens and is told, once.
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        drivers::SessionConfig c;
        c.session_id = "61";
        c.ai_name = "emma";
        CHECK(eng.drivers().create_or_update_session(c).is_ok());
        CHECK(eng.announce_bus_set_aside() == 1);
        CHECK(notices(eng, "61") == 1);
        store::Record owed;
        CHECK(!eng.store().get_into("bus.aside_owed", "msg/bad1", owed));
        // A session is there; the server stops between the next move and its tick.
        plant_and_move(eng, "bad2");
        eng.close();
    }
    {
        // Started again: told at open, once.
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        CHECK(notices(eng, "61") == 2);
        CHECK(eng.announce_bus_set_aside() == 0);
        store::Record owed;
        CHECK(!eng.store().get_into("bus.aside_owed", "msg/bad2", owed));
        eng.close();
    }
    {
        // And never again.
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open(false).ok());
        (void)eng.tick_bus();
        CHECK(notices(eng, "61") == 2);
        eng.close();
    }
}

// Who is told: an admin AI's sessions when it has any, else every session; never an archived one.
void test_set_aside_notice_recipients() {
    namespace drivers = nexus::app::drivers;
    const ScopedUniqueTempDir dir_guard("nexus_bus_set_aside_recipients");
    engine::EngineConfig cfg;
    cfg.state_dir = dir_guard.path.string();
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open(false).ok());
    for (const auto& [sid, ai] : std::vector<std::pair<std::string, std::string>>{{"51", "emma"}, {"52", "zoe"}}) {
        drivers::SessionConfig c;
        c.session_id = sid;
        c.ai_name = ai;
        CHECK(eng.drivers().create_or_update_session(c).is_ok());
    }
    const auto st = eng.bus().snapshot();
    const auto admin_zoe = engine::set_aside_notice_sessions(eng.drivers(), st,
                                                             [](const std::string& ai) { return ai == "zoe"; });
    CHECK(admin_zoe == std::vector<std::string>{"52"});
    const auto nobody = engine::set_aside_notice_sessions(eng.drivers(), st, [](const std::string&) { return false; });
    CHECK(nobody.size() == 2);
    CHECK(engine::set_aside_notice_args({{"msg", "a", true}, {"wake", "b", false}, {"msg", "c", false},
                                         {"other", "d", false}}) ==
          "[{\"corrupt\":{\"msg\":1,\"wake\":1},\"newer\":{\"msg\":1}}]");
    eng.close();
}

// The ids of outside-bus messages in the real store: one record each, written with the message, known after a restart.
void test_outside_ids_have_their_own_records() {
    store::MemFs mem;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(mem, "bus_seen", store::OpenOptions{}, st).is_ok());
    engine::A2StoreBusBackend backend(*st);
    bus::ManualClock clock(1796000000000ULL);
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BridgeReceiveRequest req;
    req.stream_name = "nexus/emma";
    req.sender_name = "outside";
    req.subject = "Subject";
    req.body = "Words.";
    {
        bus::BusEngine eng(backend, clock, scanner, sink);
        CHECK(eng.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && eng.add_ai("emma").ok);
        std::uint64_t e1 = 0;
        CHECK(eng.open_session("emma", e1).ok);
        for (const char* id : {"1-0", "2-0"}) {
            req.upstream_id = id;
            CHECK(eng.receive_bridge(req).status.ok);
        }
    }
    CHECK(st->list("bus.seen").size() == 2 && st->list("bus.msg").size() == 2);
    store::Record meta;
    CHECK(st->get_into("bus.meta", "state", meta));
    CHECK(std::string(meta.value.begin(), meta.value.end()).find("SEEN") == std::string::npos);
    bus::BusEngine again(backend, clock, scanner, sink);
    const auto rc = again.receive_bridge(req);
    CHECK(rc.status.ok && rc.status_line.rfind("DUPLICATE", 0) == 0);
    CHECK(st->list("bus.msg").size() == 2);
}

int main() {
    test_o1_per_record_writes_in_a2_store();
    test_outside_ids_have_their_own_records();
    test_legacy_single_blob_atomic_migration();
    test_unified_engine_open_migrates_writable_and_readonly_legacy_stores();
    test_quarantine_survives_engine_reopen();
    test_set_aside_notice_reaches_the_conversation();
    test_set_aside_notice_recipients();
    test_set_aside_notice_survives_restart();
    std::printf("app_engine_bus_per_record_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
