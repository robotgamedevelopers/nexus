// The probe: one program that refers to every part of core, so the libraries it loads are what core needs
// (build_unit_core_inputs reads them from it). Run, it only prints core's status names.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "boot/boot.h"
#include "crypto/crypto.h"
#include "crypto/pq_sign.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/platform.h"
#include "record/record.h"
#include "rescue/rescue.h"
#include "supervisor/supervisor.h"
#include "window/window.h" 

using namespace nexus::core::platform;
namespace iface = nexus::core::interface;

namespace {

int probe_crypto() {
    nexus::core::crypto::AesBlockCipher aes;
    nexus::core::crypto::AesOcb ocb;
    nexus::core::crypto::OcbSession session;
    const std::uint8_t k[32] = {};
    const std::uint8_t n[12] = {};
    std::uint8_t buf[16] = {};
    std::uint8_t tag[16] = {};
    // Symbol-retention probe only; results intentionally discarded.
    (void)aes.init(k, sizeof(k));
    (void)aes.encrypt_block(buf, buf);
    (void)aes.decrypt_block(buf, buf);
    (void)ocb.init(k, sizeof(k));
    (void)ocb.seal(n, nullptr, 0, buf, 16, buf, tag);
    (void)ocb.open(n, nullptr, 0, buf, 16, tag, buf);
    (void)session.init(k, sizeof(k));
    std::vector<std::uint8_t> pkt;
    std::uint64_t seq = 0;
    (void)session.seal_mosh(1, buf, 16, pkt);
    (void)session.open_mosh(pkt.data(), pkt.size(), seq, pkt);
    return 0;
}

class ProbeHeld : public nexus::core::supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return {}; }
    Status lend_to(nexus::core::supervisor::PairId) override { return Status{}; }
    Status activate(nexus::core::supervisor::PairId) override { return Status{}; }
    void revoke(nexus::core::supervisor::PairId) override {}
};

class ProbePeer : public nexus::core::supervisor::AppPeer {
public:
    Status start_pair(nexus::core::supervisor::PairId, const std::string&, const std::string&,
                      const std::vector<std::uint8_t>&) override {
        return Status{};
    }
    Status stop_pair(nexus::core::supervisor::PairId) override { return Status{}; }
    Status request_handover(nexus::core::supervisor::PairId, std::vector<std::uint8_t>&) override { return Status{}; }
    void send_frame_tick(nexus::core::supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(nexus::core::supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(nexus::core::supervisor::PairId, bool) override {}
    void poll_events(std::vector<nexus::core::supervisor::AppEvent>&) override {}
};

}  // namespace

int main(int argc, char**) {
    const std::uintptr_t parts[] = {
        reinterpret_cast<std::uintptr_t>(&durable_replace),
        reinterpret_cast<std::uintptr_t>(&read_file),
        reinterpret_cast<std::uintptr_t>(&Lock::try_acquire),
        reinterpret_cast<std::uintptr_t>(&Process::spawn),
        reinterpret_cast<std::uintptr_t>(&self_path),
        reinterpret_cast<std::uintptr_t>(&Listener::listen),
        reinterpret_cast<std::uintptr_t>(&connect_local),
        reinterpret_cast<std::uintptr_t>(&local_pair),
        reinterpret_cast<std::uintptr_t>(&write_all),
        reinterpret_cast<std::uintptr_t>(&read_some),
        reinterpret_cast<std::uintptr_t>(&send_handle),
        reinterpret_cast<std::uintptr_t>(&recv_handle),
        reinterpret_cast<std::uintptr_t>(&durable_make_directory),
        reinterpret_cast<std::uintptr_t>(&standard_handle),
        reinterpret_cast<std::uintptr_t>(&environment_value),
        reinterpret_cast<std::uintptr_t>(&environment_entries),
        reinterpret_cast<std::uintptr_t>(&process_group_id),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::verb),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::launch),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::install),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::install_boot),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::mark_good),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::service_text),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::encode),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::decode),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::load),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::save),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::update),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::load_config),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::secure_zero),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::constant_time_equal),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::mosh_nonce_value),
        reinterpret_cast<std::uintptr_t>(&probe_crypto),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::code_name),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::resolve_host_address),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::bootstrap),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::encode_instruction),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::decode_diff),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::Aes256OcbCipher::create),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::state_name),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::check_install_origin),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::install),
        reinterpret_cast<std::uintptr_t>(&iface::schema_build),
        reinterpret_cast<std::uintptr_t>(&iface::check_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::encode_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::decode_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::encode_message),
        reinterpret_cast<std::uintptr_t>(&iface::decode_message),
        reinterpret_cast<std::uintptr_t>(&iface::is_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::hash_package),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::valid_build_id),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::default_verifier),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::place_package),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::recovery_verb),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::verify_app_signature),
        reinterpret_cast<std::uintptr_t>(&nexus::core::rescue::resolve_rgb),
        reinterpret_cast<std::uintptr_t>(&nexus::core::rescue::compute_layout),
        reinterpret_cast<std::uintptr_t>(&nexus::core::rescue::banner_from_snapshot),
        reinterpret_cast<std::uintptr_t>(&nexus::core::rescue::format_banner_lines),
        reinterpret_cast<std::uintptr_t>(&nexus::core::rescue::render_frame),
        reinterpret_cast<std::uintptr_t>(&nexus::core::rescue::encode_key),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::backend_name),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::validate_geometry),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::is_platform_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::to_interface_input),
    };
    int present = 0;
    for (std::uintptr_t p : parts) present += p != 0 ? 1 : 0;
    if (argc > 1) {
        // Destroying these runs the rest of each class (release, drop, close, zeroize).
        Lock lock;
        Process process;
        Listener listener;
        ExitStatus status;
        bool ended = false;
        // Symbol-retention probe on unspawned/unconnected objects; results intentionally discarded.
        (void)process.poll(ended, status);
        (void)process.kill_group();
        (void)process.wait(status);
        Handle h;
        (void)listener.accept(h);
        nexus::core::boot::system_clock().now_ms();
        nexus::core::record::CoreRecord rec;
        (void)nexus::core::record::validate(rec);
        nexus::core::link::UdpSocket sock;
        (void)sock.open_client();
        nexus::core::link::Endpoint ep{"127.0.0.1", 1};
        std::uint8_t byte = 0;
        (void)sock.send(ep, &byte, 1);
        std::vector<std::uint8_t> pkt;
        bool got = false;
        (void)sock.receive(ep, pkt, got);
        sock.close();
        nexus::core::held::Manager manager;
        nexus::core::held::Epoch ep_held = 0;
        (void)manager.open();
        (void)manager.begin_app(ep_held);
        (void)manager.shutdown();
        iface::Session session(iface::Role::core);
        iface::Message msg;
        (void)session.send(h, msg);
        (void)session.recv(h, msg);
        iface::Hello hello;
        (void)session.accept_hello(h, hello);
        (void)session.client_handshake(h, hello);
        nexus::core::supervisor::FileRecordStore store(".");
        ProbeHeld held;
        ProbePeer peer;
        nexus::core::supervisor::Supervisor sup(".", store, held, peer, nexus::core::boot::system_clock());
        (void)sup.start();
        (void)sup.step();
        sup.on_frame_tick();
        auto snap = sup.snapshot();
        nexus::core::rescue::RescueSession rs;
        (void)rs.init(80, 24);
        rs.sync_supervisor(snap);
        std::vector<std::uint8_t> px(640u * 400u * 4u, 0);
        nexus::core::rescue::RenderTarget rt{px.data(), 640, 400, 640 * 4u, 1, nexus::core::rescue::RenderTarget::PixelFormat::bgra8};
        (void)rs.render(rt);
        nexus::core::window::Presenter win_p;
        (void)win_p.open(nexus::core::window::WindowOptions{});
        win_p.close();
    }
    std::printf("nexus core probe: %d parts, %s\n", present, code_name(Code::ok));
    return present == static_cast<int>(sizeof(parts) / sizeof(parts[0])) ? 0 : 1;
}
