// The probe: one program that refers to every part of core, so the libraries it loads are what core needs
// (build_unit_core_inputs reads them from it). Run, it only prints core's status names.
#include <cstdint>
#include <cstdio>

#include "boot/boot.h"
#include "crypto/pq_sign.h"
#include "held/held.h"
#include "interface/interface.h" 
#include "platform/platform.h"
#include "record/record.h"
#include "supervisor/supervisor.h" 

using namespace nexus::core::platform;
namespace iface = nexus::core::interface;

namespace {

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
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::state_name),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::check_install_origin),
        reinterpret_cast<std::uintptr_t>(&nexus::core::held::install),
        reinterpret_cast<std::uintptr_t>(&iface::schema_build), reinterpret_cast<std::uintptr_t>(&iface::check_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::encode_manifest), reinterpret_cast<std::uintptr_t>(&iface::decode_manifest),
        reinterpret_cast<std::uintptr_t>(&iface::encode_message), reinterpret_cast<std::uintptr_t>(&iface::decode_message),
        reinterpret_cast<std::uintptr_t>(&iface::is_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::hash_package),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::valid_build_id),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::default_verifier),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::place_package),
        reinterpret_cast<std::uintptr_t>(&nexus::core::supervisor::recovery_verb),
        reinterpret_cast<std::uintptr_t>(&nexus::core::crypto::verify_app_signature),
    };
    int present = 0;
    for (std::uintptr_t p : parts) present += p != 0 ? 1 : 0;
    if (argc > 1) {
        // Destroying these runs the rest of each class (release, drop, close).
        Lock lock;
        Process process;
        Listener listener;
        ExitStatus status;
        bool ended = false;
        process.poll(ended, status);
        process.kill_group();
        process.wait(status);
        Handle h;
        listener.accept(h);
        nexus::core::boot::system_clock().now_ms();
        nexus::core::record::CoreRecord rec;
        nexus::core::record::validate(rec);
        nexus::core::held::Manager manager;
        nexus::core::held::Epoch ep = 0;
        manager.open();
        manager.begin_app(ep);
        manager.shutdown();
        iface::Session session(iface::Role::core);
        iface::Message msg;
        session.send(h, msg);
        session.recv(h, msg);
        iface::Hello hello;
        session.accept_hello(h, hello);
        session.client_handshake(h, hello);
        nexus::core::supervisor::FileRecordStore store(".");
        ProbeHeld held;
        ProbePeer peer;
        nexus::core::supervisor::Supervisor sup(".", store, held, peer, nexus::core::boot::system_clock());
        sup.start();
        sup.step();
        sup.on_frame_tick();
        sup.snapshot();
    }
    std::printf("nexus core probe: %d parts, %s\n", present, code_name(Code::ok));
    return present == 42 ? 0 : 1;
}
