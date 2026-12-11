#include "window.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace nexus::app::window;

namespace {

std::string tla_bool(bool b) { return b ? "TRUE" : "FALSE"; }

int run_lock_walk(std::uint64_t seed, int steps, const std::string& out_path, const std::string& faulty) {
    std::mt19937_64 rng(seed);
    ClientLock lock(5.0, true);
    UiAudioEngine audio;
    WidgetRenderer renderer(256u * 1024u);
    WidgetTree tree;
    WidgetNode n;
    n.kind = WidgetKind::Text;
    n.text = "Secret AI transcript";
    tree.add_node(std::move(n));
    ChromeConfig cfg;
    const ResponsiveMetrics metrics = compute_responsive_metrics(cfg, FormFactor::Desktop, 1000, 780, {}, false, false);

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppClientLockTraceData ----\n";
    out << "EXTENDS Integers, Sequences\n";
    out << "Trace == <<\n";

    double now_sec = 0.0;
    std::vector<std::uint64_t> pending_attempts;
    int emitted = 0;

    auto emit = [&](const std::string& op, std::uint64_t ans_n, const std::string& ans_name,
                    const std::string& reason, int dt, bool frame_drew, bool audio_played,
                    bool input_delivered, bool starlark_refused) {
        if (emitted > 0) out << ",\n";
        out << "    [op |-> \"" << op << "\", n |-> " << ans_n
            << ", ans |-> \"" << ans_name << "\", reason |-> \"" << reason
            << "\", dt |-> " << dt
            << ", state |-> \"" << lock_state_name(lock.state())
            << "\", attempt |-> " << lock.attempt()
            << ", frameDrew |-> " << tla_bool(frame_drew)
            << ", audioPlayed |-> " << tla_bool(audio_played)
            << ", inputDelivered |-> " << tla_bool(input_delivered)
            << ", starlarkRefused |-> " << tla_bool(starlark_refused) << "]";
        ++emitted;
    };

    if (faulty == "contentleak") {
        // Faulty trace witness: simulate WidgetRenderer drawing content while ClientLock is locked.
        const RenderedFrame rf = renderer.render_frame(tree, nullptr, 0, lock, metrics, 0);
        (void)rf;
        emit("frame", 0, "failed", "sleep", 1, /*frame_drew=*/true, false, false, true);
        out << "\n>>\n====\n";
        out.close();
        std::printf("app_window_walk --lock seed=%llu records %d\n",
                    static_cast<unsigned long long>(seed), emitted);
        return 0;
    }

    for (int i = 0; i < steps; ++i) {
        const std::uint64_t r = rng() % 7u;
        if (r == 0 && lock.state() == LockState::Locked && lock.attempt() < 200u) {
            const std::uint64_t id = lock.prompt();
            pending_attempts.push_back(id);
            emit("prompt", 0, "failed", "sleep", 1, false, false, false, true);
        } else if (r == 1 && !pending_attempts.empty()) {
            const std::size_t idx = static_cast<std::size_t>(rng() % pending_attempts.size());
            const std::uint64_t id = pending_attempts[idx];
            pending_attempts.erase(pending_attempts.begin() + static_cast<std::ptrdiff_t>(idx));
            const LockAnswer ans = (rng() % 3u == 0u) ? LockAnswer::Failed : LockAnswer::Granted;
            lock.answer(id, ans, now_sec, "auth");
            emit("answer", id, lock_answer_name(ans), "sleep", 1, false, false, false, true);
        } else if (r == 2) {
            static constexpr LockReason kReasons[] = {
                LockReason::Sleep, LockReason::ScreenLock, LockReason::SessionSwitch, LockReason::Background};
            const LockReason reason = kReasons[rng() % 4u];
            lock.relock(reason);
            emit("relock", 0, "failed", lock_reason_name(reason), 1, false, false, false, true);
        } else if (r == 3) {
            const int dt = 1 + static_cast<int>(rng() % 5u);
            now_sec += static_cast<double>(dt);
            lock.tick(now_sec);
            emit("tick", 0, "failed", "sleep", dt, false, false, false, true);
        } else if (r == 4) {
            const bool delivered = lock.input(now_sec);
            emit("input", 0, "failed", "sleep", 1, false, false, delivered, true);
        } else if (r == 5) {
            const Status st = lock.reject_game_lock_action("game_starlark", "disable_lock");
            emit("starlark", 0, "failed", "sleep", 1, false, false, false, !st.is_ok());
        } else {
            const RenderedFrame rf = renderer.render_frame(tree, nullptr, 0, lock, metrics, static_cast<std::uint64_t>(i));
            const bool frame_drew = !rf.content_blanked && rf.cmd_count > 0;
            const bool audio_played = audio.play(CueSlot::Send, lock.draws_content(), now_sec);
            emit("frame", 0, "failed", "sleep", 1, frame_drew, audio_played, false, true);
        }
    }
    out << "\n>>\n====\n";
    out.close();
    std::printf("app_window_walk --lock seed=%llu records %d\n",
                static_cast<unsigned long long>(seed), emitted);
    return 0;
}

int run_handover_walk(std::uint64_t seed, int steps, const std::string& out_path, const std::string& faulty) {
    std::mt19937_64 rng(seed);
    WindowShell shell;
    // Match AppWindowHandover!Init: unlocked, openTabs = {1}, activeTab = 1, zero scroll/draft/sel.
    (void)shell.client_lock().prompt();
    (void)shell.client_lock().answer(1, LockAnswer::Granted, 1.0);
    auto mk = [](std::uint64_t id) {
        TabState t;
        t.tab_id = id;
        t.session_id = id * 10u;
        t.group = (id == 1u) ? TabGroup::Dashboard : (id == 2u ? TabGroup::Ai : TabGroup::Terminal);
        t.title = "tab-" + std::to_string(id);
        return t;
    };
    (void)shell.open_tab(mk(1));

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppWindowHandoverTraceData ----\n";
    out << "EXTENDS Integers, Sequences\n";
    out << "Trace == <<\n";

    int emitted = 0;
    auto emit_shell = [&](const WindowShell& cur, const std::string& op, int tab, int scroll, int draft,
                          bool sel, bool corrupt_rejected, bool drop_draft_fault = false) {
        std::set<std::uint64_t> open_ids;
        int scroll_arr[3] = {0, 0, 0};
        int draft_arr[3] = {0, 0, 0};
        for (const TabState& t : cur.tab_strip().tabs()) {
            if (t.tab_id >= 1u && t.tab_id <= 3u) {
                open_ids.insert(t.tab_id);
                scroll_arr[t.tab_id - 1u] = (t.scroll_y > 0.5f) ? 1 : 0;
                draft_arr[t.tab_id - 1u] = t.draft_text.empty() ? 0 : 1;
            }
        }
        // Closed tabs keep their last scroll/draft in the model map; mirror via tab_strip undo stack + drafts.
        for (const TabState& t : cur.tab_strip().undo_tabs()) {
            if (t.tab_id >= 1u && t.tab_id <= 3u) {
                scroll_arr[t.tab_id - 1u] = (t.scroll_y > 0.5f) ? 1 : 0;
                draft_arr[t.tab_id - 1u] = t.draft_text.empty() ? 0 : 1;
            }
        }
        if (drop_draft_fault) {
            draft_arr[0] = 0;
            draft_arr[1] = 0;
            draft_arr[2] = 0;
        }
        std::string open_str = "{";
        bool first = true;
        for (std::uint64_t id : open_ids) {
            if (!first) open_str += ", ";
            open_str += std::to_string(id);
            first = false;
        }
        open_str += "}";
        if (emitted > 0) out << ",\n";
        out << "    [op |-> \"" << op << "\", tab |-> " << tab
            << ", scroll |-> " << scroll << ", draft |-> " << draft
            << ", sel |-> " << tla_bool(sel)
            << ", openTabs |-> " << open_str
            << ", activeTab |-> " << cur.tab_strip().active_tab_id()
            << ", scrollMap |-> <<" << scroll_arr[0] << ", " << scroll_arr[1] << ", " << scroll_arr[2] << ">>"
            << ", draftMap |-> <<" << draft_arr[0] << ", " << draft_arr[1] << ", " << draft_arr[2] << ">>"
            << ", locked |-> " << tla_bool(!cur.client_lock().draws_content())
            << ", corruptRejected |-> " << tla_bool(corrupt_rejected) << "]";
        ++emitted;
    };

    if (faulty == "dropdraft") {
        // Edit tab 1 to have a non-empty draft, start_swap, then finish_swap with a dropped draft.
        (void)shell.tab_strip().set_tab_draft(1, "unsent-draft", 0.0f, 0, 0);
        (void)shell.select_tab(1, 2.0);
        emit_shell(shell, "edit", 1, 0, 1, false, true);
        const auto bytes = shell.save_handover();
        emit_shell(shell, "start_swap", 1, 0, 1, false, true);
        WindowShell next;
        (void)next.client_lock().prompt();
        (void)next.client_lock().answer(1, LockAnswer::Granted, 1.0);
        (void)next.restore_handover(nexus::app::store::ByteSpan(bytes));
        emit_shell(next, "finish_swap", 1, 0, 1, false, true, /*drop_draft_fault=*/true);
        out << "\n>>\n====\n";
        out.close();
        std::printf("app_window_walk --handover seed=%llu records %d\n",
                    static_cast<unsigned long long>(seed), emitted);
        return 0;
    }

    // Open tabs 2 and 3 via real WindowShell::open_tab so all 3 tabs participate.
    for (int tid : {2, 3}) {
        (void)shell.open_tab(mk(static_cast<std::uint64_t>(tid)));
        emit_shell(shell, "open", tid, 0, 0, false, true);
    }

    double now_sec = 2.0;
    bool in_swap = false;
    nexus::app::store::Bytes saved_bytes;

    for (int i = 0; i < steps; ++i) {
        now_sec += 1.0;
        if (in_swap) {
            const std::uint64_t c = rng() % 2u;
            if (c == 0 && !saved_bytes.empty()) {
                auto corrupt = saved_bytes;
                corrupt[corrupt.size() - 1u] ^= 0x5Au;
                WindowShell probe;
                (void)probe.client_lock().prompt();
                (void)probe.client_lock().answer(1, LockAnswer::Granted, now_sec);
                const Status bad = probe.restore_handover(nexus::app::store::ByteSpan(corrupt));
                emit_shell(shell, "corrupt", 1, 0, 0, false, !bad.is_ok());
            } else {
                WindowShell next;
                (void)next.client_lock().prompt();
                (void)next.client_lock().answer(1, LockAnswer::Granted, now_sec);
                const Status ok = next.restore_handover(nexus::app::store::ByteSpan(saved_bytes));
                if (!ok.is_ok()) return 1;
                shell = std::move(next);
                in_swap = false;
                emit_shell(shell, "finish_swap", 1, 0, 0, false, true);
            }
            continue;
        }

        const std::uint64_t r = rng() % 4u;
        if (r == 0 || r == 1) {
            const int tid = 1 + static_cast<int>(rng() % 3u);
            const int scr = static_cast<int>(rng() % 2u);
            const int drf = static_cast<int>(rng() % 2u);
            const bool sel = (rng() % 2u) == 1u;
            const std::string text = drf ? ("draft-" + std::to_string(i)) : "";
            (void)shell.select_tab(static_cast<std::uint64_t>(tid), now_sec);
            (void)shell.tab_strip().set_tab_draft(static_cast<std::uint64_t>(tid), text,
                                                  scr ? 42.0f : 0.0f, sel ? 1 : 0, sel ? 5 : 0);
            shell.draft_for_session(static_cast<std::uint64_t>(tid) * 10u).text = text;
            emit_shell(shell, "edit", tid, scr, drf, sel, true);
        } else if (r == 2) {
            if (shell.client_lock().draws_content()) {
                shell.client_lock().relock(LockReason::Manual);
            } else {
                const std::uint64_t aid = shell.client_lock().prompt();
                shell.client_lock().answer(aid, LockAnswer::Granted, now_sec, "walk");
            }
            emit_shell(shell, "toggle_lock", 1, 0, 0, false, true);
        } else {
            saved_bytes = shell.save_handover();
            in_swap = true;
            emit_shell(shell, "start_swap", 1, 0, 0, false, true);
        }
    }
    if (in_swap) {
        WindowShell next;
        (void)next.client_lock().prompt();
        (void)next.client_lock().answer(1, LockAnswer::Granted, now_sec);
        if (!next.restore_handover(nexus::app::store::ByteSpan(saved_bytes)).is_ok()) return 1;
        shell = std::move(next);
        emit_shell(shell, "finish_swap", 1, 0, 0, false, true);
    }

    out << "\n>>\n====\n";
    out.close();
    std::printf("app_window_walk --handover seed=%llu records %d\n",
                static_cast<unsigned long long>(seed), emitted);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];
    std::string mode = "--lock";
    std::string faulty;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--handover") == 0) mode = "--handover";
        else if (std::strcmp(argv[i], "--lock") == 0) mode = "--lock";
        else if (std::strncmp(argv[i], "--faulty-", 9) == 0) faulty = argv[i] + 9;
    }
    return mode == "--handover" ? run_handover_walk(seed, steps, out_path, faulty)
                                : run_lock_walk(seed, steps, out_path, faulty);
}
