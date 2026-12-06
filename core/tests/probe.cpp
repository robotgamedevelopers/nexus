// The probe: one program that refers to every part of core, so the libraries it loads are what core needs
// (build_unit_core_inputs reads them from it). Run, it only prints core's status names.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "boot/boot.h"
#include "crypto/crypto.h"
#include "link/link.h"
#include "platform/platform.h"
#include "record/record.h"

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
        process.poll(ended, status);
        process.kill_group();
        process.wait(status);
        Handle h;
        listener.accept(h);
        nexus::core::boot::system_clock().now_ms();
        nexus::core::record::CoreRecord rec;
        nexus::core::record::validate(rec);
    }
    std::printf("nexus core probe: %d parts, %s\n", present, code_name(Code::ok));
    return present == 26 ? 0 : 1;
}
