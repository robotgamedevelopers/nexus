// A damaged log's sentence is one transcript line: an admin AI's session when one exists,
// otherwise one session of the first roster AI. A damaged snapshot does not open, so it has no line.
// Made-up names. The store is a memory filesystem. No clock is added to the sentence.
#include "app/drivers/child_process.h"
#include "app/engine/engine.h"
#include "app/store/store.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;
namespace drivers = nexus::app::drivers;
namespace platform = nexus::core::platform;
namespace store = nexus::app::store;

namespace {

store::Bytes bytes_of(const char* text) {
    const std::string s(text);
    return store::Bytes(s.begin(), s.end());
}

bool whole_batch_at(const store::Bytes& log, std::size_t at) {
    if (log.size() < at + store::Journal::kBatchHeaderBytes) return false;
    const std::uint8_t* p = log.data() + at;
    if (store::get_u32(p) != 0x32425854u) return false;
    if (store::crc32c(store::ByteSpan(p, 28)) != store::get_u32(p + 28)) return false;
    const std::uint32_t n = store::get_u32(p + 20);
    if (static_cast<std::uint64_t>(at) + store::Journal::kBatchHeaderBytes + n > log.size()) return false;
    const store::ByteSpan body(p + store::Journal::kBatchHeaderBytes, n);
    return store::crc32c(body) == store::get_u32(p + 24);
}

void write_roster(const std::string& dir) {
    CHECK(platform::durable_make_directory(dir + "/nexus-config").ok());
    const std::string accounts =
        "{\"version\":3,\"owner\":\"pat\",\"workspace_org\":\"pat-org\","
        "\"accounts\":[{\"name\":\"pat-work\",\"provider\":\"claude\",\"billing\":\"subscription\"}]}";
    // ada is the first roster AI and is not admin. quinn is admin.
    const std::string ais =
        "{\"version\":2,\"ais\":["
        "{\"name\":\"ada\",\"accounts\":[\"pat-work\"],\"admin\":false},"
        "{\"name\":\"quinn\",\"accounts\":[\"pat-work\"],\"admin\":true}]}";
    CHECK(platform::durable_replace(dir + "/nexus-config/accounts.json", accounts.data(), accounts.size()).ok());
    CHECK(platform::durable_replace(dir + "/nexus-config/ais.json", ais.data(), ais.size()).ok());
}

// Two whole batches, then the first payload byte is flipped. The sentence matches Store::open's report.
bool plant_damaged_log(store::MemFs& mem, const std::string& dir, std::string& sentence) {
    std::unique_ptr<store::Store> s;
    const store::Status opened = store::Store::open(mem, dir, store::OpenOptions{}, s);
    CHECK(opened.is_ok());
    if (!opened.is_ok() || !s) {
        std::fprintf(stderr, "plant open: %s\n", opened.message().c_str());
        return false;
    }
    CHECK(s->transact([](store::Transaction& tx) { return tx.put("made", "base", bytes_of("zero")); }).is_ok());
    CHECK(s->first_snapshot().is_ok());
    CHECK(s->transact([](store::Transaction& tx) { return tx.put("made", "alpha", bytes_of("one")); }).is_ok());
    const std::uint64_t first_end = mem.durable_size(dir + "/log");
    CHECK(s->transact([](store::Transaction& tx) { return tx.put("made", "beta", bytes_of("two")); }).is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    store::Bytes original;
    CHECK(mem.read_whole(dir + "/log", original).is_ok());
    constexpr std::uint64_t kPayloadByte = 33;
    CHECK(kPayloadByte < first_end);
    CHECK(whole_batch_at(original, 0));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(first_end)));
    mem.corrupt_durable(dir + "/log", kPayloadByte, 0xFFu);
    store::Bytes damaged;
    CHECK(mem.read_whole(dir + "/log", damaged).is_ok());
    CHECK(!whole_batch_at(damaged, 0));
    CHECK(whole_batch_at(damaged, static_cast<std::size_t>(first_end)));
    sentence = "nexus-server: store " + dir + ": DAMAGED: saved changes seq 2 to seq 3 could not be read and are not in use, and the store "
               "goes on from seq 1, numbered from 4; " + std::to_string(damaged.size()) + " bytes are kept in " + dir + "/aside-log-0";
    return true;
}

int notice_count(engine::UnifiedServerEngine& eng, const std::string& sid, const std::string& text) {
    const drivers::SessionSnapshot* snap = eng.drivers().session(sid);
    if (snap == nullptr) return 0;
    int n = 0;
    for (const auto& item : snap->transcript) {
        if (item.kind == drivers::SessionSnapshot::TranscriptItem::Kind::Notice && item.text == text) ++n;
    }
    return n;
}

void add_session(engine::UnifiedServerEngine& eng, const std::string& sid, const std::string& ai) {
    drivers::SessionConfig cfg;
    cfg.session_id = sid;
    cfg.ai_name = ai;
    CHECK(eng.drivers().create_or_update_session(cfg).is_ok());
}

struct Opened {
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    std::unique_ptr<engine::UnifiedServerEngine> eng;
};

bool open_engine(const std::string& state, store::MemFs& mem, Opened& out) {
    out.cfg.state_dir = state;
    out.cfg.repo_root = NEXUS_REPO_ROOT;
    out.cfg.async_jobs_manual_executor = true;
    out.cfg.driver_process_host_override = &out.host;
    out.cfg.store_fs_override = &mem;
    out.eng = std::make_unique<engine::UnifiedServerEngine>(out.cfg);
    const platform::Status opened = out.eng->open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        std::fprintf(stderr, "engine open: %s\n", opened.what.c_str());
        return false;
    }
    CHECK(out.eng->seat_is_admin("quinn"));
    CHECK(!out.eng->seat_is_admin("ada"));
    CHECK(out.eng->drivers().session_ids().empty());
    return true;
}

// Every session's lines of it together.
int told_in_all(engine::UnifiedServerEngine& eng, const std::string& text) {
    int n = 0;
    for (const auto& sid : eng.drivers().session_ids()) n += notice_count(eng, sid, text);
    return n;
}

// One open tab is told, the one the window shows first, whoever's it is; a later tick or tab does not repeat it, and nor
// does the next start.
void test_one_open_tab_is_told_once() {
    for (const bool admin_there : {true, false}) {
        const std::string state = admin_there ? "store-damage-notice-admin" : "store-damage-notice-first";
        (void)platform::remove_tree(state);
        CHECK(platform::durable_make_directory(state).ok());
        write_roster(state);
        store::MemFs mem;
        const std::string dir = state + "/store";
        std::string sentence;
        if (!plant_damaged_log(mem, dir, sentence)) return;
        {
            Opened opened;
            if (!open_engine(state, mem, opened)) return;
            engine::UnifiedServerEngine& eng = *opened.eng;
            store::Bytes aside;
            CHECK(mem.read_whole(dir + "/aside-log-0", aside).is_ok());
            // Nobody has a tab yet: it waits.
            (void)eng.tick_bus();
            CHECK(told_in_all(eng, sentence) == 0);
            // One of an AI that is not in the roster is not shown, so it waits on.
            add_session(eng, "3", "milo");
            (void)eng.tick_bus();
            CHECK(told_in_all(eng, sentence) == 0);
            add_session(eng, "4", "ada");
            if (admin_there) add_session(eng, "8", "quinn");
            (void)eng.tick_bus();
            CHECK(told_in_all(eng, sentence) == 1);
            add_session(eng, "2", "ada");
            add_session(eng, "9", "quinn");
            (void)eng.tick_bus();
            (void)eng.tick_bus();
            CHECK(told_in_all(eng, sentence) == 1);
            eng.close();
        }
        std::vector<std::string> names;
        CHECK(mem.list(dir, names).is_ok());
        for (const auto& name : names) CHECK(name.rfind("aside-note-", 0) != 0);    // told, and put away
        (void)platform::remove_tree(state);
    }
}

// A damaged snapshot fails open. The server does not start, so there is no transcript line.
void test_damaged_snapshot_does_not_open() {
    const std::string state = "store-damage-notice-snapshot";
    (void)platform::remove_tree(state);
    CHECK(platform::durable_make_directory(state).ok());
    write_roster(state);
    store::MemFs mem;
    const std::string dir = state + "/store";
    store::OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<store::Store> s;
    CHECK(store::Store::open(mem, dir, opts, s).is_ok());
    CHECK(s->transact([](store::Transaction& tx) { return tx.put("made", "gamma", bytes_of("snap")); }).is_ok());
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();
    store::Bytes log;
    CHECK(mem.read_whole(dir + "/log", log).is_ok());
    CHECK(log.empty());
    store::Bytes snapshot;
    CHECK(mem.read_whole(dir + "/snapshot", snapshot).is_ok());
    const std::uint64_t flip = store::Journal::kSnapshotHeaderBytes + 1;
    mem.corrupt_durable(dir + "/snapshot", flip, 0x5Au);
    store::Bytes damaged;
    CHECK(mem.read_whole(dir + "/snapshot", damaged).is_ok());

    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state;
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.async_jobs_manual_executor = true;
    cfg.driver_process_host_override = &host;
    cfg.store_fs_override = &mem;
    engine::UnifiedServerEngine eng(cfg);
    const platform::Status opened = eng.open();
    CHECK(!opened.ok());
    CHECK(opened.what.find("the snapshot is damaged") != std::string::npos);
    CHECK(opened.what.find("not the build") != std::string::npos);
    CHECK(opened.what.find("backup") != std::string::npos);
    CHECK(opened.what.find(dir) != std::string::npos);
    CHECK(!eng.is_open());
    store::Bytes still;
    CHECK(mem.read_whole(dir + "/snapshot", still).is_ok());
    CHECK(still == damaged);
    store::Bytes log_after;
    CHECK(mem.read_whole(dir + "/log", log_after).is_ok());
    CHECK(log_after == log);
    (void)platform::remove_tree(state);
}

}  // namespace

int main() {
    test_one_open_tab_is_told_once();
    test_damaged_snapshot_does_not_open();
    return check::finish("app_engine_store_damage_notice_test");
}
