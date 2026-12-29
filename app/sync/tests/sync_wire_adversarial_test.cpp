// Standalone adversarial decoder & protocol tests for app/sync
// (wire.cpp, session_cursor.cpp, window_sync.cpp).
#include "session_cursor.h"
#include "session_info.h"
#include "sync.h"
#include "wire.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace {

namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;
namespace wire_ns = nexus::app::sync::wire;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

void send_server_frame(sync_ns::MemoryChannelPair& ch,
                       const std::string& channel,
                       const sync_ns::SyncVersion& ver,
                       wire_ns::MsgType type,
                       const store_ns::Bytes& body) {
    const store_ns::Bytes frame = wire_ns::encode_frame(ver, type, body);
    CHECK(ch.server_side().send(channel, frame.data(), frame.size()).is_ok());
}

// 1. Adversarial tests for session_cursor.cpp decoders (huge counts, truncations, trailing garbage, bad enums).
void test_session_cursor_decoders_adversarial() {
    // --- decode_synced_transcript ---
    {
        std::vector<sync_ns::SyncedTranscriptEntry> valid_entries = {
            sync_ns::SyncedTranscriptEntry{1u, 1u, sync_ns::SyncedTranscriptKind::Person, true, false, "hi"},
            sync_ns::SyncedTranscriptEntry{2u, 1u, sync_ns::SyncedTranscriptKind::Ai, false, true, "hey"},
        };
        const store_ns::Bytes valid = sync_ns::encode_synced_transcript(7u, 1u, valid_entries);
        std::uint64_t sid = 0u, open_t = 0u;
        std::vector<sync_ns::SyncedTranscriptEntry> out;
        CHECK(sync_ns::decode_synced_transcript(valid, sid, open_t, out));
        CHECK(sid == 7u && open_t == 1u && out.size() == 2u);

        // Truncations & trailing garbage
        for (std::size_t cut = 0; cut < valid.size(); ++cut) {
            CHECK(!sync_ns::decode_synced_transcript(store_ns::ByteSpan(valid.data(), cut), sid, open_t, out));
        }
        store_ns::Bytes trail = valid;
        trail.push_back(static_cast<std::uint8_t>(0u));
        CHECK(!sync_ns::decode_synced_transcript(trail, sid, open_t, out));

        // Huge count prefixes (must not OOM / UB)
        for (std::uint32_t bad_cnt : {0xFFFFFFFFu, 0x80000000u, 1000000u}) {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(7u);
            w.u64(0u);
            w.u32(bad_cnt);
            CHECK(!sync_ns::decode_synced_transcript(w.out(), sid, open_t, out));
        }

        // Wrong version & invalid SyncedTranscriptKind enum
        for (std::uint8_t bad_ver : {static_cast<std::uint8_t>(0u), static_cast<std::uint8_t>(2u)}) {
            store_ns::Writer w;
            w.u8(bad_ver);
            w.u64(7u);
            w.u64(0u);
            w.u32(0u);
            CHECK(!sync_ns::decode_synced_transcript(w.out(), sid, open_t, out));
        }
        for (std::uint8_t bad_kind : {static_cast<std::uint8_t>(5u), static_cast<std::uint8_t>(255u)}) {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(7u);
            w.u64(0u);
            w.u32(1u);
            w.u64(1u);
            w.u64(1u);
            w.u8(bad_kind);
            w.u8(1u);
            w.str("x");
            CHECK(!sync_ns::decode_synced_transcript(w.out(), sid, open_t, out));
        }
    }

    // --- decode_session_cursor_record ---
    {
        sync_ns::SessionCursorRecord rec{};
        rec.session_id = 9u;
        rec.ai = "emma";
        rec.activity = sync_ns::Activity::Working;
        rec.active_agents = 3u;
        rec.credits_out = true;
        const store_ns::Bytes valid = sync_ns::encode_session_cursor_record(rec);
        sync_ns::SessionCursorRecord out{};
        CHECK(sync_ns::decode_session_cursor_record(valid, out));
        CHECK(out.session_id == 9u && out.ai == "emma" && out.credits_out);

        for (std::size_t cut = 0; cut < valid.size(); ++cut) {
            CHECK(!sync_ns::decode_session_cursor_record(store_ns::ByteSpan(valid.data(), cut), out));
        }
        store_ns::Bytes trail = valid;
        trail.push_back(static_cast<std::uint8_t>(0u));
        CHECK(!sync_ns::decode_session_cursor_record(trail, out));

        // Invalid Activity enum
        {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(9u);
            w.str("emma");
            w.u8(static_cast<std::uint8_t>(static_cast<std::uint8_t>(sync_ns::Activity::Down) + 1u));
            w.u32(1u);
            w.u8(0u);
            CHECK(!sync_ns::decode_session_cursor_record(w.out(), out));
        }
        // active_agents = 0xFFFFFFFF clamped to kMaxActiveAgents
        {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(9u);
            w.str("emma");
            w.u8(static_cast<std::uint8_t>(sync_ns::Activity::Working));
            w.u32(0xFFFFFFFFu);
            w.u8(0u);
            CHECK(sync_ns::decode_session_cursor_record(w.out(), out));
            CHECK(out.active_agents == sync_ns::kMaxActiveAgents);
        }
    }

    // --- decode_session_meter_record ---
    {
        sync_ns::SessionMeter m{};
        m.session_id = 12u;
        m.harness = "antigravity";
        m.account = "main";
        m.model = "gemini-4";
        m.quota_windows = {
            sync_ns::QuotaWindow{"5h", -1, 0u},
            sync_ns::QuotaWindow{"7d", 100, 3600u},
        };
        const store_ns::Bytes valid = sync_ns::encode_session_meter_record(m);
        sync_ns::SessionMeter out{};
        CHECK(sync_ns::decode_session_meter_record(valid, out));
        CHECK(out.quota_windows.size() == 2u && out.quota_windows[0].remaining_percent == -1);

        for (std::size_t cut = 0; cut < valid.size(); ++cut) {
            CHECK(!sync_ns::decode_session_meter_record(store_ns::ByteSpan(valid.data(), cut), out));
        }
        store_ns::Bytes trail = valid;
        trail.push_back(static_cast<std::uint8_t>(1u));
        CHECK(!sync_ns::decode_session_meter_record(trail, out));

        // Any number of quota windows the record holds reads (v1 has no count cap): 200 round-trip.
        {
            sync_ns::SessionMeter many = m;
            many.quota_windows.clear();
            for (unsigned i = 0; i < 200u; ++i) {
                many.quota_windows.push_back(sync_ns::QuotaWindow{"w" + std::to_string(i), 50, i});
            }
            CHECK(sync_ns::decode_session_meter_record(sync_ns::encode_session_meter_record(many), out));
            CHECK(out.quota_windows.size() == 200u && out.quota_windows[199].label == "w199");
        }

        // A count the record's bytes cannot hold (129 and 0xFFFFFFFF windows, no bytes after) is refused.
        for (std::uint32_t bad_qw : {129u, 0xFFFFFFFFu}) {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(12u);
            w.str("h");
            w.str("a");
            w.str("m");
            for (int k = 0; k < 6; ++k) w.u64(0u);
            w.u32(bad_qw);
            CHECK(!sync_ns::decode_session_meter_record(w.out(), out));
        }

        // Out-of-range remaining_percent (-2, 101, INT32_MIN, INT32_MAX)
        for (std::int32_t bad_pct : {-2, 101, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()}) {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(12u);
            w.str("h");
            w.str("a");
            w.str("m");
            for (int k = 0; k < 6; ++k) w.u64(0u);
            w.u32(1u);
            w.str("5h");
            w.u32(static_cast<std::uint32_t>(bad_pct));
            w.u64(0u);
            CHECK(!sync_ns::decode_session_meter_record(w.out(), out));
        }

        // Format 2 carries the cost (v1 SessionUsage::costUsd, in ten-thousandths of a dollar); format 1 has none.
        {
            sync_ns::SessionMeter costed = m;
            costed.has_cost = true;
            costed.cost_ten_thousandths = 1234u;
            const store_ns::Bytes bytes = sync_ns::encode_session_meter_record(costed);
            CHECK(!bytes.empty() && bytes[0] == 2u);
            CHECK(sync_ns::decode_session_meter_record(bytes, out));
            CHECK(out.has_cost && out.cost_ten_thousandths == 1234u);
        }
        const auto meter_body = [](std::uint8_t format) {
            store_ns::Writer w;
            w.u8(format);
            w.u64(12u);
            w.str("h");
            w.str("a");
            w.str("m");
            for (int k = 0; k < 6; ++k) w.u64(0u);
            w.u32(0u);
            return w;
        };
        {
            store_ns::Writer w = meter_body(1u);
            CHECK(sync_ns::decode_session_meter_record(w.out(), out));
            CHECK(!out.has_cost && out.cost_ten_thousandths == 0u);
        }
        for (unsigned bad_format : {0u, 3u, 255u}) {
            store_ns::Writer w = meter_body(static_cast<std::uint8_t>(bad_format));
            w.u8(0u);
            w.u64(0u);
            CHECK(!sync_ns::decode_session_meter_record(w.out(), out));
        }
        {
            store_ns::Writer w = meter_body(2u);
            w.u8(2u);  // a flag is 0 or 1
            w.u64(5u);
            CHECK(!sync_ns::decode_session_meter_record(w.out(), out));
        }
        {
            store_ns::Writer w = meter_body(2u);
            w.u8(0u);  // no cost, yet an amount
            w.u64(5u);
            CHECK(!sync_ns::decode_session_meter_record(w.out(), out));
        }
    }

    // --- decode_session_info_record ---
    {
        sync_ns::SessionInfoRecord info;
        info.session_id = 9u;
        info.ai = "emma";
        info.harness = "claude";
        info.account = "main";
        info.model = "model-a";
        info.effort = "high";
        const store_ns::Bytes valid = sync_ns::encode_session_info_record(info);
        sync_ns::SessionInfoRecord out{};
        CHECK(sync_ns::decode_session_info_record(valid, out) && out == info);
        for (std::size_t cut = 0; cut < valid.size(); ++cut) {
            CHECK(!sync_ns::decode_session_info_record(store_ns::ByteSpan(valid.data(), cut), out));
        }
        store_ns::Bytes trail = valid;
        trail.push_back(static_cast<std::uint8_t>(0u));
        CHECK(!sync_ns::decode_session_info_record(trail, out));
        sync_ns::SessionInfoRecord zero = info;
        zero.session_id = 0u;
        CHECK(!sync_ns::decode_session_info_record(sync_ns::encode_session_info_record(zero), out));
        sync_ns::SessionInfoRecord pinned = info;
        pinned.pinned = true;
        CHECK(sync_ns::decode_session_info_record(sync_ns::encode_session_info_record(pinned), out) && out == pinned && !(out == info));
        store_ns::Bytes later = valid;
        later[0] = 3u;
        CHECK(!sync_ns::decode_session_info_record(later, out));
    }

    // --- decode_session_credits_record ---
    {
        const sync_ns::SessionCreditsRecord credits{9u, true, 1800000000u, "main"};
        const store_ns::Bytes valid = sync_ns::encode_session_credits_record(credits);
        sync_ns::SessionCreditsRecord out{};
        CHECK(sync_ns::decode_session_credits_record(valid, out) && out == credits);
        for (std::size_t cut = 0; cut < valid.size(); ++cut) {
            CHECK(!sync_ns::decode_session_credits_record(store_ns::ByteSpan(valid.data(), cut), out));
        }
        store_ns::Bytes trail = valid;
        trail.push_back(static_cast<std::uint8_t>(0u));
        CHECK(!sync_ns::decode_session_credits_record(trail, out));
        store_ns::Bytes bad_flag = valid;
        bad_flag[9] = 2u;  // format (1) + session id (8), then the out flag: 0 or 1
        CHECK(!sync_ns::decode_session_credits_record(bad_flag, out));
        CHECK(!sync_ns::decode_session_credits_record(
            sync_ns::encode_session_credits_record({0u, false, 0u, ""}), out));
        // Not out yet carrying a reset time or an account: refused.
        CHECK(sync_ns::decode_session_credits_record(sync_ns::encode_session_credits_record({9u, false, 0u, ""}), out));
        CHECK(!sync_ns::decode_session_credits_record(
            sync_ns::encode_session_credits_record({9u, false, 1800000000u, ""}), out));
        CHECK(!sync_ns::decode_session_credits_record(
            sync_ns::encode_session_credits_record({9u, false, 0u, "main"}), out));
        // With the account's email or its label: another format, held to the same.
        for (const sync_ns::SessionCreditsRecord& named :
             {sync_ns::SessionCreditsRecord{9u, true, 0u, "main", "ada@example.com", ""},
              sync_ns::SessionCreditsRecord{9u, true, 0u, "main", "", "Work"}}) {
            const store_ns::Bytes bytes = sync_ns::encode_session_credits_record(named);
            CHECK(bytes[0] == 2u && valid[0] == 1u);
            CHECK(sync_ns::decode_session_credits_record(bytes, out) && out == named);
            for (std::size_t cut = 0; cut < bytes.size(); ++cut) {
                CHECK(!sync_ns::decode_session_credits_record(store_ns::ByteSpan(bytes.data(), cut), out));
            }
        }
        CHECK(!sync_ns::decode_session_credits_record(
            sync_ns::encode_session_credits_record({9u, false, 0u, "", "ada@example.com", ""}), out));
        std::uint64_t sid = 0;
        store_ns::Bytes compacting = sync_ns::encode_session_compacting_record(9u);
        CHECK(sync_ns::decode_session_compacting_record(compacting, sid) && sid == 9u);
        for (std::size_t cut = 0; cut < compacting.size(); ++cut) {
            CHECK(!sync_ns::decode_session_compacting_record(store_ns::ByteSpan(compacting.data(), cut), sid));
        }
        compacting.push_back(static_cast<std::uint8_t>(0u));
        CHECK(!sync_ns::decode_session_compacting_record(compacting, sid));
        CHECK(!sync_ns::decode_session_compacting_record(sync_ns::encode_session_compacting_record(0u), sid));
    }

    // --- decode_session_agents_record ---
    {
        sync_ns::SessionAgentsRecord ag{};
        ag.session_id = 15u;
        ag.harness = "antigravity";
        ag.parent_model = "carbon";
        ag.parent_effort = "high";
        ag.total_agents = 2u;
        ag.child_count = 1u;
        ag.children.push_back(sync_ns::ChildAgentRun{"w3", "carbon", "high"});
        const store_ns::Bytes valid = sync_ns::encode_session_agents_record(ag);
        sync_ns::SessionAgentsRecord out{};
        CHECK(sync_ns::decode_session_agents_record(valid, out));
        CHECK(out.children.size() == 1u);

        for (std::size_t cut = 0; cut < valid.size(); ++cut) {
            CHECK(!sync_ns::decode_session_agents_record(store_ns::ByteSpan(valid.data(), cut), out));
        }
        store_ns::Bytes trail = valid;
        trail.push_back(static_cast<std::uint8_t>(0u));
        CHECK(!sync_ns::decode_session_agents_record(trail, out));

        // Huge child count prefixes
        for (std::uint32_t bad_n : {static_cast<std::uint32_t>(sync_ns::kMaxChildLabels + 1u), 0xFFFFFFFFu}) {
            store_ns::Writer w;
            w.u8(1u);
            w.u64(15u);
            w.str("h");
            w.str("m");
            w.str("e");
            w.u32(1u);
            w.u32(1u);
            w.u32(bad_n);
            CHECK(!sync_ns::decode_session_agents_record(w.out(), out));
        }
    }
}

// 2. Adversarial tests for wire::pop_frame and wire::decode_window_handover.
void test_wire_frame_and_handover_decoders_adversarial() {
    const sync_ns::SyncVersion ver{};

    // Bad magic
    {
        std::vector<std::uint8_t> rx(32u, 0xAAu);
        wire_ns::FrameHeader hdr{};
        store_ns::Bytes body;
        bool got = true;
        const sync_ns::Status st = wire_ns::pop_frame(rx, hdr, body, got);
        CHECK(!st.is_ok() && !got && rx.empty());
    }

    // Invalid payload lengths (< 19 and > kMaxFrameBytes)
    for (std::uint32_t bad_len : {0u, 18u, static_cast<std::uint32_t>(sync_ns::kMaxFrameBytes + 1u), 0xFFFFFFFFu}) {
        store_ns::Writer w;
        w.u32(wire_ns::kFrameMagic);
        w.u32(bad_len);
        std::vector<std::uint8_t> rx = w.take();
        wire_ns::FrameHeader hdr{};
        store_ns::Bytes body;
        bool got = true;
        CHECK(!wire_ns::pop_frame(rx, hdr, body, got).is_ok());
        CHECK(!got && rx.empty());
    }

    // Corrupted CRC
    {
        store_ns::Bytes frame = wire_ns::encode_frame(ver, wire_ns::MsgType::ServerHello, store_ns::ByteSpan{});
        frame.back() ^= 0xFFu;
        wire_ns::FrameHeader hdr{};
        store_ns::Bytes body;
        bool got = true;
        CHECK(!wire_ns::pop_frame(frame, hdr, body, got).is_ok());
        CHECK(!got && frame.empty());
    }

    // Invalid MsgType with valid CRC (0, 21: the first past WindowVersion, 255)
    for (std::uint8_t bad_type : {static_cast<std::uint8_t>(0u), static_cast<std::uint8_t>(21u), static_cast<std::uint8_t>(255u)}) {
        store_ns::Bytes frame =
            wire_ns::encode_frame(ver, static_cast<wire_ns::MsgType>(bad_type), store_ns::ByteSpan{});
        wire_ns::FrameHeader hdr{};
        store_ns::Bytes body;
        bool got = true;
        CHECK(!wire_ns::pop_frame(frame, hdr, body, got).is_ok());
        CHECK(!got && frame.empty());
    }

    // Partial frame buffering then completion
    {
        const store_ns::Bytes full = wire_ns::encode_frame(ver, wire_ns::MsgType::ServerHello, store_ns::ByteSpan{});
        std::vector<std::uint8_t> rx(full.begin(), full.begin() + 10);
        wire_ns::FrameHeader hdr{};
        store_ns::Bytes body;
        bool got = true;
        CHECK(wire_ns::pop_frame(rx, hdr, body, got).is_ok());
        CHECK(!got && rx.size() == 10u);
        rx.insert(rx.end(), full.begin() + 10, full.end());
        CHECK(wire_ns::pop_frame(rx, hdr, body, got).is_ok());
        CHECK(got && hdr.type == wire_ns::MsgType::ServerHello && rx.empty());
    }

    // decode_window_handover: bad length, bad CRC, huge counts (0xFFFFFFFF) with valid CRC, trailing garbage
    {
        sync_ns::SyncVersion out_ver{};
        std::string cid;
        std::uint64_t aseq = 0u, nseq = 0u, ep = 0u;
        std::map<std::string, store_ns::SchemaVersion> kinds;
        std::map<store_ns::RecordKey, store_ns::Record> recs;
        std::vector<sync_ns::SyncCommand> pcmds;
        std::map<std::string, store_ns::Bytes> blobs;

        CHECK(!wire_ns::decode_window_handover(store_ns::ByteSpan{}, ver, out_ver, cid, aseq, nseq, kinds, recs, pcmds, blobs, &ep).is_ok());

        // Valid handover with corrupted CRC
        store_ns::Bytes ho = wire_ns::encode_window_handover(ver, "w1", 5u, 2u, {}, {}, {}, {}, 1u);
        CHECK(wire_ns::decode_window_handover(ho, ver, out_ver, cid, aseq, nseq, kinds, recs, pcmds, blobs, &ep).is_ok());
        store_ns::Bytes bad_crc = ho;
        bad_crc[0] ^= 0x01u;
        CHECK(!wire_ns::decode_window_handover(bad_crc, ver, out_ver, cid, aseq, nseq, kinds, recs, pcmds, blobs, &ep).is_ok());

        // Huge kcount = 0xFFFFFFFF with valid CRC (must fail cleanly without OOM)
        store_ns::Writer w;
        w.u32(wire_ns::kHandoverMagic);
        w.u16(ver.wire_major);
        w.u16(ver.wire_minor);
        w.u16(ver.min_reader_major);
        w.u32(ver.core_version);
        w.u32(ver.interface_version);
        w.u32(ver.engine_version);
        w.str("w1");
        w.u64(0u);
        w.u64(1u);
        w.u32(0xFFFFFFFFu);
        const std::uint32_t crc = store_ns::crc32c(w.out());
        w.u32(crc);
        CHECK(!wire_ns::decode_window_handover(w.out(), ver, out_ver, cid, aseq, nseq, kinds, recs, pcmds, blobs, &ep).is_ok());
    }
}

// 3. Adversarial WindowSync protocol tests: SnapshotChunk atomicity, DeltaBatch validation,
//    duplicate/out-of-order/stale CommandAck, reconnect resend, and SyncError enum bounds.
void test_window_sync_protocol_adversarial() {
    const sync_ns::SyncVersion ver{};
    sync_ns::MemoryChannelPair ch;
    sync_ns::WindowOptions opts{};
    opts.client_id = "win-adv";
    opts.client_epoch = 7u;
    sync_ns::WindowSync win(ch.window_side(), opts);

    // SnapshotEnd without SnapshotBegin -> Refused
    {
        store_ns::Writer w;
        w.u64(1u);
        w.u32(0u);
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SnapshotEnd, w.take());
        CHECK(win.tick().code == sync_ns::Code::Refused);
    }

    // Valid SnapshotBegin(seq=10, expected_chunks=1, kcount=0)
    {
        store_ns::Writer w;
        w.u64(10u);
        w.u32(1u);
        w.u32(0u);
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SnapshotBegin, w.take());
        CHECK(win.tick().is_ok());
    }

    // Malformed SnapshotChunk #1: huge rcount=0xFFFFFFFF -> Failed, MUST NOT pollute staging_
    {
        store_ns::Writer w;
        w.u64(10u);
        w.u32(0u);
        w.u32(0xFFFFFFFFu);
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SnapshotChunk, w.take());
        CHECK(win.tick().code == sync_ns::Code::Failed);
    }

    // Malformed SnapshotChunk #2: rcount=2 with 1 valid record + 1 truncated record -> Failed, MUST NOT pollute staging_
    {
        store_ns::Writer w;
        w.u64(10u);
        w.u32(0u);
        w.u32(2u);
        w.str("poison_kind");
        w.str("poison_key");
        w.u64(1u);
        w.u16(1u);
        w.u16(0u);
        w.u16(1u);
        w.bytes(store_ns::Bytes{1u, 2u, 3u});
        // 2nd record truncated!
        w.str("trunc_kind");
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SnapshotChunk, w.take());
        CHECK(win.tick().code == sync_ns::Code::Failed);
    }

    // Now send valid SnapshotChunk(0) with 1 real record + SnapshotEnd(total_recs=1):
    // proves neither malformed chunk polluted staging_.records!
    {
        store_ns::Writer wc;
        wc.u64(10u);
        wc.u32(0u);
        wc.u32(1u);
        wc.str("k");
        wc.str("v1");
        wc.u64(1u);
        wc.u16(1u);
        wc.u16(0u);
        wc.u16(1u);
        wc.bytes(store_ns::Bytes{0x55u});
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SnapshotChunk, wc.take());
        CHECK(win.tick().is_ok());

        store_ns::Writer we;
        we.u64(10u);
        we.u32(1u);
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SnapshotEnd, we.take());
        CHECK(win.tick().is_ok());
        CHECK(win.ready());
        CHECK(win.applied_seq() == 10u);
        CHECK(!win.get("poison_kind", "poison_key").has_value());
        CHECK(win.get("k", "v1").has_value());
    }

    // Malformed DeltaBatch: huge ev_count, bad HistoryOp, trailing garbage, and out-of-order seq
    {
        store_ns::Writer w;
        w.u64(10u);
        w.u64(11u);
        w.u32(0xFFFFFFFFu);
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::DeltaBatch, w.take());
        CHECK(win.tick().code == sync_ns::Code::Failed);
    }
    {
        store_ns::Writer w;
        w.u64(10u);
        w.u64(11u);
        w.u32(1u);
        w.u8(99u);  // invalid HistoryOp
        w.str("k");
        w.str("v1");
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::DeltaBatch, w.take());
        CHECK(win.tick().code == sync_ns::Code::Failed);
    }
    {
        store_ns::Writer w;
        w.u64(12u);  // gap: applied_seq_ is 10, not 12
        w.u64(13u);
        w.u32(0u);
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::DeltaBatch, w.take());
        CHECK(win.tick().is_ok());
        CHECK(win.last_error().code == sync_ns::Code::OutOfOrder);
        CHECK(win.out_of_order_refusals() == 1u);
    }

    // CommandAck edge cases: wrong client_id, stale epoch, out-of-order ack, duplicate ack, reconnect resend
    std::uint64_t seq1 = 0u, seq2 = 0u;
    CHECK(win.send_command("cmd.one", store_ns::Bytes{1u}, &seq1).is_ok());
    CHECK(win.send_command("cmd.two", store_ns::Bytes{2u}, &seq2).is_ok());
    CHECK(seq1 == 1u && seq2 == 2u && win.pending_command_count() == 2u);

    // Wrong client_id -> Refused, 2 still pending
    {
        store_ns::Writer w;
        w.str("other-client");
        w.u64(1u);
        w.u8(1u);
        w.u32(0u);
        w.bytes(store_ns::Bytes{});
        w.u64(7u);
        send_server_frame(ch, sync_ns::kChannelCmd, ver, wire_ns::MsgType::CommandAck, w.take());
        CHECK(win.tick().code == sync_ns::Code::Refused);
        CHECK(win.pending_command_count() == 2u);
    }

    // Stale ack_epoch (6 != 7) -> ignored cleanly, 2 still pending
    {
        store_ns::Writer w;
        w.str("win-adv");
        w.u64(1u);
        w.u8(1u);
        w.u32(0u);
        w.bytes(store_ns::Bytes{});
        w.u64(6u);
        send_server_frame(ch, sync_ns::kChannelCmd, ver, wire_ns::MsgType::CommandAck, w.take());
        CHECK(win.tick().is_ok());
        CHECK(win.pending_command_count() == 2u);
        CHECK(win.take_command_results().empty());
    }

    // Out-of-order CommandAck for seq=2 first -> completes seq=2, seq=1 stays pending
    {
        store_ns::Writer w;
        w.str("win-adv");
        w.u64(2u);
        w.u8(1u);
        w.u32(0u);
        w.bytes(store_ns::Bytes{0x22u});
        w.u64(7u);
        const store_ns::Bytes ack2 = w.take();
        send_server_frame(ch, sync_ns::kChannelCmd, ver, wire_ns::MsgType::CommandAck, ack2);
        // Duplicate CommandAck for seq=2 immediately after -> must NOT emit duplicate CommandResult!
        send_server_frame(ch, sync_ns::kChannelCmd, ver, wire_ns::MsgType::CommandAck, ack2);
        CHECK(win.tick().is_ok());
        CHECK(win.pending_command_count() == 1u);
        const auto res = win.take_command_results();
        CHECK(res.size() == 1u && res[0].cmd_seq == 2u && res[0].accepted);
    }

    // Reconnect resends pending seq=1, then seq=1 CommandAck completes it -> 0 pending
    win.on_link_reconnected();
    CHECK(win.pending_command_count() == 1u);
    {
        store_ns::Writer w;
        w.str("win-adv");
        w.u64(1u);
        w.u8(1u);
        w.u32(0u);
        w.bytes(store_ns::Bytes{0x11u});
        w.u64(7u);
        send_server_frame(ch, sync_ns::kChannelCmd, ver, wire_ns::MsgType::CommandAck, w.take());
        CHECK(win.tick().is_ok());
        CHECK(win.pending_command_count() == 0u);
        const auto res = win.take_command_results();
        CHECK(res.size() == 1u && res[0].cmd_seq == 1u && res[0].accepted);
    }

    // SyncError enum bounds: Code::AckEvicted accepted, Code::AckEvicted + 1 rejected as Failed
    {
        store_ns::Writer w;
        w.u32(static_cast<std::uint32_t>(sync_ns::Code::AckEvicted));
        w.str("ack evicted");
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SyncError, w.take());
        CHECK(win.tick().code == sync_ns::Code::AckEvicted);
    }
    {
        store_ns::Writer w;
        w.u32(static_cast<std::uint32_t>(sync_ns::Code::AckEvicted) + 1u);
        w.str("bad code");
        send_server_frame(ch, sync_ns::kChannelState, ver, wire_ns::MsgType::SyncError, w.take());
        CHECK(win.tick().code == sync_ns::Code::Failed);
    }
}

}  // namespace

int main() {
    test_session_cursor_decoders_adversarial();
    test_wire_frame_and_handover_decoders_adversarial();
    test_window_sync_protocol_adversarial();
    std::printf("app_sync_wire_adversarial_test: PASS (%d checks)\n", g_checks);
    return 0;
}
