// v1 parity, PORTS row 55 (v1.0.59, aa0bcece4 inside #1209): every store entry keeps when it was stored (at_ms),
// stamped by the hub, so /merge can order sessions' entries by time; a store from before it still loads.
//
// Fixture: tests/fixtures/v1-parity/row-55 (README.md cites the v1 source lines). Driven homes on v2:
//   1. app/migration parse_v1_store_bytes: v2's reader of v1 stores must keep each entry's at_ms.
//   2. app/sync SessionTranscriptSequencer + kind "session_transcript" in the A2 store (app/store): v2's own stored
//      transcript entries must carry a stored-at stamp, read back increasing, and the record written before the
//      stamp existed must still decode.
// Expected on v2 at 2542e007f: cases marked [needs port] fail (no at_ms anywhere in v2's entry types); the load
// cases pass. Usage: row55_entry_time_test <fixture-dir>
#include "session_cursor.h"
#include "v1_parsers.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace mig = nexus::app::migration;
namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

int g_failed = 0;
int g_passed = 0;

#define EXPECT(cond, what)                                                                       \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, std::string(what).c_str()); \
            ok = false;                                                                          \
        }                                                                                        \
    } while (0)

// C++17 member detection: the test builds whether or not v2 has ported the field, and fails at run time where not.
template <class T, class = void>
struct has_at_ms : std::false_type {};
template <class T>
struct has_at_ms<T, std::void_t<decltype(std::declval<T&>().at_ms)>> : std::true_type {};

template <class T>
std::uint64_t at_ms_of(const T& e) {
    if constexpr (has_at_ms<T>::value) {
        return static_cast<std::uint64_t>(e.at_ms);
    } else {
        (void)e;
        return 0;
    }
}

struct Row {
    std::string name;
    std::uint8_t kind = 0;
    bool closed = true;
    std::string text;
    std::uint32_t account_email_end = 0;
    std::uint32_t detail_start = 0;
    bool answer = false;
    bool continues = false;
    bool peer = false;
    bool compaction = false;
    std::string bus_prompt;
    std::uint64_t at_ms_written = 0;
    std::uint64_t at_ms_read = 0;
    std::vector<std::uint8_t> frame;
};

std::vector<std::uint8_t> unhex(const std::string& h) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) out.push_back(static_cast<std::uint8_t>(std::stoul(h.substr(i, 2), nullptr, 16)));
    return out;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> f;
    std::string cur;
    for (char c : line) {
        if (c == '\t') {
            f.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    f.push_back(cur);
    return f;
}

bool load_rows(const std::string& dir, std::vector<Row>& rows) {
    std::ifstream in(dir + "/entries.tsv");
    if (!in) return false;
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const auto f = split_tabs(line);
        if (f.size() != 14) return false;
        Row r;
        r.name = f[0];
        r.kind = static_cast<std::uint8_t>(std::stoul(f[1]));
        r.closed = f[2] == "1";
        r.text = f[3];
        r.account_email_end = static_cast<std::uint32_t>(std::stoul(f[4]));
        r.detail_start = static_cast<std::uint32_t>(std::stoul(f[5]));
        r.answer = f[6] == "1";
        r.continues = f[7] == "1";
        r.peer = f[8] == "1";
        r.compaction = f[9] == "1";
        r.bus_prompt = f[10];
        r.at_ms_written = std::stoull(f[11]);
        r.at_ms_read = std::stoull(f[12]);
        r.frame = unhex(f[13]);
        rows.push_back(std::move(r));
    }
    return !rows.empty();
}

void le32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void le64(std::vector<std::uint8_t>& o, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void str(std::vector<std::uint8_t>& o, const std::string& s) {
    le32(o, static_cast<std::uint32_t>(s.size()));
    o.insert(o.end(), s.begin(), s.end());
}

// A v1 store log (no snapshot): record 1 makes session 1 (SetInfo, via v2's own v1 encoder), record 2 appends the
// fixture's entry frames exactly as v1 wrote them. Record 2's format and reader bytes are taken from record 1, so
// the test does not restate v2's constants.
std::vector<std::uint8_t> v1_log_with(const std::vector<Row>& rows) {
    mig::V1Change make;
    make.kind = mig::V1Change::Kind::SetInfo;
    make.info.ai_name = "wren";
    make.info.harness = "claude";
    const std::vector<std::uint8_t> rec1 = mig::encode_v1_record_payload(1, {make}, "fixture:make", 1);
    std::vector<std::uint8_t> rec2;
    rec2.push_back(rec1.at(0));
    rec2.push_back(rec1.at(1));
    le64(rec2, 1);
    le32(rec2, static_cast<std::uint32_t>(rows.size()));
    for (const Row& r : rows) {
        rec2.push_back(1u);  // Change::Kind::Append
        le32(rec2, static_cast<std::uint32_t>(r.frame.size()));
        rec2.insert(rec2.end(), r.frame.begin(), r.frame.end());
    }
    str(rec2, "fixture:append");
    le64(rec2, 1);
    std::vector<std::uint8_t> log = mig::encode_v1_log_record(1, rec1);
    const std::vector<std::uint8_t> l2 = mig::encode_v1_log_record(2, rec2);
    log.insert(log.end(), l2.begin(), l2.end());
    return log;
}

bool parse_session(const std::vector<Row>& rows, mig::V1StoreState& st, std::string& why) {
    const mig::Status s = mig::parse_v1_store_bytes({}, false, v1_log_with(rows), true, st);
    if (!s.ok()) {
        why = s.message;
        return false;
    }
    if (st.sessions.count(1) == 0) {
        why = "session 1 missing";
        return false;
    }
    return true;
}

void run(const char* name, bool (*fn)(const std::string&), const std::string& dir) {
    std::fprintf(stderr, "[ RUN  ] %s\n", name);
    if (fn(dir)) {
        ++g_passed;
        std::fprintf(stderr, "[ PASS ] %s\n", name);
    } else {
        ++g_failed;
        std::fprintf(stderr, "[ FAIL ] %s\n", name);
    }
}

// 1. A v1 store from 1.0.59 on (frames with the at_ms tail) and from before it both load, every field but the
//    time read as v1 reads it. Passes on v2 today: the reader drops the tail without refusing.
bool v1_store_with_and_without_time_loads(const std::string& dir) {
    bool ok = true;
    std::vector<Row> rows;
    if (!load_rows(dir, rows)) {
        std::fprintf(stderr, "  FAIL: fixture %s/entries.tsv unreadable\n", dir.c_str());
        return false;
    }
    mig::V1StoreState st;
    std::string why;
    if (!parse_session(rows, st, why)) {
        std::fprintf(stderr, "  FAIL: v1 store did not load: %s\n", why.c_str());
        return false;
    }
    const auto& t = st.sessions.at(1).transcript;
    EXPECT(t.size() == rows.size(), "entry count " + std::to_string(t.size()) + " != " + std::to_string(rows.size()));
    for (std::size_t i = 0; i < t.size() && i < rows.size(); ++i) {
        const Row& r = rows[i];
        const mig::V1Entry& e = t[i];
        const std::string at = r.name + ": ";
        EXPECT(e.kind == r.kind, at + "kind");
        EXPECT(e.closed == r.closed, at + "closed");
        EXPECT(e.text == r.text, at + "text");
        EXPECT(e.account_email_end == r.account_email_end, at + "account_email_end");
        EXPECT(e.detail_start == r.detail_start, at + "detail_start");
        EXPECT(e.answer == r.answer, at + "answer");
        EXPECT(e.continues == r.continues, at + "continues");
        EXPECT(e.peer == r.peer, at + "peer");
        EXPECT(e.compaction == r.compaction, at + "compaction");
        EXPECT(e.bus_prompt == r.bus_prompt, at + "bus_prompt");
    }
    return ok;
}

// 2. [needs port] Each v1 entry's time is read back exactly (0 for an entry from before 1.0.59 and for a kind that
//    carries none).
bool v1_store_keeps_each_entry_time(const std::string& dir) {
    bool ok = true;
    if (!has_at_ms<mig::V1Entry>::value) {
        std::fprintf(stderr, "  FAIL: app/migration V1Entry has no at_ms: v1 entry times are dropped on load\n");
        return false;
    }
    std::vector<Row> rows;
    if (!load_rows(dir, rows)) return false;
    mig::V1StoreState st;
    std::string why;
    if (!parse_session(rows, st, why)) {
        std::fprintf(stderr, "  FAIL: v1 store did not load: %s\n", why.c_str());
        return false;
    }
    const auto& t = st.sessions.at(1).transcript;
    for (std::size_t i = 0; i < t.size() && i < rows.size(); ++i) {
        EXPECT(at_ms_of(t[i]) == rows[i].at_ms_read,
               rows[i].name + ": at_ms " + std::to_string(at_ms_of(t[i])) + " != " + std::to_string(rows[i].at_ms_read));
    }
    const auto snapshot = mig::encode_v1_snapshot_file(2, mig::encode_v1_snapshot_payload(st));
    mig::V1StoreState reopened;
    EXPECT(mig::parse_v1_store_bytes(snapshot, true, {}, false, reopened).ok(), "reopen migrated snapshot");
    EXPECT(reopened.sessions.count(1) != 0 && reopened.sessions.at(1).transcript == t,
           "snapshot preserves each entry and its timestamp");
    return ok;
}

// 3. [needs port] The done check on the v1 side: two entries written in order read back with increasing at_ms.
bool v1_two_entries_read_back_increasing(const std::string& dir) {
    bool ok = true;
    if (!has_at_ms<mig::V1Entry>::value) {
        std::fprintf(stderr, "  FAIL: app/migration V1Entry has no at_ms: /merge cannot order migrated entries\n");
        return false;
    }
    std::vector<Row> all;
    if (!load_rows(dir, all)) return false;
    std::vector<Row> two(all.begin(), all.begin() + 2);  // person_timed, ai_timed
    mig::V1StoreState st;
    std::string why;
    if (!parse_session(two, st, why)) return false;
    const auto& t = st.sessions.at(1).transcript;
    EXPECT(t.size() == 2, "two entries");
    if (t.size() == 2) {
        EXPECT(at_ms_of(t[0]) != 0 && at_ms_of(t[1]) != 0, "both stamped");
        EXPECT(at_ms_of(t[0]) < at_ms_of(t[1]), "increasing at_ms");
    }
    return ok;
}

// 4. [needs port] v2's own store: two transcript entries written through the A2 store read back stamped, in
//    increasing (non-decreasing) order, from the persisted record, not only from memory.
bool v2_store_two_entries_stamped_increasing(const std::string&) {
    bool ok = true;
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "row55", store_ns::OpenOptions{}, store).is_ok()) {
        std::fprintf(stderr, "  FAIL: store did not open\n");
        return false;
    }
    sync_ns::SessionTranscriptSequencer seq(*store);
    EXPECT(seq.append_streaming_ai(7, 100, "first sealed reply").is_ok(), "append");
    const auto first = seq.entries_for(7);
    EXPECT(seq.append_streaming_ai(7, 100, " continued").is_ok(), "continue growing text");
    EXPECT(seq.seal_growing_text_before_command(7, "/usage: 12k tokens").is_ok(), "seal");
    const auto rec = store->get(sync_ns::kKindSessionTranscript, "7");
    if (!rec) {
        std::fprintf(stderr, "  FAIL: no session_transcript/7 record\n");
        return false;
    }
    std::uint64_t sid = 0;
    std::uint64_t open_turn = 0;
    std::vector<sync_ns::SyncedTranscriptEntry> entries;
    EXPECT(sync_ns::decode_synced_transcript(store_ns::ByteSpan(rec->value.data(), rec->value.size()), sid, open_turn,
                                             entries),
           "decode persisted record");
    EXPECT(entries.size() == 2, "two entries persisted");
    if (!has_at_ms<sync_ns::SyncedTranscriptEntry>::value) {
        std::fprintf(stderr, "  FAIL: app/sync SyncedTranscriptEntry has no at_ms: v2 store entries keep no time\n");
        return false;
    }
    if (entries.size() == 2) {
        EXPECT(first.size() == 1 && at_ms_of(first.front()) == at_ms_of(entries[0]),
               "growth and sealing preserve the original stamp");
        EXPECT(at_ms_of(entries[0]) != 0 && at_ms_of(entries[1]) != 0, "both stamped when stored");
        EXPECT(at_ms_of(entries[0]) <= at_ms_of(entries[1]), "stored order is time order");
    }
    auto truncated = rec->value;
    if (!truncated.empty()) truncated.pop_back();
    EXPECT(!sync_ns::decode_synced_transcript(store_ns::ByteSpan(truncated.data(), truncated.size()), sid, open_turn,
                                              entries),
           "a partial timestamp is refused");
    return ok;
}

// 5. A session_transcript record written before the stamp (v2 at 2542e007f) still decodes, its entries' time 0.
//    Passes today; it guards the port against breaking older records.
bool v2_record_from_before_time_still_loads(const std::string& dir) {
    bool ok = true;
    std::ifstream in(dir + "/synced-transcript-pre-at-ms.hex");
    std::string hex;
    if (!in || !std::getline(in, hex)) {
        std::fprintf(stderr, "  FAIL: fixture synced-transcript-pre-at-ms.hex unreadable\n");
        return false;
    }
    const std::vector<std::uint8_t> bytes = unhex(hex);
    std::uint64_t sid = 0;
    std::uint64_t open_turn = 0;
    std::vector<sync_ns::SyncedTranscriptEntry> entries;
    EXPECT(sync_ns::decode_synced_transcript(store_ns::ByteSpan(bytes.data(), bytes.size()), sid, open_turn, entries),
           "older record decodes");
    EXPECT(sid == 7 && open_turn == 0, "session 7, no open turn");
    EXPECT(entries.size() == 2, "two entries");
    if (entries.size() == 2) {
        EXPECT(entries[0].text == "first sealed reply" && entries[0].kind == sync_ns::SyncedTranscriptKind::Ai,
               "entry 1");
        EXPECT(entries[1].text == "/usage: 12k tokens" &&
                   entries[1].kind == sync_ns::SyncedTranscriptKind::CommandNotice,
               "entry 2");
        EXPECT(at_ms_of(entries[0]) == 0 && at_ms_of(entries[1]) == 0, "an entry from before reads time 0");
    }
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <fixture-dir>\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    run("v1_store_with_and_without_time_loads", v1_store_with_and_without_time_loads, dir);
    run("v1_store_keeps_each_entry_time [needs port]", v1_store_keeps_each_entry_time, dir);
    run("v1_two_entries_read_back_increasing [needs port]", v1_two_entries_read_back_increasing, dir);
    run("v2_store_two_entries_stamped_increasing [needs port]", v2_store_two_entries_stamped_increasing, dir);
    run("v2_record_from_before_time_still_loads", v2_record_from_before_time_still_loads, dir);
    std::fprintf(stderr, "row 55: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
