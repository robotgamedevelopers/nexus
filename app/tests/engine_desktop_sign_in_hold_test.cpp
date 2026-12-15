#include "app/engine/engine.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

constexpr char kAlphaInitialPrompt[] = "Alpha prompt before NoCredential.";
constexpr char kAlphaBlockedPrompt[] = "Alpha prompt while sign_in_held.";
constexpr char kAlphaRecoveryPrompt[] = "Alpha prompt after sign-in recovery.";
constexpr char kAlphaRecoveryAnswer[] = "Alpha signed in and recovered.";

constexpr char kBetaLimitPrompt[] = "Beta prompt hitting UsageLimit.";
constexpr char kBetaRecoveryPrompt[] = "Beta prompt after credits restored.";
constexpr char kBetaRecoveryAnswer[] = "Beta credits restored and recovered.";

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
#ifndef _WIN32
        std::string tmpl = (fs::temp_directory_path() / "nexus-signin-hold-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        if (!created) {
            throw std::runtime_error(std::string("mkdtemp failed: ") + std::strerror(errno));
        }
        path = created;
#else
        const auto base = fs::temp_directory_path();
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            auto candidate = base / ("nexus-signin-hold-" + std::to_string(attempt));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("cannot create sign-in-hold scratch directory");
#endif
    }
    ~Scratch() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    fs::path path;
};

void write_fixture(const fs::path& path, std::string_view contents) {
    std::ofstream out(path);
    out << contents;
    out.close();
    require(static_cast<bool>(out), "cannot write synthetic fixture");
}

class PerSessionMockHost : public drivers::ProcessHost {
public:
    using ReplyFn = std::function<std::vector<std::string>(const std::string& seat, std::string_view line)>;

    explicit PerSessionMockHost(ReplyFn on_write) : on_write_(std::move(on_write)) {}

    drivers::Status spawn(const drivers::HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        (void)preserve_fds;
        const std::string seat = fs::path(spec.cwd).filename().string();
        spawned_.push_back(spec);
        auto handle = std::make_unique<Handle>(*this, seat, next_pid_++);
        handles_[seat] = handle.get();
        out = std::move(handle);
        return drivers::Status::ok();
    }

    const std::vector<drivers::HarnessLaunchSpec>& spawned_specs() const { return spawned_; }

private:
    class Handle : public drivers::ProcessHandle {
    public:
        Handle(PerSessionMockHost& host, std::string seat, std::int64_t pid)
            : host_(host), seat_(std::move(seat)), pid_(pid) {}
        ~Handle() override {
            auto it = host_.handles_.find(seat_);
            if (it != host_.handles_.end() && it->second == this) {
                host_.handles_.erase(it);
            }
        }

        drivers::Status write_line(std::string_view line) override {
            if (exited_) return drivers::Status::failed("mock driver already exited");
            if (host_.on_write_) {
                for (auto& reply : host_.on_write_(seat_, line)) {
                    stdout_lines.push_back(std::move(reply));
                }
            }
            return drivers::Status::ok();
        }

        drivers::Status close_stdin() override { return drivers::Status::ok(); }

        drivers::Status read_lines(int timeout_ms, std::vector<std::string>& lines_out,
                                   bool& eof_out) override {
            (void)timeout_ms;
            lines_out.clear();
            if (!stdout_lines.empty()) {
                lines_out.swap(stdout_lines);
            }
            eof_out = exited_ && lines_out.empty();
            return drivers::Status::ok();
        }

        drivers::ProcessExit poll_exit() override {
            drivers::ProcessExit ex;
            ex.exited = exited_;
            if (exited_) ex.status = 0;
            return ex;
        }

        drivers::Status terminate(bool force = false) override {
            (void)force;
            exited_ = true;
            return drivers::Status::ok();
        }

        std::int64_t pid() const override { return pid_; }

        std::vector<std::string> stdout_lines;

    private:
        PerSessionMockHost& host_;
        std::string seat_;
        std::int64_t pid_;
        bool exited_ = false;
    };

    ReplyFn on_write_;
    std::int64_t next_pid_ = 8100;
    std::vector<drivers::HarnessLaunchSpec> spawned_;
    std::map<std::string, Handle*> handles_;
};

class Desktop {
public:
    Desktop(engine::UnifiedServerEngine& server, const engine::EngineConfig& config)
        : server_(server), window_(config) {
        sync::ServerOptions options;
        options.expose_kind = [](std::string_view kind) {
            return kind == "roster" || kind == sync::kKindSessionCursor ||
                   kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
                   kind == sync::kKindSessionPromptQueue;
        };
        require(server_.start_sync_channel(link_.server_side(), std::move(options)).ok(),
                "start local WindowSync server");
        require(window_.open(&link_.window_side()).ok(), "open desktop window engine");
        pump();
        require(window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    void render_once() {
        require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                            "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                "render desktop frame");
    }

    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
            server_.pump_sync();
            render_once();
        }
    }

    template <typename Pred>
    bool pump_until(Pred&& pred, unsigned max_rounds = 48) {
        for (unsigned round = 0; round < max_rounds; ++round) {
            if (pred()) return true;
            server_.pump_sync();
            render_once();
        }
        return pred();
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear");
    }

    void select(const window::TabState& t) {
        auto& shell = window_.shell();
        require(shell.select_tab(t.tab_id, 0).is_ok(), "select AI tab");
        pump();
        require(shell.focused_composer_session() == t.session_id,
                "selected tab composer owns focus");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(window_.shell().draft_for_session(t.session_id).text == prompt,
                "typed text reached selected session draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
        require(pump_until([&] { return window_.shell().draft_for_session(t.session_id).text.empty(); }),
                "accepted prompt cleared selected session draft");
    }

    window::WindowShell& shell() { return window_.shell(); }
    const window::WindowShell& shell() const { return window_.shell(); }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void test_sign_in_and_usage_limit_holds_and_recovery(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    // Separate accounts for alpha and beta so beta's UsageLimit hold does not bleed onto alpha.
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"},{"name":"acct-beta","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true},{"name":"beta","accounts":["acct-beta"],"admin":true}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");

    unsigned alpha_sends = 0;
    unsigned alpha_recovery_sends = 0;
    unsigned beta_sends = 0;
    unsigned beta_recovery_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha") {
            if (line.find(kAlphaInitialPrompt) != std::string_view::npos) {
                ++alpha_sends;
                drivers::proto::Error nc;
                nc.cause = "Not signed in";
                nc.fix = "Run login";
                nc.turn = 1;
                nc.code = drivers::proto::ErrorCode::NoCredential;
                return {drivers::proto::encode_driver_message(nc)};
            }
            if (line.find(kAlphaBlockedPrompt) != std::string_view::npos) {
                ++alpha_sends;
                return {};
            }
            if (line.find(kAlphaRecoveryPrompt) != std::string_view::npos) {
                ++alpha_recovery_sends;
                // Alpha may run under Mock or Claude harness after reopen; detect wire format.
                if (line.find("\"type\":\"user\"") != std::string_view::npos) {
                    return {
                        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-recov"}}})",
                        std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kAlphaRecoveryAnswer + R"("}}})",
                        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                        std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kAlphaRecoveryAnswer + R"("})",
                    };
                }
                drivers::proto::Text txt;
                txt.turn = 2;
                txt.delta = kAlphaRecoveryAnswer;
                drivers::proto::Done done;
                done.turn = 2;
                done.outcome = drivers::proto::Outcome::Ok;
                return {
                    drivers::proto::encode_driver_message(txt),
                    drivers::proto::encode_driver_message(done),
                };
            }
        }
        if (seat == "beta") {
            if (line.find(kBetaLimitPrompt) != std::string_view::npos) {
                ++beta_sends;
                return {
                    R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","message":"Out of credits","resetsAt":9999999999}})",
                };
            }
            if (line.find(kBetaRecoveryPrompt) != std::string_view::npos) {
                ++beta_recovery_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-recov"}}})",
                    std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kBetaRecoveryAnswer + R"("}}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kBetaRecoveryAnswer + R"("})",
                };
            }
            // Complete automatic reset-wake turn if clear_account_credits dispatched one.
            if (line.find("\"type\":\"user\"") != std::string_view::npos) {
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-wake"}}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Beta wake ack."}}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    R"({"type":"result","subtype":"success","is_error":false,"result":"Beta wake ack."})",
                };
            }
        }
        return {};
    });

    bus::ManualClock clock;
    clock.set(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ee";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        const std::string beta_sid = std::to_string(beta_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // Switch alpha's provisioned session to Harness::Mock so it accepts proto::Error{NoCredential}.
        {
            const auto* snap = server.drivers().session(alpha_sid);
            require(snap != nullptr, "alpha driver session exists");
            auto cfg = snap->config;
            cfg.harness = drivers::Harness::Mock;
            require(server.drivers().create_or_update_session(std::move(cfg)).is_ok(),
                    "configure alpha session to Harness::Mock");
        }

        // 1. NoCredential on alpha -> sign_in_held + driver_down + open_turn == 0 + visible banner.
        desktop.type_and_submit(alpha, kAlphaInitialPrompt);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->sign_in_held && drv->driver_down && drv->open_turn == 0 &&
                           st && st->sign_in_held && st->driver_down;
                }),
                "alpha entered sign_in_held + driver_down with open_turn == 0");
        const auto alpha_banner = desktop.shell().active_session_status_banner();
        require(alpha_banner.has_value() && alpha_banner->active && !alpha_banner->summary.empty(),
                "alpha exposes active sign-in-held status banner");
        require(alpha_sends == 1, "alpha initial prompt dispatched once");

        // Submitting another prompt while held must NOT dispatch or loop.
        desktop.type_and_submit(alpha, kAlphaBlockedPrompt);
        desktop.pump();
        desktop.pump();
        require(alpha_sends == 1, "submitting while sign_in_held did not dispatch or replay");
        const auto* alpha_still_held = server.drivers().session(alpha_sid);
        require(alpha_still_held && alpha_still_held->sign_in_held && alpha_still_held->driver_down &&
                    alpha_still_held->open_turn == 0,
                "alpha stayed sign_in_held after blocked prompt submission");

        // 2. UsageLimit on beta -> credits_out + driver_down + visible banner, zero bleed onto alpha.
        desktop.type_and_submit(beta, kBetaLimitPrompt);
        require(desktop.pump_until([&] {
                    const auto* st = desktop.shell().session_status_for(beta_id);
                    const auto* drv = server.drivers().session(beta_sid);
                    return drv && drv->credits.out() && drv->driver_down && drv->open_turn == 0 &&
                           st && st->credits_out && st->driver_down && st->has_terminal_error;
                }),
                "beta entered credits_out + driver_down + terminal error with open_turn == 0");
        const auto beta_banner = desktop.shell().active_session_status_banner();
        require(beta_banner.has_value() && beta_banner->active && !beta_banner->summary.empty(),
                "beta exposes active credits-out status banner");
        require(beta_sends == 1, "beta usage-limit prompt dispatched once");

        // Zero bleed between alpha and beta status flags.
        const auto* alpha_status = desktop.shell().session_status_for(alpha_id);
        const auto* beta_status = desktop.shell().session_status_for(beta_id);
        require(alpha_status && alpha_status->sign_in_held && !alpha_status->credits_out,
                "beta UsageLimit did not bleed credits_out onto alpha");
        require(beta_status && beta_status->credits_out && !beta_status->sign_in_held,
                "alpha NoCredential did not bleed sign_in_held onto beta");

        desktop.pump();
        require(alpha_sends == 1 && beta_sends == 1, "ticks did not replay held prompts");

        // Clear alpha sign-in hold and run a fresh recovery turn on alpha.
        require(server.drivers().resume_after_sign_in(alpha_sid, clock.now_ms()).is_ok(),
                "resume_after_sign_in cleared alpha hold");
        desktop.type_and_submit(alpha, kAlphaRecoveryPrompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return alpha_recovery_sends == 1 && drv && drv->open_turn == 0 &&
                           !drv->sign_in_held && !drv->driver_down &&
                           st && !st->sign_in_held && !st->driver_down &&
                           view && view->streaming_text().empty() &&
                           !view->committed_entries().empty() &&
                           view->committed_entries().back().text == kAlphaRecoveryAnswer;
                }),
                "alpha recovered cleanly after sign-in hold cleared");

        // Restore alpha harness to Claude before server reopen so roster validation matches accounts.json.
        {
            const auto* snap = server.drivers().session(alpha_sid);
            require(snap != nullptr, "alpha driver session exists before reopen");
            auto cfg = snap->config;
            cfg.harness = drivers::Harness::Claude;
            require(server.drivers().create_or_update_session(std::move(cfg)).is_ok(),
                    "restore alpha harness to Claude before reopen");
        }
    }

    // 3. Reopen server + desktop window: beta UsageLimit hold persists with zero replay,
    //    alpha recovered transcript persists, and clearing beta credits recovers cleanly.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        const std::string beta_sid = std::to_string(beta_id);
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopened roster retained alpha and beta session identities");

        desktop.pump();
        require(alpha_sends == 1 && alpha_recovery_sends == 1 && beta_sends == 1,
                "reopen did not replay held beta prompt or recovered alpha prompt");

        // Alpha recovered transcript survived reopen.
        desktop.select(alpha);
        const auto* alpha_view = desktop.transcript(alpha_id);
        require(alpha_view && alpha_view->streaming_text().empty() &&
                    !alpha_view->committed_entries().empty() &&
                    alpha_view->committed_entries().back().text == kAlphaRecoveryAnswer,
                "reopened window preserved recovered alpha transcript");

        // Beta UsageLimit hold survived reopen with zero replay.
        desktop.select(beta);
        const auto* beta_reopen = server.drivers().session(beta_sid);
        require(beta_reopen && beta_reopen->credits.out() && beta_reopen->driver_down &&
                    beta_reopen->last_turn_errored && beta_reopen->open_turn == 0,
                "reopen preserved beta credits_out + driver_down + terminal error state");

        // Clear beta credits hold and run a fresh recovery turn.
        (void)server.drivers().clear_account_credits("acct-beta", clock.now_ms());
        desktop.type_and_submit(beta, kBetaRecoveryPrompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(beta_sid);
                    const auto* st = desktop.shell().session_status_for(beta_id);
                    const auto* view = desktop.transcript(beta_id);
                    return beta_recovery_sends == 1 && drv && drv->open_turn == 0 &&
                           !drv->credits.out() && !drv->driver_down && !drv->last_turn_errored &&
                           st && !st->credits_out && !st->driver_down && !st->has_terminal_error &&
                           view && view->streaming_text().empty() &&
                           !view->committed_entries().empty() &&
                           view->committed_entries().back().text == kBetaRecoveryAnswer;
                }),
                "beta recovered cleanly after credits hold cleared");

        require(alpha_sends == 1 && beta_sends == 1 &&
                    alpha_recovery_sends == 1 && beta_recovery_sends == 1,
                "exact dispatch counts with zero silent replay across holds and recovery");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_sign_in_and_usage_limit_holds_and_recovery(argv[1]);
        std::cout << "desktop sign-in and usage-limit hold recovery: 3/3 scenarios passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
