#include "engine/engine.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

bool write_file(const std::filesystem::path& p, const std::string& content) {
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs << content;
        ofs.flush();
        if (!ofs.good()) return false;
    }
    // Deterministically advance mtime without sleeping so stat-only fast path always sees edits on coarse Linux ticks.
    static int g_mtime_step = 0;
    std::error_code ec;
    const auto cur = std::filesystem::last_write_time(p, ec);
    if (!ec) {
        std::filesystem::last_write_time(p, cur + std::chrono::seconds(++g_mtime_step * 2), ec);
    }
    return true;
}

} // namespace

int main() {
    namespace fs = std::filesystem;
#if defined(_WIN32)
    const auto pid = static_cast<unsigned long>(_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    const fs::path tmp = fs::temp_directory_path() / ("nexus_l3c_starlark_reload_test_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path game_root = tmp / "game_root";
    const fs::path state_dir = tmp / "state";
    const fs::path star_file = game_root / "scripts" / "tools" / "ping.star";
    fs::create_directories(star_file.parent_path(), ec);
    fs::create_directories(state_dir, ec);

    // 1. Broken script at startup: server must NOT brick, and starlark.status surfaces error. With nothing kept it
    //    starts on the release's packaged scripts (roadmap 3.4), and every reply carries the refusal.
    if (!write_file(star_file, "def ping(: broken syntax\n")) {
        std::fprintf(stderr, "failed to write broken startup script\n");
        return 1;
    }

    nexus::app::engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    if (!cfg.game_root().empty()) return 18;
    cfg.game_dir = game_root.string();
    if (cfg.game_root() != game_root.string()) return 19;
    cfg.repo_root = (tmp / "other_repo").string();
    if (cfg.game_root() != game_root.string()) return 20;
    cfg.server_guid = "00000000-0000-4000-8000-00000000003c";
    cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/ping.star", "ping");

    nexus::app::engine::UnifiedServerEngine srv(cfg);
    if (const auto st = srv.open(false); !st.ok()) {
        std::fprintf(stderr, "L3c: server bricked on broken startup script: %s\n", st.what.c_str());
        return 2;
    }
    const std::string st_broken = srv.handle_rpc("emma", "{\"op\":\"starlark.status\"}");
    if (st_broken.find("\"has_live\":true") == std::string::npos ||
        st_broken.find("\"source\":\"packaged\"") == std::string::npos ||
        st_broken.find("\"healthy\":false") == std::string::npos ||
        st_broken.find("\"starlark_error\":") == std::string::npos) {
        std::fprintf(stderr, "L3c: broken startup status unexpected: %s\n", st_broken.c_str());
        return 3;
    }

    // 2. Fix script on disk -> starlark.reload recovers live, clears starlark_error, serves v1.
    if (!write_file(star_file, "def ping():\n    return \"pong-v1\"\n")) {
        return 4;
    }
    const std::string r_v1 = srv.handle_rpc("emma", "{\"op\":\"starlark.reload\"}");
    if (r_v1.find("\"ok\":true") == std::string::npos ||
        r_v1.find("\"changed\":true") == std::string::npos ||
        r_v1.find("\"has_live\":true") == std::string::npos ||
        r_v1.find("\"starlark_error\":") != std::string::npos) {
        std::fprintf(stderr, "L3c: recovery reload unexpected: %s\n", r_v1.c_str());
        return 5;
    }
    const std::string c_v1 = srv.handle_rpc(
        "emma", "{\"op\":\"starlark.call\",\"module\":\"scripts/tools/ping.star\",\"fn\":\"ping\",\"args\":[]}");
    if (c_v1.find("pong-v1") == std::string::npos || c_v1.find("\"starlark_error\":") != std::string::npos) {
        std::fprintf(stderr, "L3c: v1 call unexpected: %s\n", c_v1.c_str());
        return 6;
    }

    // 3. Break script live -> reload fails, preserves last-good v1, surfaces starlark_error.
    if (!write_file(star_file, "def ping(: broken live edit\n")) {
        return 7;
    }
    const std::string r_bad = srv.handle_rpc("emma", "{\"op\":\"starlark.reload\"}");
    if (r_bad.find("\"ok\":false") == std::string::npos ||
        r_bad.find("\"has_live\":true") == std::string::npos ||
        r_bad.find("\"starlark_error\":") == std::string::npos) {
        std::fprintf(stderr, "L3c: broken live reload unexpected: %s\n", r_bad.c_str());
        return 8;
    }
    const std::string c_still_v1 = srv.handle_rpc(
        "emma", "{\"op\":\"starlark.call\",\"module\":\"scripts/tools/ping.star\",\"fn\":\"ping\",\"args\":[]}");
    if (c_still_v1.find("pong-v1") == std::string::npos ||
        c_still_v1.find("\"starlark_error\":") == std::string::npos) {
        std::fprintf(stderr, "L3c: last-good not preserved or error missing: %s\n", c_still_v1.c_str());
        return 9;
    }

    // 4. Fix script to v2 -> reload succeeds, error clears, serves v2.
    if (!write_file(star_file, "def ping():\n    return \"pong-v2-recovered\"\n")) {
        return 10;
    }
    const std::string r_v2 = srv.handle_rpc("emma", "{\"op\":\"starlark.reload\"}");
    if (r_v2.find("\"ok\":true") == std::string::npos ||
        r_v2.find("\"changed\":true") == std::string::npos ||
        r_v2.find("\"starlark_error\":") != std::string::npos) {
        std::fprintf(stderr, "L3c: v2 fix reload unexpected: %s\n", r_v2.c_str());
        return 11;
    }
    const std::string c_v2 = srv.handle_rpc(
        "emma", "{\"op\":\"starlark.call\",\"module\":\"scripts/tools/ping.star\",\"fn\":\"ping\",\"args\":[]}");
    if (c_v2.find("pong-v2-recovered") == std::string::npos || c_v2.find("\"starlark_error\":") != std::string::npos) {
        std::fprintf(stderr, "L3c: v2 call unexpected: %s\n", c_v2.c_str());
        return 12;
    }

    // 5. Window engine with broken game_dir at startup stays alive and recovers on fix.
    if (!write_file(star_file, "def ping(: broken window start\n")) {
        return 13;
    }
    // Reopening the same engine creates a new host. Since roadmap 3.4 a broken startup starts on the last good bundle
    // kept in the store (pong-v2-recovered, kept by the reload above): the refusal is said on every reply, and the
    // counts are those of the bundle this open's host put live. A broken startup with nothing usable kept, whose counts
    // from the previous open must not survive, is engine_last_good_boot_test's step 5.
    if (srv.loaded_starlark_modules() == 0) return 21;
    srv.close();
    if (const auto reopen = srv.open(true); !reopen.ok()) {
        std::fprintf(stderr, "L3c: reopening server failed: %s\n", reopen.what.c_str());
        return 22;
    }
    const auto kept_live = srv.starlark().live_bundle();
    if (srv.starlark_last_error().empty() || !kept_live ||
        srv.loaded_starlark_modules() != kept_live->module_count() ||
        srv.passed_starlark_tests() != kept_live->test_count()) {
        std::fprintf(stderr, "L3c: broken reopen did not start on the kept bundle with its own counts\n");
        return 23;
    }
    const std::string c_kept = srv.handle_rpc(
        "emma", "{\"op\":\"starlark.call\",\"module\":\"scripts/tools/ping.star\",\"fn\":\"ping\",\"args\":[]}");
    if (c_kept.find("pong-v2-recovered") == std::string::npos || c_kept.find("\"starlark_error\":") == std::string::npos) {
        std::fprintf(stderr, "L3c: broken reopen did not answer from the kept bundle: %s\n", c_kept.c_str());
        return 24;
    }
    nexus::app::engine::UnifiedWindowEngine win(cfg);
    if (const auto ws = win.open(nullptr); !ws.ok()) {
        std::fprintf(stderr, "L3c: window bricked on broken startup: %s\n", ws.what.c_str());
        return 14;
    }
    if (win.starlark_last_error().empty()) {
        std::fprintf(stderr, "L3c: window did not record broken startup error\n");
        return 15;
    }
    if (!write_file(star_file, "def ping():\n    return \"pong-window-recovered\"\n")) {
        return 16;
    }
    bool w_changed = false;
    const auto w_rep = win.reload_starlark_if_changed(&w_changed);
    if (!w_rep.ok || !w_changed || !win.starlark_last_error().empty()) {
        std::fprintf(stderr, "L3c: window did not recover cleanly on valid edit\n");
        return 17;
    }

    fs::remove_all(tmp, ec);
    std::printf("[PASS] app_engine_starlark_reload_test\n");
    return 0;
}
