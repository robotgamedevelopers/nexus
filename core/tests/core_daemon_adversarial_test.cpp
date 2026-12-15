#include "rescue/rescue.h"
#include "rescue/terminal.h"
#include "supervisor/supervisor.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::core;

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

struct TempDir {
    std::filesystem::path path;
    TempDir() {
#if !defined(_WIN32)
        std::string tmpl = (std::filesystem::temp_directory_path() / "nexus_core_adv_XXXXXX").string();
        char* made = ::mkdtemp(tmpl.data());
        if (made != nullptr) path = made;
#else
        path = std::filesystem::temp_directory_path() / "nexus_core_adv_win";
        std::filesystem::create_directories(path);
#endif
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void test_rescue_grid_overflow_and_vt_parser_torture() {
    rescue::Grid g;
    // Out-of-bounds init refused cleanly
    CHECK(!g.init(0, 0, 0).ok());
    CHECK(!g.init(static_cast<std::uint16_t>(rescue::kMaxCols + 1u), 10, 0).ok());
    CHECK(!g.init(10, static_cast<std::uint16_t>(rescue::kMaxRows + 1u), 0).ok());
    CHECK(!g.init(10, 10, 20001).ok());

    CHECK(g.init(40, 12, 64).ok());
    g.set_scroll_region(3, 9);
    g.set_origin_mode(true);

    // Exact INT32_MAX / INT32_MIN signed-overflow regressions in move_cursor & move_cursor_rel!
    const std::int32_t imax = std::numeric_limits<std::int32_t>::max();
    const std::int32_t imin = std::numeric_limits<std::int32_t>::min();
    g.move_cursor(imax, imax);
    CHECK(g.cursor_row() == 9u && g.cursor_col() == 39u);
    g.move_cursor(imin, imin);
    CHECK(g.cursor_row() == 3u && g.cursor_col() == 0u);

    g.move_cursor(2, 5);
    g.move_cursor_rel(imax, imax);
    CHECK(g.cursor_row() == 9u && g.cursor_col() == 39u);
    g.move_cursor_rel(imin, imin);
    CHECK(g.cursor_row() == 3u && g.cursor_col() == 0u);

    // VtParser torture: huge CSI params, OSC overflow, invalid UTF-8, alt-screen + extreme resize
    rescue::VtParser vt;
    const std::string csi_torture =
        "\x1b[9999999999A\x1b[9999999999B\x1b[9999999999C\x1b[9999999999D"
        "\x1b[999999;999999H\x1b[999999;999999r\x1b[38;2;999;999;999m\x1b[48;5;999m"
        "\x1b[?1049hALT-SCREEN\x1b[?1049l";
    vt.feed(g, reinterpret_cast<const std::uint8_t*>(csi_torture.data()), csi_torture.size());

    // OSC overflow (> kMaxOscBytes)
    std::string osc = "\x1b]0;" + std::string(rescue::kMaxOscBytes + 256u, 'A') + "\x07";
    vt.feed(g, reinterpret_cast<const std::uint8_t*>(osc.data()), osc.size());
    CHECK(vt.osc_truncated_count() >= 1u);

    // Invalid UTF-8 bytes (overlong, lone continuation, 0xFF, surrogate)
    const std::uint8_t bad_utf8[] = {0x80u, 0xC0u, 0xAFu, 0xEDu, 0xA0u, 0x80u, 0xFFu, 0xF4u, 0x90u, 0x80u, 0x80u};
    vt.feed(g, bad_utf8, sizeof(bad_utf8));

    // Extreme resizes: 1x1 -> 80x24 -> invalid 0x0
    CHECK(g.resize(1, 1).ok());
    CHECK(g.cols() == 1u && g.rows() == 1u && g.cursor_row() == 0u && g.cursor_col() == 0u);
    CHECK(g.resize(80, 24).ok());
    CHECK(!g.resize(0, 10).ok());
    CHECK(!g.resize(10, 0).ok());
}

void test_rescue_terminal_spawn_options_hardening() {
    const std::vector<std::string> raw_env = {
        "HOME=/Users/glenn",
        "TERM=vt100",
        "PATH=/old/path",
        "NEXUS_CORE_ROOT=/old/root",
        std::string("EVIL=1\0INJECTED=2", 17),
    };

    // NUL or newline or relative env_shell falls back to /bin/sh
    auto sp_nul = rescue::build_shell_spawn_options(
        "/tmp/root", "c1", std::string("/bin/zsh\0--evil", 15), "/usr/bin", raw_env, platform::invalid_handle);
    CHECK(!sp_nul.argv.empty() && sp_nul.argv[0] == "/bin/sh");

    auto sp_nl = rescue::build_shell_spawn_options(
        "/tmp/root", "c1", "/bin/zsh\n", "/usr/bin", raw_env, platform::invalid_handle);
    CHECK(!sp_nl.argv.empty() && sp_nl.argv[0] == "/bin/sh");

    auto sp_rel = rescue::build_shell_spawn_options(
        "/tmp/root", "c1", "zsh", "/usr/bin", raw_env, platform::invalid_handle);
    CHECK(!sp_rel.argv.empty() && sp_rel.argv[0] == "/bin/sh");

    // Valid absolute shell preserved, NUL env entry dropped, TERM/PATH/NEXUS_CORE_ROOT set cleanly
    auto sp_ok = rescue::build_shell_spawn_options(
        "/tmp/root", "c1", "/bin/zsh", "/usr/bin", raw_env, platform::invalid_handle);
    CHECK(sp_ok.argv.size() == 2u && sp_ok.argv[0] == "/bin/zsh" && sp_ok.argv[1] == "-i");
    bool saw_home = false, saw_term = false, saw_evil = false;
    for (const auto& e : sp_ok.environment) {
        if (e == "HOME=/Users/glenn") saw_home = true;
        if (e == "TERM=xterm") saw_term = true;
        if (e.rfind("EVIL=", 0) == 0) saw_evil = true;
    }
    CHECK(saw_home && saw_term && !saw_evil);
}

void test_supervisor_control_and_missing_root() {
    TempDir td;
    CHECK(!td.path.empty());
    CHECK(!supervisor::control_endpoint(td.path.string()).empty());

    std::string reply;
    const auto st = supervisor::control_request(td.path.string(), "status", reply);
    CHECK(!st.ok());
    CHECK(reply.empty());
}

}  // namespace

int main() {
    test_rescue_grid_overflow_and_vt_parser_torture();
    test_rescue_terminal_spawn_options_hardening();
    test_supervisor_control_and_missing_root();
    if (g_failed != 0) {
        std::fprintf(stderr, "core_daemon_adversarial_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("core_daemon_adversarial_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
