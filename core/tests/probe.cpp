// The probe: calls every part of core L1-L7 so build_unit_core_inputs audits core's whole closure.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "boot/boot.h"
#include "crypto/crypto.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/platform.h"
#include "record/record.h"
#include "supervisor/adapters.h"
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
    aes.init(k, sizeof(k));
    aes.encrypt_block(buf, buf);
    aes.decrypt_block(buf, buf);
    ocb.init(k, sizeof(k));
    ocb.seal(n, nullptr, 0, buf, 16, buf, tag);
    ocb.open(n, nullptr, 0, buf, 16, tag, buf);
    session.init(k, sizeof(k));
    std::vector<std::uint8_t> pkt;
    std::uint64_t seq = 0;
    session.seal_mosh(1, buf, 16, pkt);
    session.open_mosh(pkt.data(), pkt.size(), seq, pkt);
    return 0;
}

}  // namespace

int main(int argc, char**) {
    const std::uintptr_t parts[] = {
        reinterpret_cast<std::uintptr_t>(&durable_replace), reinterpret_cast<std::uintptr_t>(&read_file),
        reinterpret_cast<std::uintptr_t>(&Lock::try_acquire), reinterpret_cast<std::uintptr_t>(&Process::spawn),
        reinterpret_cast<std::uintptr_t>(&self_path), reinterpret_cast<std::uintptr_t>(&Listener::listen),
        reinterpret_cast<std::uintptr_t>(&connect_local), reinterpret_cast<std::uintptr_t>(&local_pair),
        reinterpret_cast<std::uintptr_t>(&write_all), reinterpret_cast<std::uintptr_t>(&read_some),
        reinterpret_cast<std::uintptr_t>(&send_handle), reinterpret_cast<std::uintptr_t>(&recv_handle),
        reinterpret_cast<std::uintptr_t>(&durable_make_directory), reinterpret_cast<std::uintptr_t>(&standard_handle),
        reinterpret_cast<std::uintptr_t>(&environment_value), reinterpret_cast<std::uintptr_t>(&environment_entries),
        reinterpret_cast<std::uintptr_t>(&process_group_id),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::verb), reinterpret_cast<std::uintptr_t>(&nexus::core::boot::launch),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::install), reinterpret_cast<std::uintptr_t>(&nexus::core::boot::install_boot),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::mark_good), reinterpret_cast<std::uintptr_t>(&nexus::core::boot::service_text),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::encode), reinterpret_cast<std::uintptr_t>(&nexus::core::record::decode),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::load), reinterpret_cast<std::uintptr_t>(&nexus::core::record::save),
        reinterpret_cast<std::uintptr_t>(&nexus::core::record::update), reinterpret_cast<std::uintptr_t>(&nexus::core::record::load_config),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::secure_zero), reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::constant_time_equal),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::mosh_nonce_value), reinterpret_cast<std::uintptr_t>(&probe_crypto),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::code_name), reinterpret_cast<std::uintptr_t>(&nexus::core::link::resolve_host_address),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::bootstrap), reinterpret_cast<std::uintptr_t>(&nexus::core::link::encode_instruction),
        reinterpret_cast<std::uintptr_t>(&nexus::core::link::decode_diff), reinterpret_cast<std::uintptr_t>(&nexus::core::link::Aes256OcbCipher::create),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::state_name), reinterpret_cast<std::uintptr_t>(&nexus::core::held::check_install_origin),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::install),
        reinterpret_cast<std::uintptr_t>(&iface::schema_build), reinterpret_cast<std::uintptr_t>(&iface::check_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::encode_manifest), reinterpret_cast<std::uintptr_t>(&iface::decode_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::encode_message), reinterpret_cast<std::uintptr_t>(&iface::decode_message),
        reinterpret_cast<std::uintptr_t>(&iface::is_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::hash_package),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::valid_build_id),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::default_verifier),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::place_package),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::backend_name),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::validate_geometry),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::is_platform_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&nexus::core::window::to_interface_input),
    };
    int present = 0;
    for (std::uintptr_t p : parts) present += p != 0 ? 1 : 0;
    if (argc > 1) {
        Lock lock; Process process; Listener listener; ExitStatus status; bool ended = false;
        process.poll(ended, status); process.kill_group(); process.wait(status);
        Handle h; listener.accept(h);
        nexus::core::boot::system_clock().now_ms();
        nexus::core::link::UdpSocket sock; sock.open_client();
        nexus::core::held::Manager mgr;
        nexus::core::supervisor::CoreRecordStoreAdapter rec_store(".");
        nexus::core::supervisor::CoreHeldTableAdapter held_table(".");
        nexus::core::supervisor::CoreHeldHostAdapter held_host(mgr);
        nexus::core::supervisor::InterfaceAppPeer peer({}, {});
        nexus::core::supervisor::Supervisor sup(".", rec_store, held_host, peer, nexus::core::boot::system_clock());
        sup.start(); sup.step(); sup.on_frame_tick(); sup.snapshot();
        nexus::core::window::Presenter win_p;
        if (!win_p.open(nexus::core::window::WindowOptions{}).ok()) return 2;
        win_p.close();
    }
    std::printf("nexus core probe: %d parts, %s\n", present, code_name(Code::ok));
    return present == 57 ? 0 : 1;
}
