// The probe: one program that refers to every part of core, so the libraries it loads are what core needs
// (build_unit_core_inputs reads them from it). Run, it only prints core's status names.
#include <cstdint>
#include <cstdio>

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h" 
#include "platform/platform.h"
#include "record/record.h"

using namespace nexus::core::platform;
namespace iface = nexus::core::interface;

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
    }
    std::printf("nexus core probe: %d parts, %s\n", present, code_name(Code::ok));
    return present == 36 ? 0 : 1;
}
