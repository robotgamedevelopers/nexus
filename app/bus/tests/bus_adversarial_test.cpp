// Independent adversarial & worst-state verification suite for app/bus (A9):
// - Corrupt/truncated/oversized NXBUS record & wire decoding
// - Timer/schedule arithmetic overflow & boundary edge cases (until_of, next_due, parse_duration, parse_utc, parse_wake_schedule)
// - Delivery dedup, CAS retry bounds, subject/body UTF-8 & control-character validation
// - Board post/read/take limits, attachment traversal/size/count checks, and visibility enforcement
#include "bus.h"
#include "scheduler.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(expr)) {                                                                   \
            ++g_failed;                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
        }                                                                                \
    } while (0)

class AlwaysConflictStore final : public StoreBackend {
public:
    int commit_calls = 0;
    Status load(StoredState& out) override {
        out = StoredState{};
        return Status::Ok();
    }
    Status commit(std::uint64_t, const StoredState&) override {
        ++commit_calls;
        return Status::Refused("cas_conflict", "injected conflict", "retry");
    }
};

void test_codec_adversarial() {
    BusState st;
    // Empty input is valid empty state
    CHECK(decode_state("", st).ok);

    // Invalid headers & truncation
    CHECK(!decode_state("NXBUS\t1\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2", st).ok);
    CHECK(!decode_state("NXBUS\t2\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nEND", st).ok);
    CHECK(!decode_state("NXBUS\t2\nEND\nextra\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nUNKNOWN\nEND\n", st).ok);

    // Malformed string lengths, negative/overflowing counts, bad booleans/uints
    CHECK(!decode_state("NXBUS\t2\nSEEN\nS:99999999999999999999999:abc\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nSEEN\nS:-1:a\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nSEEN\nS:5:abc\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nSEEN\nS:1:ab\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nSEEN\nS:1\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nCONT\nU:\nU:1\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nCONT\nU:-1\nU:1\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nCONT\nU:18446744073709551616\nU:1\nEND\n", st).ok);
    CHECK(!decode_state("NXBUS\t2\nCONT\nU:12abc\nU:1\nEND\n", st).ok);

    // Oversized AI endpoint count (limit 1024)
    CHECK(!decode_state("NXBUS\t2\nAI\nU:1\nS:4:emma\nS:5:local\nB:0\nU:1025\nEND\n", st).ok);
    // Invalid boolean in AI
    CHECK(!decode_state("NXBUS\t2\nAI\nU:1\nS:4:emma\nS:5:local\nB:2\nU:0\nEND\n", st).ok);
    // Invalid Duty enum (> 2)
    CHECK(!decode_state("NXBUS\t2\nPRES\nS:4:emma\nU:3\nU:0\nU:0\nS:0:\nU:1\nEND\n", st).ok);

    // Build a populated state and verify byte-by-byte truncation & decode_meta isolation
    BusState populated;
    populated.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a9";
    populated.epoch = "0000000000000001";
    AiEndpoint ai;
    ai.ai_uid = 1;
    ai.name = "emma";
    ai.default_instance = "local";
    populated.ais.push_back(ai);

    BusMessage msg;
    msg.seq = 1;
    msg.id = "m-1";
    msg.from_ai = "emma";
    msg.to_ai = "emma";
    msg.subject = "hi";
    msg.body = "world";
    msg.stage = MessageStage::Queued;
    populated.messages.push_back(msg);

    ScheduledWake wk;
    wk.id = "w-1";
    wk.author_ai = "emma";
    wk.target_ai = "emma";
    wk.due_at_ms = 1'700'000'000'000ull;
    wk.subject = "ping";
    populated.wakes.push_back(wk);

    BoardNote bn;
    bn.id = "nb-1";
    bn.author_ai = "emma";
    bn.text = "hello board";
    bn.files.push_back(NoteAttachment{"a.txt", "cid-1", 10, "00"});
    populated.board.push_back(bn);

    const std::string enc_state = encode_state(populated);
    BusState decoded;
    CHECK(decode_state(enc_state, decoded).ok);
    CHECK(decoded.messages.size() == 1);
    CHECK(decoded.wakes.size() == 1);
    CHECK(decoded.board.size() == 1);

    // decode_meta MUST refuse MSG/WAKE/BOARD records (allow_items=false)
    BusState meta_only;
    CHECK(!decode_meta(enc_state, meta_only).ok);
    CHECK(decode_meta(encode_meta(populated), meta_only).ok);
    CHECK(meta_only.messages.empty() && meta_only.wakes.empty() && meta_only.board.empty());

    // Every strict prefix truncation of encoded state MUST fail cleanly (no UB/crash)
    for (std::size_t cut = 1; cut < enc_state.size(); ++cut) {
        BusState tmp;
        CHECK(!decode_state(std::string_view(enc_state.data(), cut), tmp).ok);
    }

    // Per-record encode/decode & truncation + trailing bytes
    const std::string enc_msg = encode_message(msg);
    BusMessage dec_msg;
    CHECK(decode_message(enc_msg, dec_msg).ok);
    CHECK(dec_msg.id == "m-1");
    CHECK(!decode_message(enc_msg + "X", dec_msg).ok);
    for (std::size_t cut = 0; cut < enc_msg.size(); ++cut) {
        CHECK(!decode_message(std::string_view(enc_msg.data(), cut), dec_msg).ok);
    }

    const std::string enc_wk = encode_wake(wk);
    ScheduledWake dec_wk;
    CHECK(decode_wake(enc_wk, dec_wk).ok);
    CHECK(dec_wk.id == "w-1");
    CHECK(!decode_wake(enc_wk + "X", dec_wk).ok);
    for (std::size_t cut = 0; cut < enc_wk.size(); ++cut) {
        CHECK(!decode_wake(std::string_view(enc_wk.data(), cut), dec_wk).ok);
    }

    const std::string enc_bn = encode_board_note(bn);
    BoardNote dec_bn;
    CHECK(decode_board_note(enc_bn, dec_bn).ok);
    CHECK(dec_bn.id == "nb-1" && dec_bn.files.size() == 1);
    CHECK(!decode_board_note(enc_bn + "X", dec_bn).ok);
    for (std::size_t cut = 0; cut < enc_bn.size(); ++cut) {
        CHECK(!decode_board_note(std::string_view(enc_bn.data(), cut), dec_bn).ok);
    }

    // Oversized attachment count in BOARD (> kMaxFilesPerNote = 20)
    const std::string bad_board =
        "NXBUS\t2\nBOARD\nS:4:nb-x\nS:4:emma\nS:0:\nU:1\nS:2:hi\nS:0:\nU:0\nU:21\nEND\n";
    CHECK(!decode_board_note(bad_board, dec_bn).ok);
}

void test_timer_and_schedule_overflow() {
    constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();

    // parse_duration edge cases & overflow
    CHECK(!parse_duration("").has_value());
    CHECK(!parse_duration("0s").has_value());
    CHECK(!parse_duration("0m").has_value());
    CHECK(!parse_duration("10").has_value());
    CHECK(!parse_duration("10x").has_value());
    CHECK(!parse_duration("-5m").has_value());
    CHECK(!parse_duration("999999999999999999999s").has_value());
    CHECK(!parse_duration("18446744073709551615d").has_value());
    CHECK(!parse_duration("200000000000d20000000000d").has_value());
    CHECK(parse_duration("1h30m").value_or(0) == 5'400'000ull);

    // parse_utc leap year & bounds
    CHECK(parse_utc("2024-02-29T00:00:00Z").has_value());
    CHECK(!parse_utc("2023-02-29T00:00:00Z").has_value());
    CHECK(!parse_utc("1969-12-31T23:59:59Z").has_value());
    CHECK(!parse_utc("2026-13-01T00:00:00Z").has_value());
    CHECK(!parse_utc("2026-01-32T00:00:00Z").has_value());
    CHECK(!parse_utc("2026-01-01T24:00:00Z").has_value());

    // until_of overflow & wrap-around protection
    CHECK(!until_of("", 1000).has_value());
    CHECK(!until_of("+0m", 1000).has_value());
    CHECK(!until_of("+169h", 1000).has_value());
    CHECK(until_of("+168h", 1000).has_value());
    // Near UINT64_MAX: MUST return nullopt instead of wrapping around!
    CHECK(!until_of("+1m", kMaxU64 - 1000).has_value());
    CHECK(!until_of("+1h", kMaxU64 - 1000).has_value());
    CHECK(!until_of("2026-12-20T00:00:00Z", kMaxU64 - 1000).has_value());

    // next_due saturation near UINT64_MAX (never wraps <= now_ms!)
    CHECK(next_due(1000, 0, 5000) == 1000);
    CHECK(next_due(5000, 1000, 1000) == 5000);
    CHECK(next_due(1000, 1000, 1000) == 2000);
    CHECK(next_due(1000, 300'000, kMaxU64 - 10) == kMaxU64);
    CHECK(next_due(kMaxU64 - 100, 300'000, kMaxU64 - 50) == kMaxU64);
    CHECK(next_due(0, 1, kMaxU64) == kMaxU64);

    // parse_wake_schedule overflow & validation
    WakeScheduleSpec spec;
    CHECK(!parse_wake_schedule("", "", "", "", 1000, spec).ok);
    CHECK(!parse_wake_schedule("2026-12-20T00:00:00Z", "10m", "", "", 1000, spec).ok);
    CHECK(!parse_wake_schedule("", "", "5m", "", 1000, spec).ok);  // every requires key
    CHECK(!parse_wake_schedule("", "", "4m", "k1", 1000, spec).ok);  // < 5m
    CHECK(!parse_wake_schedule("", "", "31d", "k1", 1000, spec).ok);  // > 30d
    CHECK(!parse_wake_schedule("", "31d", "", "", 1000, spec).ok);  // > 30d
    // Near UINT64_MAX: MUST refuse instead of wrapping around!
    CHECK(!parse_wake_schedule("", "10m", "", "", kMaxU64 - 1000, spec).ok);
    CHECK(!parse_wake_schedule("", "", "5m", "k1", kMaxU64 - 1000, spec).ok);
    CHECK(parse_wake_schedule("", "10m", "", "", 1'700'000'000'000ull, spec).ok);
    CHECK(spec.due_at_ms == 1'700'000'000'000ull + 600'000ull);
}

void test_bus_validation_dedup_and_cas_bounds() {
    MemoryStoreBackend store;
    ManualClock clock(1'700'000'000'000ull);
    NullWakeSink sink;
    BuiltinSecretScanner scanner;
    BusEngine eng(store, clock, scanner, sink);

    CHECK(eng.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a9").ok);
    CHECK(eng.add_ai("emma").ok);
    CHECK(eng.add_ai("rowan").ok);
    std::uint64_t sid_e = 0, sid_r = 0;
    CHECK(eng.open_session("emma", sid_e, "main").ok);
    CHECK(eng.open_session("rowan", sid_r, "main").ok);

    // Control chars (C0, NUL, DEL, C1 U+0085, U+2028) and invalid UTF-8 in subject MUST be refused
    auto send_subj = [&](std::string subj, std::string body = "ok") {
        SendRequest req;
        req.from_ai = "emma";
        req.to = "rowan";
        req.subject = std::move(subj);
        req.body = std::move(body);
        return eng.send(req).status;
    };
    CHECK(!send_subj("line1\nline2").ok);
    CHECK(!send_subj("tab\there").ok);
    CHECK(!send_subj(std::string("nul\0byte", 8)).ok);
    CHECK(!send_subj("del\x7f" "char").ok);
    CHECK(!send_subj("c1\xc2\x85" "nel").ok);
    CHECK(!send_subj("ls\xe2\x80\xa8" "sep").ok);
    CHECK(!send_subj("\xff\xfe").ok);
    CHECK(!send_subj("", "").ok);
    CHECK(!send_subj(std::string(kMaxSubjectBytes + 1, 'a'), "ok").ok);
    CHECK(send_subj("clean subject", "clean body").ok);

    // Bridge upstream_id dedup
    BridgeReceiveRequest br;
    br.stream_name = "nexus/rowan-main";
    br.upstream_id = "up-dedup-1";
    br.sender_name = "outside-peer";
    br.subject = "hello";
    br.body = "first";
    const auto r1 = eng.receive_bridge(br);
    CHECK(r1.status.ok);
    const auto r2 = eng.receive_bridge(br);
    CHECK(r2.status.ok);
    BusState snap;
    CHECK(eng.snapshot_checked(snap).ok);
    std::size_t dup_count = 0;
    for (const auto& m : snap.messages) {
        if (m.upstream_id == "up-dedup-1") ++dup_count;
    }
    CHECK(dup_count == 1);

    // CAS retry bound: AlwaysConflictStore must terminate with cas_exhausted in <= kMaxCasRetries
    AlwaysConflictStore bad_store;
    BusEngine bad_eng(bad_store, clock, scanner, sink);
    const Status cs = bad_eng.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a9");
    CHECK(!cs.ok && cs.code == "cas_exhausted");
    CHECK(bad_store.commit_calls == 16);
}

void test_board_adversarial() {
    MemoryStoreBackend store;
    ManualClock clock(1'700'000'000'000ull);
    NullWakeSink sink;
    BuiltinSecretScanner scanner;
    BusEngine eng(store, clock, scanner, sink);

    CHECK(eng.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a9").ok);
    CHECK(eng.add_ai("emma").ok);
    CHECK(eng.add_ai("rowan").ok);
    CHECK(eng.add_ai("stella").ok);

    // Empty, invalid UTF-8, >4000 chars refused
    CHECK(!eng.board_post(BoardPostRequest{"emma", "", "", {}}).status.ok);
    CHECK(!eng.board_post(BoardPostRequest{"emma", "", "\xff\xfe", {}}).status.ok);
    CHECK(!eng.board_post(BoardPostRequest{"emma", "", std::string(kMaxNoteChars + 1, 'x'), {}}).status.ok);

    // Attachment validation: path traversal, control chars, duplicate case-insensitive, >10MiB, >50MiB, >20 files
    for (const char* bad_name : {"", ".", "..", "../evil", "a/b", "a\\b", "bad\x01name"}) {
        BoardPostRequest req{"emma", "", "note", {NoteAttachment{bad_name, "c", 10, "00"}}};
        CHECK(!eng.board_post(req).status.ok);
    }
    {
        BoardPostRequest req{"emma", "", "dup",
                             {NoteAttachment{"File.txt", "c1", 10, "00"}, NoteAttachment{"file.txt", "c2", 10, "00"}}};
        CHECK(!eng.board_post(req).status.ok);
    }
    {
        BoardPostRequest req{"emma", "", "big", {NoteAttachment{"big.bin", "c1", kMaxFileBytes + 1, "00"}}};
        CHECK(!eng.board_post(req).status.ok);
    }
    {
        BoardPostRequest req{"emma", "", "toobig", {}};
        for (int i = 0; i < 6; ++i) {
            req.files.push_back(NoteAttachment{"f" + std::to_string(i) + ".bin", "c", kMaxFileBytes, "00"});
        }
        CHECK(!eng.board_post(req).status.ok);  // 60 MiB > 50 MiB
    }
    {
        BoardPostRequest req{"emma", "", "many", {}};
        for (int i = 0; i < 21; ++i) {
            req.files.push_back(NoteAttachment{"f" + std::to_string(i) + ".txt", "c", 1, "00"});
        }
        CHECK(!eng.board_post(req).status.ok);  // 21 > 20
    }

    // Targeted note visibility & double-take protection
    const auto priv = eng.board_post(BoardPostRequest{"emma", "rowan", "secret note", {}});
    CHECK(priv.status.ok);
    BoardNote out_bn;
    std::string fmt;
    CHECK(!eng.board_read("stella", priv.id, out_bn, fmt).ok);
    CHECK(!eng.board_take("stella", priv.id).status.ok);
    CHECK(eng.board_read("rowan", priv.id, out_bn, fmt).ok);
    const auto t1 = eng.board_take("rowan", priv.id);
    CHECK(t1.status.ok);
    const auto t2 = eng.board_take("emma", priv.id);
    CHECK(!t2.status.ok && t2.status.code == "already_taken" && t2.already_taken_by == "rowan");

    // 50 open board notes limit per author
    for (int i = 0; i < 50; ++i) {
        CHECK(eng.board_post(BoardPostRequest{"stella", "", "open " + std::to_string(i), {}}).status.ok);
    }
    const auto over = eng.board_post(BoardPostRequest{"stella", "", "51st note", {}});
    CHECK(!over.status.ok && over.status.code == "board_limit");
}

}  // namespace

int main() {
    test_codec_adversarial();
    test_timer_and_schedule_overflow();
    test_bus_validation_dedup_and_cas_bounds();
    test_board_adversarial();
    std::printf("app_bus_adversarial_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
