// The probe: one program that refers to every part of core (so build_unit_core_inputs inspects core's full dynamic
// library closure) and exercises every layer checking every Status return.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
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

using namespace nexus::core;
using platform::Code;
using platform::Status;

namespace {

#define PROBE_OK(expr)                                                                            \
    do {                                                                                          \
        const auto probe_s_ = (expr);                                                             \
        if (!probe_s_.ok()) {                                                                     \
            std::fprintf(stderr, "probe failed at %s:%d (%s): %s\n", __FILE__, __LINE__, #expr,   \
                         probe_s_.what.c_str());                                                  \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)

#define PROBE_TRUE(cond)                                                                          \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "probe check failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)

int probe_crypto_and_pq() {
    crypto::AesBlockCipher aes;
    crypto::AesOcb ocb;
    crypto::OcbSession session;
    const std::uint8_t k[32] = {1, 2, 3, 4};
    const std::uint8_t n[12] = {5, 6, 7, 8};
    std::uint8_t pt[16] = {9, 10, 11, 12};
    std::uint8_t blk[16] = {};
    std::uint8_t ct[16] = {};
    std::uint8_t dec[16] = {};
    std::uint8_t tag[16] = {};
    PROBE_OK(aes.init(k, sizeof(k)));
    PROBE_OK(aes.encrypt_block(pt, blk));
    PROBE_OK(aes.decrypt_block(blk, dec));
    PROBE_TRUE(std::memcmp(pt, dec, sizeof(pt)) == 0);
    PROBE_OK(ocb.init(k, sizeof(k)));
    PROBE_OK(ocb.seal(n, nullptr, 0, pt, sizeof(pt), ct, tag));
    PROBE_OK(ocb.open(n, nullptr, 0, ct, sizeof(ct), tag, dec));
    PROBE_TRUE(std::memcmp(pt, dec, sizeof(pt)) == 0);
    PROBE_OK(session.init(k, sizeof(k)));
    std::vector<std::uint8_t> pkt, unsealed;
    std::uint64_t seq = 0;
    PROBE_OK(session.seal_mosh(1, pt, sizeof(pt), pkt));
    PROBE_OK(session.open_mosh(pkt.data(), pkt.size(), seq, unsealed));
    PROBE_TRUE(seq == 1 && unsealed.size() == sizeof(pt) && std::memcmp(unsealed.data(), pt, sizeof(pt)) == 0);

    std::array<std::uint8_t, crypto::kMlDsa65SeedBytes> seed{};
    seed[0] = 0x42u;
    crypto::Bytes pq_pk, pq_sk, pq_sig;
    PROBE_OK(crypto::mldsa65_keypair_from_seed(seed, pq_pk, pq_sk));
    PROBE_OK(crypto::mldsa65_sign_deterministic(pt, sizeof(pt), pq_sk.data(), pq_sk.size(), pq_sig));
    PROBE_TRUE(crypto::mldsa65_verify(pt, sizeof(pt), pq_sig.data(), pq_sig.size(), pq_pk.data(), pq_pk.size()));
    return 0;
}

class ProbeHeld final : public supervisor::HeldHost {
public: explicit ProbeHeld(held::Manager& mgr) : mgr_(mgr) {}
    std::vector<std::string> list_held() const override { return {}; }
    Status lend_to(supervisor::PairId) override { return Status{}; }
    Status activate(supervisor::PairId) override {
        held::Epoch ep = 0;
        return mgr_.begin_app(ep);
    }
    void revoke(supervisor::PairId) override {}
private: held::Manager& mgr_;
};

class ProbePeer final : public supervisor::AppPeer {
public: Status start_pair(supervisor::PairId, const std::string&, const std::string&, const std::vector<std::uint8_t>&) override { return Status{}; }
    Status stop_pair(supervisor::PairId) override { return Status{}; }
    Status request_handover(supervisor::PairId, std::vector<std::uint8_t>&) override { return Status{}; }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>&) override {}
};

int probe_runtime() {
    if (probe_crypto_and_pq() != 0) return 1;

    const std::string root = "probe_work";
    (void)platform::remove_tree(root);
    PROBE_OK(platform::durable_make_directory(root));

    platform::Lock lock;
    PROBE_OK(platform::Lock::try_acquire(root + "/probe.lock", lock));
    PROBE_OK(platform::durable_replace(root + "/note.txt", "ok", 2));
    std::string note;
    PROBE_OK(platform::read_file(root + "/note.txt", 16, note));
    PROBE_TRUE(note == "ok");

    platform::Handle a, b;
    PROBE_OK(platform::local_pair(a, b));
    interface::Session core_sess(interface::Role::core);
    interface::Session app_sess(interface::Role::application);
    interface::Hello hreq{interface::Side::window, interface::kInterfaceMajor, 0, interface::kInterfaceMinor, interface::schema_build(), 0, 1};
    interface::Message hello_msg{};
    hello_msg.kind = interface::MessageKind::hello;
    hello_msg.hello = hreq;
    PROBE_OK(app_sess.send(b, hello_msg));
    interface::Hello got_hello{};
    PROBE_OK(core_sess.accept_hello(a, got_hello));
    interface::Message hrep{};
    PROBE_OK(app_sess.recv(b, hrep));
    PROBE_TRUE(got_hello.side == interface::Side::window && hrep.hello_reply.accepted);

    link::Aes256OcbCipher link_cipher;
    std::vector<std::uint8_t> lkey(link::kAes256KeyBytes, 0x11u), lpkt, lplain;
    std::uint64_t dseq = 0;
    PROBE_OK(link::Aes256OcbCipher::create(lkey, link_cipher));
    const std::uint8_t msg[4] = {'p', 'i', 'n', 'g'};
    PROBE_OK(link_cipher.seal(1, msg, sizeof(msg), lpkt));
    PROBE_OK(link_cipher.open(lpkt.data(), lpkt.size(), dseq, lplain));
    PROBE_TRUE(dseq == 1 && lplain.size() == 4);

    supervisor::FileRecordStore store(root);
    PROBE_OK(store.init_survival());
    held::Manager held_mgr;
    PROBE_OK(held_mgr.open());
    ProbeHeld held_host(held_mgr);
    ProbePeer peer;

    rescue::DisplayRuntime runtime;
    window::WindowOptions wopts{};
    wopts.headless = true;
    wopts.rescue_width_px = 640;
    wopts.rescue_height_px = 400;
    PROBE_OK(runtime.open(wopts, 3, window::make_headless_backend_host()));

    supervisor::Options sopts{};
    sopts.headless = true;
    supervisor::Supervisor sup(root, store, held_host, peer, boot::system_clock(), sopts);
    PROBE_OK(sup.start());
    PROBE_TRUE(sup.snapshot().phase == supervisor::Phase::rescue);

    const char diag[] = "probe rescue diagnostic\r\n";
    runtime.feed_pty(reinterpret_cast<const std::uint8_t*>(diag), sizeof(diag) - 1);
    interface::FrameTick tick{};
    PROBE_OK(runtime.step_frame(sup, tick));
    PROBE_TRUE(runtime.rescue().active() && runtime.presenter().snapshot().rescue_active);

    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> rgba;
    PROBE_OK(runtime.presenter().readback_presented(rw, rh, rgba));
    PROBE_TRUE(rw == 640 && rh == 400 && rgba.size() == 640u * 400u * 4u);

    window::WindowEvent kev{};
    kev.kind = interface::InputKind::text;
    kev.text[0] = 'l'; kev.text[1] = 's'; kev.text_len = 2;
    PROBE_OK(runtime.presenter().inject_event(kev));
    bool had_ev = false;
    interface::Message out_msg{};
    window::OwnerId target = 99;
    std::vector<std::uint8_t> pty_bytes;
    PROBE_OK(runtime.route_next_input(had_ev, out_msg, target, pty_bytes));
    PROBE_TRUE(had_ev && target == window::kRescueOwner && pty_bytes.size() == 2 && pty_bytes[0] == 'l' && pty_bytes[1] == 's');

    runtime.close();
    PROBE_OK(held_mgr.shutdown());
    lock.release();
    PROBE_OK(platform::remove_tree(root));
    return 0;
}

}  // namespace

int main() {
    const std::uintptr_t parts[] = {
        reinterpret_cast<std::uintptr_t>(&platform::durable_replace),
        reinterpret_cast<std::uintptr_t>(&platform::read_file),
        reinterpret_cast<std::uintptr_t>(&platform::Lock::try_acquire),
        reinterpret_cast<std::uintptr_t>(&platform::Process::spawn),
        reinterpret_cast<std::uintptr_t>(&platform::self_path),
        reinterpret_cast<std::uintptr_t>(&platform::Listener::listen),
        reinterpret_cast<std::uintptr_t>(&platform::connect_local),
        reinterpret_cast<std::uintptr_t>(&platform::local_pair),
        reinterpret_cast<std::uintptr_t>(&platform::write_all_timeout),
        reinterpret_cast<std::uintptr_t>(&platform::read_some_timeout),
        reinterpret_cast<std::uintptr_t>(&platform::send_handle),
        reinterpret_cast<std::uintptr_t>(&platform::recv_handle),
        reinterpret_cast<std::uintptr_t>(&platform::durable_make_directory),
        reinterpret_cast<std::uintptr_t>(&platform::standard_handle),
        reinterpret_cast<std::uintptr_t>(&platform::environment_value),
        reinterpret_cast<std::uintptr_t>(&platform::environment_entries),
        reinterpret_cast<std::uintptr_t>(&platform::process_group_id),
        reinterpret_cast<std::uintptr_t>(&boot::verb),
        reinterpret_cast<std::uintptr_t>(&boot::launch),
        reinterpret_cast<std::uintptr_t>(&boot::install),
        reinterpret_cast<std::uintptr_t>(&boot::install_boot),
        reinterpret_cast<std::uintptr_t>(&boot::mark_good),
        reinterpret_cast<std::uintptr_t>(&boot::service_text),
        reinterpret_cast<std::uintptr_t>(&record::encode),
        reinterpret_cast<std::uintptr_t>(&record::decode),
        reinterpret_cast<std::uintptr_t>(&record::load),
        reinterpret_cast<std::uintptr_t>(&record::save),
        reinterpret_cast<std::uintptr_t>(&record::update),
        reinterpret_cast<std::uintptr_t>(&record::load_config),
        reinterpret_cast<std::uintptr_t>(&crypto::secure_zero),
        reinterpret_cast<std::uintptr_t>(&crypto::constant_time_equal),
        reinterpret_cast<std::uintptr_t>(&crypto::mosh_nonce_value),
        reinterpret_cast<std::uintptr_t>(&crypto::verify_app_signature),
        reinterpret_cast<std::uintptr_t>(&link::code_name),
        reinterpret_cast<std::uintptr_t>(&link::resolve_host_address),
        reinterpret_cast<std::uintptr_t>(&link::bootstrap),
        reinterpret_cast<std::uintptr_t>(&link::encode_instruction),
        reinterpret_cast<std::uintptr_t>(&link::decode_diff),
        reinterpret_cast<std::uintptr_t>(&link::Aes256OcbCipher::create),
        reinterpret_cast<std::uintptr_t>(&held::state_name),
        reinterpret_cast<std::uintptr_t>(&platform::DynamicLibrary::open),
        reinterpret_cast<std::uintptr_t>(&held::check_install_origin),
        reinterpret_cast<std::uintptr_t>(&held::check_live_install_origin),
        reinterpret_cast<std::uintptr_t>(&held::install),
        reinterpret_cast<std::uintptr_t>(&interface::schema_build),
        reinterpret_cast<std::uintptr_t>(&interface::check_manifest),
        reinterpret_cast<std::uintptr_t>(&interface::encode_manifest),
        reinterpret_cast<std::uintptr_t>(&interface::decode_manifest),
        reinterpret_cast<std::uintptr_t>(&interface::encode_message),
        reinterpret_cast<std::uintptr_t>(&interface::decode_message),
        reinterpret_cast<std::uintptr_t>(&interface::is_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&supervisor::hash_package),
        reinterpret_cast<std::uintptr_t>(&supervisor::valid_build_id),
        reinterpret_cast<std::uintptr_t>(&supervisor::default_verifier),
        reinterpret_cast<std::uintptr_t>(&supervisor::application_library_name),
        reinterpret_cast<std::uintptr_t>(&supervisor::place_package),
        reinterpret_cast<std::uintptr_t>(&supervisor::place_application),
        reinterpret_cast<std::uintptr_t>(&supervisor::recovery_verb),
        reinterpret_cast<std::uintptr_t>(&rescue::resolve_rgb),
        reinterpret_cast<std::uintptr_t>(&rescue::compute_layout),
        reinterpret_cast<std::uintptr_t>(&rescue::banner_from_snapshot),
        reinterpret_cast<std::uintptr_t>(&rescue::format_banner_lines),
        reinterpret_cast<std::uintptr_t>(&rescue::render_frame),
        reinterpret_cast<std::uintptr_t>(&rescue::encode_key),
        reinterpret_cast<std::uintptr_t>(&window::backend_name),
        reinterpret_cast<std::uintptr_t>(&window::validate_geometry),
        reinterpret_cast<std::uintptr_t>(&window::is_platform_rescue_chord),
        reinterpret_cast<std::uintptr_t>(&window::to_interface_input),
    };
    int present = 0;
    for (std::uintptr_t p : parts) present += p != 0 ? 1 : 0;
    if (present != static_cast<int>(sizeof(parts) / sizeof(parts[0]))) return 1;
    if (probe_runtime() != 0) return 1;
    std::printf("nexus core probe: %d parts, %s\n", present, platform::code_name(Code::ok));
    return 0;
}
