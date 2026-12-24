// Tests of core/interface (nexus core, layer 6):
//   unit       in-memory only (no sockets, no processes): manifest checks & roundtrip, all 11 schema message types,
//              truncation/corruption/NaN/UTF-8 refusals, rescue-chord rules
//   functional real platform::local_pair + send_handle/recv_handle (zero sleep): hello handshake, version refusal
//              messages, pre-hello & duplicate-hello refusals, rescue-chord send & receive guards, frame framing bounds
//              (zero/oversize/corrupt/truncated), full-duplex threads, handover, channels, processes + lent handles,
//              frame_tick, surface handle passing, heartbeats, and input events
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <iterator>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "check.h"
#include "interface/interface.h"
#include "interface_minor0_bytes.h"

using namespace nexus::core;
using namespace nexus::core::interface;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

void write_u32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

std::string drain(const platform::Handle& h, std::size_t want) {
    std::string out;
    char buf[64];
    while (out.size() < want) {
        std::size_t got = 0;
        if (!platform::read_some(h, buf, std::min(sizeof buf, want - out.size()), got).ok() || got == 0) break;
        out.append(buf, got);
    }
    return out;
}

struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool ready = false;
    void open() {
        {
            std::lock_guard<std::mutex> lock(m);
            ready = true;
        }
        cv.notify_all();
    }
    void wait() {
        std::unique_lock<std::mutex> lock(m);
        cv.wait(lock, [&] { return ready; });
    }
};

void unit_manifest() {
    phase("unit_manifest");
    Manifest good{1, 0, 0, schema_build(), 1, 3};
    CHECK_OK(check_manifest(good, 1, 0));
    Manifest forward_compat{1, 0, 2, schema_build(), 1, 2};
    CHECK_OK(check_manifest(forward_compat, 1, 0));

    Manifest bad_zero{0, 0, 0, 0, 0, 0};
    CHECK_REFUSED(check_manifest(bad_zero, 1, 0), platform::Code::invalid);

    Manifest bad_major{2, 0, 0, 0, 0, 0};
    platform::Status sm = check_manifest(bad_major, 1, 0);
    CHECK_REFUSED(sm, platform::Code::invalid);
    CHECK(sm.what.find("2.0") != std::string::npos);
    CHECK(sm.what.find("1.0") != std::string::npos);

    Manifest newer_minor{1, 1, 1, 0, 0, 0};
    platform::Status sn = check_manifest(newer_minor, 1, 0);
    CHECK_REFUSED(sn, platform::Code::invalid);
    CHECK(sn.what.find("1.1") != std::string::npos);
    CHECK(sn.what.find("1.0") != std::string::npos);
    CHECK(sn.what.find("upgrade core") != std::string::npos);

    Manifest inverted{1, 2, 1, 0, 0, 0};
    CHECK_REFUSED(check_manifest(inverted, 1, 5), platform::Code::invalid);

    Manifest inverted_epoch{1, 0, 0, 0, 4, 3};
    CHECK_REFUSED(check_manifest(inverted_epoch, 1, 0), platform::Code::invalid);
    CHECK_OK(check_rollback_compat({1, 0, 0, schema_build(), 2, 3}, {1, 0, 0, schema_build(), 1, 3}));
    CHECK_REFUSED(check_rollback_compat({1, 0, 0, schema_build(), 1, 4}, {1, 0, 0, schema_build(), 1, 3}),
                  platform::Code::invalid);
    CHECK_REFUSED(check_rollback_compat({1, 0, 0, schema_build(), 4, 4}, {1, 0, 0, schema_build(), 1, 3}),
                  platform::Code::invalid);
    CHECK_REFUSED(check_rollback_compat({1, 0, 0, schema_build(), 1, 1}, {1, 0, 0, schema_build(), 2, 3}),
                  platform::Code::invalid);

    std::vector<std::uint8_t> bytes;
    CHECK_OK(encode_manifest(good, bytes));
    Manifest out;
    CHECK_OK(decode_manifest(bytes.data(), bytes.size(), out));
    CHECK(out.major == 1 && out.min_minor == 0 && out.minor == 0 && out.schema_build == schema_build());
    CHECK(out.min_readable_state_epoch == 1 && out.current_state_epoch == 3);

    CHECK_REFUSED(decode_manifest(bytes.data(), bytes.size() / 2, out), platform::Code::invalid);
    CHECK_REFUSED(decode_manifest(nullptr, 0, out), platform::Code::invalid);

    // core.md H9: raising core's interface minor version must remain compatible with already-installed apps.
    const Hello app_1_0{Side::server, 1, 0, 0, schema_build(), 1, 1};
    CHECK_OK(check_hello_reply(app_1_0, HelloReply{true, 1, 0, "ok"}, 1));
    CHECK_OK(check_hello_reply(app_1_0, HelloReply{true, 1, 1, "ok"}, 1));
    CHECK_OK(check_hello_reply(app_1_0, HelloReply{true, 1, 5, "ok"}, 1));

    const Hello app_req_2{Side::window, 1, 2, 3, schema_build(), 1, 1};
    CHECK_OK(check_hello_reply(app_req_2, HelloReply{true, 1, 2, "ok"}, 1));
    CHECK_OK(check_hello_reply(app_req_2, HelloReply{true, 1, 4, "ok"}, 1));
    // Core older than the app's min_minor is still refused even if accepted=true.
    CHECK_REFUSED(check_hello_reply(app_req_2, HelloReply{true, 1, 1, "ok"}, 1), platform::Code::invalid);
    // Major mismatch, zero major, or accepted=false are refused.
    CHECK_REFUSED(check_hello_reply(app_1_0, HelloReply{true, 2, 0, "ok"}, 1), platform::Code::invalid);
    CHECK_REFUSED(check_hello_reply(app_1_0, HelloReply{true, 0, 0, "ok"}, 1), platform::Code::invalid);
    CHECK_REFUSED(check_hello_reply(app_1_0, HelloReply{false, 1, 1, "nope"}, 1), platform::Code::invalid);
}

void unit_codec_roundtrip() {
    phase("unit_codec_roundtrip");
    auto roundtrip = [](const Message& in, Message& out) {
        std::vector<std::uint8_t> bytes;
        CHECK_OK(encode_message(in, kMaxFrameBytes, bytes));
        CHECK_OK(decode_message(bytes.data(), bytes.size(), out));
        CHECK(out.kind == in.kind);
    };

    Message m, o;
    m.kind = MessageKind::hello;
    m.hello = {Side::window, 1, 0, 2, schema_build(), 4, 5};
    roundtrip(m, o);
    CHECK(o.hello.side == Side::window && o.hello.minor == 2 && o.hello.min_readable_state_epoch == 4 && o.hello.current_state_epoch == 5);

    m = Message{};
    m.kind = MessageKind::hello_reply;
    m.hello_reply = {true, 1, 0, "ok"};
    roundtrip(m, o);
    CHECK(o.hello_reply.accepted && o.hello_reply.major == 1 && o.hello_reply.reason == "ok");

    m = Message{};
    m.kind = MessageKind::ready;
    m.ready = {Side::server, "store open"};
    roundtrip(m, o);
    CHECK(o.ready.side == Side::server && o.ready.detail == "store open");

    m = Message{};
    m.kind = MessageKind::heartbeat;
    m.heartbeat = {Side::window, 999};
    roundtrip(m, o);
    CHECK(o.heartbeat.side == Side::window && o.heartbeat.round == 999);

    m = Message{};
    m.kind = MessageKind::handover;
    m.handover = {Side::server, 7, {0x00, 0xFF, 'a', 'b', 0x7F}};
    roundtrip(m, o);
    CHECK(o.handover.generation == 7 && o.handover.payload == m.handover.payload);

    m = Message{};
    m.kind = MessageKind::channel;
    m.channel = {ChannelOp::data, 42, "sync", "done", {0x01, 0x00, 0xFE}};
    roundtrip(m, o);
    CHECK(o.channel.op == ChannelOp::data && o.channel.id == 42 && o.channel.name == "sync" &&
          o.channel.payload == m.channel.payload && o.channel.reason == "done");

    m = Message{};
    m.kind = MessageKind::process_request;
    m.process_request = {ProcessOp::spawn, 88, "/usr/bin/claude", "/tmp/work", {"claude", "--chat"}, {"HOME=/tmp"}, true, 5};
    roundtrip(m, o);
    CHECK(o.process_request.op == ProcessOp::spawn && o.process_request.process_id == 88 &&
          o.process_request.executable == "/usr/bin/claude" && o.process_request.args.size() == 2 &&
          o.process_request.env == std::vector<std::string>({"HOME=/tmp"}) && o.process_request.held &&
          o.process_request.descriptor_slot == 5);

    m = Message{};
    m.kind = MessageKind::process_notice;
    m.process_notice = {ProcessNoticeOp::exited, 88, 12345, true, 9, 0, "signal"};
    roundtrip(m, o);
    CHECK(o.process_notice.op == ProcessNoticeOp::exited && o.process_notice.os_pid == 12345 &&
          o.process_notice.signaled && o.process_notice.exit_code == 9 && o.process_notice.error == "signal");

    m = Message{};
    m.kind = MessageKind::frame_tick;
    m.frame_tick = {321, 2560, 1440, 1280.0f, 720.0f, 2.0f};
    roundtrip(m, o);
    CHECK(o.frame_tick.frame_number == 321 && o.frame_tick.width_px == 2560 && o.frame_tick.scale == 2.0f);

    m = Message{};
    m.kind = MessageKind::surface;
    m.surface = {321, 2560, 1440, 2.0f, SurfaceKind::iosurface, 10240, 0x42475241};
    roundtrip(m, o);
    CHECK(o.surface.kind == SurfaceKind::iosurface && o.surface.stride == 10240 && o.surface.format == 0x42475241);

    m = Message{};
    m.kind = MessageKind::input;
    m.input = {InputKind::scroll, mod::shift, 10, 20, false, true, "hi", 1.5f, 2.5f, -3.0f, 4.0f, 1, 2, true, 100, 200, 1.5f};
    roundtrip(m, o);
    CHECK(o.input.kind == InputKind::scroll && o.input.text == "hi" && o.input.dx == -3.0f && o.input.focused);
}

void unit_codec_refusals_and_rescue() {
    phase("unit_codec_refusals_and_rescue");
    std::vector<std::uint8_t> out;
    Message bad_utf8;
    bad_utf8.kind = MessageKind::channel;
    bad_utf8.channel.name = "\xFF\xFE";
    CHECK_REFUSED(encode_message(bad_utf8, kMaxFrameBytes, out), platform::Code::invalid);

    Message bad_nan;
    bad_nan.kind = MessageKind::frame_tick;
    bad_nan.frame_tick.scale = std::numeric_limits<float>::quiet_NaN();
    CHECK_REFUSED(encode_message(bad_nan, kMaxFrameBytes, out), platform::Code::invalid);

    Message big;
    big.kind = MessageKind::handover;
    big.handover.payload.assign(1024, 0x5A);
    CHECK_REFUSED(encode_message(big, 128, out), platform::Code::too_long);

    Message decoded;
    CHECK_REFUSED(decode_message(nullptr, 0, decoded), platform::Code::invalid);
    const char garbage[] = "{\"json\":true}";
    CHECK_REFUSED(decode_message(garbage, sizeof garbage - 1, decoded), platform::Code::invalid);

    RescueChord r{};
    CHECK(valid_rescue_chord(r));
    CHECK(!valid_rescue_chord(RescueChord{mod::control, 0, 0}));

    Input press;
    press.kind = InputKind::key_down;
    press.modifiers = r.modifiers | mod::caps_lock;
    press.key_code = r.key_code;
    CHECK(is_rescue_chord(press, r));

    Input release = press;
    release.kind = InputKind::key_up;
    release.key_code = 0;
    release.key_sym = r.key_sym;
    CHECK(is_rescue_chord(release, r));

    Input text_ev = press;
    text_ev.kind = InputKind::text;
    CHECK(!is_rescue_chord(text_ev, r));

    Input other = press;
    other.modifiers = mod::control;
    CHECK(!is_rescue_chord(other, r));

    // Invalid blank rescue chord blocks all keys rather than disabling guard.
    CHECK(is_rescue_chord(other, RescueChord{0, 0, 0}));
}

void func_handshake_and_version_refusals() {
    phase("func_handshake_and_version_refusals");
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello h{Side::server, 1, 0, 2, schema_build(), 1, 2};
        HelloReply rep;
        platform::Status ts; std::thread t([&] { ts = app.client_handshake(a, h, &rep); });
        Hello accepted;
        CHECK_OK(core.accept_hello(c, accepted));
        t.join();
        CHECK_OK(ts);
        CHECK(rep.accepted && core.phase() == Phase::accepted && app.phase() == Phase::accepted);
        CHECK(accepted.side == Side::server && accepted.minor == 2 && core.hello_count() == 1);
    }
    // Mismatched major refused, naming both versions and fix.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello bad{Side::window, 2, 0, 0, schema_build(), 0, 0};
        platform::Status app_s;
        std::thread t([&] { app_s = app.client_handshake(a, bad); });
        Hello out;
        platform::Status core_s = core.accept_hello(c, out);
        t.join();
        CHECK_REFUSED(core_s, platform::Code::invalid);
        CHECK_REFUSED(app_s, platform::Code::invalid);
        CHECK(core_s.what.find("2.0") != std::string::npos && core_s.what.find("1.1") != std::string::npos);
        CHECK(app_s.what.find("2.0") != std::string::npos && core.phase() == Phase::refused && app.phase() == Phase::refused);
    }
    // Newer min_minor refused, naming both versions and upgrade fix.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello newer{Side::server, 1, 2, 2, schema_build(), 0, 0};
        platform::Status app_s;
        std::thread t([&] { app_s = app.client_handshake(a, newer); });
        Hello out;
        platform::Status core_s = core.accept_hello(c, out);
        t.join();
        CHECK_REFUSED(core_s, platform::Code::invalid);
        CHECK_REFUSED(app_s, platform::Code::invalid);
        CHECK(app_s.what.find("1.2") != std::string::npos && app_s.what.find("1.1") != std::string::npos);
        CHECK(app_s.what.find("upgrade core") != std::string::npos);
    }
}

void func_pre_hello_dup_hello_and_rescue_guard() {
    phase("func_pre_hello_dup_hello_and_rescue_guard");
    // Pre-hello message refused.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Message m;
        m.kind = MessageKind::ready;
        m.ready = {Side::window, "early"};
        // App session itself refuses sending before hello.
        CHECK_REFUSED(app.send(a, m), platform::Code::invalid);
        // Raw wire pre-hello message is refused by Core.
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(m, kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(a, hdr, 8));
        CHECK_OK(platform::write_all(a, body.data(), body.size()));
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::invalid);
        CHECK(core.phase() == Phase::refused && core.delivered_count() == 0);
    }
    // Pre-hello channel message refused on raw wire.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core);
        Message m;
        m.kind = MessageKind::channel;
        m.channel = {ChannelOp::open, 1, "early_ch", {}, {}};
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(m, kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(a, hdr, 8));
        CHECK_OK(platform::write_all(a, body.data(), body.size()));
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::invalid);
        CHECK(core.phase() == Phase::refused && core.delivered_count() == 0);
    }
    // Duplicate hello refused; rescue chord blocked on send AND stripped on recv.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello h{Side::window, 1, 0, 0, schema_build(), 0, 0};
        platform::Status ts; std::thread t([&] { ts = app.client_handshake(a, h); });
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        t.join();
        CHECK_OK(ts);

        // Rescue chord blocked on Core send without poisoning session.
        Message rescue;
        rescue.kind = MessageKind::input;
        rescue.input.kind = InputKind::key_down;
        rescue.input.modifiers = RescueChord{}.modifiers | mod::caps_lock;
        rescue.input.key_code = RescueChord{}.key_code;
        CHECK_REFUSED(core.send(c, rescue), platform::Code::invalid);
        CHECK(core.phase() == Phase::accepted);

        // Normal input still arrives cleanly after rescue send was blocked.
        Message normal;
        normal.kind = MessageKind::input;
        normal.input.kind = InputKind::key_down;
        normal.input.key_sym = 'q';
        CHECK_OK(core.send(c, normal));
        Message got;
        CHECK_OK(app.recv(a, got));
        CHECK(got.kind == MessageKind::input && got.input.key_sym == 'q');

        // Duplicate hello sent raw is refused by Core.
        Message dup;
        dup.kind = MessageKind::hello;
        dup.hello = h;
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(dup, kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(a, hdr, 8));
        CHECK_OK(platform::write_all(a, body.data(), body.size()));
        const platform::Status dup_s = core.recv(c, got);
        CHECK(dup_s.code == platform::Code::invalid);
        CHECK(dup_s.what.find("duplicate hello") != std::string::npos);
        CHECK(core.phase() == Phase::refused);
    }
    // Raw wire rescue chord injection is stripped/refused by Application receiver.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello h{Side::window, 1, 0, 0, schema_build(), 0, 0};
        platform::Status ts; std::thread t([&] { ts = app.client_handshake(a, h); });
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        t.join();
        CHECK_OK(ts);

        Message rescue;
        rescue.kind = MessageKind::input;
        rescue.input.kind = InputKind::key_up;
        rescue.input.modifiers = RescueChord{}.modifiers;
        rescue.input.key_sym = RescueChord{}.key_sym;
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(rescue, kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(c, hdr, 8));
        CHECK_OK(platform::write_all(c, body.data(), body.size()));
        Message got;
        CHECK_REFUSED(app.recv(a, got), platform::Code::invalid);
        CHECK(app.phase() == Phase::refused && app.delivered_count() == 0);
    }
}

void func_accept_hello_phase_guard_and_send_transport_failure() {
    phase("func_accept_hello_phase_guard_and_send_transport_failure");
    // Second accept_hello after handshake must fail before reading/consuming a queued ready message.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello h{Side::window, 1, 0, 0, schema_build(), 1, 1};
        platform::Status hs;
        std::thread t([&] { hs = app.client_handshake(a, h); });
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        t.join();
        CHECK_OK(hs);

        Message rdy;
        rdy.kind = MessageKind::ready;
        rdy.ready = {Side::window, "drawn"};
        CHECK_OK(app.send(a, rdy));

        Hello dup_acc;
        CHECK_REFUSED(core.accept_hello(c, dup_acc), platform::Code::invalid);
        CHECK(core.phase() == Phase::accepted);

        // Repeat positive hello_reply via Session::send in `accepted` must fail locally without writing to stream.
        Message dup_reply;
        dup_reply.kind = MessageKind::hello_reply;
        dup_reply.hello_reply = {true, 1, 0, {}};
        CHECK_REFUSED(core.send(c, dup_reply), platform::Code::invalid);
        CHECK(core.phase() == Phase::accepted);

        Message got;
        CHECK_OK(core.recv(c, got));
        CHECK(got.kind == MessageKind::ready && got.ready.detail == "drawn" && core.phase() == Phase::ready);
        CHECK_REFUSED(core.accept_hello(c, dup_acc), platform::Code::invalid);
        CHECK(core.phase() == Phase::ready);

        // Repeat positive hello_reply via Session::send in `ready` must also fail locally without poisoning session.
        CHECK_REFUSED(core.send(c, dup_reply), platform::Code::invalid);
        CHECK(core.phase() == Phase::ready);

        Message hb_ok;
        hb_ok.kind = MessageKind::heartbeat;
        hb_ok.heartbeat = {Side::window, 9};
        CHECK_OK(core.send(c, hb_ok));
        Message app_got;
        CHECK_OK(app.recv(a, app_got));
        CHECK(app_got.kind == MessageKind::heartbeat && app_got.heartbeat.round == 9);
    }
    // accept_hello on closed session refuses Code::closed before reading.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        a.reset();
        Session core(Role::core);
        Hello acc;
        CHECK_REFUSED(core.accept_hello(c, acc), platform::Code::closed);
        CHECK(core.phase() == Phase::closed);
        CHECK_REFUSED(core.accept_hello(c, acc), platform::Code::closed);
    }
    // Mid-frame transport write failure after emitting header bytes transitions session to closed.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello h{Side::server, 1, 0, 0, schema_build(), 1, 1};
        platform::Status hs;
        std::thread ht([&] { hs = app.client_handshake(a, h); });
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        ht.join();
        CHECK_OK(hs);

        bool saw_header = false;
        std::thread peer([&] {
            std::uint8_t hdr[8] = {};
            std::size_t have = 0;
            while (have < sizeof hdr) {
                std::size_t got = 0;
                if (!platform::read_some(a, hdr + have, sizeof hdr - have, got).ok() || got == 0) break;
                have += got;
            }
            saw_header = (have == sizeof hdr && hdr[0] == 'N' && hdr[1] == 'I');
            a.reset();
        });

        Message big;
        big.kind = MessageKind::channel;
        big.channel = {ChannelOp::data, 1, "big", {}, std::vector<std::uint8_t>(std::size_t(4) << 20, 0xAB)};
        CHECK_REFUSED(core.send(c, big), platform::Code::closed);
        peer.join();
        CHECK(saw_header);
        CHECK(core.phase() == Phase::closed);

        Message small;
        small.kind = MessageKind::heartbeat;
        small.heartbeat = {Side::server, 1};
        CHECK_REFUSED(core.send(c, small), platform::Code::closed);
    }
    // Non-closed transport failure on send transitions session to refused.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core), app(Role::application);
        Hello h{Side::server, 1, 0, 0, schema_build(), 1, 1};
        platform::Status hs;
        std::thread ht([&] { hs = app.client_handshake(a, h); });
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        ht.join();
        CHECK_OK(hs);

        Message hb;
        hb.kind = MessageKind::heartbeat;
        hb.heartbeat = {Side::server, 1};
        CHECK_REFUSED(core.send(platform::Handle{}, hb), platform::Code::os);
        CHECK(core.phase() == Phase::refused);
        CHECK_REFUSED(core.send(c, hb), platform::Code::invalid);
    }
}

void func_corrupt_oversize_and_truncated_frames() {
    phase("func_corrupt_oversize_and_truncated_frames");
    Limits lim;
    lim.max_frame_bytes = 512;

    // Corrupt magic (JSON text).
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core, lim);
        CHECK_OK(platform::write_all(a, "{\"hi\":1}", 8));
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::invalid);
    }
    // Zero-length frame.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core, lim);
        std::uint8_t hdr[8] = {'N', 'I', 0, 0, 0, 0, 0, 0};
        CHECK_OK(platform::write_all(a, hdr, 8));
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::invalid);
    }
    // Oversize frame rejected before reading body.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core, lim);
        std::uint8_t hdr[8] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, 513);
        CHECK_OK(platform::write_all(a, hdr, 8));
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::too_long);
    }
    // Truncated body then EOF.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Session core(Role::core, lim);
        std::uint8_t hdr[12] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, 32);
        CHECK_OK(platform::write_all(a, hdr, 12));
        a.reset();
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::closed);
    }
}

void func_all_families_and_handles() {
    phase("func_all_families_and_handles");
    // Window side: ready, heartbeat, frame_tick, surface (passed handle), input, channel, handover, clean EOF.
    platform::Handle cw, aw;
    CHECK_OK(platform::local_pair(cw, aw));
    Session core_w(Role::core), win(Role::application);
    bool w_ok = false;
    platform::Status w_hs, w_rdy, w_tick, w_pair, w_sf, w_px, w_hb, w_ch;
    Gate core_got_sf;
    std::thread wt([&] {
        w_hs = win.client_handshake(aw, Hello{Side::window, 1, 0, 0, schema_build(), 1, 1});
        Message rdy;
        rdy.kind = MessageKind::ready;
        rdy.ready = {Side::window, "drawn"};
        w_rdy = win.send(aw, rdy);
        Message tick;
        w_tick = win.recv(aw, tick);
        platform::Handle surf_a, surf_b;
        w_pair = platform::local_pair(surf_a, surf_b);
        Message sf;
        sf.kind = MessageKind::surface;
        sf.surface = {7, 1920, 1080, 2.0f, SurfaceKind::shm, 7680, 1};
        sf.handle = std::move(surf_a);
        w_sf = win.send(aw, sf);
        // XNU can drop/EOF an AF_UNIX socket if its last fd closes while in SCM_RIGHTS transit; reset after recv.
        core_got_sf.wait();
        sf.handle.reset();
        w_px = platform::write_all(surf_b, "px", 2);
        Message hb;
        hb.kind = MessageKind::heartbeat;
        hb.heartbeat = {Side::window, 7};
        w_hb = win.send(aw, hb);
        Message ch;
        ch.kind = MessageKind::channel;
        ch.channel = {ChannelOp::data, 3, "sync", {}, {9, 8, 7}};
        w_ch = win.send(aw, ch);
        w_ok = win.phase() == Phase::ready && tick.kind == MessageKind::frame_tick &&
               tick.frame_tick.frame_number == 7 && tick.frame_tick.width_px == 1920 && tick.frame_tick.scale == 2.0f;
    });

    Hello hw;
    CHECK_OK(core_w.accept_hello(cw, hw));
    Message msg;
    CHECK_OK(core_w.recv(cw, msg));
    CHECK(msg.kind == MessageKind::ready && core_w.phase() == Phase::ready);

    Message tick;
    tick.kind = MessageKind::frame_tick;
    tick.frame_tick = {7, 1920, 1080, 960.0f, 540.0f, 2.0f};
    CHECK_OK(core_w.send(cw, tick));

    CHECK_OK(core_w.recv(cw, msg));
    core_got_sf.open();
    CHECK(msg.kind == MessageKind::surface && msg.surface.frame_number == 7 && msg.handle.valid());
    CHECK(drain(msg.handle, 2) == "px");

    CHECK_OK(core_w.recv(cw, msg));
    CHECK(msg.kind == MessageKind::heartbeat && msg.heartbeat.round == 7);

    CHECK_OK(core_w.recv(cw, msg));
    CHECK(msg.kind == MessageKind::channel && msg.channel.payload == std::vector<std::uint8_t>({9, 8, 7}));
    wt.join();
    CHECK_OK(w_hs); CHECK_OK(w_rdy); CHECK_OK(w_tick); CHECK_OK(w_pair);
    CHECK_OK(w_sf); CHECK_OK(w_px); CHECK_OK(w_hb); CHECK_OK(w_ch); CHECK(w_ok);
    aw.reset();
    CHECK_REFUSED(core_w.recv(cw, msg), platform::Code::closed);
    CHECK(core_w.phase() == Phase::closed);

    // Server side: handover + processes (spawn/hold/lend with descriptor passing/exit notice) + channel open/close.
    platform::Handle cs, as;
    CHECK_OK(platform::local_pair(cs, as));
    Session core_s(Role::core), srv(Role::application);
    bool s_ok = false;
    platform::Status s_hs, s_ho, s_pr, s_pn, s_wr;
    Gate srv_got_lent;
    std::thread st([&] {
        s_hs = srv.client_handshake(as, Hello{Side::server, 1, 0, 0, schema_build(), 1, 2});
        Message ho;
        ho.kind = MessageKind::handover;
        ho.handover = {Side::server, 3, {0xCA, 0xFE, 0x00, 0xBE}};
        s_ho = srv.send(as, ho);
        Message pr;
        pr.kind = MessageKind::process_request;
        pr.process_request = {ProcessOp::spawn, 11, "/bin/sh", "/", {"sh", "-c", "true"}, {}, true, 0};
        s_pr = srv.send(as, pr);
        Message pn;
        s_pn = srv.recv(as, pn);
        srv_got_lent.open();
        s_ok = pn.kind == MessageKind::process_notice && pn.process_notice.op == ProcessNoticeOp::lent &&
               pn.process_notice.descriptor_slot == 3 && pn.handle.valid();
        if (pn.handle.valid()) s_wr = platform::write_all(pn.handle, "lent", 4);
    });

    Hello hs;
    CHECK_OK(core_s.accept_hello(cs, hs));
    CHECK_OK(core_s.recv(cs, msg));
    CHECK(msg.kind == MessageKind::handover && msg.handover.payload == std::vector<std::uint8_t>({0xCA, 0xFE, 0x00, 0xBE}));
    CHECK_OK(core_s.recv(cs, msg));
    CHECK(msg.kind == MessageKind::process_request && msg.process_request.held && msg.process_request.args.size() == 3);

    platform::Handle l1, l2;
    CHECK_OK(platform::local_pair(l1, l2));
    Message lent;
    lent.kind = MessageKind::process_notice;
    lent.process_notice = {ProcessNoticeOp::lent, 11, 555, false, 0, 3, {}};
    lent.handle = std::move(l1);
    CHECK_OK(core_s.send(cs, lent));
    srv_got_lent.wait();
    lent.handle.reset();
    CHECK(drain(l2, 4) == "lent");
    st.join();
    CHECK_OK(s_hs); CHECK_OK(s_ho); CHECK_OK(s_pr); CHECK_OK(s_pn); CHECK_OK(s_wr); CHECK(s_ok);
}

void func_handover_keeps_outgoing_session_ready() {
    phase("func_handover_keeps_outgoing_session_ready");
    Limits limits;
    limits.io_timeout_ms = 1000;
    struct Link {
        explicit Link(const Limits& limits) : core(Role::core, limits), app(Role::application, limits) {}

        platform::Handle core_conn, app_conn;
        Session core, app;
    };
    Link outgoing(limits), candidate(limits);
    Message got;
    auto handshake = [&](Link& link) {
        CHECK_OK(platform::local_pair(link.core_conn, link.app_conn));
        Message hello;
        hello.kind = MessageKind::hello;
        hello.hello = {Side::window, 1, 0, 0, schema_build(), 1, 1};
        CHECK_OK(link.app.send(link.app_conn, hello));
        Hello peer;
        CHECK_OK(link.core.accept_hello(link.core_conn, peer));
        CHECK_OK(link.app.recv(link.app_conn, got));
        CHECK(got.kind == MessageKind::hello_reply && got.hello_reply.accepted);
    };
    auto mark_ready = [&](Link& link) {
        Message ready;
        ready.kind = MessageKind::ready;
        ready.ready = {Side::window, "drawn"};
        CHECK_OK(link.app.send(link.app_conn, ready));
        CHECK_OK(link.core.recv(link.core_conn, got));
        CHECK(got.kind == MessageKind::ready);
    };
    handshake(outgoing);
    mark_ready(outgoing);

    Message snapshot;
    snapshot.kind = MessageKind::handover;
    snapshot.handover = {Side::window, 4, {'d', 'r', 'a', 'f', 't'}};
    CHECK_OK(outgoing.app.send(outgoing.app_conn, snapshot));
    CHECK_OK(outgoing.core.recv(outgoing.core_conn, got));
    CHECK(got.kind == MessageKind::handover && got.handover.generation == 4);

    handshake(candidate);
    CHECK_OK(candidate.core.send(candidate.core_conn, snapshot));
    CHECK_OK(candidate.app.recv(candidate.app_conn, got));
    CHECK(got.kind == MessageKind::handover && got.handover.payload == snapshot.handover.payload);
    mark_ready(candidate);
    CHECK(outgoing.core.phase() == Phase::ready && outgoing.app.phase() == Phase::ready);

    // The outgoing window can answer heartbeats while the candidate is ready.
    Message beat;
    beat.kind = MessageKind::heartbeat;
    beat.heartbeat = {Side::window, 9};
    CHECK_OK(outgoing.core.send(outgoing.core_conn, beat));
    CHECK_OK(outgoing.app.recv(outgoing.app_conn, got));
    CHECK(got.kind == MessageKind::heartbeat && got.heartbeat.round == 9);
    CHECK_OK(outgoing.app.send(outgoing.app_conn, beat));
    CHECK_OK(outgoing.core.recv(outgoing.core_conn, got));
    CHECK(got.kind == MessageKind::heartbeat && got.heartbeat.round == 9);

    // Rollback can resume the outgoing window's frame ticks on the same session.
    candidate.core_conn.reset();
    CHECK_REFUSED(candidate.app.recv(candidate.app_conn, got), platform::Code::closed);
    Message tick;
    tick.kind = MessageKind::frame_tick;
    tick.frame_tick = {10, 640, 480, 640.0f, 480.0f, 1.0f};
    CHECK_OK(outgoing.core.send(outgoing.core_conn, tick));
    CHECK_OK(outgoing.app.recv(outgoing.app_conn, got));
    CHECK(got.kind == MessageKind::frame_tick && got.frame_tick.frame_number == 10);

    outgoing.core_conn.reset();
    CHECK_REFUSED(outgoing.app.recv(outgoing.app_conn, got), platform::Code::closed);
    CHECK(outgoing.app.phase() == Phase::closed);
}

void unit_slice1_aurora_hardening() {
    // Rescue chord mask matching: superset modifier (e.g. + super) matches; missing required modifier does not.
    RescueChord rc{};
    Input superset{};
    superset.kind = InputKind::key_down;
    superset.modifiers = rc.modifiers | mod::super;
    superset.key_code = rc.key_code;
    CHECK(is_rescue_chord(superset, rc));

    Input missing_mod = superset;
    missing_mod.modifiers = mod::control | mod::alt;
    CHECK(!is_rescue_chord(missing_mod, rc));

    // Moved-from Session is closed and unusable.
    Session s1(Role::core);
    Session s2(std::move(s1));
    CHECK(s1.phase() == Phase::closed && !s1.has_peer());
    Session s3(Role::application);
    s3 = std::move(s2);
    CHECK(s2.phase() == Phase::closed && !s2.has_peer());
}

void func_slice1_aurora_hardening() {
    // 9a) Oversized payload_len > max_frame_bytes rejected immediately once 8-byte header arrives (BEFORE body bytes!).
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Limits lim;
        lim.max_frame_bytes = 2048;
        lim.io_timeout_ms = 200;
        Session core(Role::core, lim);
        std::uint8_t hdr[8] = {'N', 'I', 0, 0};
        write_u32(hdr + 4, 8192);  // > 2048, send ZERO body bytes and keep `a` open!
        CHECK_OK(platform::write_all(a, hdr, 8));
        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::too_long);
        CHECK(core.phase() == Phase::refused);
    }

    // 9b) Peer hanging between Surface frame body (kFlagHandle=1) and SCM_RIGHTS send_handle:
    // poll_recv returns ready=false in 0ms; recv times out at io_timeout_ms instead of hanging forever!
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Limits lim;
        lim.io_timeout_ms = 200;
        Session core(Role::core, lim), app(Role::application, lim);
        Message hello;
        hello.kind = MessageKind::hello;
        hello.hello = {Side::window, 1, 0, 0, schema_build(), 0, 0};
        CHECK_OK(app.send(a, hello));
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        Message reply;
        CHECK_OK(app.recv(a, reply));
        CHECK(reply.kind == MessageKind::hello_reply && reply.hello_reply.accepted);

        Message surf;
        surf.kind = MessageKind::surface;
        surf.surface = {1, 16, 16, 1.0f, SurfaceKind::shm, 64, 0};
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(surf, kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 1, 0};  // kFlagHandle = 1, but NO send_handle!
        write_u32(hdr + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(a, hdr, 8));
        CHECK_OK(platform::write_all(a, body.data(), body.size()));

        // The frame is whole and flagged with a handle: even a poll waits for the handle (it is in flight right
        // behind the frame; on Windows its id is a write of its own), and refuses at the I/O timeout when none comes.
        Message got;
        bool ready = true;
        CHECK_REFUSED(core.poll_recv(c, got, ready), platform::Code::busy);
        CHECK(!ready);
        CHECK(core.phase() == Phase::refused);
    }

    // 9c) Pre-handshake Hello with stray SCM_RIGHTS handle drains & closes the stray fd on refusal!
    {
        platform::Handle c, a, stray_r, stray_w;
        CHECK_OK(platform::local_pair(c, a));
        CHECK_OK(platform::local_pair(stray_r, stray_w));
        Session core(Role::core);
        Message m;
        m.kind = MessageKind::hello;
        m.hello = {Side::server, 1, 0, 0, schema_build(), 0, 0};
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(m, kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 1, 0};  // unexpected handle on Hello!
        write_u32(hdr + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(a, hdr, 8));
        CHECK_OK(platform::write_all(a, body.data(), body.size()));
        CHECK_OK(platform::send_handle(a, stray_r.get()));
        stray_r.reset();  // only the in-flight SCM_RIGHTS copy remains!

        Message got;
        CHECK_REFUSED(core.recv(c, got), platform::Code::invalid);
        CHECK(core.phase() == Phase::refused);
        // Verify stray_r was drained and closed (writing to stray_w fails with closed/broken pipe)!
        const char probe = 'x';
        CHECK(!platform::write_all(stray_w, &probe, 1).ok());
    }

    // 9d) Limits::enforce_target_state_epoch enforces check_state_epoch_compat on handshake!
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Limits lim;
        lim.enforce_target_state_epoch = true;
        lim.target_min_state_epoch = 1;
        lim.target_current_state_epoch = 3;
        Session core(Role::core, lim), app(Role::application);
        Hello incompatible{Side::server, 1, 0, 0, schema_build(), /*min=*/5, /*cur=*/6};
        HelloReply rep;
        platform::Status ts;
        std::thread t([&] { ts = app.client_handshake(a, incompatible, &rep); });
        Hello acc;
        CHECK_REFUSED(core.accept_hello(c, acc), platform::Code::invalid);
        t.join();
        CHECK(!ts.ok() && !rep.accepted);
    }

    // 9e) core.md H9: upgraded core (1.2) accepts and completes handshake with installed app built for 1.0.
    {
        platform::Handle c, a;
        CHECK_OK(platform::local_pair(c, a));
        Limits core_lim;
        core_lim.major = 1;
        core_lim.minor = 2;
        Limits app_lim;
        app_lim.major = 1;
        app_lim.minor = 0;
        Session core(Role::core, core_lim), app(Role::application, app_lim);
        Hello installed_app{Side::server, 1, 0, 0, schema_build(), 1, 1};
        HelloReply rep;
        platform::Status ts;
        std::thread t([&] { ts = app.client_handshake(a, installed_app, &rep); });
        Hello acc;
        CHECK_OK(core.accept_hello(c, acc));
        t.join();
        CHECK_OK(ts);
        CHECK(rep.accepted && rep.major == 1 && rep.minor == 2);
        CHECK(core.phase() == Phase::accepted && app.phase() == Phase::accepted);
    }
}

// A peer that reads nothing costs a post no time, whatever has a descriptor with it; all of it comes, in order, once the
// peer reads. What waits for the connection (send, a descriptor on a full one) waits no longer than it is told.
void func_post_never_waits() {
    phase("func_post_never_waits");
#if !defined(_WIN32)
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count(); };
    platform::Handle a, b;
    CHECK_OK(platform::local_pair(a, b));
    Limits limits;
    limits.io_timeout_ms = 300;
    Session core(Role::core, limits), app(Role::application, limits);
    std::thread greet([&] { Hello hello; CHECK_OK(core.accept_hello(a, hello)); });
    CHECK_OK(app.client_handshake(b, Hello{Side::window, 1, 0, 0, schema_build(), 1, 1}));
    greet.join();
    Message ready;
    ready.kind = MessageKind::ready;
    ready.ready.side = Side::window;
    CHECK_OK(app.send(b, ready));

    constexpr int kMessages = 200;
    auto began = Clock::now();
    for (int i = 0; i < kMessages; ++i) {
        Message m;
        if (i % 3 == 0) {       // a frame, with its surface
            platform::Handle r, w;
            CHECK_OK(platform::local_pair(r, w));
            const std::string mark = "surface " + std::to_string(i);
            CHECK_OK(platform::write_all(w, mark.data(), mark.size()));
            m.kind = MessageKind::surface;
            m.surface.frame_number = static_cast<std::uint64_t>(i);
            m.surface.width_px = m.surface.height_px = 8;
            m.surface.stride = 32;
            m.surface.kind = SurfaceKind::shm;
            m.handle = std::move(r);
        } else {
            m.kind = MessageKind::channel;
            m.channel = {ChannelOp::data, 9, "echo", {}, std::vector<std::uint8_t>(static_cast<std::size_t>(i) * 331u, static_cast<std::uint8_t>(i))};
        }
        CHECK_OK(app.post(b, std::move(m)));
    }
    CHECK(ms(began) < 1000);
    CHECK(app.unsent() > 0);
    const std::size_t waits = app.unsent();
    CHECK_OK(app.flush(b));
    CHECK(app.unsent() == waits);

    // The connection is full: a descriptor waits as long as it is told, and is then not sent.
    began = Clock::now();
    CHECK(platform::send_handle_timeout(b, a.get(), 0).code == platform::Code::busy);
    CHECK(platform::send_handle_timeout(b, a.get(), 100).code == platform::Code::busy);
    CHECK(ms(began) >= 100 && ms(began) < 1000);

    Message got;
    bool there = false;
    CHECK_OK(core.poll_recv(a, got, there));
    CHECK(there && got.kind == MessageKind::ready);
    int next = 0;
    began = Clock::now();
    while (next < kMessages && ms(began) < 10000) {
        CHECK_OK(app.flush(b));
        for (int n = 0; n < 1 + next % 5 && next < kMessages; ++n) {
            const auto st = core.poll_recv(a, got, there);
            CHECK_OK(st);
            if (!st.ok()) return;
            if (!there) break;
            if (next % 3 == 0) {
                const std::string mark = "surface " + std::to_string(next);
                CHECK(got.kind == MessageKind::surface && got.surface.frame_number == static_cast<std::uint64_t>(next));
                CHECK(drain(got.handle, mark.size()) == mark);
            } else {
                CHECK(got.kind == MessageKind::channel && got.channel.payload.size() == static_cast<std::size_t>(next) * 331u);
                CHECK(got.channel.payload.empty() || got.channel.payload.back() == static_cast<std::uint8_t>(next));
            }
            ++next;
        }
    }
    CHECK(next == kMessages && app.unsent() == 0);

    // send() is the one that waits: what was posted goes before it, and a peer that does not read ends it in time.
    for (int i = 0; i < 40; ++i) {
        Message m;
        m.kind = MessageKind::channel;
        m.channel = {ChannelOp::data, 9, "echo", {}, std::vector<std::uint8_t>(64u * 1024u, 1)};
        CHECK_OK(app.post(b, std::move(m)));
    }
    Message last;
    last.kind = MessageKind::channel;
    last.channel = {ChannelOp::data, 9, "echo", {}, {}};
    began = Clock::now();
    CHECK(app.send(b, last).code == platform::Code::busy);
    CHECK(ms(began) >= 250 && ms(began) < 3000);
    CHECK(app.phase() == Phase::refused);
#endif
}

// The messages whose minor 0 bytes are kept in interface_minor0_bytes.h.
std::vector<std::pair<const char*, Message>> minor0_messages() {
    std::vector<std::pair<const char*, Message>> all;
    Message m;
    m.kind = MessageKind::hello; m.hello = {Side::window, 1, 0, 0, 0x1122334455667788ull, 1, 2};
    all.emplace_back("hello", std::move(m)); m = Message{};
    m.kind = MessageKind::hello_reply; m.hello_reply = {true, 1, 0, "ok"};
    all.emplace_back("hello_reply", std::move(m)); m = Message{};
    m.kind = MessageKind::frame_tick; m.frame_tick = {321, 2560, 1440, 1280.0f, 720.0f, 2.0f};
    all.emplace_back("frame_tick", std::move(m)); m = Message{};
    m.kind = MessageKind::surface; m.surface = {321, 2560, 1440, 2.0f, SurfaceKind::iosurface, 10240, 2};
    all.emplace_back("surface", std::move(m)); m = Message{};
    m.kind = MessageKind::input; m.input = {InputKind::pointer_down, mod::shift, 0, 0, false, false, "", 1.5f, 2.5f, 0.0f, 0.0f, 0, 0, false, 0, 0, 2.0f};
    all.emplace_back("pointer_down", std::move(m)); m = Message{};
    m.kind = MessageKind::input; m.input = {InputKind::scroll, 0, 0, 0, false, false, "", 1.5f, 2.5f, 0.0f, -40.0f, 0, 0, false, 0, 0, 1.0f};
    all.emplace_back("scroll", std::move(m)); m = Message{};
    m.kind = MessageKind::input; m.input = {InputKind::text, 0, 0, 6, false, true, "\xE6\x97\xA5\xE6\x9C\xAC", 0.0f, 0.0f, 0.0f, 0.0f, 0, 0, false, 0, 0, 1.0f};
    all.emplace_back("composing", std::move(m)); m = Message{};
    m.kind = MessageKind::input; m.input = {InputKind::text, 0, 0, 0, false, false, "pasted\ntext", 0.0f, 0.0f, 0.0f, 0.0f, 0, 0, false, 0, 0, 1.0f};
    all.emplace_back("pasted_text", std::move(m));
    return all;
}

std::string hex(const std::vector<std::uint8_t>& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t b : bytes) { out += digits[b >> 4]; out += digits[b & 15]; }
    return out;
}

std::vector<std::uint8_t> unhex(const std::string& text) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        out.push_back(static_cast<std::uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
    }
    return out;
}

// An old side and a new one still talk, by the bytes: a build of minor 0 wrote interface_minor0_bytes.h. What this build
// sends a minor 0 peer is those bytes exactly, whatever the later fields hold; and it reads those bytes, with every later
// field at its default.
void unit_minor0_bytes_both_ways() {
    phase("unit_minor0_bytes_both_ways");
    const auto messages = minor0_messages();
    CHECK(messages.size() == std::size(kMinor0Bytes));
    for (std::size_t i = 0; i < messages.size() && i < std::size(kMinor0Bytes); ++i) {
        const auto& [name, message] = messages[i];
        CHECK(std::string(name) == kMinor0Bytes[i].name);
        const bool handshake = message.kind == MessageKind::hello || message.kind == MessageKind::hello_reply;
        std::vector<std::uint8_t> bytes;
        CHECK_OK(encode_message(message, kMaxFrameBytes, bytes, 0));
        CHECK(hex(bytes) == kMinor0Bytes[i].hex);

        Message later;
        later.kind = message.kind;
        later.hello = message.hello;
        later.hello_reply = message.hello_reply;
        later.frame_tick = message.frame_tick;
        later.frame_tick.present_at_ns = 77; later.frame_tick.headroom = 2.0f; later.frame_tick.potential_headroom = 4.0f; later.frame_tick.notch_right = 9.0f; later.frame_tick.must_draw = true;
        later.surface = message.surface;
        later.surface.color_space = color_space::extended_srgb; later.surface.caret_x = 5; later.surface.caret_width = 2; later.surface.caret_height = 9; later.surface.cursor = cursor::text;
        later.input = message.input;
        later.input.clicks = 2; later.input.scroll_lines = true; later.input.selection_end = 3; later.input.files = {"/a"};
        CHECK_OK(encode_message(later, kMaxFrameBytes, bytes, 0));
        CHECK(hex(bytes) == kMinor0Bytes[i].hex);
        CHECK_OK(encode_message(later, kMaxFrameBytes, bytes));
        CHECK(handshake || hex(bytes) != kMinor0Bytes[i].hex);

        const std::vector<std::uint8_t> old = unhex(kMinor0Bytes[i].hex);
        Message read;
        CHECK_OK(decode_message(old.data(), old.size(), read));
        CHECK(read.kind == message.kind);
        CHECK(read.hello.schema_build == message.hello.schema_build && read.hello_reply.reason == message.hello_reply.reason);
        CHECK(read.frame_tick.frame_number == message.frame_tick.frame_number && read.frame_tick.scale == message.frame_tick.scale);
        CHECK(read.frame_tick.present_at_ns == 0 && read.frame_tick.headroom == 0.0f && read.frame_tick.potential_headroom == 0.0f);
        CHECK(read.surface.stride == message.surface.stride && read.surface.format == message.surface.format);
        CHECK(!read.surface.unchanged && read.surface.color_space == color_space::unspecified && read.surface.caret_width == 0 && read.surface.cursor == cursor::arrow);
        CHECK(read.input.kind == message.input.kind && read.input.text == message.input.text && read.input.dy == message.input.dy);
        CHECK(read.input.clicks == 0 && !read.input.scroll_lines && read.input.files.empty() && read.input.image_bytes == 0);
    }
}

void unit_minor1_messages() {
    phase("unit_minor1_messages");
    std::vector<std::uint8_t> bytes;
    Message m, o;
    m.kind = MessageKind::frame_tick;
    m.frame_tick = {9, 2560, 1440, 1280.0f, 720.0f, 2.0f, 123456789012345ull, 1.5f, 16.0f, 500.0f, 0.0f, 700.0f, 32.0f, true};
    CHECK_OK(encode_message(m, kMaxFrameBytes, bytes));
    CHECK_OK(decode_message(bytes.data(), bytes.size(), o));
    CHECK(o.frame_tick.present_at_ns == 123456789012345ull && o.frame_tick.headroom == 1.5f && o.frame_tick.potential_headroom == 16.0f);
    CHECK(o.frame_tick.notch_left == 500.0f && o.frame_tick.notch_top == 0.0f && o.frame_tick.notch_right == 700.0f && o.frame_tick.notch_bottom == 32.0f && o.frame_tick.must_draw);

    m = Message{};
    m.kind = MessageKind::surface;
    m.surface = {9, 2560, 1440, 2.0f, SurfaceKind::iosurface, 20480, surface_format::rgba16f, false, color_space::extended_srgb, 1, 2, 3, 4, cursor::hand};
    CHECK_OK(encode_message(m, kMaxFrameBytes, bytes));
    CHECK_OK(decode_message(bytes.data(), bytes.size(), o));
    CHECK(o.surface.format == surface_format::rgba16f && o.surface.color_space == color_space::extended_srgb);
    CHECK(o.surface.caret_x == 1 && o.surface.caret_y == 2 && o.surface.caret_width == 3 && o.surface.caret_height == 4 && o.surface.cursor == cursor::hand);
    // Half floats, an unchanged answer, a paste and a drop have no form in minor 0.
    CHECK_REFUSED(encode_message(m, kMaxFrameBytes, bytes, 0), platform::Code::invalid);
    m.surface = Surface{};
    m.surface.unchanged = true;
    CHECK_REFUSED(encode_message(m, kMaxFrameBytes, bytes, 0), platform::Code::invalid);

    m = Message{};
    m.kind = MessageKind::input;
    m.input.kind = InputKind::paste;
    m.input.text = "words";
    m.input.files = {"/tmp/one.png", "/tmp/two words.txt"};
    m.input.image_bytes = 5ull << 30;
    CHECK_REFUSED(encode_message(m, kMaxFrameBytes, bytes, 0), platform::Code::invalid);
    CHECK_OK(encode_message(m, kMaxFrameBytes, bytes));
    CHECK_OK(decode_message(bytes.data(), bytes.size(), o));
    CHECK(o.input.kind == InputKind::paste && o.input.text == "words" && o.input.files == m.input.files && o.input.image_bytes == 5ull << 30);
    // A minor 0 peer is sent a paste's text as text, and nothing for what it has no form for.
    CHECK(input_for_minor(m, 1) && m.input.kind == InputKind::paste);
    CHECK(input_for_minor(m, 0) && m.input.kind == InputKind::text && m.input.text == "words" && m.input.image_bytes == 0);
    m.input = Input{};
    m.input.kind = InputKind::paste;
    m.input.files = {"/tmp/one.png"};
    CHECK(!input_for_minor(m, 0));
    m.input.kind = InputKind::drop;
    m.input.text = "words";
    CHECK(!input_for_minor(m, 0));
    CHECK(input_for_minor(m, 1));
}

// A session of each side at each pair of minors: they agree on the lower, and only at 1 does an unchanged answer or a
// paste pass, either way.
void func_minors_agree() {
    phase("func_minors_agree");
    for (const std::uint32_t core_minor : {0u, 1u}) {
        for (const std::uint32_t app_minor : {0u, 1u}) {
            platform::Handle c, a;
            CHECK_OK(platform::local_pair(c, a));
            Limits limits;
            limits.minor = core_minor;
            Session core(Role::core, limits), app(Role::application);
            CHECK(core.agreed_minor() == 0 && app.agreed_minor() == 0);
            platform::Status hs;
            std::thread t([&] { hs = app.client_handshake(a, Hello{Side::window, 1, 0, app_minor, schema_build(), 1, 1}); });
            Hello hello;
            CHECK_OK(core.accept_hello(c, hello));
            t.join();
            CHECK_OK(hs);
            const std::uint32_t agreed = std::min(core_minor, app_minor);
            CHECK(core.agreed_minor() == agreed && app.agreed_minor() == agreed);

            Message tick, got;
            tick.kind = MessageKind::frame_tick;
            tick.frame_tick = {4, 640, 400, 320.0f, 200.0f, 2.0f, 99, 1.0f, 2.0f};
            CHECK_OK(core.send(c, tick));
            CHECK_OK(app.recv(a, got));
            CHECK(got.frame_tick.frame_number == 4 && got.frame_tick.present_at_ns == (agreed == 1 ? 99u : 0u));

            Message paste;
            paste.kind = MessageKind::input;
            paste.input.kind = InputKind::paste;
            paste.input.text = "words";
            platform::Handle image, image_far;
            CHECK_OK(platform::local_pair(image, image_far));
            paste.input.image_bytes = 2;
            // The image's length and its file go together.
            CHECK_REFUSED(core.send(c, paste), platform::Code::invalid);
            paste.handle = std::move(image);
            Message same;
            same.kind = MessageKind::surface;
            same.surface.frame_number = 4;
            same.surface.unchanged = true;
            if (agreed == 1) {
                // More than a frame holds: refused before a byte is sent, and the session goes on.
                Message huge;
                huge.kind = MessageKind::input;
                huge.input.kind = InputKind::paste;
                huge.input.files.assign(20, std::string(1u << 20, 'f'));
                CHECK_REFUSED(core.send(c, huge), platform::Code::too_long);
                CHECK_OK(core.send(c, paste));
                CHECK_OK(app.recv(a, got));
                CHECK(got.input.kind == InputKind::paste && got.input.text == "words" && got.handle.valid());
                CHECK_OK(app.send(a, same));
                CHECK_OK(core.recv(c, got));
                CHECK(got.kind == MessageKind::surface && got.surface.unchanged && got.surface.frame_number == 4 && !got.handle.valid());
                // A surface that is not "unchanged" still needs its handle.
                same.surface.unchanged = false;
                CHECK_REFUSED(app.send(a, same), platform::Code::invalid);
            } else {
                CHECK_REFUSED(core.send(c, paste), platform::Code::invalid);
                CHECK(input_for_minor(paste, core.agreed_minor()));
                CHECK_OK(core.send(c, paste));
                CHECK_OK(app.recv(a, got));
                CHECK(got.input.kind == InputKind::text && got.input.text == "words" && !got.handle.valid());
                CHECK_REFUSED(app.send(a, same), platform::Code::invalid);
                CHECK(app.phase() == Phase::accepted);
                // Written to the wire all the same, it is refused where it arrives.
                std::vector<std::uint8_t> body;
                CHECK_OK(encode_message(same, kMaxFrameBytes, body));
                std::uint8_t header[8] = {'N', 'I', 0, 0, 0, 0, 0, 0};
                write_u32(header + 4, static_cast<std::uint32_t>(body.size()));
                CHECK_OK(platform::write_all(a, header, sizeof header));
                CHECK_OK(platform::write_all(a, body.data(), body.size()));
                CHECK_REFUSED(core.recv(c, got), platform::Code::invalid);
                CHECK(core.phase() == Phase::refused);
            }
        }
    }
}

// A peer that reads nothing costs a post no time, whatever has a descriptor with it; all of it comes, in order, once the
// peer reads. What waits for the connection (send, a descriptor on a full one) waits no longer than it is told.
void func_post_never_waits() {
    phase("func_post_never_waits");
#if !defined(_WIN32)
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count(); };
    platform::Handle a, b;
    CHECK_OK(platform::local_pair(a, b));
    Limits limits;
    limits.io_timeout_ms = 300;
    Session core(Role::core, limits), app(Role::application, limits);
    std::thread greet([&] { Hello hello; CHECK_OK(core.accept_hello(a, hello)); });
    CHECK_OK(app.client_handshake(b, Hello{Side::window, 1, 0, 0, schema_build(), 1, 1}));
    greet.join();
    Message ready;
    ready.kind = MessageKind::ready;
    ready.ready.side = Side::window;
    CHECK_OK(app.send(b, ready));

    constexpr int kMessages = 200;
    auto began = Clock::now();
    for (int i = 0; i < kMessages; ++i) {
        Message m;
        if (i % 3 == 0) {       // a frame, with its surface
            platform::Handle r, w;
            CHECK_OK(platform::local_pair(r, w));
            const std::string mark = "surface " + std::to_string(i);
            CHECK_OK(platform::write_all(w, mark.data(), mark.size()));
            m.kind = MessageKind::surface;
            m.surface.frame_number = static_cast<std::uint64_t>(i);
            m.surface.width_px = m.surface.height_px = 8;
            m.surface.stride = 32;
            m.surface.kind = SurfaceKind::shm;
            m.handle = std::move(r);
        } else {
            m.kind = MessageKind::channel;
            m.channel = {ChannelOp::data, 9, "echo", {}, std::vector<std::uint8_t>(static_cast<std::size_t>(i) * 331u, static_cast<std::uint8_t>(i))};
        }
        CHECK_OK(app.post(b, std::move(m)));
    }
    CHECK(ms(began) < 1000);
    CHECK(app.unsent() > 0);
    const std::size_t waits = app.unsent();
    CHECK_OK(app.flush(b));
    CHECK(app.unsent() == waits);

    // The connection is full: a descriptor waits as long as it is told, and is then not sent.
    began = Clock::now();
    CHECK(platform::send_handle_timeout(b, a.get(), 0).code == platform::Code::busy);
    CHECK(platform::send_handle_timeout(b, a.get(), 100).code == platform::Code::busy);
    CHECK(ms(began) >= 100 && ms(began) < 1000);

    Message got;
    bool there = false;
    CHECK_OK(core.poll_recv(a, got, there));
    CHECK(there && got.kind == MessageKind::ready);
    int next = 0;
    began = Clock::now();
    while (next < kMessages && ms(began) < 10000) {
        CHECK_OK(app.flush(b));
        for (int n = 0; n < 1 + next % 5 && next < kMessages; ++n) {
            const auto st = core.poll_recv(a, got, there);
            CHECK_OK(st);
            if (!st.ok()) return;
            if (!there) break;
            if (next % 3 == 0) {
                const std::string mark = "surface " + std::to_string(next);
                CHECK(got.kind == MessageKind::surface && got.surface.frame_number == static_cast<std::uint64_t>(next));
                CHECK(drain(got.handle, mark.size()) == mark);
            } else {
                CHECK(got.kind == MessageKind::channel && got.channel.payload.size() == static_cast<std::size_t>(next) * 331u);
                CHECK(got.channel.payload.empty() || got.channel.payload.back() == static_cast<std::uint8_t>(next));
            }
            ++next;
        }
    }
    CHECK(next == kMessages && app.unsent() == 0);

    // A frame whose descriptor has not come yet: a poll says there is nothing, at once, and gives it when it is whole.
    {
        Message m;
        m.kind = MessageKind::surface;
        m.surface.frame_number = 77;
        m.surface.width_px = m.surface.height_px = 8;
        m.surface.stride = 32;
        m.surface.kind = SurfaceKind::shm;
        std::vector<std::uint8_t> body;
        CHECK_OK(encode_message(m, kMaxFrameBytes, body));
        std::uint8_t header[8] = {'N', 'I', 1, 0, 0, 0, 0, 0};
        write_u32(header + 4, static_cast<std::uint32_t>(body.size()));
        CHECK_OK(platform::write_all(b, header, sizeof header));
        CHECK_OK(platform::write_all(b, body.data(), body.size()));
        began = Clock::now();
        for (int i = 0; i < 3; ++i) {
            CHECK_OK(core.poll_recv(a, got, there));
            CHECK(!there);
        }
        CHECK(ms(began) < 200);
        platform::Handle r, w;
        CHECK_OK(platform::local_pair(r, w));
        CHECK_OK(platform::send_handle(b, r.get()));
        CHECK_OK(core.poll_recv(a, got, there));
        CHECK(there && got.kind == MessageKind::surface && got.surface.frame_number == 77 && got.handle.valid());
    }

    // send() is the one that waits: what was posted goes before it, and a peer that does not read ends it in time.
    for (int i = 0; i < 40; ++i) {
        Message m;
        m.kind = MessageKind::channel;
        m.channel = {ChannelOp::data, 9, "echo", {}, std::vector<std::uint8_t>(64u * 1024u, 1)};
        CHECK_OK(app.post(b, std::move(m)));
    }
    Message last;
    last.kind = MessageKind::channel;
    last.channel = {ChannelOp::data, 9, "echo", {}, {}};
    began = Clock::now();
    CHECK(app.send(b, last).code == platform::Code::busy);
    CHECK(ms(began) >= 250 && ms(began) < 3000);
    CHECK(app.phase() == Phase::refused);
#endif
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    const bool run_unit = mode.empty() || mode == "unit";
    const bool run_func = mode.empty() || mode == "functional";
    if (!run_unit && !run_func) {
        std::fprintf(stderr, "usage: %s [unit|functional]\n", argv[0]);
        return 2;
    }
    if (run_unit) {
        unit_manifest();
        unit_codec_roundtrip();
        unit_codec_refusals_and_rescue();
        unit_slice1_aurora_hardening();
        unit_minor0_bytes_both_ways();
        unit_minor1_messages();
    }
    if (run_func) {
        func_handshake_and_version_refusals();
        func_pre_hello_dup_hello_and_rescue_guard();
        func_corrupt_oversize_and_truncated_frames();
        func_accept_hello_phase_guard_and_send_transport_failure();
        func_all_families_and_handles();
        func_handover_keeps_outgoing_session_ready();
        func_slice1_aurora_hardening();
        func_post_never_waits();
        func_minors_agree();
    }
    return check::finish("interface_test");
}
