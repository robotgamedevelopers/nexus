// The probe: one program that refers to every part of core, so the libraries it loads are what core needs
// (build_unit_core_inputs reads them from it). Run, it only prints core's status names.
#include <cstdint>
#include <cstdio>

#include "boot/boot.h"
#include "interface/interface.h"
#include "platform/platform.h"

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
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::verb), reinterpret_cast<std::uintptr_t>(&nexus::core::boot::launch),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::install), reinterpret_cast<std::uintptr_t>(&nexus::core::boot::install_boot),
        reinterpret_cast<std::uintptr_t>(&nexus::core::boot::mark_good), reinterpret_cast<std::uintptr_t>(&nexus::core::boot::service_text),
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
        // Symbol-retention probe on unspawned/unconnected objects; results intentionally discarded.
        (void)process.poll(ended, status);
        (void)process.kill_group();
        (void)process.wait(status);
        Handle h;
        (void)listener.accept(h);
        nexus::core::boot::system_clock().now_ms();
        iface::Session session(iface::Role::core);
        iface::Message msg;
        (void)session.send(h, msg);
        (void)session.recv(h, msg);
        iface::Hello hello;
        (void)session.accept_hello(h, hello);
        (void)session.client_handshake(h, hello);
    }
    std::printf("nexus core probe: %d parts, %s\n", present, code_name(Code::ok));
    return present == 27 ? 0 : 1;
}
