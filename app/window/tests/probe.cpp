#include "window.h"

#include <cstdio>

int main() {
    using namespace nexus::app::window;
    ChromeConfig cfg;
    TabStrip strip;
    (void)strip.validate_config(cfg);
    ClientLock lock(600.0, true);
    auto auth = make_platform_authenticator(PlatformAuthKind::LinuxPamPolkit);
    (void)lock.overlay_descriptor(*auth);
    const auto dash = compute_pending_dash_pattern(240.0f, 64.0f, 2.0f, 10.0f, 3.0f, 2.0f, 1);
    ReplyImageCache cache;
    (void)cache.held_bytes();
    KnightRiderBar bar;
    bar.set_row_width(660.0f, 1.0f);
    AnimationPolicy anim;
    bar.tick(0.016, anim);
    TerminalTabView term(1, 80, 24);
    term.feed_output("nexus");
    SoundEvents sounds;
    (void)sounds.raise(sound_event::kTabSelected, false);
    WidgetRenderer renderer(64u * 1024u);
    WidgetTree tree;
    ResponsiveMetrics metrics = compute_responsive_metrics(cfg, FormFactor::Desktop, 1000.0f, 780.0f, {}, false, false);
    const RenderedFrame rf = renderer.render_frame(tree, nullptr, 0, lock, metrics, 0);
    WindowShell shell;
    SessionTranscript st;
    st.append_streaming_ai(1, "stream");
    st.append_command_notice(format_antigravity_usage(nexus::app::sync::SessionMeter{}), true, "antigravity");
    SecretDialogController sdc;
    (void)sdc.is_open();
    (void)shell.open_ai_named_session(99, 990, "probe pro", "probe brief");
    (void)shell.save_handover();
    std::printf("app_window_probe: dash=%d locked=%d cmds=%zu\n",
                dash.dashed ? 1 : 0, rf.locked ? 1 : 0, rf.cmd_count);
    return (dash.dashed && rf.locked) ? 0 : 1;
}
