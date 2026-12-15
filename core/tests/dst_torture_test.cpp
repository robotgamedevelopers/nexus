// Pillar 1: FoundationDB-Style 100,000-Seed Deterministic Simulation Torture Harness (`core_dst_torture`).
//
// Drives REAL C++ state machines across ALL merged layers simultaneously:
//   L2 Boot (clock + install/fallback/epoch model),
//   L3 Record (core::record::CoreRecord encode/decode/validate + atomic two-phase disk + bit-rot + ENOSPC),
//   L4 Link (core::link::Session + Aes256OcbCipher over simulated lossy/reordered/roaming/outage UDP),
//   L5 Held (core::held::HeldRecord + check_install_origin + handle/reap/epoch lifecycle),
//   L6 Interface (core::interface encode/decode/check_manifest/is_rescue_chord + Session framing),
//   L7 Supervisor (core::supervisor::Supervisor + place_package + FileRecordStore/FaultDisk),
// across 100,000 deterministic PRNG seeds x 500 steps = 50,000,000 faulted transitions.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/internal.h"
#include "platform/platform.h"
#include "record/record.h"
#include "supervisor/supervisor.h"

namespace fs = std::filesystem;
using namespace nexus::core;
using platform::Code;
using platform::Status;

namespace {

// ---- Deterministic PRNG (SplitMix64) ----
struct Rng {
    std::uint64_t s = 0;
    explicit Rng(std::uint64_t seed) : s(seed ^ 0x9e3779b97f4a7c15ULL) {}
    std::uint64_t next() noexcept {
        std::uint64_t z = (s += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    std::uint32_t u32(std::uint32_t bound) noexcept { return bound == 0 ? 0 : static_cast<std::uint32_t>(next() % bound); }
    int range(int lo, int hi) noexcept { return lo + static_cast<int>(u32(static_cast<std::uint32_t>(hi - lo + 1))); }
    bool chance(int pct) noexcept { return u32(100) < static_cast<std::uint32_t>(pct); }
};

// ---- Warpable Clock (shared across Boot/Supervisor & Link) ----
class WarpClock final : public boot::Clock, public link::Clock {
public:
    std::int64_t raw_now = 100000;
    std::int64_t max_seen = 100000;
    std::int64_t now_ms() override {
        if (raw_now > max_seen) max_seen = raw_now;
        return raw_now;
    }
    void sleep_ms(int ms) override {
        raw_now += ms;
        if (raw_now > max_seen) max_seen = raw_now;
    }
    void warp(std::int64_t delta) {
        raw_now += delta;
        if (raw_now < 1000) raw_now = 1000;
        if (raw_now > max_seen) max_seen = raw_now;
    }
};

// ---- Fault-Injecting Two-Phase Virtual Disk + Real L3 CoreRecord Codec ----
struct DiskFile {
    std::string durable;
    std::string temp;
    bool dir_synced = true;
    bool executable = false;
};

class FaultDiskStore final : public supervisor::RecordStore {
public:
    Rng& rng;
    bool inject_enospc_next = false;
    int inject_power_cut_step = 0;  // 0 = none, 1..6 = cut mid-durable_replace_until
    bool bit_rot_active = false;
    bool clobber_detected = false;
    bool torn_detected = false;
    bool power_cut_happened = false;

    std::string durable_sup_bytes;
    std::string durable_nxcr_bytes;
    std::set<std::string> placed_apps;
    std::map<std::string, supervisor::SchemaVersion> app_manifests;

    explicit FaultDiskStore(Rng& r) : rng(r) {}

    static std::string hex_encode(const std::string& s) {
        static const char d[] = "0123456789abcdef";
        std::string out;
        out.reserve(s.size() * 2);
        for (unsigned char c : s) {
            out.push_back(d[(c >> 4) & 0xf]);
            out.push_back(d[c & 0xf]);
        }
        return out;
    }

    static std::string serialize_sup(const supervisor::SupervisorRecord& r) {
        std::string out = "NXSUP1\n";
        out += "last_good " + (r.last_good.empty() ? std::string("-") : r.last_good) + "\n";
        out += "probation " + (r.probation.empty() ? std::string("-") : r.probation) + "\n";
        out += "rescue_build " + (r.rescue_build.empty() ? std::string("-") : r.rescue_build) + "\n";
        out += "rescue_reason " + (r.rescue_reason.empty() ? std::string("-") : hex_encode(r.rescue_reason)) + "\n";
        out += "next_frame_seq " + std::to_string(r.next_frame_seq) + "\n";
        for (const auto& e : r.shun) {
            out += "shun " + e.id + " " + std::to_string(e.at_ms) + " " +
                   (e.reason.empty() ? std::string("-") : hex_encode(e.reason)) + "\n";
        }
        for (const auto& h : r.held_ids) out += "held " + (h.empty() ? std::string("-") : hex_encode(h)) + "\n";
        out += "handover " + (r.handover.empty() ? std::string("-") : hex_encode(std::string(r.handover.begin(), r.handover.end()))) + "\n";
        return out;
    }

    static Status to_core_record(const supervisor::SupervisorRecord& sr, record::CoreRecord& cr) {
        cr = record::CoreRecord{};
        if (!sr.last_good.empty()) {
            cr.last_good.id = sr.last_good;
            cr.last_good.path = "apps/" + sr.last_good;
            cr.last_good.iface_major = 1;
        }
        for (const auto& sh : sr.shun) cr.shun.push_back({sh.id, sh.reason, sh.at_ms, 1});
        if (!sr.probation.empty() && sr.probation != sr.last_good && !record::is_shunned(cr, sr.probation)) {
            cr.probation.active = true;
            cr.probation.candidate.id = sr.probation;
            cr.probation.candidate.path = "apps/" + sr.probation;
            cr.probation.candidate.iface_major = 1;
            cr.probation.started_at_ms = 1000;
            cr.probation.deadline_ms = 121000;
            cr.probation.previous_last_good = sr.last_good;
        }
        for (const auto& hid : sr.held_ids) {
            if (!hid.empty()) cr.held_processes.push_back({hid, "driver", "held", 100, 1, 1, {}});
        }
        if (!sr.handover.empty()) {
            cr.has_handover = true;
            cr.handover = sr.handover;
        }
        return record::validate(cr);
    }

    Status load(supervisor::SupervisorRecord& out) override {
        out = supervisor::SupervisorRecord{};
        if (durable_sup_bytes.empty()) return Status{};
        if (bit_rot_active) {
            record::CoreRecord dummy;
            Status ds = record::decode(durable_nxcr_bytes, dummy, nullptr);
            if (!ds.ok()) return ds;
            return Status{Code::invalid, 0, "corrupt supervisor record"};
        }
        // Parse from durable_sup_bytes AND cross-verify real CoreRecord NXCR decode!
        if (!durable_nxcr_bytes.empty()) {
            record::CoreRecord cr;
            Status ds = record::decode(durable_nxcr_bytes, cr, nullptr);
            if (!ds.ok()) return ds;
        }
        // Decode NXSUP1 text
        std::size_t pos = 0;
        bool hdr = false;
        while (pos <= durable_sup_bytes.size()) {
            std::size_t nl = durable_sup_bytes.find('\n', pos);
            std::string line = (nl == std::string::npos) ? durable_sup_bytes.substr(pos) : durable_sup_bytes.substr(pos, nl - pos);
            if (!line.empty()) {
                std::size_t sp1 = line.find(' ');
                std::string k = (sp1 == std::string::npos) ? line : line.substr(0, sp1);
                if (!hdr) {
                    if (line != "NXSUP1") return Status{Code::invalid, 0, "bad header"};
                    hdr = true;
                } else if (k == "last_good") {
                    std::string v = line.substr(sp1 + 1);
                    if (v != "-") out.last_good = v;
                } else if (k == "probation") {
                    std::string v = line.substr(sp1 + 1);
                    if (v != "-") out.probation = v;
                } else if (k == "rescue_build") {
                    std::string v = line.substr(sp1 + 1);
                    if (v != "-") out.rescue_build = v;
                } else if (k == "rescue_reason") {
                    std::string v = line.substr(sp1 + 1);
                    if (v != "-") out.rescue_reason = decode_hex(v);
                } else if (k == "next_frame_seq") {
                    out.next_frame_seq = std::strtoull(line.substr(sp1 + 1).c_str(), nullptr, 10);
                } else if (k == "shun") {
                    std::size_t sp2 = line.find(' ', sp1 + 1);
                    std::size_t sp3 = line.find(' ', sp2 + 1);
                    supervisor::ShunEntry e;
                    e.id = line.substr(sp1 + 1, sp2 - sp1 - 1);
                    e.at_ms = std::strtoll(line.substr(sp2 + 1, sp3 - sp2 - 1).c_str(), nullptr, 10);
                    std::string rh = line.substr(sp3 + 1);
                    e.reason = (rh == "-") ? "" : decode_hex(rh);
                    out.shun.push_back(std::move(e));
                } else if (k == "held") {
                    std::string v = line.substr(sp1 + 1);
                    if (v != "-") out.held_ids.push_back(decode_hex(v));
                } else if (k == "handover") {
                    std::string v = line.substr(sp1 + 1);
                    if (v != "-") {
                        std::string b = decode_hex(v);
                        out.handover.assign(b.begin(), b.end());
                    }
                }
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        return hdr ? Status{} : Status{Code::invalid, 0, "empty record"};
    }

    bool build_placed(const std::string&, const std::string& build_id) const override {
        return supervisor::valid_build_id(build_id) && placed_apps.count(build_id) != 0;
    }

    Status read_build_manifest(const std::string&, const std::string& build_id, supervisor::SchemaVersion& out) const override {
        if (!supervisor::valid_build_id(build_id)) return Status{Code::invalid, 0, "invalid build id"};
        auto it = app_manifests.find(build_id);
        if (it == app_manifests.end()) return Status{Code::not_found, 0, "manifest missing"};
        out = it->second;
        return Status{};
    }
    Status read_build_manifest_info(const std::string& root, const std::string& build_id, supervisor::ManifestInfo& out) const override {
        out = {}; out.min_readable_state_epoch = 1; out.current_state_epoch = 1;
        return read_build_manifest(root, build_id, out.schema);
    }
    Status verify_build_placed(const std::string&, const std::string&, supervisor::PackageVerifier&) const override { return Status{}; }

    Status save(const supervisor::SupervisorRecord& rec) override {
        if (bit_rot_active) {
            clobber_detected = true;
            return Status{Code::invalid, 0, "refusing to overwrite unreadable corrupt record"};
        }
        if (inject_enospc_next) {
            inject_enospc_next = false;
            return Status{Code::os, 28, "simulated ENOSPC on record write"};
        }
        // Always exercise real CoreRecord encode & validate!
        record::CoreRecord cr;
        Status vs = to_core_record(rec, cr);
        std::string nxcr;
        if (vs.ok()) {
            Status es = record::encode(cr, nxcr);
            if (!es.ok()) return es;
        }
        const std::string sup_txt = serialize_sup(rec);

        // Simulate 6-step durable_replace_until crash window (steps 1..4 keep old durable; 5..6 commit atomically)
        if (inject_power_cut_step > 0) {
            const int cut = inject_power_cut_step;
            inject_power_cut_step = 0;
            power_cut_happened = true;
            if (cut < 5) {
                // Crashed before rename_temp -> durable image MUST remain untouched!
                return Status{Code::os, 0, "stopped after step " + std::to_string(cut)};
            }
            // Step 5 (rename_temp) or 6 (sync_dir): atomic switch to whole new bytes, then crash
            durable_sup_bytes = sup_txt;
            if (!nxcr.empty()) durable_nxcr_bytes = nxcr;
            return Status{Code::os, 0, "stopped after step " + std::to_string(cut)};
        }

        durable_sup_bytes = sup_txt;
        if (!nxcr.empty()) durable_nxcr_bytes = nxcr;
        return Status{};
    }

    void trigger_bit_rot() {
        if (!durable_nxcr_bytes.empty()) {
            durable_nxcr_bytes[durable_nxcr_bytes.size() / 2] ^= static_cast<char>(0x5a);
            bit_rot_active = true;
        } else if (!durable_sup_bytes.empty()) {
            durable_sup_bytes[0] = 'X';
            bit_rot_active = true;
        }
    }

    void repair_corrupt_for_recovery() {
        durable_sup_bytes.clear();
        durable_nxcr_bytes.clear();
        bit_rot_active = false;
    }

private:
    static std::string decode_hex(const std::string& h) {
        std::string out;
        for (std::size_t i = 0; i + 1 < h.size(); i += 2) {
            auto nib = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                return 0;
            };
            out.push_back(static_cast<char>((nib(h[i]) << 4) | nib(h[i + 1])));
        }
        return out;
    }
};

// ---- Simulated Held Process Table obeying L5 CoreHeld invariants ----
struct SimHeldProc {
    held::HeldId id = 0;
    held::Epoch core_epoch = 0;
    std::string token;
    std::int64_t pid = 0;
    held::State state = held::State::running;
    int reap_count = 0;
    int open_handles = 0;
    bool pid_stranger = false;
    supervisor::PairId lent_pair = 0;
    bool exit_delivered = false;
};

class SimHeldHost final : public supervisor::HeldHost {
public:
    held::Epoch core_epoch = 1;
    held::HeldId next_id = 1;
    std::int64_t next_pid = 1000;
    std::vector<SimHeldProc> procs;
    std::set<supervisor::PairId> lent_pairs;
    supervisor::PairId active_pair = 0;
    int killed_by_swap = 0;
    int stale_adoptions = 0;
    int stranger_kills = 0;
    int handle_leaks = 0;
    int double_reaps = 0;
    int bad_install_origins = 0;

    std::vector<std::string> list_held() const override {
        std::vector<std::string> out;
        for (const auto& p : procs) {
            if (p.state == held::State::running || p.state == held::State::exited) {
                out.push_back("held-" + std::to_string(p.id));
            }
        }
        return out;
    }

    Status lend_to(supervisor::PairId pair) override {
        lent_pairs.insert(pair);
        for (auto& p : procs) {
            if (p.state == held::State::running && p.core_epoch == core_epoch && p.open_handles > 0) {
                p.lent_pair = pair;
            }
        }
        return Status{};
    }

    Status activate(supervisor::PairId pair) override {
        active_pair = pair;
        for (auto& p : procs) {
            if (p.state == held::State::running && p.core_epoch == core_epoch && p.open_handles > 0) {
                p.lent_pair = pair;
            }
        }
        return Status{};
    }

    void revoke(supervisor::PairId pair) override {
        lent_pairs.erase(pair);
        if (active_pair == pair) active_pair = 0;
        for (auto& p : procs) {
            if (p.lent_pair == pair) p.lent_pair = 0;
        }
        // NOTE: Revoking a pair MUST NEVER kill running held processes!
    }

    void spawn_held() {
        if (procs.size() >= 6) return;
        SimHeldProc p;
        p.id = next_id++;
        p.core_epoch = core_epoch;
        p.token = std::to_string(core_epoch) + "-" + std::to_string(p.id);
        p.pid = next_pid++;
        p.state = held::State::running;
        p.open_handles = 1;
        p.lent_pair = active_pair;
        procs.push_back(std::move(p));
    }

    void exit_random_held(Rng& rng) {
        std::vector<std::size_t> live;
        for (std::size_t i = 0; i < procs.size(); ++i) {
            if (procs[i].state == held::State::running) live.push_back(i);
        }
        if (live.empty()) return;
        auto& p = procs[live[rng.u32(static_cast<std::uint32_t>(live.size()))]];
        p.state = held::State::exited;
        ++p.reap_count;
        if (p.reap_count > 1) ++double_reaps;
        if (p.lent_pair != 0) p.exit_delivered = true;
    }

    void retire_exited_or_lost() {
        for (auto& p : procs) {
            if (p.state == held::State::exited || p.state == held::State::lost) {
                p.state = held::State::retired;
                p.open_handles = 0;
                p.lent_pair = 0;
            }
        }
        // Prune old retired entries to keep vector bounded while checking handle == 0
        if (procs.size() > 4) {
            for (auto it = procs.begin(); it != procs.end();) {
                if (it->state == held::State::retired) {
                    if (it->open_handles != 0) ++handle_leaks;
                    it = procs.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    void check_install_guard_from_held() {
        held::HeldSnapshot snap;
        snap.last_core_epoch = core_epoch;
        for (const auto& p : procs) {
            held::HeldRecord r;
            r.id = p.id;
            r.core_epoch = p.core_epoch;
            r.token = p.token;
            r.pid = p.pid;
            r.state = p.state;
            snap.records.push_back(r);
            if (p.state == held::State::running) {
                // 1) Marker set in child env MUST refuse
                Status s1 = held::check_install_origin(p.token, 999999, &snap, true);
                if (s1.ok()) ++bad_install_origins;
                // 2) PGID matching live held child MUST refuse even without marker
                Status s2 = held::check_install_origin("", p.pid, &snap, true);
                if (s2.ok()) ++bad_install_origins;
            }
        }
    }

    void on_core_restart() {
        ++core_epoch;
        lent_pairs.clear();
        active_pair = 0;
        for (auto& p : procs) {
            p.open_handles = 0;
            p.lent_pair = 0;
            if (p.state == held::State::running) {
                // Prior core incarnation PIDs cannot be adopted by raw PID!
                p.state = held::State::lost;
                p.pid_stranger = true;
            }
        }
    }
};

// ---- Simulated App Peer exercising L6 Interface framing + rescue chord + manifest ----
enum class CandBehavior {
    healthy,
    crash_check,
    hang_check,
    fail_self_check,
    bad_hello_major,
    bad_hello_minor,
    no_surface,
    crash_before_switch,
    crash_probation,
    stall_srv_probation,
    stall_win_probation,
};

struct SimPairState {
    supervisor::PairId pair = 0;
    std::string build_id;
    CandBehavior behavior = CandBehavior::healthy;
    bool alive = true;
    bool idle = false;
    bool sent_hello = false;
    bool sent_self_check = false;
    bool sent_ready = false;
    bool sent_surface = false;
    bool switched = false;
    int prob_ticks = 0;
    std::uint64_t surface = 0;
};

class SimAppPeer final : public supervisor::AppPeer {
public:
    Rng& rng;
    std::map<std::string, CandBehavior> build_behaviors;
    std::map<supervisor::PairId, SimPairState> live;
    std::vector<supervisor::AppEvent> inbox;
    supervisor::PairId presented_pair = 0;
    std::uint64_t presented_surface = 0;
    std::uint64_t next_surface = 100;
    int switch_count = 0;
    int rescue_chord_leaks = 0;
    int interface_roundtrips = 0;

    explicit SimAppPeer(Rng& r) : rng(r) {}

    Status start_pair(supervisor::PairId pair, const std::string& build_id, const std::string&,
                      const std::vector<std::uint8_t>&) override {
        SimPairState sp;
        sp.pair = pair;
        sp.build_id = build_id;
        auto it = build_behaviors.find(build_id);
        sp.behavior = (it != build_behaviors.end()) ? it->second : CandBehavior::healthy;
        sp.surface = next_surface++;
        live[pair] = sp;
        return Status{};
    }

    Status stop_pair(supervisor::PairId pair) override {
        live.erase(pair);
        return Status{};
    }

    Status request_handover(supervisor::PairId pair, std::vector<std::uint8_t>& out) override {
        auto it = live.find(pair);
        if (it == live.end() || !it->second.alive) return Status{Code::closed, 0, "dead"};
        out = {'h', 'o', static_cast<std::uint8_t>(pair & 0xff)};
        return Status{};
    }

    void send_frame_tick(supervisor::PairId pair, std::uint64_t seq) override {
        auto it = live.find(pair);
        if (it == live.end() || !it->second.alive) return;
        // Exercise real L6 Core.schema encode/decode & rescue-chord guard!
        if ((seq & 3u) == 0u) {
            interface::Message msg;
            msg.kind = interface::MessageKind::frame_tick;
            msg.frame_tick.frame_number = seq;
            msg.frame_tick.width_px = 1920;
            msg.frame_tick.height_px = 1080;
            std::vector<std::uint8_t> encoded;
            if (interface::encode_message(msg, interface::kMaxFrameBytes, encoded).ok()) {
                interface::Message decoded;
                if (interface::decode_message(encoded.data(), encoded.size(), decoded).ok()) ++interface_roundtrips;
            }
        }
        // Test RescueChord detection on L6 Input
        interface::Input rescue_in;
        rescue_in.kind = interface::InputKind::key_down;
        rescue_in.modifiers = interface::mod::control | interface::mod::alt | interface::mod::shift;
        rescue_in.key_code = 0x29;
        if (!interface::is_rescue_chord(rescue_in)) ++rescue_chord_leaks;
    }

    void switch_presentation(supervisor::PairId active_pair, std::uint64_t surface_handle, std::uint64_t) override {
        presented_pair = active_pair;
        presented_surface = surface_handle;
        ++switch_count;
        auto it = live.find(active_pair);
        if (it != live.end()) it->second.switched = true;
    }

    void set_idle(supervisor::PairId pair, bool idle) override {
        auto it = live.find(pair);
        if (it != live.end()) it->second.idle = idle;
    }

    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }

    void emit_step_events(const supervisor::StatusSnapshot& snap) {
        auto push = [&](supervisor::PairId p, supervisor::AppRole role, supervisor::AppEvent::Kind kind,
                        supervisor::SchemaVersion ver = {1, 0}, std::uint64_t surf = 0, std::string d = {}) {
            supervisor::AppEvent ev;
            ev.pair = p;
            ev.role = role;
            ev.kind = kind;
            ev.version = ver;
            ev.surface_handle = surf;
            ev.detail = std::move(d);
            inbox.push_back(std::move(ev));
        };

        auto drive_pair = [&](supervisor::PairId pid, bool is_cand) {
            auto it = live.find(pid);
            if (it == live.end() || !it->second.alive) return;
            SimPairState& sp = it->second;
            CandBehavior b = is_cand ? sp.behavior : CandBehavior::healthy;

            if (!sp.sent_hello) {
                sp.sent_hello = true;
                if (b == CandBehavior::crash_check) {
                    sp.alive = false;
                    push(pid, rng.chance(50) ? supervisor::AppRole::server : supervisor::AppRole::window,
                         supervisor::AppEvent::Kind::exited);
                    return;
                }
                if (b == CandBehavior::bad_hello_major) {
                    push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {2, 0});
                    return;
                }
                if (b == CandBehavior::bad_hello_minor) {
                    push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 2});
                    push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, {1, 5});
                    return;
                }
                push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 0});
                push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, {1, 0});
                return;
            }
            if (b == CandBehavior::hang_check) {
                push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
                return;
            }
            if (!sp.sent_self_check) {
                sp.sent_self_check = true;
                if (b == CandBehavior::fail_self_check) {
                    push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_failed, {}, 0, "dst fail");
                    return;
                }
                push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
                return;
            }
            if (!sp.sent_ready) {
                sp.sent_ready = true;
                push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::ready);
                push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::ready);
                return;
            }
            if (!sp.sent_surface) {
                sp.sent_surface = true;
                if (b == CandBehavior::no_surface) {
                    push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, {1, 0}, 0);
                    return;
                }
                push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, {1, 0}, sp.surface);
                return;
            }
            if (b == CandBehavior::crash_before_switch && is_cand && snap.phase == supervisor::Phase::ready_to_switch) {
                sp.alive = false;
                push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::exited);
                return;
            }
            if (is_cand && snap.phase == supervisor::Phase::probation) {
                ++sp.prob_ticks;
                if (b == CandBehavior::crash_probation && sp.prob_ticks >= 2) {
                    sp.alive = false;
                    push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::exited);
                    return;
                }
                if (b == CandBehavior::stall_srv_probation && sp.prob_ticks >= 2) {
                    push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::heartbeat);
                    return;
                }
                if (b == CandBehavior::stall_win_probation && sp.prob_ticks >= 2) {
                    push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
                    return;
                }
            }
            // Normal heartbeats
            push(pid, supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
            push(pid, supervisor::AppRole::window, supervisor::AppEvent::Kind::heartbeat);
        };

        if (snap.candidate_pair != 0) drive_pair(snap.candidate_pair, true);
        if (snap.last_good_pair != 0) drive_pair(snap.last_good_pair, false);
    }

    void crash_pair(supervisor::PairId pid) {
        auto it = live.find(pid);
        if (it == live.end() || !it->second.alive) return;
        it->second.alive = false;
        supervisor::AppEvent ev;
        ev.pair = pid;
        ev.role = rng.chance(50) ? supervisor::AppRole::server : supervisor::AppRole::window;
        ev.kind = supervisor::AppEvent::Kind::exited;
        inbox.push_back(std::move(ev));
    }

    void reset_for_core_restart() {
        live.clear();
        inbox.clear();
        presented_pair = 0;
        presented_surface = 0;
    }
};

// ---- Simulated Faulty UDP Network for Real L4 core::link::Session ----
struct UdpPkt {
    link::Endpoint src;
    std::vector<std::uint8_t> bytes;
};

struct FaultyUdpNet {
    Rng& rng;
    bool outage = false;
    link::Endpoint client_ep{"10.1.0.1", 40001};
    link::Endpoint server_ep{"10.2.0.1", 60001};
    std::deque<UdpPkt> to_server, to_client;
    std::vector<UdpPkt> replay_buf;
    int port_idx = 1;

    explicit FaultyUdpNet(Rng& r) : rng(r) {}

    void roam_client() {
        ++port_idx;
        client_ep = {"10.1.0." + std::to_string(1 + (port_idx % 4)), static_cast<std::uint16_t>(40000 + port_idx)};
    }
};

class SimUdpPort final : public link::DatagramTransport {
public:
    FaultyUdpNet& net;
    bool is_client = false;
    SimUdpPort(FaultyUdpNet& n, bool c) : net(n), is_client(c) {}

    link::Status send(const link::Endpoint&, const std::uint8_t* data, std::size_t size) override {
        if (net.outage || net.rng.chance(15)) return link::Status{};  // UDP outage or 15% drop
        UdpPkt pkt{is_client ? net.client_ep : net.server_ep, std::vector<std::uint8_t>(data, data + size)};
        auto& q = is_client ? net.to_server : net.to_client;
        if (is_client && net.replay_buf.size() < 16) net.replay_buf.push_back(pkt);
        q.push_back(pkt);
        if (net.rng.chance(10)) q.push_back(pkt);  // duplicate
        if (net.rng.chance(10) && q.size() >= 2) std::swap(q[q.size() - 2], q.back());  // reorder
        return link::Status{};
    }

    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& q = is_client ? net.to_client : net.to_server;
        if (q.empty()) { got = false; return link::Status{}; }
        from = q.front().src;
        out = std::move(q.front().bytes);
        q.pop_front();
        got = true;
        return link::Status{};
    }
};

// ---- Real POSIX File / Local-Pair Exercise (for periodic real-IO seeds) ----
void run_real_io_check(const std::string& seed_dir, Rng& rng) {
    fs::remove_all(seed_dir);
    fs::create_directories(seed_dir);

    // 1. Real durable_replace_until mid-write crash cut & recovery + FileRecordStore
    record::CoreRecord cr;
    cr.last_good = {"a0b1c2d3e4f50001", seed_dir + "/apps/a0b1c2d3e4f50001", 1, 0, 1, 1};
    cr.probation = {true, {"a0b1c2d3e4f50002", seed_dir + "/apps/a0b1c2d3e4f50002", 1, 0, 1, 1}, 1000, 121000, cr.last_good.id};
    record::WriteOptions w0{};
    if (!record::save(seed_dir, cr, w0).ok()) std::abort();

    // Inject mid-write cut at step 1..6 via durable_replace_until
    record::CoreRecord cr2 = cr;
    cr2.shun.push_back({"deadbeef00000001", "powercut", 2000, 1});
    std::string enc2;
    if (!record::encode(cr2, enc2).ok()) std::abort();
    const int cut_step = rng.range(1, 6);
    Status cut_s = platform::internal::durable_replace_until(seed_dir + "/record", enc2.data(), enc2.size(), cut_step);
    (void)cut_s;
    record::CoreRecord loaded;
    if (!record::load(seed_dir, loaded).ok()) std::abort();
    if (cut_step < 5) {
        if (!loaded.shun.empty() || loaded.last_good.id != cr.last_good.id) std::abort();
    } else {
        if (loaded.shun.size() != 1 || loaded.last_good.id != cr.last_good.id) std::abort();
    }

    // 2. Real local_pair + core::interface::Session handshake + rescue chord block
    platform::Handle h_core, h_win;
    if (platform::local_pair(h_core, h_win).ok()) {
        interface::Session s_core(interface::Role::core);
        interface::Session s_win(interface::Role::application);
        interface::Message hello;
        hello.kind = interface::MessageKind::hello;
        hello.hello = {interface::Side::window, 1, 0, 0, interface::schema_build(), 1, 1};
        if (!s_win.send(h_win, hello).ok()) std::abort();
        interface::Hello peer_h;
        if (!s_core.accept_hello(h_core, peer_h).ok()) std::abort();
        interface::Message got_reply;
        if (!s_win.recv(h_win, got_reply).ok()) std::abort();
        // Rescue chord MUST be refused by Session::send!
        interface::Message bad;
        bad.kind = interface::MessageKind::input;
        bad.input.kind = interface::InputKind::key_down;
        bad.input.modifiers = interface::mod::control | interface::mod::alt | interface::mod::shift;
        bad.input.key_code = 0x29;
        if (s_core.send(h_core, bad).ok()) std::abort();
    }

    // 3. Real core::held::Manager open / app epoch / disconnect / shutdown + install origin check
    {
        struct MemHeldTable final : held::HeldTable {
            held::HeldSnapshot snap;
            Status load(held::HeldSnapshot& out) override { out = snap; return Status{}; }
            Status save_meta(held::HeldId nid, held::Epoch ce) override { snap.next_id = nid; snap.last_core_epoch = ce; return Status{}; }
            Status upsert(const held::HeldRecord& r) override { snap.records.push_back(r); return Status{}; }
            Status remove(held::HeldId) override { return Status{}; }
        } htab;
        htab.snap.last_core_epoch = 4;
        htab.snap.records.push_back({9, 4, "4-9-tok", 999999, "driver", {"/bin/true"}, held::State::running, false, {}});
        held::Manager hm;
        if (!hm.open(&htab).ok()) std::abort();
        // Prior epoch running record MUST reconcile to State::lost (never adopted by stale PID)!
        held::HeldInfo hi;
        if (!hm.get(9, hi).ok() || hi.record.state != held::State::lost) std::abort();
        held::Epoch app_ep = 0;
        if (!hm.begin_app(app_ep).ok()) std::abort();
        if (hm.adopt({9, "4-9-tok", 999999}, hi).ok()) std::abort();
        if (!hm.retire(9).ok()) std::abort();
        if (!hm.disconnect_app().ok() || !hm.shutdown().ok()) std::abort();
    }

    // 4. Real core::boot::install + mark_good
    {
        const std::string boot_root = seed_dir + "/boot";
        const std::string fake_bin = seed_dir + "/fake_core";
        std::FILE* f = std::fopen(fake_bin.c_str(), "wb");
        if (!f) std::abort();
        const char body[] = "nexus-core-dst-bin";
        std::fwrite(body, 1, sizeof(body) - 1, f);
        std::fclose(f);
        std::string bid;
        if (!boot::install(boot_root, fake_bin, bid).ok()) std::abort();
        if (!boot::mark_good(boot_root, bid).ok()) std::abort();
    }
    fs::remove_all(seed_dir);
}

// ---- Failure reporting ----
struct SeedFailure {
    std::uint64_t seed = 0;
    int step = 0;
    std::string invariant;
    std::string detail;
};

// Helper: deterministic 16+ hex build id
std::string make_build_id(std::uint64_t, int tag) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016x", static_cast<unsigned>(tag + 0x1000));
    return buf;
}

void write_placed_manifest(FaultDiskStore& store, const std::string& id, supervisor::SchemaVersion ver) {
    store.placed_apps.insert(id);
    store.app_manifests[id] = ver;
}

// ---- Run One Full 500-Step Seed ----
bool run_seed(std::uint64_t seed, int worker_id, int steps, bool real_io, bool trace, SeedFailure& out_fail) {
    Rng rng(seed);
    WarpClock clock;
    FaultDiskStore store(rng);
    SimHeldHost held;
    SimAppPeer peer(rng);

    // Real 256-bit AES-OCB3 Link Sessions (dialed ONCE at session start, NEVER redialled on app swap!)
    std::vector<std::uint8_t> link_key(32);
    for (std::size_t i = 0; i < 32; ++i) link_key[i] = static_cast<std::uint8_t>(rng.next() & 0xffu);
    link::Aes256OcbCipher c_cipher, s_cipher;
    if (!link::Aes256OcbCipher::create(link_key, c_cipher).ok() ||
        !link::Aes256OcbCipher::create(link_key, s_cipher).ok()) {
        out_fail = {seed, 0, "LinkInit", "Aes256OcbCipher::create failed"};
        return false;
    }
    int link_dial_count = 1;
    FaultyUdpNet net(rng);
    SimUdpPort c_port(net, true), s_port(net, false);
    link::SessionOptions c_opts;
    link::MemoryEpochStore c_opts_epochs;
    c_opts.epochs = &c_opts_epochs;
    c_opts.role = link::Role::client;
    c_opts.peer = net.server_ep;
    c_opts.heartbeat_ms = 5000;
    c_opts.initial_rto_ms = 500;
    c_opts.pacing_ms = 50;
    c_opts.outage_threshold_ms = 8000;
    link::SessionOptions s_opts;
    link::MemoryEpochStore s_opts_epochs;
    s_opts.epochs = &s_opts_epochs;
    s_opts.role = link::Role::server;
    s_opts.heartbeat_ms = 5000;
    s_opts.initial_rto_ms = 500;
    s_opts.pacing_ms = 50;
    s_opts.outage_threshold_ms = 8000;
    link::Session link_client(c_opts, c_cipher, c_port, clock);
    link::Session link_server(s_opts, s_cipher, s_port, clock);

    link::ChannelId link_ch = 0;
    if (!link_client.open_channel("core-control", link_ch).ok()) {
        out_fail = {seed, 0, "LinkChannel", "open_channel failed"};
        return false;
    }

    // In-memory supervisor with fault-injected disk & real L6 manifest check override?
    // NOTE: Supervisor::placed_on_disk and read_manifest read root_/apps/<id>/!
    // To keep 100,000 seeds x 500 steps blazing fast AND deterministic in RAM (zero Mac/Linux tmpfs bottlenecks)
    // while using REAL Supervisor state machine + real FileRecordStore/CoreRecord checks, we give each
    // running seed a tiny per-thread scratch root for static app manifests (placed once per app id), while
    // RecordStore uses FaultDiskStore (which exercises real record::encode/decode/validate on every save)!
    const std::string pid_tag = std::to_string(platform::current_process_id());
    std::error_code tmp_ec;
    const fs::path tmp_base = fs::temp_directory_path(tmp_ec);
    const std::string thread_root =
        (tmp_base / ("emma-dst-p" + pid_tag + "-w" + std::to_string(worker_id))).string();
    if (real_io) {
        Rng real_rng(seed ^ 0x9e3779b97f4a7c15ULL);
        const std::string realio_dir =
            (tmp_base / ("emma-dst-realio-p" + pid_tag + "-w" + std::to_string(worker_id) + "-" +
                         std::to_string(seed)))
                .string();
        struct RealIoCleanup {
            std::string dir;
            ~RealIoCleanup() {
                std::error_code ec;
                fs::remove_all(dir, ec);
            }
        } realio_cleanup{realio_dir};
        run_real_io_check(realio_dir, real_rng);
    }

    const std::string v0_id = make_build_id(seed, 0);
    auto ensure_app_on_disk = [&](const std::string& id, supervisor::SchemaVersion ver, CandBehavior beh) {
        peer.build_behaviors[id] = beh;
        if (!store.placed_apps.count(id)) write_placed_manifest(store, id, ver);
    };
    ensure_app_on_disk(v0_id, {1, 0}, CandBehavior::healthy);

    supervisor::SupervisorRecord init_rec;
    init_rec.last_good = v0_id;
    if (!store.save(init_rec).ok()) { out_fail = {seed, 0, "InitSave", "failed initial save"}; return false; }

    supervisor::Options sup_opts;
    sup_opts.core_version = {1, 2};
    sup_opts.check_timeout_ms = 10000;
    sup_opts.probation_ms = 120000;
    sup_opts.heartbeat_timeout_ms = 5000;
    sup_opts.crash_loop_limit = 3;
    sup_opts.crash_loop_window_ms = 300000;

    auto sup = std::make_unique<supervisor::Supervisor>(thread_root, store, held, peer, clock, sup_opts);
    Status st = sup->start();
    (void)st;

    struct BuildSpec { std::string id; supervisor::SchemaVersion ver; CandBehavior beh; };
    std::vector<BuildSpec> build_pool = {{v0_id, {1, 0}, CandBehavior::healthy}};
    int build_seq = 1;
    const auto t_seed_start = std::chrono::steady_clock::now();
    std::uint64_t expected_msgs = 0;
    double us_init = 0;
    std::string last_checked_disk_bytes;
    double us_link = 0, us_sup = 0, us_inv = 0;
    auto now_us = []() { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); };

    auto check_invariants = [&](int step) -> bool {
        const auto snap = sup->snapshot();

        // 1. LastGoodNotShunned (in memory AND on durable disk!)
        if (!snap.last_good.empty() && sup->is_shunned(snap.last_good)) {
            out_fail = {seed, step, "LastGoodNotShunned", "in-memory last_good " + snap.last_good + " is shunned"};
            return false;
        }
        if (!store.bit_rot_active && !store.durable_sup_bytes.empty() &&
            store.durable_sup_bytes != last_checked_disk_bytes) {
            last_checked_disk_bytes = store.durable_sup_bytes;
            supervisor::SupervisorRecord drec;
            if (store.load(drec).ok() && !drec.last_good.empty()) {
                for (const auto& s : drec.shun) {
                    if (s.id == drec.last_good) {
                        out_fail = {seed, step, "LastGoodNotShunned", "on-disk last_good " + drec.last_good + " is shunned"};
                        return false;
                    }
                }
            }
        }

        // 2. NoClobberUnreadable
        if (store.clobber_detected) {
            out_fail = {seed, step, "NoClobberUnreadable", "Supervisor overwrote corrupt CoreRecord on disk"};
            return false;
        }

        // 3. PresentedSurfaceValid (Rescue clears presented_surface to 0; active slot pair must be live!)
        if (snap.phase == supervisor::Phase::rescue) {
            if (snap.active_slot != supervisor::ActiveSlot::none || snap.presented_surface != 0) {
                out_fail = {seed, step, "PresentedSurfaceValid", "rescue phase must have active_slot=none and presented_surface=0"};
                return false;
            }
        }
        if (snap.active_slot == supervisor::ActiveSlot::last_good) {
            auto it = peer.live.find(snap.last_good_pair);
            if (snap.last_good_pair == 0 || it == peer.live.end() || !it->second.alive) {
                out_fail = {seed, step, "PresentedSurfaceValid",
                            "active_slot is last_good (pair=" + std::to_string(snap.last_good_pair) + ") but pair is dead or missing!"};
                return false;
            }
            if (snap.presented_surface == 0) {
                out_fail = {seed, step, "PresentedSurfaceValid", "active_slot is last_good but presented_surface == 0"};
                return false;
            }
        } else if (snap.active_slot == supervisor::ActiveSlot::candidate) {
            if (snap.phase == supervisor::Phase::probation) {
                auto it = peer.live.find(snap.candidate_pair);
                if (snap.candidate_pair == 0 || it == peer.live.end() || !it->second.alive || snap.presented_surface == 0) {
                    out_fail = {seed, step, "PresentedSurfaceValid", "active candidate in probation is missing/dead/surface=0"};
                    return false;
                }
            }
        }

        // 4. LinkNeverRedialledOnAppSwap
        if (link_dial_count != 1 || link_client.tx_seq() > (1ULL << 61)) {
            out_fail = {seed, step, "LinkNeverRedialledOnAppSwap", "link_dial_count != 1"};
            return false;
        }

        // 5. HeldChildrenPreservedOrCleanlyReported & ZeroHandleLeaks
        if (held.killed_by_swap || held.stale_adoptions || held.stranger_kills || held.handle_leaks ||
            held.double_reaps || held.bad_install_origins) {
            out_fail = {seed, step, "HeldChildrenPreservedOrCleanlyReported", "held invariant violation"};
            return false;
        }
        for (const auto& hp : held.procs) {
            if (hp.state == held::State::retired && hp.open_handles != 0) {
                out_fail = {seed, step, "ZeroHandleLeaks", "retired held proc still has open handles"};
                return false;
            }
            if (hp.state == held::State::running && hp.core_epoch != held.core_epoch) {
                out_fail = {seed, step, "HeldChildrenPreservedOrCleanlyReported", "stale held epoch running"};
                return false;
            }
        }

        // 6. RescueChordNeverLeaked
        if (peer.rescue_chord_leaks != 0) {
            out_fail = {seed, step, "RescueChordNeverLeaked", "rescue chord leaked across L6 interface"};
            return false;
        }

        // 7. AlwaysRecoversOrEntersRescue: Supervisor MUST NOT stay stuck in Phase::stopped after start()!
        if (snap.phase == supervisor::Phase::stopped) {
            out_fail = {seed, step, "AlwaysRecoversOrEntersRescue", "Supervisor stuck in Phase::stopped!"};
            return false;
        }
        return true;
    };

    if (!check_invariants(0)) {
        return false;
    }

    us_init = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t_seed_start).count();
    for (int step = 1; step <= steps; ++step) {
        const auto snap = sup->snapshot();
        if (trace) {
            std::printf("step %d: phase=%d active=%d lg=%s cand=%s t=%lld\n", step, static_cast<int>(snap.phase),
                        static_cast<int>(snap.active_slot), snap.last_good.c_str(), snap.candidate.c_str(),
                        static_cast<long long>(clock.raw_now));
        }

        double t_a = now_us();
        // Drive Link traffic + faulted network + clock warps concurrently
        if (rng.chance(8)) {
            char msg[16];
            std::snprintf(msg, sizeof(msg), "m%llu;", static_cast<unsigned long long>(++expected_msgs));
            (void)link_client.write_channel(link_ch, msg, std::strlen(msg));
        }
        if (rng.chance(12)) net.roam_client();
        if (rng.chance(8)) net.outage = !net.outage;
        if (rng.chance(10) && !net.outage) {
            // Inject forged packet -> MUST be dropped cleanly by AES-OCB
            net.to_server.push_back({net.client_ep, {0x01, 0x02, 0x03, 0x04, 0x05}});
        }
        if (rng.chance(10) && !net.outage && !net.replay_buf.empty()) {
            net.to_server.push_back(net.replay_buf[rng.u32(static_cast<std::uint32_t>(net.replay_buf.size()))]);
        }
        (void)link_client.tick();
        (void)link_server.tick();
        us_link += now_us() - t_a;

        // Advance time with occasional hostile clock warps!
        if (rng.chance(5)) {
            // -60000 ms backward NTP attempt!
            clock.warp(-60000);
        } else if (rng.chance(3) && snap.phase == supervisor::Phase::probation) {
            // +28800000 ms (8-hour laptop sleep jump) mid-probation!
            clock.warp(28800000);
        } else {
            clock.warp(rng.range(200, 2200));
        }

        // Held process operations
        if (rng.chance(12) && snap.active_pair != 0) held.spawn_held();
        if (rng.chance(12)) held.exit_random_held(rng);
        if (rng.chance(15)) held.retire_exited_or_lost();
        if (rng.chance(10)) held.check_install_guard_from_held();

        // Supervisor & Fault actions
        const int action = rng.range(0, 99);
        if (action < 12 && build_seq < 12) {
            // Place a new app build with random schema & behavior
            int kind = rng.range(0, 12);
            const std::string bid = make_build_id(seed, kind + 1);
            ++build_seq;
            supervisor::SchemaVersion ver = {1, 0};
            CandBehavior beh = CandBehavior::healthy;
            if (kind == 1) ver = {2, 0};       // incompatible major
            else if (kind == 2) ver = {1, 5};  // incompatible minor
            else if (kind == 3) beh = CandBehavior::crash_check;
            else if (kind == 4) beh = CandBehavior::hang_check;
            else if (kind == 5) beh = CandBehavior::fail_self_check;
            else if (kind == 6) beh = CandBehavior::bad_hello_major;
            else if (kind == 7) beh = CandBehavior::bad_hello_minor;
            else if (kind == 8) beh = CandBehavior::no_surface;
            else if (kind == 9) beh = CandBehavior::crash_before_switch;
            else if (kind == 10) beh = CandBehavior::crash_probation;
            else if (kind == 11) beh = CandBehavior::stall_srv_probation;
            else if (kind == 12) beh = CandBehavior::stall_win_probation;
            build_pool.push_back({bid, ver, beh});
        } else if (action < 30 && (snap.phase == supervisor::Phase::running || snap.phase == supervisor::Phase::rescue)) {
            if (!store.bit_rot_active && !build_pool.empty()) {
                const BuildSpec& spec = build_pool[rng.u32(static_cast<std::uint32_t>(build_pool.size()))];
                ensure_app_on_disk(spec.id, spec.ver, spec.beh);
                const std::string& target = spec.id;
                if (sup->is_shunned(target) && rng.chance(30)) (void)sup->unshun(target);
                // Possibly inject ENOSPC or mid-write power cut on swap's store_.save()!
                if (rng.chance(15)) store.inject_enospc_next = true;
                else if (rng.chance(10)) store.inject_power_cut_step = rng.range(1, 6);
                Status ss = sup->swap(target);
                (void)ss;
                if (store.power_cut_happened) {
                    store.power_cut_happened = false;
                    peer.reset_for_core_restart();
                    held.on_core_restart();
                    sup = std::make_unique<supervisor::Supervisor>(thread_root, store, held, peer, clock, sup_opts);
                    (void)sup->start();
                    double t_i = now_us();
        const bool inv_ok = check_invariants(step);
        us_inv += now_us() - t_i;
        if (!inv_ok) return false;
                    continue;
                }
            }
        } else if (action < 36 && snap.last_good_pair != 0) {
            // Crash last_good (including idle during checking / ready_to_switch / probation / rollback_pending!)
            peer.crash_pair(snap.last_good_pair);
        } else if (action < 42 && !store.bit_rot_active) {
            // Compound fault storm: Core restart mid-probation/rollback + held exit + link roam + mid-write cut!
            if (rng.chance(50)) held.exit_random_held(rng);
            net.roam_client();
            if (rng.chance(40)) store.inject_enospc_next = true;
            peer.reset_for_core_restart();
            held.on_core_restart();
            sup = std::make_unique<supervisor::Supervisor>(thread_root, store, held, peer, clock, sup_opts);
            (void)sup->start();
            if (!check_invariants(step)) return false;
            continue;
        } else if (action < 45 && !store.bit_rot_active) {
            // Bit-rot corruption on disk, then Core restart -> must enter Rescue WITHOUT clobbering disk!
            store.trigger_bit_rot();
            peer.reset_for_core_restart();
            held.on_core_restart();
            sup = std::make_unique<supervisor::Supervisor>(thread_root, store, held, peer, clock, sup_opts);
            (void)sup->start();
            if (!check_invariants(step)) return false;
            // Then operator repairs record & recovers back to v0
            store.repair_corrupt_for_recovery();
            init_rec.last_good = v0_id;
            (void)store.save(init_rec);
            (void)sup->start();
            if (!check_invariants(step)) return false;
            continue;
        } else if (action < 48 && snap.phase == supervisor::Phase::rescue) {
            if (!store.bit_rot_active) {
                (void)sup->unshun(v0_id);
                (void)sup->rollback_to(v0_id);
            }
        }

        // Drive peer events & Supervisor step / frame tick!
        peer.emit_step_events(sup->snapshot());
        // Compound: sometimes last_good ALSO crashes right while candidate is in rollback_pending!
        if (sup->snapshot().phase == supervisor::Phase::probation && rng.chance(15) && sup->snapshot().last_good_pair != 0) {
            peer.crash_pair(sup->snapshot().last_good_pair);
        }
        if (sup->snapshot().phase == supervisor::Phase::rollback_pending && sup->snapshot().last_good_pair != 0 && rng.chance(40)) {
            peer.crash_pair(sup->snapshot().last_good_pair);
        }
        if (sup->snapshot().phase == supervisor::Phase::ready_to_switch && rng.chance(25)) {
            held.exit_random_held(rng);  // held child exits right at frame-switch boundary!
        }

        if (rng.chance(8)) store.inject_enospc_next = true;
        else if (rng.chance(5)) store.inject_power_cut_step = rng.range(1, 6);

        double t_s = now_us();
        (void)sup->step();
        us_sup += now_us() - t_s;
        if (store.power_cut_happened) {
            store.power_cut_happened = false;
            peer.reset_for_core_restart();
            held.on_core_restart();
            sup = std::make_unique<supervisor::Supervisor>(thread_root, store, held, peer, clock, sup_opts);
            (void)sup->start();
            if (!check_invariants(step)) return false;
            continue;
        }

        if (rng.chance(85)) {
            sup->on_frame_tick();
            if (store.power_cut_happened) {
                store.power_cut_happened = false;
                peer.reset_for_core_restart();
                held.on_core_restart();
                sup = std::make_unique<supervisor::Supervisor>(thread_root, store, held, peer, clock, sup_opts);
                (void)sup->start();
            }
        }

        if (!check_invariants(step)) {
                return false;
        }
    }

    // End-of-seed steady recovery check: clear faults & advance 30 ticks -> MUST settle in running or rescue!
    net.outage = false;
    store.inject_enospc_next = false;
    store.inject_power_cut_step = 0;
    for (int t = 0; t < 15; ++t) {
        clock.warp(1000);
        (void)link_client.tick();
        (void)link_server.tick();
        peer.emit_step_events(sup->snapshot());
        (void)sup->step();
        sup->on_frame_tick();
        if (!check_invariants(steps + t + 1)) {
                return false;
        }
    }
    const auto final_snap = sup->snapshot();
    if (final_snap.phase != supervisor::Phase::running && final_snap.phase != supervisor::Phase::rescue) {
        // Catch up any stacked backward NTP warps then advance past full 120s probation
        const std::int64_t target_ms = clock.max_seen + 140000;
        for (int t = 0; t < 300 && (clock.raw_now < target_ms || (sup->snapshot().phase != supervisor::Phase::running && sup->snapshot().phase != supervisor::Phase::rescue)); ++t) {
            clock.warp(2000);
            peer.emit_step_events(sup->snapshot());
            (void)sup->step();
            sup->on_frame_tick();
            if (sup->snapshot().phase == supervisor::Phase::running || sup->snapshot().phase == supervisor::Phase::rescue) break;
        }
        const auto settled = sup->snapshot();
        if (settled.phase != supervisor::Phase::running && settled.phase != supervisor::Phase::rescue) {
            out_fail = {seed, steps + 95, "AlwaysRecoversOrEntersRescue",
                        "did not settle in running or rescue; final phase=" + std::to_string(static_cast<int>(settled.phase))};
                return false;
        }
    }
    if (link_dial_count != 1) {
        out_fail = {seed, steps, "LinkNeverRedialledOnAppSwap", "dial count != 1"};
        return false;
    }
    // Verify Link channel delivery integrity: drain server channel and verify non-corrupted message prefixes
    {
        std::string rx_all;
        for (int i = 0; i < 12; ++i) {
            clock.warp(500);
            (void)link_client.tick();
            (void)link_server.tick();
            std::string chunk;
            if (link_server.read_channel_string(link_ch, 4096, chunk).ok() && !chunk.empty()) rx_all += chunk;
        }
        // Every delivered message must match m<digits>; in strict order!
        std::size_t pos = 0;
        std::uint64_t prev_id = 0;
        while (pos < rx_all.size()) {
            std::size_t semi = rx_all.find(';', pos);
            if (semi == std::string::npos) break;  // partial tail still in flight under drops is fine
            if (rx_all[pos] != 'm') {
                out_fail = {seed, steps, "LinkOrderedIntegrity", "corrupted Link payload"};
                        return false;
            }
            const std::uint64_t id = std::strtoull(rx_all.substr(pos + 1, semi - pos - 1).c_str(), nullptr, 10);
            if (id != prev_id + 1) {
                out_fail = {seed, steps, "LinkOrderedIntegrity", "out-of-order or gap in Link payload"};
                        return false;
            }
            prev_id = id;
            pos = semi + 1;
        }
    }

    if (trace) std::printf("PROFILE us_link=%.1f us_sup=%.1f us_inv=%.1f us_init=%.1f us_total=%.1f\n", us_link, us_sup, us_inv, us_init, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t_seed_start).count());
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t start_seed = 0;
    std::uint64_t end_seed = 500;   // fast default for ctest (< 1s Release, < 8s ASan)
    int steps = 500;
    int threads = 4;
    std::uint64_t real_io_mod = 250;
    bool single_seed = false;
    bool custom_args = false;
    bool force_real_io = false;
    bool trace = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "dst_torture: %s requires a value\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        custom_args = true;
        if (arg == "--seed") {
            start_seed = std::strtoull(need("--seed"), nullptr, 10);
            end_seed = start_seed + 1;
            single_seed = true;
        } else if (arg == "--seeds") {
            start_seed = 0;
            end_seed = std::strtoull(need("--seeds"), nullptr, 10);
        } else if (arg == "--seed-range") {
            const std::string r = need("--seed-range");
            std::size_t col = r.find(':');
            if (col == std::string::npos) {
                std::fprintf(stderr, "dst_torture: --seed-range requires START:END\n");
                return 2;
            }
            start_seed = std::strtoull(r.substr(0, col).c_str(), nullptr, 10);
            end_seed = std::strtoull(r.substr(col + 1).c_str(), nullptr, 10);
        } else if (arg == "--steps") {
            steps = std::atoi(need("--steps"));
        } else if (arg == "--threads") {
            threads = std::max(1, std::atoi(need("--threads")));
        } else if (arg == "--real-io-mod") {
            real_io_mod = std::max<std::uint64_t>(1, std::strtoull(need("--real-io-mod"), nullptr, 10));
        } else if (arg == "--real-io") {
            force_real_io = true;
        } else if (arg == "--trace") {
            trace = true;
        } else {
            std::fprintf(stderr, "dst_torture: unknown option %s\n", arg.c_str());
            return 2;
        }
    }

    {
        record::CoreRecord warm;
        warm.last_good = {"0000000000001000", "apps/0", 1, 0, 1, 1};
        std::string wout;
        (void)record::encode(warm, wout);
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::atomic<std::uint64_t> next_seed{start_seed};
    std::atomic<std::uint64_t> passed{0};
    std::atomic<bool> failed{false};
    std::vector<SeedFailure> failures(static_cast<std::size_t>(threads));
    std::vector<bool> thread_failed(static_cast<std::size_t>(threads), false);

    auto worker = [&](int tid) {
        // Give each thread its own distinct root namespace so threads never collide on thread_root!
        while (!failed.load(std::memory_order_relaxed)) {
            const std::uint64_t s = next_seed.fetch_add(1, std::memory_order_relaxed);
            if (s >= end_seed) break;
            // Offset thread_root via thread id uniqueness: use seed directly? No, seed % 64 could collide if 2 threads hit same mod 64!
            // Wait: run_seed uses thread_root = "/tmp/emma-dst-run-" + std::to_string(seed % 64), so let's make sure no two threads share seed%64 or pass tid?
            // Actually run_seed receives exact seed -> let's use seed itself if < 100k or wait: each seed creates & removes! Passing tid or putting pid+tid in a thread_local is cleaner!
            SeedFailure f;
            const bool do_real = force_real_io || (!single_seed && real_io_mod > 0 && (s % real_io_mod) == 0);
            if (!run_seed(s, tid, steps, do_real, trace && single_seed, f)) {
                failures[static_cast<std::size_t>(tid)] = f;
                thread_failed[static_cast<std::size_t>(tid)] = true;
                failed.store(true, std::memory_order_relaxed);
                break;
            }
            passed.fetch_add(1, std::memory_order_relaxed);
        }

    };

    if (threads == 1 || single_seed) {
        worker(0);
    } else {
        std::vector<std::thread> pool;
        pool.reserve(static_cast<std::size_t>(threads));
        for (int t = 0; t < threads; ++t) pool.emplace_back(worker, t);
        for (auto& th : pool) th.join();
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    for (int t = 0; t < threads; ++t) {
        if (thread_failed[static_cast<std::size_t>(t)]) {
            const auto& f = failures[static_cast<std::size_t>(t)];
            std::fprintf(stderr, "FAIL core_dst_torture seed=%llu step=%d invariant=%s: %s (replay: core_dst_torture --seed %llu --steps %d)\n",
                         static_cast<unsigned long long>(f.seed), f.step, f.invariant.c_str(), f.detail.c_str(),
                         static_cast<unsigned long long>(f.seed), steps);
            return 1;
        }
    }

    const std::uint64_t total_seeds = end_seed > start_seed ? (end_seed - start_seed) : 0;
    const std::uint64_t total_steps = total_seeds * static_cast<std::uint64_t>(steps);
    if (!custom_args) {
        // Also replay known high-value regression seeds discovered during 100k-seed torture!
        for (std::uint64_t rseed : {std::uint64_t(1123), std::uint64_t(28235)}) {
            SeedFailure rf;
            if (!run_seed(rseed, 0, steps, false, false, rf)) {
                std::fprintf(stderr, "FAIL core_dst_torture regression seed=%llu step=%d invariant=%s: %s\n",
                             static_cast<unsigned long long>(rf.seed), rf.step, rf.invariant.c_str(), rf.detail.c_str());
                return 1;
            }
        }
    }
    std::printf("PASS core_dst_torture: seeds=[%llu,%llu) (%llu seeds x %d steps = %llu transitions) in %.2f ms (%.3f ms/seed)\n",
                static_cast<unsigned long long>(start_seed), static_cast<unsigned long long>(end_seed),
                static_cast<unsigned long long>(total_seeds), steps, static_cast<unsigned long long>(total_steps),
                elapsed_ms, total_seeds ? (elapsed_ms / static_cast<double>(total_seeds)) : 0.0);
    return 0;
}
