#include "window.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace nexus::app::window;

namespace {

int run_lock_walk(std::uint64_t seed, int steps, const std::string& out_path, const std::string& faulty) {
    std::mt19937_64 rng(seed);
    ClientLock lock(5.0, true);
    auto auth = make_platform_authenticator(PlatformAuthKind::AppleLocalAuthentication);
    SoundEvents sounds;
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
    std::uint64_t last_attempt = 0;
    int emitted = 0;
    for (int i = 0; i < steps; ++i) {
        now_sec += 1.0;
        const std::uint64_t r = rng() % 6u;
        std::string op = "frame";
        bool refused = false;
        if (r == 0 && lock.state() == LockState::Locked) {
            last_attempt = lock.prompt();
            op = "prompt";
        } else if (r == 1 && lock.state() == LockState::Prompting) {
            const LockAnswer ans = (rng() % 3u == 0u) ? LockAnswer::Failed : LockAnswer::Granted;
            lock.answer(last_attempt, ans, now_sec, "auth");
            op = (ans == LockAnswer::Granted) ? "unlock" : "refuse";
        } else if (r == 2) {
            lock.relock(LockReason::Sleep);
            op = "relock";
        } else if (r == 3) {
            now_sec += 6.0;
            lock.tick(now_sec);
            op = (lock.state() == LockState::Locked) ? "idle" : "tick";
        } else if (r == 4) {
            const Status st = lock.reject_game_lock_action("game_starlark", "disable_lock");
            refused = !st.is_ok();
            op = "starlark";
        }

        const RenderedFrame rf = renderer.render_frame(tree, nullptr, 0, lock, metrics, static_cast<std::uint64_t>(i));
        bool frame_drew = !rf.content_blanked && rf.cmd_count > 0;
        if (faulty == "contentleak" && i == 0) {
            frame_drew = true;  // Faulty trace witness: leak content while locked!
        }
        const bool audio_played = sounds.raise(sound_event::kPromptSent, lock.draws_content());
        const bool input_ok = lock.input(now_sec);

        if (emitted > 0) out << ",\n";
        out << "    [op |-> \"" << op << "\", state |-> \"" << lock_state_name(lock.state())
            << "\", frameDrew |-> " << (frame_drew ? "TRUE" : "FALSE")
            << ", audioPlayed |-> " << (audio_played ? "TRUE" : "FALSE")
            << ", inputDelivered |-> " << (input_ok ? "TRUE" : "FALSE")
            << ", refused |-> " << (refused ? "TRUE" : "FALSE") << "]";
        ++emitted;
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
    (void)shell.client_lock().prompt();
    (void)shell.client_lock().answer(1, LockAnswer::Granted, 1.0);
    auto mk = [](std::uint64_t id, std::uint64_t sid, TabGroup g, const char* title) {
        TabState t;
        t.tab_id = id;
        t.session_id = sid;
        t.group = g;
        t.title = title;
        return t;
    };
    (void)shell.open_tab(mk(1, 10, TabGroup::Dashboard, "Sprint"));
    (void)shell.open_tab(mk(2, 20, TabGroup::Ai, "Emma"));
    (void)shell.open_tab(mk(3, 30, TabGroup::Terminal, "zsh"));

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppWindowHandoverTraceData ----\n";
    out << "EXTENDS Integers, Sequences\n";
    out << "Trace == <<\n";

    int emitted = 0;
    for (int i = 0; i < steps; ++i) {
        const std::uint64_t aid = 20;
        auto& draft = shell.draft_for_session(aid);
        draft.text = "step-" + std::to_string(i);
        (void)shell.tab_strip().set_tab_draft(2, draft.text, static_cast<float>(10 + (i % 7) * 12), 1, 5);
        (void)shell.select_tab((rng() % 2u == 0u) ? 2u : 3u, static_cast<double>(i));

        auto bytes = shell.save_handover();
        auto corrupt = bytes;
        corrupt[corrupt.size() - 1] ^= 0x5Au;

        WindowShell next;
        const Status bad = next.restore_handover(nexus::app::store::ByteSpan(corrupt));
        const Status ok = next.restore_handover(nexus::app::store::ByteSpan(bytes));

        bool preserved = ok.is_ok() &&
                         next.tab_strip().tabs().size() == shell.tab_strip().tabs().size() &&
                         next.tab_strip().active_tab_id() == shell.tab_strip().active_tab_id() &&
                         next.draft_for_session(aid).text == draft.text;
        if (faulty == "dropdraft" && i == 0) {
            preserved = false;
        }
        const bool corrupt_refused = !bad.is_ok();

        if (emitted > 0) out << ",\n";
        out << "    [tabCount |-> " << next.tab_strip().tabs().size()
            << ", preserved |-> " << (preserved ? "TRUE" : "FALSE")
            << ", corruptRefused |-> " << (corrupt_refused ? "TRUE" : "FALSE") << "]";
        ++emitted;
        (void)shell.restore_handover(nexus::app::store::ByteSpan(bytes));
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
