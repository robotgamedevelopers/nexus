#include "fs.h"
#include "window_shell.h"

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

void pump(sync::ServerSync& srv, sync::WindowSync& win, window::WindowShell& shell, int rounds = 6) {
    window::AnimationPolicy anim;
    for (int i = 0; i < rounds; ++i) {
        (void)win.tick();
        (void)srv.tick();
        (void)win.tick();
        shell.sync_from_engine(win, sync::LinkPhase::Connected, 0u, 0.016, anim);
    }
}

void test_format_session_status_banner_all_states() {
    // 1. Healthy
    sync::SessionStatusRecord healthy;
    healthy.session_id = "1";
    healthy.driver_alive = true;
    const auto b_ok = window::format_session_status_banner(healthy);
    CHECK(!b_ok.active);
    CHECK(b_ok.severity == window::SessionStatusSeverity::Healthy);
    CHECK(b_ok.session_id == 1u);
    CHECK(b_ok.summary.empty() && b_ok.detail.empty());

    // 2. driver_down only
    sync::SessionStatusRecord down;
    down.session_id = "2";
    down.driver_down = true;
    const auto b_down = window::format_session_status_banner(down);
    CHECK(b_down.active && b_down.severity == window::SessionStatusSeverity::Error);
    CHECK(b_down.session_id == 2u && b_down.code == "driver_down");
    CHECK(b_down.summary == "Driver stopped");
    CHECK(!b_down.detail.empty());

    // 3. sign_in_held
    sync::SessionStatusRecord sign_in;
    sign_in.session_id = "3";
    sign_in.sign_in_held = true;
    sign_in.driver_down = true;
    sign_in.error_code = "no_credential";
    sign_in.error_message = "sign in required";
    const auto b_sign = window::format_session_status_banner(sign_in);
    CHECK(b_sign.active && b_sign.severity == window::SessionStatusSeverity::Warning);
    CHECK(b_sign.code == "no_credential");
    CHECK(b_sign.summary == "Sign-in required");
    CHECK(b_sign.detail == "sign in required");

    // 4. credits_out
    sync::SessionStatusRecord credits;
    credits.session_id = "4";
    credits.credits_out = true;
    credits.driver_down = true;
    const auto b_cred = window::format_session_status_banner(credits);
    CHECK(b_cred.active && b_cred.severity == window::SessionStatusSeverity::Warning);
    CHECK(b_cred.code == "credits_out");
    CHECK(b_cred.summary == "Account out of credits");

    // 5. has_terminal_error + last_exit_status
    sync::SessionStatusRecord exit_err;
    exit_err.session_id = "5";
    exit_err.driver_down = true;
    exit_err.has_terminal_error = true;
    exit_err.last_exit_status = 137;
    exit_err.error_code = "driver_exit";
    exit_err.error_message = "RETURNED: driver exited while turn was open.";
    const auto b_exit = window::format_session_status_banner(exit_err);
    CHECK(b_exit.active && b_exit.severity == window::SessionStatusSeverity::Error);
    CHECK(b_exit.code == "driver_exit");
    CHECK(b_exit.summary.find("exit 137") != std::string::npos);
    CHECK(b_exit.detail.find("RETURNED:") != std::string::npos);

    // 6. uncertain_dispatch + uncertain_request_id
    sync::SessionStatusRecord unc;
    unc.session_id = "6";
    unc.driver_alive = true;
    unc.has_terminal_error = true;
    unc.uncertain_dispatch = true;
    unc.error_code = "dispatch_uncertain";
    unc.error_message = "Prompt delivery could not be confirmed.";
    unc.uncertain_request_id = "4:win1:0000000000000001:0000000000000009";
    const auto b_unc = window::format_session_status_banner(unc);
    CHECK(b_unc.active && b_unc.severity == window::SessionStatusSeverity::Warning);
    CHECK(b_unc.code == "dispatch_uncertain");
    CHECK(b_unc.summary.find("unconfirmed") != std::string::npos);
    CHECK(b_unc.detail.find("request=4:win1:0000000000000001:0000000000000009") != std::string::npos);

    // 7. An ended login and a stopped driver are said before it, with it in the detail.
    unc.sign_in_held = true;
    const auto b_login = window::format_session_status_banner(unc);
    CHECK(b_login.summary == "Sign-in required" && b_login.code == "sign_in_held");
    CHECK(b_login.detail.find("could not be confirmed") != std::string::npos);
    unc.sign_in_held = false;
    unc.driver_alive = false;
    unc.driver_down = true;
    const auto b_stopped = window::format_session_status_banner(unc);
    CHECK(b_stopped.summary == "Driver stopped" && b_stopped.code == "driver_down");
    CHECK(b_stopped.detail.find("could not be confirmed") != std::string::npos);
}

void test_window_shell_sync_banner_render_and_recovery() {
    store::MemFs fs;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "win_status_surface", store::OpenOptions{}, st).is_ok());

    sync::MemoryChannelPair pair;
    sync::ServerSync srv(*st, pair.server_side());
    CHECK(srv.start().is_ok());

    sync::WindowOptions wopts;
    wopts.client_id = "win-surface";
    wopts.client_epoch = 1u;
    sync::WindowSync win(pair.window_side(), wopts);
    CHECK(win.send_hello().is_ok());

    window::WindowShell shell(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    window::TabState tab1;
    tab1.tab_id = 1u;
    tab1.group = window::TabGroup::Ai;
    tab1.title = "alpha";
    tab1.session_id = 1u;
    CHECK(shell.open_tab(tab1).is_ok());

    window::TabState tab2;
    tab2.tab_id = 2u;
    tab2.group = window::TabGroup::Ai;
    tab2.title = "beta";
    tab2.session_id = 2u;
    CHECK(shell.open_tab(tab2).is_ok());
    CHECK(shell.select_tab(1u, 0.0).is_ok());
    window::WidgetTree root_tree;
    window::WidgetNode root_node;
    root_node.kind = window::WidgetKind::Column;
    (void)root_tree.add_node(root_node);
    shell.set_panel_tree(0u, std::move(root_tree));

    // Publish healthy transcript + status for session 1.
    sync::SessionProjectionInput proj;
    proj.session_id = 1u;
    proj.driver_alive = true;
    proj.transcript_entries.push_back(sync::SyncedTranscriptEntry{1u, 1u, sync::SyncedTranscriptKind::Person, true, false, "hi"});
    proj.transcript_entries.push_back(sync::SyncedTranscriptEntry{2u, 1u, sync::SyncedTranscriptKind::Ai, true, false, "hello"});
    CHECK(sync::publish_session_projection(*st, proj).is_ok());
    pump(srv, win, shell);

    CHECK(!shell.tab_has_error(1u));
    CHECK(!shell.session_status_banner_for(1u).has_value());
    CHECK(!shell.active_session_status_banner().has_value());
    const auto* tx0 = shell.find_transcript_for_session(1u);
    CHECK(tx0 != nullptr && tx0->committed_entries().size() == 2u);
    const auto healthy_frame = shell.render_active_frame(1u);

    // Transition session 1 to terminal error + exit 137.
    proj.driver_alive = false;
    proj.driver_down = true;
    proj.last_turn_errored = true;
    proj.last_exit_status = 137;
    proj.last_error_code = "driver_exit";
    proj.last_error_message = "driver exited 137";
    CHECK(sync::publish_session_projection(*st, proj).is_ok());
    pump(srv, win, shell);

    CHECK(shell.tab_has_error(1u));
    CHECK(!shell.tab_has_error(2u));
    const auto active_b = shell.active_session_status_banner();
    CHECK(active_b.has_value() && active_b->severity == window::SessionStatusSeverity::Error);
    CHECK(active_b->summary.find("exit 137") != std::string::npos);
    CHECK(active_b->detail == "driver exited 137");

    // Rendering active frame draws the status banner without mutating Starlark diagnostics_ or transcript!
    const auto err_frame = shell.render_active_frame(2u);
    CHECK(err_frame.cmd_count > healthy_frame.cmd_count);
    bool found_overlay = false;
    for (std::size_t i = 0; i < err_frame.cmd_count; ++i) {
        if (err_frame.cmds[i].kind == window::DrawCmdKind::DiagnosticOverlay &&
            err_frame.cmds[i].text.find("exit 137") != std::string_view::npos) {
            found_overlay = true;
        }
    }
    CHECK(found_overlay);
    for (std::size_t i = 0; i < err_frame.hit_count; ++i) {
        CHECK(err_frame.hits[i].role != window::HitRole::DiagnosticSendToAi);
    }
    CHECK(shell.diagnostics().empty());

    shell.set_panel_starlark_error(0u, "example panel", "example error", "example detail");
    const auto combined_frame = shell.render_active_frame(3u);
    const window::DrawCmd* status_draw = nullptr;
    const window::DrawCmd* diagnostic_draw = nullptr;
    for (std::size_t i = 0; i < combined_frame.cmd_count; ++i) {
        const auto& cmd = combined_frame.cmds[i];
        if (cmd.kind != window::DrawCmdKind::DiagnosticOverlay) continue;
        if (cmd.text.find("exit 137") != std::string_view::npos) status_draw = &cmd;
        if (cmd.text == "example error") diagnostic_draw = &cmd;
    }
    CHECK(status_draw != nullptr && diagnostic_draw != nullptr);
    if (status_draw && diagnostic_draw) {
        CHECK(status_draw->rect.y + status_draw->rect.h <= diagnostic_draw->rect.y);
    }
    std::size_t send_actions = 0;
    for (std::size_t i = 0; i < combined_frame.hit_count; ++i) {
        if (combined_frame.hits[i].role == window::HitRole::DiagnosticSendToAi) ++send_actions;
    }
    CHECK(send_actions == 1u);
    shell.clear_panel_starlark_error(0u);
    CHECK(shell.find_transcript_for_session(1u)->committed_entries().size() == 2u);

    // Switching to healthy tab 2 hides active banner while tab 1 error flag remains set.
    CHECK(shell.select_tab(2u, 1.0).is_ok());
    CHECK(!shell.active_session_status_banner().has_value());
    CHECK(shell.tab_has_error(1u));

    // Switch back to tab 1, transition to uncertain_dispatch, verify repeated syncs don't duplicate transcript.
    CHECK(shell.select_tab(1u, 2.0).is_ok());
    proj.driver_alive = true;
    proj.driver_down = false;
    proj.last_exit_status.reset();
    proj.uncertain_dispatch = true;
    proj.uncertain_request_id = "11:win-surface:0000000000000001:0000000000000002";
    proj.last_error_code = "dispatch_uncertain";
    proj.last_error_message = "unconfirmed delivery";
    CHECK(sync::publish_session_projection(*st, proj).is_ok());
    pump(srv, win, shell, 12);

    const auto unc_b = shell.active_session_status_banner();
    CHECK(unc_b.has_value() && unc_b->severity == window::SessionStatusSeverity::Warning);
    CHECK(unc_b->detail.find("request=11:win-surface:0000000000000001:0000000000000002") != std::string::npos);
    CHECK(shell.find_transcript_for_session(1u)->committed_entries().size() == 2u);

    // Recovery: clear all error/uncertain flags -> banner & tab_has_error clear cleanly.
    proj.last_turn_errored = false;
    proj.uncertain_dispatch = false;
    proj.uncertain_request_id.clear();
    proj.last_error_code.clear();
    proj.last_error_message.clear();
    CHECK(sync::publish_session_projection(*st, proj).is_ok());
    pump(srv, win, shell);

    CHECK(!shell.tab_has_error(1u));
    CHECK(!shell.session_status_banner_for(1u).has_value());
    CHECK(!shell.active_session_status_banner().has_value());
    CHECK(shell.find_transcript_for_session(1u)->committed_entries().size() == 2u);
}

}  // namespace

int main() {
    test_format_session_status_banner_all_states();
    test_window_shell_sync_banner_render_and_recovery();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_window_status_surface_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_window_status_surface_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
