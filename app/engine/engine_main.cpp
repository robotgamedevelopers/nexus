#include "app/starlark/starlark.h"
#include "app/starlark/json_lite.h"
// nexus-engine: Unified Nexus v2 13-Layer Engine + 9-Layer Game Runtime Executable.
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/homes_check.h"
#include "app/migration/importer_gate.h"
#include "app/runtime/loader.h"
#include "app/engine/server_wrap_store.h"
#include "app/engine/no_core_dumps.h"

#include <chrono>
#include <charconv>
#include <iostream>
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
    // No core file holds the vault's keys or any secret this process has (app/engine/no_core_dumps.h).
    if (!no_core_dumps()) {
        std::fprintf(stderr, "nexus-engine: core dumps could not be turned off: errno %d\n", errno);
    }

    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: nexus-engine <server|window|ssp-server|ssp-client|text-client|import|cutover|self-check> [options]\n");
        return 2;
    }

    const std::string mode = argv[1];
    EngineConfig cfg;
    SspClientOptions connection;
    bool read_latest = false;
    std::string module_path;
    std::string bind_host = "127.0.0.1";  // loopback unless --bind names the tailnet address; never a wildcard
    std::string server_host = "127.0.0.1";
    std::string ready_file;
    std::string connect_file;
    bool print_connect = false;
    std::uint16_t port = 0;
    std::int64_t max_ms = mode == "text-client" ? 600000 : 30000;
    std::intptr_t conn_fd = nexus::core::platform::invalid_handle;
    bool expect_handover = false;
    bool send_shutdown = false;
    bool ephemeral_state = false;
    bool cutover_dry_run = false;
    bool cutover_rollback = false;
    std::string home_dir;
    std::string v1_server_dir;
    std::string v1_client_dir;
    std::string v2_root_dir;
    std::string import_from;
    std::string import_to;
    std::string import_client;
    std::string import_home;
    std::string import_mas_owner, import_workspace_org, import_profile;
    bool check_homes = false;
    bool check_names = false;
    bool import_look = false;
    bool import_trial = false;
    bool release_v1 = false;
    std::string server_unit_path;
    std::string macos_plist_path;
    std::string service_ctl_bin;
    std::string launchd_domain;
    std::uint32_t expected_held = 0;
    std::uint64_t hb_timeout_ms = 0;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next_val = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string{};
        };
        if (arg == "--state-dir") cfg.state_dir = next_val();
        else if (arg == "--repo-root") cfg.repo_root = next_val();
        else if (arg == "--module") module_path = next_val();
        else if (arg == "--bind") bind_host = next_val();
        else if (arg == "--host") server_host = next_val();
        else if (arg == "--gateway-port" || arg == "--text-session") {
            const auto value = next_val();
            std::uint64_t n = 0;
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, n);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !n ||
                (arg == "--gateway-port" && (n < 1024 || n > 65534))) {
                std::fprintf(stderr, "invalid %s\n", arg.c_str());
                return 2;
            }
            if (arg == "--gateway-port") connection.gateway_port = static_cast<std::uint16_t>(n);
            else connection.text_session = std::to_string(n);
        }
        else if (arg == "--read-latest") read_latest = true;
        else if (arg == "--fold-peer-talk") cfg.fold_peer_talk = true;
        else if (arg == "--port") port = static_cast<std::uint16_t>(std::strtoul(next_val().c_str(), nullptr, 10));
        else if (arg == "--connect-file") connect_file = next_val();
        else if (arg == "--print-connect") print_connect = true;
        else if (arg == "--key-hex") {
            std::fprintf(stderr, "nexus-engine: --key-hex is gone: a key on the command line is readable by every local "
                                 "user (ps); the server keeps its key in <state-dir>/link.key and the client reads "
                                 "--connect-file\n");
            return 2;
        }
        else if (arg == "--ready-file") ready_file = next_val();
        else if (arg == "--max-ms") max_ms = std::strtoll(next_val().c_str(), nullptr, 10);
        else if (arg == "--connection-fd") conn_fd = static_cast<std::intptr_t>(std::strtoll(next_val().c_str(), nullptr, 10));
        else if (arg == "--expect-handover") expect_handover = true;
        else if (arg == "--expected-held") expected_held = static_cast<std::uint32_t>(std::strtoul(next_val().c_str(), nullptr, 10));
        else if (arg == "--heartbeat-timeout-ms") hb_timeout_ms = std::strtoull(next_val().c_str(), nullptr, 10);
        else if (arg == "--shutdown") send_shutdown = true;
        else if (arg == "--ephemeral-state") ephemeral_state = true;
        else if (arg == "--dry-run") cutover_dry_run = true;
        else if (arg == "--rollback") cutover_rollback = true;
        else if (arg == "--home-dir") home_dir = next_val();
        else if (arg == "--v1-server-dir") v1_server_dir = next_val();
        else if (arg == "--v1-client-dir") v1_client_dir = next_val();
        else if (arg == "--v2-root-dir") v2_root_dir = next_val();
        else if (arg == "--from") import_from = next_val();
        else if (arg == "--to") import_to = next_val();
        else if (arg == "--client") import_client = next_val();
        else if (arg == "--home") import_home = next_val();
        else if (arg == "--mas-owner") import_mas_owner = next_val();
        else if (arg == "--workspace-org") import_workspace_org = next_val();
        else if (arg == "--profile") import_profile = next_val();
        else if (arg == "--release-v1") release_v1 = true;
        else if (arg == "--check-homes") check_homes = true;
        else if (arg == "--check-names") check_names = true;
        else if (arg == "--look") import_look = true;
        else if (arg == "--trial") import_trial = true;
        else if (arg == "--server-unit") server_unit_path = next_val();
        else if (arg == "--macos-plist") macos_plist_path = next_val();
        else if (arg == "--service-ctl") service_ctl_bin = next_val();
        else if (arg == "--launchd-domain") launchd_domain = next_val();
        else if (mode == "import" || mode == "self-check") {
            // A mistyped flag is not what was asked for, and an import without it would say all is well.
            std::fprintf(stderr, "nexus-engine %s: %s is no option of it\n", mode.c_str(), arg.c_str());
            return 2;
        }
    }

    // Row 1.16: the person's login home (each AI's memory and home root, as v1's server HOME), when --home-dir names
    // it. The installed server is the application module (run_unified_l6_side), which takes it from HOME.
    if (!home_dir.empty()) cfg.login_home = home_dir;
    // The helper programs' directory, for ssp-server; the installed server reads the same name (run_unified_l6_side).
    if (const char* nova = std::getenv("NEXUS_NOVA_BIN_DIR"); mode == "ssp-server" && nova != nullptr) cfg.nova_bin_dir = nova;

    if (mode == "self-check" || mode == "--self-check") {
        if (cfg.state_dir.empty()) {
            std::fprintf(stderr, "nexus-engine self-check: --state-dir required\n");
            return 2;
        }
        std::error_code ec_clean;
        if (ephemeral_state) std::filesystem::remove_all(cfg.state_dir, ec_clean);
        // A check of a kept state dir opens its vault as the server does, with the seat keys' wrapping key.
        if (!ephemeral_state) {
            if (const auto ws = give_server_wrap_store(cfg); !ws.ok()) {
                std::fprintf(stderr, "nexus-engine self-check failed: %s\n", ws.format().c_str());
                return 1;
            }
        }
        UnifiedServerEngine eng(cfg);
        if (const auto st = eng.open(false); !st.ok()) {
            std::fprintf(stderr, "nexus-engine self-check failed: %s\n", st.what.c_str());
            return 1;
        }
        std::printf("nexus-engine self-check ok: wall=%s modules=%zu self_tests=%zu%s\n",
                    eng.active_wall_plan().ok() ? "ok" : "refused",
                    eng.loaded_starlark_modules(),
                    eng.passed_starlark_tests(), eng.import_held() ? " ais=held" : "");
        // An imported server, before the person's word: whether each AI's program would get its wall, with nothing started.
        if (!eng.import_held()) return 0;
        bool good = eng.active_wall_plan().ok();
        if (eng.loaded_starlark_modules() == 0) {
            good = false;
            std::printf("scripts: REFUSED: none were loaded (--repo-root names the directory that has scripts/)\n");
        }
        for (const auto& s : eng.bus().snapshot().sessions) {
            const std::string sid = std::to_string(s.id);
            const auto* snap = eng.drivers().session(sid);
            if (s.archived || snap == nullptr) continue;
            if (eng.has_configured_roster() && !eng.on_roster(snap->config.ai_name)) {
                std::printf("wall of %s, session %s: none: ais.json does not name it, so nothing starts it\n", snap->config.ai_name.c_str(), sid.c_str());
                continue;
            }
            const auto ws = snap->config.binary.empty() ? nexus::app::drivers::Status::refused("no program is named for its harness")
                                                        : eng.drivers().check_wall(sid);
            good = good && ws.is_ok();
            std::printf("wall of %s, session %s: %s\n", snap->config.ai_name.c_str(), sid.c_str(),
                        ws.is_ok() ? "ok" : ("REFUSED: " + ws.message()).c_str());
        }
        return good ? 0 : 3;  // 3: it opens, and something would not start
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
        if (!connection.text_session.empty()) {
            cfg.allow_window_prompt = [sid = connection.text_session](const auto& id, const auto&) {
                return sid == id;
            };
        }
        // Its vault is the server's: seat keys wrapped under the server's key, never written in plaintext.
        if (const auto ws = give_server_wrap_store(cfg); !ws.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-server: %s\n", ws.format().c_str());
            return 1;
        }
        UnifiedServerEngine eng(cfg);
        if (const auto st = eng.open(false); !st.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-server open failed: %s\n", st.what.c_str());
            return 1;
        }
        if (!connection.text_session.empty()) {
            const auto* snap = eng.drivers().session(connection.text_session);
            bool found = false;
            for (const auto& s : eng.bus().snapshot().sessions) {
                if (snap && !snap->config.binary.empty() && std::to_string(s.id) == connection.text_session && !s.archived &&
                    s.instance == "local" && s.ai_name == snap->config.ai_name) found = true;
            }
            if (!found) {
                std::fprintf(stderr, "no configured local driver for --text-session\n");
                return 2;
            }
            (void)eng.tick_bus();
        }
        // The install's key, random, made once and kept 0600 in the state directory (opened above, so it exists).
        std::vector<std::uint8_t> key;
        bool key_is_new = false;
        if (const auto ks = load_or_create_link_key(cfg.state_dir + "/link.key", key, &key_is_new); !ks.ok()) {
            std::fprintf(stderr, "nexus-engine ssp-server: link key: %s\n", ks.what.c_str());
            return 1;
        }
        const int rc = run_ssp_server_loop(eng, bind_host, port, key, ready_file, max_ms, cfg.state_dir, key_is_new,
                                           print_connect, connection.text_session);
        nexus::core::link::secure_zero(key.data(), key.size());
        return rc;
    }

    if (mode == "ssp-client" || mode == "text-client") {
        if (mode == "text-client") {
            if (connection.text_session.empty() || send_shutdown || max_ms <= 0) {
                std::fprintf(stderr, "text-client requires --text-session and a positive timeout\n");
                return 2;
            }
            cfg.fold_peer_talk = true;
            connection.timeout_ms = max_ms;
            if (!read_latest && (!std::getline(std::cin, connection.prompt) || connection.prompt.empty() ||
                                 connection.prompt.front() == '/')) {
                std::fprintf(stderr, "expected one plain text prompt on stdin\n");
                return 2;
            }
        } else if (!connection.text_session.empty() || read_latest) return 2;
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
        const auto st = run_ssp_client(cfg, server_host, port, ci.key, send_shutdown, rep, connection);
        nexus::core::link::secure_zero(ci.key.data(), ci.key.size());
        if (!st.ok()) {
            std::fprintf(stderr, "nexus-engine %s failed: %s\n", mode.c_str(), st.what.c_str());
            return 1;
        }
        if (mode == "text-client") return 0;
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

    // The side-by-side import (app/migration/importer.h): reads a v1 server directory, writes a new v2 state directory,
    // and touches nothing else. One line per kind: its name, how many, and the checksum the receipt keeps.
    if (mode == "import") {
        // Before v1 is ended: whether its stores have, and an import would carry, each secret its credentials.json names.
        if (check_names) {
            if (import_from.empty() || import_home.empty()) {
                std::fprintf(stderr, "nexus-engine import --check-names: --from <v1 server dir> and --home <the home of v1's login> required\n");
                return 2;
            }
            std::vector<std::string> lines;
            const auto st = nexus::app::migration::check_secret_names(import_from, import_home, lines);
            for (const auto& line : lines) std::printf("notice secrets: %s\n", line.c_str());
            if (!st.ok()) {
                std::fprintf(stderr, "nexus-engine import --check-names %s: %s%s%s\n", nexus::app::migration::status_code_name(st.code),
                             st.message.c_str(), st.fix.empty() ? "" : "; ", st.fix.c_str());
                return 1;
            }
            std::printf("nexus-engine import --check-names ok\n");
            return 0;
        }
        if (import_from.empty() || import_to.empty()) {
            std::fprintf(stderr, "nexus-engine import: --from <v1 server dir> and --to <new v2 state dir> required "
                                 "(with --release-v1: --to is the imported state dir); at the switch also --home <the home "
                                 "of v1's login>, whose secret store an import needs to be released, and --client <v1's "
                                 "window dir, ~/.nexus/client>; --mas-owner and --workspace-org when the import says it "
                                 "found neither; --profile <dir> when v1's drivers name two that differ\n");
            return 2;
        }
        // Before the person's word (app/engine/import_hold.h): what was carried by whole directories, all the way down.
        if (check_homes) {
            nexus::app::migration::HomesCheckReport homes;
            if (const auto st = nexus::app::migration::check_homes(import_from, import_to, homes); !st.ok()) {
                std::fprintf(stderr, "nexus-engine import --check-homes %s: %s%s%s\n", nexus::app::migration::status_code_name(st.code),
                             st.message.c_str(), st.fix.empty() ? "" : "; ", st.fix.c_str());
                return 1;
            }
            std::printf("nexus-engine import --check-homes ok: directories=%zu entries=%llu bytes=%llu\n", homes.trees,
                        static_cast<unsigned long long>(homes.entries), static_cast<unsigned long long>(homes.bytes));
            return 0;
        }
        if (import_trial && release_v1) {
            std::fprintf(stderr, "nexus-engine import: a --trial is never released\n");
            return 2;
        }
        // The swap step (app/migration/importer_gate.h): once v1 is stopped, give v2 what the import held back.
        if (release_v1) {
            nexus::app::migration::GateOptions gopts;
            gopts.from = import_from;
            gopts.to = import_to;
            nexus::app::migration::GateReport gate_rep;
            if (const auto st = nexus::app::migration::release_v1_gate(gopts, gate_rep); !st.ok()) {
                std::fprintf(stderr, "nexus-engine import --release-v1 %s: %s%s%s\n",
                             nexus::app::migration::status_code_name(st.code), st.message.c_str(),
                             st.fix.empty() ? "" : "; ", st.fix.c_str());
                return 1;
            }
            std::printf("nexus-engine import --release-v1 ok: wakes=%llu sessions=%llu open_turns=%llu "
                        "shown_prompts=%llu person_prompts=%llu held_messages=%llu interrupted=%llu ended_work=%llu\n",
                        static_cast<unsigned long long>(gate_rep.wakes),
                        static_cast<unsigned long long>(gate_rep.sessions),
                        static_cast<unsigned long long>(gate_rep.open_turns),
                        static_cast<unsigned long long>(gate_rep.shown_prompts),
                        static_cast<unsigned long long>(gate_rep.person_prompts),
                        static_cast<unsigned long long>(gate_rep.held_messages),
                        static_cast<unsigned long long>(gate_rep.interrupted),
                        static_cast<unsigned long long>(gate_rep.ended_work));
            for (const auto& line : gate_rep.notices) std::printf("notice release: %s\n", line.c_str());
            return 0;
        }
        nexus::app::migration::ImportOptions iopts;
        iopts.from = import_from;
        iopts.to = import_to;
        iopts.client_dir = import_client;
        iopts.home_dir = import_home;
        iopts.mas_owner = import_mas_owner;
        iopts.workspace_org = import_workspace_org;
        iopts.profile = import_profile;
        iopts.look_only = import_look;
        iopts.trial = import_trial;
        nexus::app::migration::ImportReport irep;
        // What took its time, of a switch in which v1 is stopped meanwhile.
        struct Times final : nexus::app::migration::ImportObserver {
            std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
            std::vector<std::pair<std::string, double>> slow;
            void on_step(std::string_view step, std::string_view kind) override {
                const auto now = std::chrono::steady_clock::now();
                const double s = std::chrono::duration<double>(now - last).count();
                last = now;
                if (s >= 0.5) slow.emplace_back(std::string(step) + (kind.empty() ? "" : " " + std::string(kind)), s);
            }
        } times;
        iopts.observer = &times;
        if (const auto st = nexus::app::migration::run_import(iopts, irep); !st.ok()) {
            std::string fix_words = st.fix;
            if (!fix_words.empty() && !cfg.game_root().empty()) {
                nexus::starlark::CapabilityHost caps;
                nexus::starlark::StarlarkHost host(caps);
                if (host.load_game_tree(cfg.game_root()).ok) {
                    std::string q = "[\"";
                    for (unsigned char c : fix_words) {
                        if (c == '\"' || c == '\\') q.push_back('\\');
                        if (c >= 0x20 && c != 0x7f) q.push_back(static_cast<char>(c));
                    }
                    q += "\"]";
                    const auto w = host.call("scripts/views/session_labels.star", "import_fix_words", q);
                    nexus::starlark::detail::JsonValue v;
                    std::string why;
                    if (w.ok && nexus::starlark::detail::parse_json(w.result_json, v, why)) {
                        if (const auto* s = v.as_string()) fix_words = *s;
                    }
                }
            }
            std::fprintf(stderr, "nexus-engine import %s: %s%s%s\n",
                         nexus::app::migration::status_code_name(st.code), st.message.c_str(),
                         fix_words.empty() ? "" : "; ", fix_words.c_str());
            return 1;
        }
        if (import_look) {
            std::printf("nexus-engine import --look ok\n");
            for (const auto& [name, line] : irep.notices) std::printf("notice %s: %s\n", name.c_str(), line.c_str());
            return 0;
        }
        std::printf("nexus-engine import ok: kinds=%zu reads=%zu\n", irep.kinds.size(), irep.v1_reads.size());
        for (const auto& [name, tally] : irep.kinds) {
            std::printf("kind %s count=%llu sha256=%s\n", name.c_str(),
                        static_cast<unsigned long long>(tally.count), tally.sha256.c_str());
        }
        for (const auto& [name, line] : irep.notices) std::printf("notice %s: %s\n", name.c_str(), line.c_str());
        for (const auto& [what, s] : times.slow) std::printf("time %s %.1f s\n", what.c_str(), s);
        return 0;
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
