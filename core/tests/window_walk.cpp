// Model-bound walk for WindowPresenterTrace.tla: drives the real C++ window::Presenter across seeded steps covering
// initial presentation, 3-slot surface submissions, resize stretching, atomic frame-boundary swaps, crash/hang
// preservation, rollback, rescue chord interception without leaking, and exit from rescue.
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "walk.h"
#include "window/window.h"

namespace iface = nexus::core::interface;
namespace win = nexus::core::window;

namespace {

std::string owner_tla(win::OwnerId id, bool rescue_active) {
    if (rescue_active && id == win::kRescueOwner) return "\"rescue\"";
    if (id == 1) return "\"lg\"";
    if (id == 2) return "\"cand\"";
    return "\"none\"";
}

std::string op_tla(win::TraceOp op, bool flag, bool prev_rescue, bool after_rescue) {
    switch (op) {
        case win::TraceOp::init: return "\"init\"";
        case win::TraceOp::submit_surface: return "\"submit\"";
        case win::TraceOp::request_swap: return "\"req_swap\"";
        case win::TraceOp::commit_frame: return "\"commit\"";
        case win::TraceOp::owner_crash: return "\"crash\"";
        case win::TraceOp::rollback_owner: return "\"rollback\"";
        case win::TraceOp::resize: return "\"resize\"";
        case win::TraceOp::exit_rescue: return "\"exit_rescue\"";
        case win::TraceOp::input_event:
            if (flag) {
                if (!prev_rescue && after_rescue) return "\"rescue_enter\"";
                if (prev_rescue && !after_rescue) return "\"rescue_exit\"";
            }
            return "\"input\"";
    }
    return "\"input\"";
}

class TraceRecorder final : public win::TraceObserver {
public:
    std::vector<std::string> records;
    bool prev_rescue = false;

    TraceRecorder() {
        records.push_back(
            "[op |-> \"init\", owner |-> \"none\", size |-> 1, active |-> \"none\", presented |-> \"none\", "
            "swapPending |-> FALSE, rescue |-> FALSE, stretched |-> FALSE, blank |-> FALSE, leaked |-> FALSE, dropped |-> FALSE]");
    }

    void on_trace(const win::TraceEvent& ev) override {
        if (ev.op == win::TraceOp::init) {
            prev_rescue = ev.after.rescue_active;
            return;
        }
        const auto& s = ev.after;
        const std::string op = op_tla(ev.op, ev.flag, prev_rescue, s.rescue_active);
        prev_rescue = s.rescue_active;
        const std::string rec =
            "[op |-> " + op +
            ", owner |-> " + (ev.owner == 1 ? "\"lg\"" : ev.owner == 2 ? "\"cand\"" : "\"none\"") +
            ", size |-> " + std::string(ev.width_px >= 64u ? "2" : "1") +
            ", active |-> " + owner_tla(s.active_owner, s.rescue_active) +
            ", presented |-> " + owner_tla(s.presented_owner, s.rescue_active) +
            ", swapPending |-> " + walk::boolean(s.swap_pending) +
            ", rescue |-> " + walk::boolean(s.rescue_active) +
            ", stretched |-> " + walk::boolean(s.stretched) +
            ", blank |-> " + walk::boolean(s.blank_on_swap) +
            ", leaked |-> " + walk::boolean(s.rescue_leaked) +
            ", dropped |-> " + walk::boolean(s.crash_dropped) + "]";
        records.push_back(rec);
    }

    void record_activate(win::OwnerId owner, const win::PresenterSnapshot& s) {
        prev_rescue = s.rescue_active;
        const std::string rec =
            "[op |-> \"init\", owner |-> " + std::string(owner == 1 ? "\"lg\"" : "\"cand\"") +
            ", size |-> 1, active |-> " + owner_tla(s.active_owner, s.rescue_active) +
            ", presented |-> " + owner_tla(s.presented_owner, s.rescue_active) +
            ", swapPending |-> " + walk::boolean(s.swap_pending) +
            ", rescue |-> " + walk::boolean(s.rescue_active) +
            ", stretched |-> " + walk::boolean(s.stretched) +
            ", blank |-> " + walk::boolean(s.blank_on_swap) +
            ", leaked |-> " + walk::boolean(s.rescue_leaked) +
            ", dropped |-> " + walk::boolean(s.crash_dropped) + "]";
        records.push_back(rec);
    }
};

std::string module_name_from_path(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::size_t start = (slash == std::string::npos) ? 0u : slash + 1u;
    const std::size_t dot = path.rfind('.');
    const std::size_t end = (dot != std::string::npos && dot > start) ? dot : path.size();
    return path.substr(start, end - start);
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    TraceRecorder rec;
    win::Presenter p(&rec);
    win::WindowOptions opts;
    opts.headless = true;
    opts.initial = {32, 32, 1.0f, {}, true};
    if (!p.open(opts).ok()) return 3;

    if (args.faulty == "blankswap") p.plant_fault(true, false, false);
    else if (args.faulty == "rescueleak") p.plant_fault(false, true, false);
    else if (args.faulty == "crashdrop") p.plant_fault(false, false, true);

    std::vector<std::uint8_t> px32(32u * 32u * 4u, 0x22u);
    std::vector<std::uint8_t> px64(64u * 64u * 4u, 0x44u);
    std::array<bool, 3> alive{false, false, false};
    std::array<bool, 3> ready{false, false, false};

    if (!p.activate_initial(1).ok()) return 4;
    alive[1] = true;
    rec.record_activate(1, p.snapshot());

    if (!p.submit_surface(1, {1, 32, 32, 1.0f, iface::SurfaceKind::shm, 128, win::PixelFormat::rgba8}, px32.data()).ok()) return 5;
    ready[1] = true;

    iface::FrameTick tick{};
    if (!p.tick_frame(tick).ok()) return 6;

    walk::Random rng(args.seed);
    iface::Message msg;
    msg.input.text.reserve(64);
    std::uint64_t seq = 2;
    std::uint32_t cur_win_sz = 32;

    for (int step = 0; step < args.steps; ++step) {
        const auto s = p.snapshot();
        const unsigned r = rng.below(100);
        if (args.faulty == "blankswap" && !s.blank_on_swap && !s.rescue_active) {
            if (p.request_swap(2).ok() && p.tick_frame(tick).ok()) continue;
        }
        if (args.faulty == "rescueleak" && !s.rescue_leaked) {
            win::WindowEvent cev{};
            cev.kind = iface::InputKind::key_down;
            cev.modifiers = iface::mod::super | iface::mod::control | iface::mod::shift;
            cev.key_sym = 'R';
            if (p.inject_event(cev).ok()) {
                win::OwnerId tgt = 0; bool tog = false;
                while (p.pop_input(msg, tgt, tog)) {}
                continue;
            }
        }
        if (args.faulty == "crashdrop" && !s.crash_dropped && s.presented_owner != 0) {
            if (p.notify_owner_fault(s.presented_owner, false).ok()) continue;
        }

        if (r < 22) {
            const win::OwnerId o = rng.below(2) == 0 ? 1u : 2u;
            const std::uint32_t sz = (rng.below(3) == 0) ? (cur_win_sz == 32u ? 64u : 32u) : cur_win_sz;
            const auto& buf = (sz == 32u) ? px32 : px64;
            if (p.submit_surface(o, {++seq, sz, sz, 1.0f, iface::SurfaceKind::shm, sz * 4u, win::PixelFormat::rgba8}, buf.data()).ok()) {
                alive[o] = true;
                ready[o] = true;
            }
        } else if (r < 34 && !s.rescue_active) {
            const win::OwnerId cand = (s.active_owner == 1) ? 2u : 1u;
            if (p.request_swap(cand).ok()) alive[cand] = true;
        } else if (r < 60) {
            if (!p.tick_frame(tick).ok()) return 8;
        } else if (r < 70) {
            cur_win_sz = (cur_win_sz == 32u) ? 64u : 32u;
            if (!p.set_geometry({cur_win_sz, cur_win_sz, 1.0f, {}, true}).ok()) return 9;
        } else if (r < 78) {
            const win::OwnerId o = rng.below(2) == 0 ? 1u : 2u;
            if (p.notify_owner_fault(o, true).ok()) alive[o] = false;
        } else if (r < 85) {
            const win::OwnerId fb = (ready[1]) ? 1u : (ready[2] ? 2u : 0u);
            if (fb != 0 && !p.rollback_to(fb).ok()) return 10;
        } else if (r < 93) {
            win::WindowEvent cev{};
            cev.kind = iface::InputKind::key_down;
            cev.modifiers = iface::mod::super | iface::mod::control | iface::mod::shift;
            cev.key_sym = 'R';
            if (p.inject_event(cev).ok()) {
                win::OwnerId tgt = 0; bool tog = false;
                while (p.pop_input(msg, tgt, tog)) {}
            }
        } else if (s.rescue_active && ready[1]) {
            if (!p.exit_rescue(1).ok()) return 11;
        } else {
            win::WindowEvent nev{};
            nev.kind = iface::InputKind::key_down;
            nev.key_sym = 'a';
            if (p.inject_event(nev).ok()) {
                win::OwnerId tgt = 0; bool tog = false;
                while (p.pop_input(msg, tgt, tog)) {}
            }
        }
    }

    return walk::write(args.out, module_name_from_path(args.out), rec.records, "") ? 0 : 7;
}
