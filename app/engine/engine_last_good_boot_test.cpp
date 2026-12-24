// Roadmap 3.4 through the whole server engine: a broken script at boot starts the server on the last good bundle,
// kept in its store. Functional: it opens UnifiedServerEngine on a state directory and a game tree of its own.
//   1. A good boot keeps its bundle in the store only once the open succeeded.
//   2. The next boot, with the tree on disk broken, starts on the kept bundle: calls answer from it, every reply
//      carries the refusal of the tree on disk, and starlark.status says it started on the kept bundle, in its words.
//   3. The fixed tree goes live on reload and replaces the kept bundle.
//   4. With no kept bundle (a fresh state directory) a broken tree at boot starts on the packaged scripts.
//   5. A damaged kept record is refused by name: the packaged scripts start, and no count of an earlier open survives.
#include "engine/engine.h"
#include "app/store/fs.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

bool write_file(const fs::path& p, const std::string& content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs << content;
        if (!ofs.good()) return false;
    }
    static int step = 0;
    const auto cur = fs::last_write_time(p, ec);
    if (!ec) fs::last_write_time(p, cur + std::chrono::seconds(++step * 2), ec);
    return true;
}

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream os;
    os << in.rdbuf();
    return os.str();
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

engine::EngineConfig config_for(const fs::path& state_dir, const fs::path& game_root) {
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.game_dir = game_root.string();
    cfg.repo_root = game_root.string();
    cfg.server_guid = "00000000-0000-4000-8000-0000000003a4";
    cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/ping.star", "ping");
    return cfg;
}

int fail(int code, const char* what, const std::string& detail) {
    std::fprintf(stderr, "engine_last_good_boot_test: %s: %s\n", what, detail.c_str());
    return code;
}

const char* kCall = R"({"op":"starlark.call","module":"scripts/tools/ping.star","fn":"ping","args":[]})";

}  // namespace

int main() {
#if defined(_WIN32)
    const auto pid = static_cast<unsigned long>(_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    const fs::path tmp = fs::current_path() / ("last-good-boot-" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path game_root = tmp / "game";
    const fs::path state_dir = tmp / "state";
    const fs::path ping = game_root / "scripts" / "tools" / "ping.star";
    fs::create_directories(state_dir, ec);
    if (!write_file(game_root / "scripts" / "views" / "boot_notice.star",
                    read_text(fs::path(NEXUS_REPO_ROOT) / "scripts" / "views" / "boot_notice.star"))) {
        return fail(1, "write boot_notice.star", game_root.string());
    }

    // 1. A good boot: live from disk, and kept once the open succeeded.
    if (!write_file(ping, "def ping():\n    return \"pong-kept\"\n")) return fail(2, "write ping", ping.string());
    {
        engine::UnifiedServerEngine srv(config_for(state_dir, game_root));
        if (const auto st = srv.open(false); !st.ok()) return fail(3, "good open", st.what);
        const std::string status = srv.handle_rpc("emma", R"({"op":"starlark.status"})");
        if (!has(status, "\"has_live\":true") || !has(status, "\"source\":\"disk\"") ||
            !has(status, "\"pending\":false") || has(status, "\"kept_sha256\":\"\"")) {
            return fail(4, "good boot status", status);
        }
        engine::KeptBundle kept;
        std::string why;
        if (!engine::LastGoodBundle::read_kept(srv.store(), kept, why)) return fail(5, "nothing kept", why);
        if (!has(status, "\"live_sha256\":\"" + kept.sha256 + "\"")) return fail(6, "kept is not what is live", status);
        srv.close();
    }

    // 2. The tree on disk breaks; the next boot starts on the kept bundle and says so.
    if (!write_file(ping, "def ping(: broken at boot\n")) return fail(7, "break ping", ping.string());
    {
        engine::UnifiedServerEngine srv(config_for(state_dir, game_root));
        if (const auto st = srv.open(false); !st.ok()) return fail(8, "open on a broken tree", st.what);
        const std::string call = srv.handle_rpc("emma", kCall);
        if (!has(call, "pong-kept") || !has(call, "\"starlark_error\":")) return fail(9, "call on kept", call);
        if (srv.starlark_last_error().empty() || srv.loaded_starlark_modules() == 0) {
            return fail(10, "engine state on kept", srv.starlark_last_error());
        }
        const std::string status = srv.handle_rpc("emma", R"({"op":"starlark.status"})");
        if (!has(status, "\"has_live\":true") || !has(status, "\"healthy\":false") ||
            !has(status, "\"source\":\"kept\"") || !has(status, "\"told\":\"kept\"") ||
            !has(status, "last good scripts") || !has(status, "ping.star")) {
            return fail(11, "status on kept", status);
        }

        // 3. The fixed tree goes live on reload and becomes the kept bundle.
        if (!write_file(ping, "def ping():\n    return \"pong-fixed\"\n")) return fail(12, "fix ping", ping.string());
        const std::string reload = srv.handle_rpc("emma", R"({"op":"starlark.reload"})");
        if (!has(reload, "\"changed\":true") || has(reload, "\"starlark_error\":")) {
            return fail(13, "reload of the fixed tree", reload);
        }
        const std::string fixed = srv.handle_rpc("emma", kCall);
        if (!has(fixed, "pong-fixed") || has(fixed, "\"starlark_error\":")) return fail(14, "call after fix", fixed);
        const std::string after = srv.handle_rpc("emma", R"({"op":"starlark.status"})");
        if (!has(after, "\"source\":\"disk\"") || !has(after, "\"told\":\"nothing\"") ||
            !has(after, "\"pending\":false")) {
            return fail(15, "status after fix", after);
        }
        srv.close();
    }
    if (!write_file(ping, "def ping(: broken again\n")) return fail(16, "break ping again", ping.string());
    {
        engine::UnifiedServerEngine srv(config_for(state_dir, game_root));
        if (const auto st = srv.open(false); !st.ok()) return fail(17, "open on a broken tree again", st.what);
        const std::string call = srv.handle_rpc("emma", kCall);
        if (!has(call, "pong-fixed")) return fail(18, "the reloaded tree was not kept", call);
        if (srv.loaded_starlark_modules() == 0) return fail(22, "no counts on the kept bundle", "");
        srv.close();

        // 5. The kept record is damaged while the server is down: the next boot refuses it by name and starts on the
        //    packaged scripts, and the same engine object holds the floor's counts, none of the previous open's.
        {
            auto disk = store::make_os_fs();
            std::unique_ptr<store::Store> st;
            if (!store::Store::open(*disk, (state_dir / "store").string(), store::OpenOptions{}, st).is_ok()) {
                return fail(23, "open the server's store", state_dir.string());
            }
            const auto record = st->get(engine::kLastGoodKind, engine::kLastGoodKey);
            if (!record) return fail(24, "no kept record to damage", "");
            store::Bytes damaged = record->value;
            damaged[damaged.size() / 2] ^= 0x5a;
            if (!st->transact([&](store::Transaction& tx) {
                    return tx.put(engine::kLastGoodKind, engine::kLastGoodKey, damaged);
                }).is_ok()) {
                return fail(25, "damage the kept record", "");
            }
            (void)st->close();
        }
        if (const auto st = srv.open(false); !st.ok()) return fail(26, "open with a damaged kept record", st.what);
        const std::string status = srv.handle_rpc("emma", R"({"op":"starlark.status"})");
        const auto floor_live = srv.starlark().live_bundle();
        if (!has(status, "\"has_live\":true") || !has(status, "\"told\":\"packaged\"") ||
            !has(status, "hash is not its content") || !floor_live ||
            floor_live->module_count() != engine::packaged_scripts::kModuleCount ||
            srv.loaded_starlark_modules() != floor_live->module_count() ||
            srv.passed_starlark_tests() != floor_live->test_count()) {
            return fail(27, "status with a damaged kept record", status);
        }
        srv.close();
    }

    // 4. No kept bundle: a fresh state directory with the broken tree starts on the release's packaged scripts, with a
    //    working UI (the stock words answer), says so in their words, and keeps nothing.
    {
        const fs::path fresh_state = tmp / "fresh-state";
        fs::create_directories(fresh_state, ec);
        engine::UnifiedServerEngine srv(config_for(fresh_state, game_root));
        if (const auto st = srv.open(false); !st.ok()) return fail(19, "open with nothing kept", st.what);
        const std::string status = srv.handle_rpc("emma", R"({"op":"starlark.status"})");
        if (!has(status, "\"has_live\":true") || !has(status, "\"source\":\"packaged\"") ||
            !has(status, "\"told\":\"packaged\"") || !has(status, "\"kept_error\":\"no_kept_bundle\"") ||
            !has(status, "scripts this release ships") || !has(status, "\"starlark_error\":")) {
            return fail(20, "status with nothing kept", status);
        }
        const auto label = srv.starlark().call("scripts/views/session_labels.star", "session_unnamed", "[]");
        if (!label.ok || label.result_json != "\"new session\"") {
            return fail(28, "the packaged scripts do not answer", label.ok ? label.result_json : label.error);
        }
        engine::KeptBundle kept;
        std::string why;
        if (engine::LastGoodBundle::read_kept(srv.store(), kept, why)) return fail(21, "a refused tree was kept", "");
        srv.close();
    }

    fs::remove_all(tmp, ec);
    std::printf("engine_last_good_boot_test: passed\n");
    return 0;
}
