// nexus-engine: Unified Nexus v2 13-Layer Engine + 9-Layer Game Runtime Executable.
#include "app/engine/engine.h"
#include "app/engine/engine_cli.h"
#include "app/runtime/loader.h"

#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <errno.h>
#include <signal.h>
#endif

int main(int argc, char** argv) {
    using namespace nexus::app::engine;
#if !defined(_WIN32)
    {
        struct sigaction sa{};
        sa.sa_handler = SIG_IGN;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        if (::sigaction(SIGPIPE, &sa, nullptr) != 0) {
            std::fprintf(stderr, "nexus-engine: sigaction(SIGPIPE, SIG_IGN) failed: errno %d\n", errno);
            return 1;
        }
    }
#endif

    EngineCliArgs parsed;
    if (const int prc = parse_engine_cli(argc, argv, parsed, stderr); prc != 0) {
        return prc;
    }

    const std::string& mode = parsed.mode;
    EngineConfig& cfg = parsed.cfg;
    const std::string& module_path = parsed.module_path;
    const std::string& bind_host = parsed.bind_host;
    const std::string& server_host = parsed.server_host;
    const std::string& ready_file = parsed.ready_file;
    const std::string& connect_file = parsed.connect_file;
    const bool print_connect = parsed.print_connect;
    std::uint16_t port = parsed.port;
    const std::int64_t max_ms = parsed.max_ms;
    const std::intptr_t conn_fd = parsed.conn_fd;
    const bool expect_handover = parsed.expect_handover;
    const bool send_shutdown = parsed.send_shutdown;
    const bool ephemeral_state = parsed.ephemeral_state;
    const bool cutover_dry_run = parsed.cutover_dry_run;
    const bool cutover_rollback = parsed.cutover_rollback;
    const std::string& home_dir = parsed.home_dir;
    const std::string& v1_server_dir = parsed.v1_server_dir;
    const std::string& v1_client_dir = parsed.v1_client_dir;
    const std::string& v2_root_dir = parsed.v2_root_dir;
    const std::string& server_unit_path = parsed.server_unit_path;
    const std::string& macos_plist_path = parsed.macos_plist_path;
    const std::string& service_ctl_bin = parsed.service_ctl_bin;
    const std::string& launchd_domain = parsed.launchd_domain;
    const std::uint32_t expected_held = parsed.expected_held;
    const std::uint64_t hb_timeout_ms = parsed.hb_timeout_ms;

    if (mode == "self-check" || mode == "--self-check") {
        if (cfg.state_dir.empty()) {
            std::fprintf(stderr, "nexus-engine self-check: --state-dir required\n");
            return 2;
        }
        std::error_code ec_clean;
        if (ephemeral_state) std::filesystem::remove_all(cfg.state_dir, ec_clean);
        UnifiedServerEngine eng(cfg);
        if (const auto st = eng.open(false); !st.ok()) {
            std::fprintf(stderr, "nexus-engine self-check failed: %s\n", st.what.c_str());
            return 1;
        }
        std::printf("nexus-engine self-check ok: wall=%s modules=%zu self_tests=%zu\n",
                    eng.active_wall_plan().ok() ? "ok" : "refused",
                    eng.loaded_starlark_modules(),
                    eng.passed_starlark_tests());
        return 0;
    }

    if (mode == "server" || mode == "window") {
        const auto side = (mode == "server") ? nexus::core::interface::Side::server
                                             : nexus::core::interface::Side::window;
        NexusAppRunOptions opts{};
        opts.struct_size = static_cast<std::uint32_t>(sizeof(NexusAppRunOptions));
        opts.abi_version = NEXUS_APP_ABI_VERSION;
        opts.connection_handle = conn_fd;
        opts.flags = expect_handover ? NEXUS_APP_FLAG_EXPECT_HANDOVER : 0u;
        opts.expected_held = expected_held;
        opts.heartbeat_timeout_ms = hb_timeout_ms;

        if (!module_path.empty()) {
            nexus::app::runtime::AppModule app_mod;
            if (const auto ls = nexus::app::runtime::AppModule::load(module_path, app_mod); !ls.ok()) {
                std::fprintf(stderr, "nexus-engine module load failed: %s\n", ls.what.c_str());
                return 1;
            }
            nexus::core::platform::Handle conn_h(conn_fd);
            const auto rs = app_mod.run(side, conn_h, expect_handover, expected_held, hb_timeout_ms);
            (void)conn_h.release();
            if (!rs.ok()) {
                std::fprintf(stderr, "nexus-engine module failed: %s\n", rs.what.c_str());
                return 1;
            }
            return 0;
        }

        const int rc = run_unified_l6_side(side, &opts, cfg);
        if (rc != 0) std::fprintf(stderr, "nexus-engine %s exited %d: %s\n", mode.c_str(), rc, opts.error_buf);
        return rc;
    }

    if (mode == "ssp-server") {
        if (cfg.state_dir.empty()) {
            std::fprintf(stderr, "nexus-engine ssp-server: --state-dir required\n");
            return 2;
        }
        if (const auto bs = check_link_bind_address(bind_host); !bs.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-server: %s\n", bs.what.c_str());
            return 2;
        }
        UnifiedServerEngine eng(cfg);
        if (const auto st = eng.open(false); !st.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-server open failed: %s\n", st.what.c_str());
            return 1;
        }
        // The install's key, random, made once and kept 0600 in the state directory (opened above, so it exists).
        std::vector<std::uint8_t> key;
        bool key_is_new = false;
        if (const auto ks = load_or_create_link_key(cfg.state_dir + "/link.key", key, &key_is_new); !ks.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-server: link key: %s\n", ks.what.c_str());
            return 1;
        }
        const int rc = run_ssp_server_loop(eng, bind_host, port, key, ready_file, max_ms, cfg.state_dir, key_is_new,
                                           print_connect);
        nexus::core::link::secure_zero(key.data(), key.size());
        return rc;
    }

    if (mode == "ssp-client") {
        if (connect_file.empty()) {
            std::fprintf(stderr, "nexus-engine ssp-client: --connect-file required (a 0600 file with the server's "
                                 "NEXUS CONNECT line, its ready file or the ssh bootstrap's)\n");
            return 2;
        }
        nexus::core::link::ConnectInfo ci;
        if (const auto cs = read_connect_file(connect_file, ci); !cs.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-client: %s\n", cs.what.c_str());
            return 2;
        }
        if (port == 0) port = ci.port;
        SspClientReport rep;
        if (const auto st = run_ssp_client_e2e(cfg, server_host, port, ci.key, send_shutdown, rep); !st.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-client failed: %s\n", st.what.c_str());
            return 1;
        }
        std::printf(
            "nexus-engine ssp-client ok: backend=%s connected=%d policy=%d sprint=%d sync=%d surface=%d (%ux%u, non_bg=%zu)\n",
            rep.window_backend.c_str(),
            rep.connected ? 1 : 0,
            rep.policy_ok ? 1 : 0,
            rep.sprint_landed ? 1 : 0,
            rep.sync_replicated ? 1 : 0,
            rep.iosurface_or_shm_presented ? 1 : 0,
            rep.rendered_w,
            rep.rendered_h,
            rep.non_bg_pixels);
        return (rep.connected && rep.policy_ok && rep.sprint_landed &&
                rep.sync_replicated && rep.iosurface_or_shm_presented)
                   ? 0
                   : 1;
    }

    if (mode == "cutover") {
        if (home_dir.empty() || v1_server_dir.empty() || v2_root_dir.empty()) {
            std::fprintf(stderr,
                         "nexus-engine cutover: --home-dir, --v1-server-dir, and --v2-root-dir required\n");
            return 2;
        }
        UnifiedCutoverConfig ucfg;
        ucfg.repo_root = cfg.repo_root;
        ucfg.dry_run = cutover_dry_run;
#if defined(__APPLE__)
        ucfg.handover.v1.host = nexus::app::migration::HostKind::MacOs;
#else
        ucfg.handover.v1.host = nexus::app::migration::HostKind::Linux;
#endif
        ucfg.handover.v1.home_dir = home_dir;
        ucfg.handover.v1.v1_server_dir = v1_server_dir;
        ucfg.handover.v1.v1_client_dir = v1_client_dir.empty() ? (home_dir + "/.nexus/client") : v1_client_dir;
        ucfg.handover.v1.server_service_unit_path = server_unit_path;
        ucfg.handover.v1.macos_client_plist_path = macos_plist_path;
        ucfg.handover.v2_root_dir = v2_root_dir;
        if (!service_ctl_bin.empty()) {
            ucfg.subprocess_service_cfg.launchctl_executable = service_ctl_bin;
            ucfg.subprocess_service_cfg.systemctl_executable = service_ctl_bin;
        }
        if (!launchd_domain.empty()) {
            ucfg.subprocess_service_cfg.launchd_domain = launchd_domain;
        }
        if (cutover_rollback) {
            if (const auto st = run_unified_rollback(ucfg, "manual-cli-rollback"); !st.ok()) {
                std::fprintf(stderr, "nexus-engine cutover --rollback failed: %s\n", st.what.c_str());
                return 1;
            }
            std::printf("nexus-engine cutover rollback ok\n");
            return 0;
        }
        nexus::app::migration::HandoverReport rep;
        if (const auto st = run_unified_cutover(ucfg, rep); !st.ok()) {
            std::fprintf(stderr, "nexus-engine cutover failed: %s\n", st.what.c_str());
            return 1;
        }
        std::printf("nexus-engine cutover ok: dry_run=%d phase=%s owner=%s v1_identical=%d records=%zu\n",
                    rep.dry_run ? 1 : 0,
                    nexus::app::migration::phase_tla_name(rep.phase),
                    nexus::app::migration::service_owner_tla_name(rep.service_owner),
                    rep.v1_byte_identical ? 1 : 0,
                    rep.counts.a2_records_committed);
        return 0;
    }

    std::fprintf(stderr, "nexus-engine: unknown mode '%s'\n", mode.c_str());
    return 2;
}
