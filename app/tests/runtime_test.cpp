// nexus application, layer A1: comprehensive unit & functional tests covering real dlopen, manifest & rollback
// checks, handover + lent descriptor adoption, duplex channels + swap drain flush, process notices, surfaces,
// rescue-chord double-guard, and zero-sleep heartbeat deadlines.
#include "app/runtime/loader.h"
#include "app/runtime/runtime.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstring>
#include <chrono>
#include <filesystem>
#include <limits>
#if defined(_WIN32)
#  include <process.h>
#else
#  include <dlfcn.h>
#  include <unistd.h>
#endif
#include <string>
#include <thread>
#include <vector>

#ifndef NEXUS_TEST_REAL_MODULE
#  error "NEXUS_TEST_REAL_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_BAD_MAJOR_MODULE
#  error "NEXUS_TEST_BAD_MAJOR_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_NEWER_MINOR_MODULE
#  error "NEXUS_TEST_NEWER_MINOR_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_BAD_ABI_MODULE
#  error "NEXUS_TEST_BAD_ABI_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_BAD_SCHEMA_MODULE
#  error "NEXUS_TEST_BAD_SCHEMA_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_MISSING_SYM_MODULE
#  error "NEXUS_TEST_MISSING_SYM_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_V2_ADDITIVE_MODULE
#  error "NEXUS_TEST_V2_ADDITIVE_MODULE must be defined"
#endif
#ifndef NEXUS_TEST_V3_BREAKING_MODULE
#  error "NEXUS_TEST_V3_BREAKING_MODULE must be defined"
#endif

namespace {

using nexus::app::runtime::AppHandler;
using nexus::app::runtime::AppHost;
using nexus::app::runtime::AppManifest;
using nexus::app::runtime::AppModule;
using nexus::app::runtime::AppPhase;
using nexus::app::runtime::HeldProcess;
using nexus::app::runtime::HostConfig;
using nexus::app::runtime::check_record_readability;
using nexus::app::runtime::check_swap_compatibility;
using nexus::core::interface::Channel;
using nexus::core::interface::ChannelOp;
using nexus::core::interface::FrameTick;
using nexus::core::interface::Hello;
using nexus::core::interface::Input;
using nexus::core::interface::InputKind;
using nexus::core::interface::Message;
using nexus::core::interface::MessageKind;
using nexus::core::interface::ProcessNotice;
using nexus::core::interface::ProcessNoticeOp;
using nexus::core::interface::ProcessOp;
using nexus::core::interface::ProcessRequest;
using nexus::core::interface::Role;
using nexus::core::interface::Session;
using nexus::core::interface::Side;
using nexus::core::interface::Surface;
using nexus::core::interface::SurfaceKind;
using nexus::core::platform::Code;
using nexus::core::platform::Handle;
using nexus::core::platform::Status;
using nexus::core::platform::local_pair;
using nexus::core::platform::read_some;
using nexus::core::platform::write_all;

struct TestHandler final : public AppHandler {
    std::uint64_t handover_gen = 0;
    std::vector<std::uint8_t> handover_bytes;
    std::vector<Channel> received_channels;
    std::vector<ProcessNotice> notices;
    std::vector<FrameTick> ticks;
    std::vector<Input> inputs;
    std::vector<std::uint64_t> beats;

    Status on_handover(std::uint64_t gen, const std::vector<std::uint8_t>& payload) override {
        handover_gen = gen;
        handover_bytes = payload;
        return Status{};
    }
    Status on_channel(const Channel& ch) override {
        received_channels.push_back(ch);
        return Status{};
    }
    Status on_process_notice(const ProcessNotice& n, const HeldProcess*) override {
        notices.push_back(n);
        return Status{};
    }
    Status on_frame_tick(const FrameTick& tick) override {
        ticks.push_back(tick);
        return Status{};
    }
    Status on_input(const Input& input) override {
        inputs.push_back(input);
        return Status{};
    }
    Status on_heartbeat(const nexus::core::interface::Heartbeat& beat) override {
        beats.push_back(beat.round);
        return Status{};
    }
};

AppManifest default_manifest() {
    AppManifest m;
    m.core_major = nexus::core::interface::kInterfaceMajor;
    m.core_min_minor = 0;
    m.core_minor = nexus::core::interface::kInterfaceMinor;
    m.schema_build = nexus::core::interface::schema_build();
    m.app_version = "1.0.17";
    m.record_versions_read = {1u};
    m.record_versions_written = {1u};
    m.record_write = 1u;
    return m;
}

Status connect_host(AppHost& host, Session& core_sess, Handle& core_conn, Handle& app_conn,
                    Hello& peer_hello, std::uint64_t now_ms = 0) {
    if (Status ps = local_pair(core_conn, app_conn); !ps.ok()) return ps;
    Status cs;
    std::thread ct([&]() { cs = core_sess.accept_hello(core_conn, peer_hello); });
    Status hs = host.handshake(app_conn, now_ms);
    ct.join();
    if (!cs.ok()) return cs;
    return hs;
}

void test_loader_and_manifest_refusals() {
    AppModule missing;
    CHECK_REFUSED(AppModule::load("/nonexistent/nexus/no_such_application.module", missing), Code::not_found);
    CHECK(!missing.valid());

    AppModule empty_path;
    CHECK_REFUSED(AppModule::load("", empty_path), Code::invalid);

    AppModule bad_major;
    Status s_maj = AppModule::load(NEXUS_TEST_BAD_MAJOR_MODULE, bad_major);
    CHECK_REFUSED(s_maj, Code::invalid);
    CHECK(s_maj.what.find("major") != std::string::npos);
    CHECK(!bad_major.valid());

    AppModule newer_minor;
    Status s_min = AppModule::load(NEXUS_TEST_NEWER_MINOR_MODULE, newer_minor);
    CHECK_REFUSED(s_min, Code::invalid);
    CHECK(s_min.what.find("minor") != std::string::npos);

    AppModule bad_abi;
    Status s_abi = AppModule::load(NEXUS_TEST_BAD_ABI_MODULE, bad_abi);
    CHECK_REFUSED(s_abi, Code::invalid);
    CHECK(s_abi.what.find("abi") != std::string::npos);

    AppModule bad_schema;
    Status s_sch = AppModule::load(NEXUS_TEST_BAD_SCHEMA_MODULE, bad_schema,
                                   nexus::core::interface::kInterfaceMajor,
                                   nexus::core::interface::kInterfaceMinor,
                                   nexus::core::interface::schema_build());
    CHECK_REFUSED(s_sch, Code::invalid);
    CHECK(s_sch.what.find("schema") != std::string::npos);

    AppModule missing_sym;
    Status s_sym = AppModule::load(NEXUS_TEST_MISSING_SYM_MODULE, missing_sym);
    CHECK_REFUSED(s_sym, Code::invalid);
    CHECK(s_sym.what.find(NEXUS_APP_SYM_RUN_SERVER) != std::string::npos);

    AppModule real_mod;
    CHECK_OK(AppModule::load(NEXUS_TEST_REAL_MODULE, real_mod,
                             nexus::core::interface::kInterfaceMajor,
                             nexus::core::interface::kInterfaceMinor,
                             nexus::core::interface::schema_build()));
    CHECK(real_mod.valid());
    CHECK(real_mod.manifest().app_version == "1.0.17");
    CHECK(real_mod.manifest().core_major == nexus::core::interface::kInterfaceMajor);
    CHECK(real_mod.manifest().record_write == 1u);
}

void test_additive_rollback_compatibility() {
    AppModule v1, v2, v3;
    CHECK_OK(AppModule::load(NEXUS_TEST_REAL_MODULE, v1));
    CHECK_OK(AppModule::load(NEXUS_TEST_V2_ADDITIVE_MODULE, v2));
    CHECK_OK(AppModule::load(NEXUS_TEST_V3_BREAKING_MODULE, v3));

    // v2 reads {1, 2}, so v2 can replace v1 (which wrote {1}).
    CHECK_OK(check_record_readability(v2.manifest(), v1.manifest()));
    CHECK_OK(check_swap_compatibility(v1.manifest(), v2.manifest(), /*require_rollback=*/false));

    // v1 only reads {1}, so if v2 writes {2}, rolling back to v1 fails require_rollback until v1+2 reads {1,2}.
    Status rb_fail = check_swap_compatibility(v1.manifest(), v2.manifest(), /*require_rollback=*/true);
    CHECK_REFUSED(rb_fail, Code::invalid);
    CHECK(rb_fail.what.find("record version 2") != std::string::npos);

    // An additive build reading {1, 2} while writing {1} upgrades to {1, 2} with rollback safety intact.
    AppManifest rollback_capable = v1.manifest();
    rollback_capable.record_versions_read = {1u, 2u};
    CHECK_OK(check_swap_compatibility(rollback_capable, v2.manifest(), /*require_rollback=*/true));

    // v3 drops version 1: cannot even read v1's existing store.
    Status fwd_fail = check_swap_compatibility(v1.manifest(), v3.manifest(), /*require_rollback=*/false);
    CHECK_REFUSED(fwd_fail, Code::invalid);
    CHECK(fwd_fail.what.find("record version 1") != std::string::npos);
}

void test_dlopen_server_and_window_end_to_end() {
    AppModule mod;
    CHECK_OK(AppModule::load(NEXUS_TEST_REAL_MODULE, mod));

    // 1. Server side via dlopen with initial swap handover + 1 lent process handle + echo + drain handover.
    Handle core_conn, app_conn;
    CHECK_OK(local_pair(core_conn, app_conn));

    Status worker_status;
    std::thread srv([&]() {
        worker_status = mod.run(Side::server, app_conn, /*expect_handover=*/true, /*expected_held=*/1u, 0);
    });

    Session core_sess(Role::core);
    Hello hello;
    CHECK_OK(core_sess.accept_hello(core_conn, hello));
    CHECK(hello.side == Side::server);
    CHECK(hello.min_readable_state_epoch == 1u && hello.current_state_epoch == 1u);

    Message ho;
    ho.kind = MessageKind::handover;
    ho.handover.side = Side::server;
    ho.handover.generation = 7;
    ho.handover.payload = {'v', 'a', 'u', 'l', 't', '-', '7'};
    CHECK_OK(core_sess.send(core_conn, ho));

    Handle lent_a, lent_b;
    CHECK_OK(local_pair(lent_a, lent_b));
    Message pn;
    pn.kind = MessageKind::process_notice;
    pn.process_notice.op = ProcessNoticeOp::lent;
    pn.process_notice.process_id = 42;
    pn.process_notice.os_pid = 9001;
    pn.process_notice.descriptor_slot = 3;
    pn.handle = std::move(lent_b);
    CHECK_OK(core_sess.send(core_conn, pn));

    Message ready_msg;
    CHECK_OK(core_sess.recv(core_conn, ready_msg));
    CHECK(ready_msg.kind == MessageKind::ready);
    CHECK(ready_msg.ready.side == Side::server);

    Message echo_req;
    echo_req.kind = MessageKind::channel;
    echo_req.channel.op = ChannelOp::data;
    echo_req.channel.id = 11;
    echo_req.channel.name = "echo";
    echo_req.channel.payload = {'p', 'i', 'n', 'g'};
    CHECK_OK(core_sess.send(core_conn, echo_req));

    Message echo_rep;
    CHECK_OK(core_sess.recv(core_conn, echo_rep));
    CHECK(echo_rep.kind == MessageKind::channel);
    CHECK(echo_rep.channel.id == 11 && echo_rep.channel.payload == echo_req.channel.payload);

    Message drain_req;
    drain_req.kind = MessageKind::channel;
    drain_req.channel.op = ChannelOp::data;
    drain_req.channel.id = 12;
    drain_req.channel.name = "nexus.runtime.drain";
    CHECK_OK(core_sess.send(core_conn, drain_req));

    Message emitted_ho;
    CHECK_OK(core_sess.recv(core_conn, emitted_ho));
    CHECK(emitted_ho.kind == MessageKind::handover);
    CHECK(emitted_ho.handover.generation == 8);
    CHECK(emitted_ho.handover.payload == ho.handover.payload);

    srv.join();
    CHECK_OK(worker_status);

    // 2. Window side via dlopen: cold start -> ready -> frame tick -> beat ack -> clean EOF exit.
    Handle wc_conn, wa_conn;
    CHECK_OK(local_pair(wc_conn, wa_conn));
    Status win_status;
    std::thread win([&]() { win_status = mod.run(Side::window, wa_conn, false, 0, 0); });

    Session win_core(Role::core);
    Hello w_hello;
    CHECK_OK(win_core.accept_hello(wc_conn, w_hello));
    CHECK(w_hello.side == Side::window);

    Message w_ready;
    CHECK_OK(win_core.recv(wc_conn, w_ready));
    CHECK(w_ready.kind == MessageKind::ready);

    Message tick;
    tick.kind = MessageKind::frame_tick;
    tick.frame_tick.frame_number = 55;
    tick.frame_tick.width_px = 1920;
    tick.frame_tick.height_px = 1080;
    CHECK_OK(win_core.send(wc_conn, tick));

    Message beat_ack;
    CHECK_OK(win_core.recv(wc_conn, beat_ack));
    CHECK(beat_ack.kind == MessageKind::heartbeat);
    CHECK(beat_ack.heartbeat.round == 55);

    wc_conn.reset();
    win.join();
    CHECK_OK(win_status);
}

void test_early_ready_refusal_and_handle_adoption() {
    HostConfig cfg;
    cfg.side = Side::server;
    cfg.manifest = default_manifest();
    cfg.require_handover = true;
    cfg.expected_held = 2;

    AppHost host(cfg);
    Session core_sess(Role::core);
    Handle core_conn, app_conn;
    Hello hello;
    CHECK_OK(connect_host(host, core_sess, core_conn, app_conn, hello));
    CHECK(host.phase() == AppPhase::adopting);
    CHECK(!host.can_mark_ready());
    CHECK_REFUSED(host.mark_ready(app_conn, "too-early"), Code::invalid);
    CHECK(host.phase() == AppPhase::adopting);

    // Adopt handover alone: still refuses until 2 lent descriptors arrive.
    Message ho;
    ho.kind = MessageKind::handover;
    ho.handover.side = Side::server;
    ho.handover.generation = 2;
    ho.handover.payload = {'o', 'k'};
    CHECK_OK(core_sess.send(core_conn, ho));
    TestHandler handler;
    CHECK_OK(host.recv_once(app_conn, handler));
    CHECK(host.handover_adopted());
    CHECK(!host.can_mark_ready());
    CHECK_REFUSED(host.mark_ready(app_conn, "missing-lent"), Code::invalid);

    // Adopt 2 real lent handles and verify they actually pass bytes across the transferred socket!
    Handle p1_a, p1_b, p2_a, p2_b;
    CHECK_OK(local_pair(p1_a, p1_b));
    CHECK_OK(local_pair(p2_a, p2_b));

    for (int idx = 0; idx < 2; ++idx) {
        Message pn;
        pn.kind = MessageKind::process_notice;
        pn.process_notice.op = ProcessNoticeOp::lent;
        pn.process_notice.process_id = static_cast<std::uint64_t>(idx + 100);
        pn.process_notice.descriptor_slot = static_cast<std::uint32_t>(idx + 1);
        pn.handle = std::move(idx == 0 ? p1_b : p2_b);
        CHECK_OK(core_sess.send(core_conn, pn));
        CHECK_OK(host.recv_once(app_conn, handler));
    }

    CHECK(host.can_mark_ready());
    CHECK_OK(host.mark_ready(app_conn, "all-adopted"));
    Message ready;
    CHECK_OK(core_sess.recv(core_conn, ready));
    CHECK(ready.kind == MessageKind::ready);

    // Verify lent descriptor stored in host.held_processes() actually works!
    const auto it = host.held_processes().find(100);
    CHECK(it != host.held_processes().end());
    CHECK(it->second.held && it->second.handle.valid());
    const std::uint8_t ping[2] = {0x41, 0x5A};
    CHECK_OK(write_all(it->second.handle, ping, 2));
    std::uint8_t pong[2] = {};
    std::size_t got = 0;
    CHECK_OK(read_some(p1_a, pong, 2, got));
    CHECK(got == 2 && pong[0] == 0x41 && pong[1] == 0x5A);
}

void test_channels_processes_surfaces_and_swap_drain() {
    // Server side: channel multiplexing, queued drain flush before handover, process requests.
    HostConfig scfg;
    scfg.side = Side::server;
    scfg.manifest = default_manifest();
    AppHost s_host(scfg);
    Session core_s(Role::core);
    Handle sc_conn, sa_conn;
    Hello sh;
    CHECK_OK(connect_host(s_host, core_s, sc_conn, sa_conn, sh));
    CHECK_OK(s_host.mark_ready(sa_conn));
    Message tmp;
    CHECK_OK(core_s.recv(sc_conn, tmp));

    // ProcessRequest + server cannot submit surface.
    CHECK_REFUSED(s_host.submit_surface(sa_conn, Surface{}, Handle{}), Code::invalid);
    ProcessRequest req;
    req.op = ProcessOp::spawn;
    req.process_id = 7;
    req.executable = "/bin/true";
    req.held = true;
    CHECK_OK(s_host.request_process(sa_conn, req));
    CHECK_OK(core_s.recv(sc_conn, tmp));
    CHECK(tmp.kind == MessageKind::process_request && tmp.process_request.process_id == 7);

    // Channel queuing + drain refuses new open + refuses handover until flushed.
    Channel ch_open{ChannelOp::open, 5, "vault", "", {}};
    Channel ch_data{ChannelOp::data, 5, "vault", "", {'a', 'b'}};
    Channel ch_close{ChannelOp::close, 5, "vault", "swap", {}};
    CHECK_OK(s_host.queue_channel(ch_open));
    CHECK_OK(s_host.queue_channel(ch_data));
    CHECK_OK(s_host.begin_drain());
    CHECK(s_host.phase() == AppPhase::draining);
    CHECK_REFUSED(s_host.queue_channel(Channel{ChannelOp::open, 6, "new", "", {}}), Code::invalid);
    CHECK_REFUSED(s_host.emit_handover(sa_conn, 1, {'x'}), Code::invalid);

    CHECK_OK(s_host.queue_channel(ch_close));
    CHECK_OK(s_host.flush_channels(sa_conn));
    CHECK(s_host.pending_outbound_count() == 0);
    for (int i = 0; i < 3; ++i) {
        CHECK_OK(core_s.recv(sc_conn, tmp));
        CHECK(tmp.kind == MessageKind::channel && tmp.channel.id == 5);
    }
    CHECK_OK(s_host.emit_handover(sa_conn, 1, {'f', 'i', 'n'}));
    CHECK(s_host.phase() == AppPhase::handed_over);
    CHECK_OK(core_s.recv(sc_conn, tmp));
    CHECK(tmp.kind == MessageKind::handover && tmp.handover.generation == 1);

    // Window side: FrameTick, Surface + handle, non-rescue Input, and server-only process refusal.
    HostConfig wcfg;
    wcfg.side = Side::window;
    wcfg.manifest = default_manifest();
    AppHost w_host(wcfg);
    Session core_w(Role::core);
    Handle wc_conn, wa_conn;
    Hello wh;
    CHECK_OK(connect_host(w_host, core_w, wc_conn, wa_conn, wh));
    CHECK_OK(w_host.mark_ready(wa_conn));
    CHECK_OK(core_w.recv(wc_conn, tmp));
    CHECK_REFUSED(w_host.request_process(wa_conn, req), Code::invalid);

    Handle surf_a, surf_b;
    CHECK_OK(local_pair(surf_a, surf_b));
    Surface surf{12, 800, 600, 2.0f, SurfaceKind::shm, 3200, 1};
    CHECK_OK(w_host.submit_surface(wa_conn, surf, std::move(surf_b)));
    CHECK_OK(core_w.recv(wc_conn, tmp));
    CHECK(tmp.kind == MessageKind::surface && tmp.surface.frame_number == 12 && tmp.handle.valid());
}

void test_security_dso_abi_manifest_and_dispatch_hardening() {
    // 1. Bare filename, directory path, and symlink leaf must all be refused by AppModule::load.
    {
        const std::filesystem::path real_p(NEXUS_TEST_REAL_MODULE);
        const std::string bare = real_p.filename().string();
        AppModule bare_mod;
        CHECK_REFUSED(AppModule::load(bare, bare_mod), Code::invalid);
        CHECK(!bare_mod.valid());

#if defined(_WIN32)
        const auto pid = static_cast<unsigned long>(::_getpid());
#else
        const auto pid = static_cast<unsigned long>(::getpid());
#endif
        const auto tick = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const std::filesystem::path tmp_dir =
            std::filesystem::temp_directory_path() /
            ("nexus_runtime_sec_audit_dir-" + std::to_string(pid) + "-" + std::to_string(tick));
        struct TmpDirGuard {
            std::filesystem::path dir;
            ~TmpDirGuard() {
                std::error_code dec;
                std::filesystem::remove_all(dir, dec);
            }
        } tmp_guard{tmp_dir};
        std::error_code ec;
        std::filesystem::remove_all(tmp_dir, ec);
        std::filesystem::create_directories(tmp_dir, ec);
        AppModule dir_mod;
        CHECK_REFUSED(AppModule::load(tmp_dir.string(), dir_mod), Code::invalid);
        CHECK(!dir_mod.valid());

#if !defined(_WIN32)
        const std::filesystem::path sym_p = tmp_dir / "module_symlink.so";
        CHECK(::symlink(NEXUS_TEST_REAL_MODULE, sym_p.c_str()) == 0);
        AppModule sym_mod;
        CHECK_REFUSED(AppModule::load(sym_p.string(), sym_mod), Code::invalid);
        CHECK(!sym_mod.valid());
#endif
        std::filesystem::remove_all(tmp_dir, ec);
    }

    // 2. Oversized manifest array count, oversized app_version, and unreadable written version refused cleanly.
    {
        const std::uint32_t v1 = 1u;
        NexusAppManifest huge_cnt{};
        huge_cnt.struct_size = static_cast<std::uint32_t>(sizeof(NexusAppManifest));
        huge_cnt.abi_version = NEXUS_APP_ABI_VERSION;
        huge_cnt.core_major = nexus::core::interface::kInterfaceMajor;
        huge_cnt.core_minor = nexus::core::interface::kInterfaceMinor;
        huge_cnt.app_version = "1.0.0";
        huge_cnt.record_versions_read = &v1;
        huge_cnt.record_versions_read_count = std::numeric_limits<std::size_t>::max() / 2u;
        huge_cnt.record_versions_written = &v1;
        huge_cnt.record_versions_written_count = 1u;
        huge_cnt.record_write = 1u;
        AppManifest parsed;
        CHECK_REFUSED(nexus::app::runtime::manifest_from_c(&huge_cnt, parsed), Code::invalid);

        const std::string long_ver(300u, 'v');
        NexusAppManifest long_ver_m = huge_cnt;
        long_ver_m.record_versions_read_count = 1u;
        long_ver_m.app_version = long_ver.c_str();
        CHECK_REFUSED(nexus::app::runtime::manifest_from_c(&long_ver_m, parsed), Code::invalid);

        AppManifest bad_written = default_manifest();
        bad_written.record_versions_read = {1u};
        bad_written.record_versions_written = {1u, 99u};
        bad_written.record_write = 1u;
        CHECK_REFUSED(nexus::app::runtime::check_app_manifest(
                          bad_written, bad_written.core_major, bad_written.core_minor, 0),
                      Code::invalid);
    }

    // 3. Undersized NexusAppRunOptions must fail without writing error_buf out of bounds.
#if !defined(_WIN32)
    {
        void* raw = ::dlopen(NEXUS_TEST_REAL_MODULE, RTLD_NOW | RTLD_LOCAL);
        CHECK(raw != nullptr);
        NexusAppRunFn run_srv = nullptr;
        void* sym = ::dlsym(raw, NEXUS_APP_SYM_RUN_SERVER);
        CHECK(sym != nullptr);
        std::memcpy(&run_srv, &sym, sizeof(run_srv));
        struct SmallOptionsPrefix {
            std::uint32_t struct_size;
            std::uint32_t abi_version;
        } small_opts{static_cast<std::uint32_t>(sizeof(SmallOptionsPrefix)), NEXUS_APP_ABI_VERSION};
        const int rc = run_srv(reinterpret_cast<NexusAppRunOptions*>(&small_opts));
        CHECK(rc == static_cast<int>(Code::invalid));
        ::dlclose(raw);
    }
#endif

    // 4. AppHost refuses handover for the opposite side and inbound channel id 0.
    {
        HostConfig cfg;
        cfg.side = Side::server;
        cfg.manifest = default_manifest();
        AppHost host(cfg);
        Session core_sess(Role::core);
        Handle core_conn, app_conn;
        Hello h;
        CHECK_OK(connect_host(host, core_sess, core_conn, app_conn, h));

        TestHandler handler;
        Message wrong_ho;
        wrong_ho.kind = MessageKind::handover;
        wrong_ho.handover.side = Side::window;
        wrong_ho.handover.generation = 1;
        CHECK_REFUSED(host.dispatch_message(wrong_ho, handler), Code::invalid);
        CHECK(!host.handover_adopted());
        CHECK(host.phase() == AppPhase::refused);

        AppHost ch_host(cfg);
        Session ch_core(Role::core);
        Handle cc, ca;
        Hello ch_h;
        CHECK_OK(connect_host(ch_host, ch_core, cc, ca, ch_h));
        CHECK_OK(ch_host.mark_ready(ca));
        Message bad_ch;
        bad_ch.kind = MessageKind::channel;
        bad_ch.channel.op = ChannelOp::data;
        bad_ch.channel.id = 0;
        bad_ch.channel.name = "bad";
        CHECK_REFUSED(ch_host.dispatch_message(bad_ch, handler), Code::invalid);
        CHECK(ch_host.channels().empty());
        CHECK(ch_host.phase() == AppPhase::refused);
    }
}

void test_rescue_chord_double_guard_and_zero_sleep_deadlines() {
    HostConfig cfg;
    cfg.side = Side::window;
    cfg.manifest = default_manifest();
    cfg.heartbeat_timeout_ms = 500;
    cfg.initial_now_ms = 1000;

    AppHost host(cfg);
    Session core_sess(Role::core);
    Handle core_conn, app_conn;
    Hello h;
    CHECK_OK(connect_host(host, core_sess, core_conn, app_conn, h, 1000));
    CHECK_OK(host.mark_ready(app_conn, "win", 1000));
    Message wire;
    CHECK_OK(core_sess.recv(core_conn, wire));

    // Normal beats within window advance timestamps cleanly without any sleep().
    CHECK_OK(host.send_heartbeat(app_conn, 1, 1300));
    CHECK_OK(core_sess.recv(core_conn, wire));

    Message beat_in;
    beat_in.kind = MessageKind::heartbeat;
    beat_in.heartbeat.side = Side::window;
    beat_in.heartbeat.round = 2;
    CHECK_OK(core_sess.send(core_conn, beat_in));
    TestHandler handler;
    CHECK_OK(host.recv_once(app_conn, handler, 1400));
    CHECK(handler.beats.size() == 1 && handler.beats[0] == 2);

    // Core session refuses sending rescue chord onto wire.
    Message rescue;
    rescue.kind = MessageKind::input;
    rescue.input.kind = InputKind::key_down;
    rescue.input.modifiers = cfg.limits.rescue.modifiers;
    rescue.input.key_code = cfg.limits.rescue.key_code;
    rescue.input.key_sym = cfg.limits.rescue.key_sym;
    CHECK_REFUSED(core_sess.send(core_conn, rescue), Code::invalid);

    // Normal non-rescue input is delivered cleanly.
    Message normal;
    normal.kind = MessageKind::input;
    normal.input.kind = InputKind::key_down;
    normal.input.key_code = 0x04;
    normal.input.key_sym = 'a';
    CHECK_OK(core_sess.send(core_conn, normal));
    CHECK_OK(host.recv_once(app_conn, handler, 1500));
    CHECK(handler.inputs.size() == 1 && handler.inputs[0].key_sym == 'a');

    // Defense-in-depth guard inside AppHost refuses injected rescue chord before handler delivery.
    CHECK_REFUSED(host.dispatch_message(rescue, handler, 1550), Code::invalid);
    CHECK(handler.inputs.size() == 1);
    CHECK(host.phase() == AppPhase::refused);

    // Separate instance checking heartbeat deadline expiry at now_ms > last_beat + 500ms (zero sleep).
    AppHost dl_host(cfg);
    Session dl_core(Role::core);
    Handle dc, da;
    Hello dh;
    CHECK_OK(connect_host(dl_host, dl_core, dc, da, dh, 1000));
    CHECK_OK(dl_host.mark_ready(da, "dl", 1000));
    CHECK_OK(dl_core.recv(dc, wire));
    CHECK_OK(dl_host.check_deadline(1500));
    CHECK_REFUSED(dl_host.send_heartbeat(da, 99, 1501), Code::closed);
    CHECK(dl_host.phase() == AppPhase::refused);
}


void test_a1_hardening_lent_dedup_manifest_and_adopt_deadline() {
    // 1. Empty record_versions_read or missing record_write is refused by check_app_manifest.
    AppManifest empty_reads = default_manifest();
    empty_reads.record_versions_read.clear();
    CHECK_REFUSED(check_app_manifest(empty_reads, empty_reads.core_major, empty_reads.core_minor, 0), Code::invalid);

    AppManifest zero_write = default_manifest();
    zero_write.record_write = 0;
    CHECK_REFUSED(check_app_manifest(zero_write, zero_write.core_major, zero_write.core_minor, 0), Code::invalid);

    AppManifest unfloored_write = default_manifest();
    unfloored_write.record_versions_read = {1u};
    unfloored_write.record_write = 2u;
    CHECK_REFUSED(check_app_manifest(unfloored_write, unfloored_write.core_major, unfloored_write.core_minor, 0),
                  Code::invalid);

    // 2. Duplicate ProcessNoticeOp::lent for the same process_id does NOT inflate held_adopted_.
    HostConfig cfg;
    cfg.side = Side::server;
    cfg.manifest = default_manifest();
    cfg.expected_held = 2;
    AppHost host(cfg);
    Session core_sess(Role::core);
    Handle core_conn, app_conn;
    Hello hello;
    CHECK_OK(connect_host(host, core_sess, core_conn, app_conn, hello));

    TestHandler handler;
    for (int dup = 0; dup < 2; ++dup) {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        Message pn;
        pn.kind = MessageKind::process_notice;
        pn.process_notice.op = ProcessNoticeOp::lent;
        pn.process_notice.process_id = 777;
        pn.handle = std::move(b);
        CHECK_OK(core_sess.send(core_conn, pn));
        CHECK_OK(host.recv_once(app_conn, handler));
    }
    CHECK(host.held_adopted() == 1);
    CHECK(!host.can_mark_ready());
    CHECK_REFUSED(host.mark_ready(app_conn, "dup-777"), Code::invalid);

    // Distinct second process_id unlocks ready.
    {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        Message pn;
        pn.kind = MessageKind::process_notice;
        pn.process_notice.op = ProcessNoticeOp::lent;
        pn.process_notice.process_id = 778;
        pn.handle = std::move(b);
        CHECK_OK(core_sess.send(core_conn, pn));
        CHECK_OK(host.recv_once(app_conn, handler));
    }
    CHECK(host.held_adopted() == 2 && host.can_mark_ready());

#if !defined(_WIN32)
    // 3. Stalled pre-ready adoption in AppModule::run exits cleanly within deadline instead of hanging forever.
    AppModule mod;
    CHECK_OK(AppModule::load(NEXUS_TEST_REAL_MODULE, mod));
    Handle stall_core, stall_app;
    CHECK_OK(local_pair(stall_core, stall_app));
    Status stall_st;
    std::thread srv([&]() {
        stall_st = mod.run(Side::server, stall_app, /*expect_handover=*/true, /*expected_held=*/1u,
                           /*heartbeat_timeout_ms=*/60u);
    });
    Session stall_sess(Role::core);
    Hello stall_hello;
    CHECK_OK(stall_sess.accept_hello(stall_core, stall_hello));
    // Intentionally never send handover or lent descriptor; srv must time out promptly.
    srv.join();
    CHECK(!stall_st.ok());
    CHECK(stall_st.what.find("deadline") != std::string::npos);
#endif
}

}  // namespace

int main() {
    test_loader_and_manifest_refusals();
    test_additive_rollback_compatibility();
    test_dlopen_server_and_window_end_to_end();
    test_early_ready_refusal_and_handle_adoption();
    test_channels_processes_surfaces_and_swap_drain();
    test_security_dso_abi_manifest_and_dispatch_hardening();
    test_rescue_chord_double_guard_and_zero_sleep_deadlines();
    test_a1_hardening_lent_dedup_manifest_and_adopt_deadline();
    return check::finish("app_runtime_test");
}
