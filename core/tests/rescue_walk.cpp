#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "rescue/rescue.h"
#include "walk.h"

using namespace nexus::core;
using namespace nexus::core::rescue;

namespace {

const char* trigger_str(Trigger t) {
    switch (t) {
    case Trigger::none: return "none";
    case Trigger::chord: return "chord";
    case Trigger::no_good_build: return "no_good_build";
    case Trigger::crash_loop: return "crash_loop";
    }
    return "none";
}

struct TraceRecorder {
    std::vector<std::string> records;
    static void on_step(const TraceStep& s, void* user) {
        auto* self = static_cast<TraceRecorder*>(user);
        std::size_t osc_b = 0;
        const char* osc_st = "ground";
        if (s.osc_state == 2) {
            osc_st = "osc_truncated";
            osc_b = 2;
        } else if (s.osc_state == 1) {
            osc_st = "osc";
            osc_b = (s.osc_bytes >= kMaxOscBytes - 1) ? 2 : 1;
        }
        char buf[512]{};
        std::snprintf(buf, sizeof(buf),
            "[op |-> \"%s\", mode |-> \"%s\", trigger |-> \"%s\", screen |-> \"%s\", "
            "rows |-> %u, cols |-> %u, scrollback |-> %u, viewOffset |-> %u, "
            "cursorRow |-> %u, cursorCol |-> %u, pendingWrap |-> %s, ptyOpen |-> %s, goodBuildReady |-> %s, "
            "oscState |-> \"%s\", oscBytes |-> %zu]",
            s.action, s.active ? "rescue" : "app", trigger_str(s.trigger),
            s.alt_screen ? "alt" : "main", s.rows, s.cols, s.scrollback, s.view_offset,
            s.cursor_row, s.cursor_col, walk::boolean(s.pending_wrap).c_str(), walk::boolean(s.pty_open).c_str(),
            walk::boolean(s.good_build_ready).c_str(), osc_st, osc_b);
        self->records.emplace_back(buf);
    }
};

} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 1;
    walk::Random rng(args.seed);
    TraceRecorder rec;
    RescueSession session;
    if (!session.init(3, 3, 2, &TraceRecorder::on_step, &rec).ok()) return 1;

    if (args.faulty == "earlyreturn") {
        supervisor::StatusSnapshot snap;
        snap.phase = supervisor::Phase::rescue;
        snap.rescue_reason = "no_good_build";
        session.sync_supervisor(snap, 3);
        session.set_fault_mode(1);
        (void)session.try_return_to_app();
        return walk::write(args.out, "RescueViewTraceData", rec.records, "") ? 0 : 1;
    }

    if (args.faulty == "scrolloverflow") {
        interface::RescueChord chord{};
        interface::Input chord_in{};
        chord_in.kind = interface::InputKind::key_down;
        chord_in.modifiers = chord.modifiers;
        chord_in.key_code = chord.key_code;
        chord_in.key_sym = chord.key_sym;
        std::uint8_t pty_buf[64]{};
        InputResult ires{};
        (void)session.on_input(chord_in, chord, pty_buf, sizeof(pty_buf), ires);
        for (int i = 0; i < 6; ++i) {
            const std::uint8_t nl = static_cast<std::uint8_t>('\n');
            session.feed_pty(&nl, 1);
        }
        if (!rec.records.empty()) {
            const std::string key = "scrollback |-> ";
            const std::size_t pos = rec.records.back().find(key);
            if (pos != std::string::npos) {
                const std::size_t val_start = pos + key.size();
                const std::size_t val_end = rec.records.back().find(',', val_start);
                if (val_end != std::string::npos) {
                    rec.records.back().replace(val_start, val_end - val_start, "3");
                }
            }
        }
        return walk::write(args.out, "RescueViewTraceData", rec.records, "") ? 0 : 1;
    }

    interface::RescueChord chord{};
    interface::Input chord_in{};
    chord_in.kind = interface::InputKind::key_down;
    chord_in.modifiers = chord.modifiers;
    chord_in.key_code = chord.key_code;
    chord_in.key_sym = chord.key_sym;
    std::uint8_t pty_buf[64]{};
    InputResult ires{};

    while (static_cast<int>(rec.records.size()) <= args.steps) {
        unsigned pick = rng.below(100);
        if (!session.active()) {
            if (pick < 45) {
                (void)session.on_input(chord_in, chord, pty_buf, sizeof(pty_buf), ires);
            } else if (pick < 70) {
                supervisor::StatusSnapshot snap;
                snap.phase = supervisor::Phase::rescue;
                snap.rescue_reason = "bootstrap failed";
                session.sync_supervisor(snap, 3);
            } else if (pick < 90) {
                supervisor::StatusSnapshot snap;
                snap.phase = supervisor::Phase::rescue;
                snap.last_good = "build-good-1";
                snap.rescue_reason = "crash loop";
                session.sync_supervisor(snap, 3);
            } else {
                std::uint16_t nr = static_cast<std::uint16_t>(1u + rng.below(3u));
                std::uint16_t nc = static_cast<std::uint16_t>(1u + rng.below(3u));
                (void)session.resize(nc, nr);
            }
            continue;
        }
        VtState vst = session.parser().state();
        if (vst == VtState::osc_string || vst == VtState::osc_escape) {
            if (pick < 60) {
                std::size_t cur = session.parser().osc_len();
                if (cur + 1 < kMaxOscBytes) {
                    std::size_t fill = (kMaxOscBytes - 1) - cur;
                    std::string chunk(fill, 'x');
                    session.feed_pty(reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size());
                } else {
                    const std::uint8_t extra = 'z';
                    session.feed_pty(&extra, 1);
                }
            } else {
                const std::uint8_t bel = 0x07u;
                session.feed_pty(&bel, 1);
            }
            continue;
        }
        if (pick < 18) {
            const std::uint8_t ch = static_cast<std::uint8_t>('a' + rng.below(26));
            session.feed_pty(&ch, 1);
        } else if (pick < 34) {
            const std::uint8_t nl = '\n';
            session.feed_pty(&nl, 1);
        } else if (pick < 44) {
            interface::Input k{};
            k.kind = interface::InputKind::key_down;
            k.key_sym = 'x';
            (void)session.on_input(k, chord, pty_buf, sizeof(pty_buf), ires);
        } else if (pick < 52 && !session.grid().alt_active()) {
            const std::uint8_t seq[] = "\x1b[?1049h";
            session.feed_pty(seq, sizeof(seq) - 1);
        } else if (pick < 60 && session.grid().alt_active()) {
            const std::uint8_t seq[] = "\x1b[?1049l";
            session.feed_pty(seq, sizeof(seq) - 1);
        } else if (pick < 67) {
            session.scroll_view(1);
        } else if (pick < 74) {
            session.scroll_view(-1);
        } else if (pick < 82) {
            std::uint16_t nr = static_cast<std::uint16_t>(1u + rng.below(3u));
            std::uint16_t nc = static_cast<std::uint16_t>(1u + rng.below(3u));
            (void)session.resize(nc, nr);
        } else if (pick < 89) {
            const std::uint8_t osc[] = "\x1b]0;hi";
            session.feed_pty(osc, sizeof(osc) - 1);
        } else if (pick < 94 && !session.good_build_ready()) {
            session.app_recovered();
        } else if (session.good_build_ready()) {
            if (rng.below(2) == 0) (void)session.on_input(chord_in, chord, pty_buf, sizeof(pty_buf), ires);
            else (void)session.try_return_to_app();
        }
    }
    return walk::write(args.out, "RescueViewTraceData", rec.records, "") ? 0 : 1;
}
