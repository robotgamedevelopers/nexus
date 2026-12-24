// The game tree's compile runs off the engine's loop (roadmap row 3.6), with the engine's manual job executor: no
// real time, no thread of the test's own, no socket. The test's tree is written under its working directory.
//   1. StarlarkHost's two halves: preparing changes nothing a reader sees; publishing installs in one step; a
//      prepared reload another load overtook is refused as stale and changes nothing.
//   2. While a compile is in flight the loop answers other requests and serves the bundle in force; the call
//      that asked for it is answered once the compile is installed, by the new bundle.
//   3. A request arriving during a compile waits for the next look; a failed compile keeps the bundle in force,
//      records its error once and is not compiled again; a closed connection's answer is dropped.
//   4. The window's frame never compiles and its loop never waits: a frame draws with the bundle in force while the
//      compile job runs, and the first frame after the job ends installs it.
#include "app/engine/engine.h"
#include "app/engine/last_good_bundle.h"
#include "app/engine/script_reload.h"
#include "app/store/fs.h"
#include "tests/check.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace engine = nexus::app::engine;
namespace sl = nexus::starlark;
namespace store = nexus::app::store;
namespace fs = std::filesystem;

namespace {

int g_mtime_step = 0;

void write_script(const fs::path& p, const std::string& text) {
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        CHECK(static_cast<bool>(out));
    }
    // A new mtime with no sleep, so coarse filesystem clocks still see the edit.
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    CHECK(!ec);
    fs::last_write_time(p, t + std::chrono::seconds(++g_mtime_step * 2), ec);
    CHECK(!ec);
}

std::string ping_source(const std::string& word) {
    return "def ping():\n    return \"" + word + "\"\n";
}

fs::path fresh_tree(const std::string& name) {
    std::error_code ec;
    const fs::path root = fs::current_path() / name;
    fs::remove_all(root, ec);
    fs::create_directories(root / "game" / "scripts" / "tools", ec);
    fs::create_directories(root / "state", ec);
    CHECK(!ec);
    return root;
}

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

void test_host_halves() {
    const fs::path root = fresh_tree("halves");
    const fs::path game = root / "game";
    const fs::path file = game / "scripts" / "tools" / "ping.star";
    write_script(file, ping_source("one"));
    sl::CapabilityHost caps;
    sl::StarlarkHost host(caps);
    CHECK(host.load_game_tree(game.string()).ok);
    CHECK(host.live_generation() == 1);

    // Preparing compiles and changes nothing a reader sees.
    write_script(file, ping_source("two"));
    CHECK(host.game_tree_needs_reload(game.string()));
    sl::PreparedReload prepared = host.prepare_game_tree_reload(game.string());
    CHECK(prepared.outcome() == sl::PreparedReload::Outcome::compiled);
    CHECK(prepared.base_generation() == 1);
    CHECK(host.live_generation() == 1);
    CHECK(has(host.call("scripts/tools/ping.star", "ping").result_json, "one"));

    // Publishing installs it in one step.
    bool changed = false;
    bool stale = true;
    const auto rep = host.publish_prepared(std::move(prepared), &changed, &stale);
    CHECK(rep.ok && changed && !stale && rep.generation == 2);
    CHECK(has(host.call("scripts/tools/ping.star", "ping").result_json, "two"));
    CHECK(!host.game_tree_needs_reload(game.string()));

    // A prepared reload overtaken by another load is refused and changes nothing, the error recorded included.
    write_script(file, ping_source("three"));
    sl::PreparedReload overtaken = host.prepare_game_tree_reload(game.string());
    CHECK(overtaken.outcome() == sl::PreparedReload::Outcome::compiled);
    write_script(file, "def ping(: broken\n");
    CHECK(!host.reload_game_tree_if_changed(game.string()).ok);
    const std::string recorded = host.last_error();
    CHECK(!recorded.empty());
    const auto stale_rep = host.publish_prepared(std::move(overtaken), &changed, &stale);
    CHECK(!stale_rep.ok && stale && !changed);
    CHECK(host.live_generation() == 2 && host.last_error() == recorded);
    CHECK(has(host.call("scripts/tools/ping.star", "ping").result_json, "two"));

    // A refused tree needs no look until it changes.
    CHECK(!host.game_tree_needs_reload(game.string()));
    const sl::PreparedReload again = host.prepare_game_tree_reload(game.string());
    CHECK(again.outcome() == sl::PreparedReload::Outcome::rejected);

    // A compile that throws is a failed compile: the bundle in force stays, the error is recorded, and the same
    // tree is not tried again until it changes.
    write_script(file, ping_source("four"));
    host.set_compile_fault_for_test(true);
    sl::PreparedReload threw = host.prepare_game_tree_reload(game.string());
    CHECK(threw.outcome() == sl::PreparedReload::Outcome::failed);
    CHECK(has(threw.error(), "the compile failed to run"));
    const auto threw_rep = host.publish_prepared(std::move(threw), &changed, &stale);
    CHECK(!threw_rep.ok && !changed && !stale);
    CHECK(host.live_generation() == 2 && has(host.last_error(), "the compile failed to run"));
    CHECK(has(host.call("scripts/tools/ping.star", "ping").result_json, "two"));
    CHECK(!host.game_tree_needs_reload(game.string()));
    CHECK(host.prepare_game_tree_reload(game.string()).outcome() == sl::PreparedReload::Outcome::rejected);
    host.set_compile_fault_for_test(false);
    write_script(file, ping_source("five"));
    CHECK(host.game_tree_needs_reload(game.string()));
    CHECK(host.reload_game_tree_if_changed(game.string()).ok);
    CHECK(has(host.call("scripts/tools/ping.star", "ping").result_json, "five"));
}

struct Server {
    explicit Server(const fs::path& root) : eng(config(root)) { CHECK(eng.open().ok()); }
    static engine::EngineConfig config(const fs::path& root) {
        engine::EngineConfig cfg;
        cfg.state_dir = (root / "state").string();
        cfg.game_dir = (root / "game").string();
        cfg.repo_root = (root / "no-repo").string();
        cfg.server_guid = "00000000-0000-4000-8000-0000000003a6";
        cfg.async_jobs_manual_executor = true;
        cfg.starlark_rpc_exports_extra.emplace_back("scripts/tools/ping.star", "ping");
        return cfg;
    }
    engine::UnifiedServerEngine eng;
};

constexpr char kCall[] = R"({"op":"starlark.call","module":"scripts/tools/ping.star","fn":"ping","args":[]})";
constexpr char kReload[] = R"({"op":"starlark.reload"})";
constexpr char kStatus[] = R"({"op":"starlark.status"})";
// With request ids: their answers can come after a later request's, so each carries its id.
constexpr char kCallId[] =
    R"({"op":"starlark.call","id":41,"module":"scripts/tools/ping.star","fn":"ping","args":[]})";
constexpr char kReloadId[] = R"({"op":"starlark.reload","id":"r-1"})";

// The kept last good bundle (roadmap 3.4) holds this text: a compile off the loop keeps what it put live, as a compile
// in place does.
bool kept_has(engine::UnifiedServerEngine& eng, const std::string& needle) {
    engine::KeptBundle kept;
    std::string why;
    if (!engine::LastGoodBundle::read_kept(eng.store(), kept, why)) return false;
    for (const auto& m : kept.modules) {
        if (has(m.source, needle)) return true;
    }
    return false;
}

void test_loop_answers_while_compiling() {
    const fs::path root = fresh_tree("loop");
    const fs::path file = root / "game" / "scripts" / "tools" / "ping.star";
    write_script(file, ping_source("pong-v1"));
    Server s(root);
    engine::ScriptReloader* rl = s.eng.script_reloader();
    CHECK(rl != nullptr);
    if (rl == nullptr) return;
    CHECK(kept_has(s.eng, "pong-v1"));
    const auto conn = s.eng.open_async_connection(31);
    std::vector<std::string> replies;
    auto keep = [&replies](std::string r) { replies.push_back(std::move(r)); };

    // Unchanged tree: the call is answered at once, with no compile.
    CHECK(has(s.eng.handle_rpc_async("emma", kCall, conn, keep), "pong-v1"));
    CHECK(rl->compiles_started() == 0);

    // An edit: the call waits for its compile, which runs off the loop.
    write_script(file, ping_source("pong-v2"));
    CHECK(s.eng.handle_rpc_async("emma", kCallId, conn, keep).empty());
    CHECK(rl->phase() == engine::ScriptReloader::Phase::compiling);
    CHECK(rl->compiles_started() == 1);

    // Meanwhile the loop answers, and the bundle in force serves.
    const std::string status = s.eng.handle_rpc_async("emma", kStatus, conn, keep);
    CHECK(!status.empty() && has(status, "\"ok\":true"));
    CHECK(s.eng.starlark().live_generation() == 1);
    CHECK(has(s.eng.starlark().call("scripts/tools/ping.star", "ping").result_json, "pong-v1"));
    CHECK(has(s.eng.async_drain_refusal(), "script compile"));

    // A reload asked for during the compile waits for the next look; no second compile starts.
    CHECK(s.eng.handle_rpc_async("emma", kReloadId, conn, keep).empty());
    CHECK(rl->compiles_started() == 1 && rl->waiting_on_next() == 1);
    CHECK(replies.empty());

    // The compile runs; the loop installs it when it drains, then answers both.
    CHECK(s.eng.async_jobs().run_next_manual_work());
    CHECK(s.eng.starlark().live_generation() == 1);
    CHECK(replies.empty());
    CHECK(s.eng.drain_async_completions() == 1);
    CHECK(s.eng.starlark().live_generation() == 2);
    CHECK(replies.size() == 2);
    if (replies.size() == 2) {
        CHECK(has(replies[0], "pong-v2") && !has(replies[0], "starlark_error"));
        CHECK(replies[0].rfind("{\"id\":41,\"ok\":true", 0) == 0);
        CHECK(has(replies[1], "\"ok\":true") && has(replies[1], "\"generation\":2"));
        CHECK(replies[1].rfind("{\"id\":\"r-1\",\"ok\":true", 0) == 0);
    }
    CHECK(rl->phase() == engine::ScriptReloader::Phase::idle);
    CHECK(rl->compiles_started() == 1);
    CHECK(s.eng.async_drain_refusal().empty());

    // A broken edit: the call waits, then is served by the bundle in force with the error; the error is
    // recorded and the same tree is not compiled again.
    replies.clear();
    write_script(file, "def ping(: broken\n");
    CHECK(s.eng.handle_rpc_async("emma", kCall, conn, keep).empty());
    CHECK(s.eng.async_jobs().run_next_manual_work());
    CHECK(s.eng.drain_async_completions() == 1);
    CHECK(replies.size() == 1);
    if (replies.size() == 1) CHECK(has(replies[0], "pong-v2") && has(replies[0], "starlark_error"));
    CHECK(!s.eng.starlark_last_error().empty());
    CHECK(s.eng.starlark().live_generation() == 2);
    CHECK(kept_has(s.eng, "pong-v2") && !kept_has(s.eng, "broken"));
    const std::string later = s.eng.handle_rpc_async("emma", kCall, conn, keep);
    CHECK(has(later, "pong-v2") && has(later, "starlark_error"));
    CHECK(rl->compiles_started() == 2);
    const std::string reload_now = s.eng.handle_rpc_async("emma", kReload, conn, keep);
    CHECK(has(reload_now, "\"ok\":false") && has(reload_now, "\"changed\":false"));
    CHECK(reload_now.rfind("{\"ok\":", 0) == 0);
    CHECK(s.eng.handle_rpc_async("emma", kReloadId, conn, keep).rfind("{\"id\":\"r-1\",\"ok\":false", 0) == 0);
    CHECK(rl->compiles_started() == 2);

    // A fix asked for by a connection that then closes: the compile is installed, the answer dropped.
    replies.clear();
    const auto gone = s.eng.open_async_connection(32);
    write_script(file, ping_source("pong-v3"));
    CHECK(s.eng.handle_rpc_async("emma", kCall, gone, keep).empty());
    s.eng.on_async_connection_closed(32);
    CHECK(s.eng.async_jobs().run_next_manual_work());
    CHECK(s.eng.drain_async_completions() == 1);
    CHECK(replies.empty());
    CHECK(s.eng.starlark().live_generation() == 3 && s.eng.starlark_last_error().empty());
    CHECK(has(s.eng.handle_rpc_async("emma", kCall, conn, keep), "pong-v3"));

    // A compile job that throws: the waiting call is served by the bundle in force with the error, and the same
    // tree starts no further compile until it changes.
    replies.clear();
    s.eng.starlark().set_compile_fault_for_test(true);
    write_script(file, ping_source("pong-v4"));
    CHECK(s.eng.handle_rpc_async("emma", kCall, conn, keep).empty());
    const auto before_throw = rl->compiles_started();
    CHECK(s.eng.async_jobs().run_next_manual_work());
    CHECK(s.eng.drain_async_completions() == 1);
    CHECK(replies.size() == 1);
    if (replies.size() == 1) CHECK(has(replies[0], "pong-v3") && has(replies[0], "the compile failed to run"));
    CHECK(has(s.eng.starlark_last_error(), "the compile failed to run"));
    CHECK(has(s.eng.handle_rpc_async("emma", kCall, conn, keep), "pong-v3"));
    CHECK(rl->compiles_started() == before_throw && rl->phase() == engine::ScriptReloader::Phase::idle);
    s.eng.starlark().set_compile_fault_for_test(false);
    write_script(file, ping_source("pong-v5"));
    CHECK(s.eng.handle_rpc_async("emma", kCall, conn, keep).empty());
    CHECK(s.eng.async_jobs().run_next_manual_work());
    CHECK(s.eng.drain_async_completions() == 1);
    CHECK(replies.size() == 2);
    if (replies.size() == 2) CHECK(has(replies[1], "pong-v5") && !has(replies[1], "starlark_error"));
    CHECK(kept_has(s.eng, "pong-v5"));
}

void test_window_frame_never_compiles() {
    const fs::path root = fresh_tree("window");
    const fs::path file = root / "game" / "scripts" / "tools" / "ping.star";
    write_script(file, ping_source("w1"));
    engine::UnifiedWindowEngine win(Server::config(root));
    CHECK(win.open(nullptr).ok());
    engine::ScriptReloader* rl = win.script_reloader();
    CHECK(rl != nullptr && win.script_jobs() != nullptr);
    if (rl == nullptr || win.script_jobs() == nullptr) return;
    write_script(file, ping_source("w2"));
    // What a frame does: drain, then ask. The compile is a job; nothing is installed until it is drained.
    (void)win.script_jobs()->drain_completions();
    (void)rl->request();
    CHECK(rl->phase() == engine::ScriptReloader::Phase::compiling);
    CHECK(!rl->take_installed_new());
    CHECK(win.script_reload_in_flight() && !win.script_reload_finished());
    CHECK(win.script_jobs()->run_next_manual_work());
    CHECK(win.script_reload_in_flight() && win.script_reload_finished());
    CHECK(win.drain_script_reload() == 1);
    CHECK(!win.script_reload_in_flight());
    CHECK(rl->take_installed_new());
    CHECK(!rl->take_installed_new());
    CHECK(win.starlark_last_error().empty());
}

// The window's loop never waits for a compile: it blocks only for its next message, and the next frame installs an
// ended compile. A window on the threaded executor opens no wakeup to wait on, so there is none to fail or spin on.
void test_window_frame_installs_ended_compile() {
    const fs::path root = fresh_tree("window-frame");
    write_script(root / "game" / "scripts" / "tools" / "ping.star", ping_source("w1"));
    const fs::path view = root / "game" / "scripts" / "views" / "panel.star";
    std::error_code ec;
    fs::create_directories(view.parent_path(), ec);
    CHECK(!ec);
    const std::string panel_head =
        "def surface(ctx):\n    return {\"id\":\"p\",\"title\":\"P\",\"watches\":[],\"root\":{\"kind\":\"column\","
        "\"key\":\"r\",\"children\":[{\"kind\":\"text\",\"key\":\"t\",\"value\":\"";
    const std::string panel_tail = "\"}]}}\n";
    write_script(view, panel_head + "v1" + panel_tail);
    {
        engine::EngineConfig cfg = Server::config(root);
        cfg.async_jobs_manual_executor = false;
        engine::UnifiedWindowEngine threaded(cfg);
        CHECK(threaded.open(nullptr).ok());
        CHECK(threaded.script_reloader() != nullptr && !threaded.script_reload_in_flight());
    }
    engine::UnifiedWindowEngine win(Server::config(root));
    CHECK(win.open(nullptr).ok());
    if (win.script_reloader() == nullptr || win.script_jobs() == nullptr) {
        CHECK(false);
        return;
    }
    std::vector<std::uint8_t> rgba;
    const auto panel_says = [&win](const std::string& word) {
        return has(win.call_view("scripts/views/panel.star", "surface", "[{}]").result_json, word);
    };
    (void)win.render_surface_rgba("scripts/views/panel.star", "surface", "{}", 1, 64, 48, rgba);
    CHECK(!win.script_reload_in_flight() && panel_says("v1"));
    write_script(view, panel_head + "v2" + panel_tail);
    // A frame asks for the compile and draws with the bundle in force; nothing is installed while the job runs.
    (void)win.render_surface_rgba("scripts/views/panel.star", "surface", "{}", 2, 64, 48, rgba);
    CHECK(win.script_reload_in_flight() && !win.script_reload_finished() && panel_says("v1"));
    (void)win.render_surface_rgba("scripts/views/panel.star", "surface", "{}", 3, 64, 48, rgba);
    CHECK(win.script_reload_in_flight() && !win.script_reload_finished() && panel_says("v1"));
    // The job ends off the loop; the next frame installs it, with no wait and no other call.
    CHECK(win.script_jobs()->run_next_manual_work());
    CHECK(win.script_reload_finished());
    (void)win.render_surface_rgba("scripts/views/panel.star", "surface", "{}", 4, 64, 48, rgba);
    CHECK(!win.script_reload_in_flight() && !win.script_reload_finished() && panel_says("v2"));
    CHECK(!win.script_reloader()->take_installed_new());
    CHECK(win.starlark_last_error().empty());
}

// A MemFs that refuses the append holding a record of the kept last good bundle, while told to: the commit that keeps a
// bundle then fails, and with it the store.
class RefuseKeepFs final : public store::MemFs {
public:
    bool refuse = false;
    int refused = 0;

    store::Status open_append(const std::string& path, std::unique_ptr<store::AppendFile>& out,
                              std::uint64_t* size_out = nullptr) override {
        std::unique_ptr<store::AppendFile> inner;
        const store::Status st = store::MemFs::open_append(path, inner, size_out);
        if (st.is_ok()) out = std::make_unique<File>(*this, std::move(inner));
        return st;
    }

private:
    class File final : public store::AppendFile {
    public:
        File(RefuseKeepFs& fs, std::unique_ptr<store::AppendFile> inner) : fs_(fs), inner_(std::move(inner)) {}
        store::Status size(std::uint64_t& bytes) const override { return inner_->size(bytes); }
        store::Status append(store::ByteSpan data) override {
            const std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
            if (fs_.refuse && text.find(engine::kLastGoodKind) != std::string_view::npos) {
                ++fs_.refused;
                return store::Status::failed("made-up full disk");
            }
            return inner_->append(data);
        }
        store::Status sync() override { return inner_->sync(); }

    private:
        RefuseKeepFs& fs_;
        std::unique_ptr<store::AppendFile> inner_;
    };
};

// A bundle whose keeping fails the store stops the engine there (row 3.8): a call that waited for its compile does not
// run, and an open is a failed open, never a server that says it is ready on a store that takes no write.
void test_failed_keep_is_a_fail_stop() {
    const fs::path root = fresh_tree("keep-fails");
    const fs::path file = root / "game" / "scripts" / "tools" / "ping.star";
    const auto traced = [](const std::string& word) {
        return "def ping():\n    trace_emit(\"" + word + "\", {})\n    return \"" + word + "\"\n";
    };
    write_script(file, traced("k1"));
    RefuseKeepFs mem;
    engine::EngineConfig cfg = Server::config(root);
    cfg.store_fs_override = &mem;
    {
        std::size_t ran = 0;  // each call that runs emits one trace (outlives the engine, whose sink counts here)
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        eng.starlark_caps().set_trace_sink([&ran](const sl::TraceRecord&) { ++ran; });
        const auto conn = eng.open_async_connection(41);
        std::vector<std::string> replies;
        const auto keep = [&replies](std::string r) { replies.push_back(std::move(r)); };
        CHECK(has(eng.handle_rpc_async("emma", kCall, conn, keep), "k1"));
        CHECK(ran == 1);  // a call that runs is seen here

        write_script(file, traced("k2"));
        CHECK(eng.handle_rpc_async("emma", kCall, conn, keep).empty());
        mem.refuse = true;
        CHECK(eng.async_jobs().run_next_manual_work());
        (void)eng.drain_async_completions();
        CHECK(mem.refused == 1);  // the fault fired, on the keep
        CHECK(!eng.fail_stop().ok());
        CHECK(replies.empty());
        CHECK(ran == 1);  // and the waiting call did not run
    }
    {
        engine::UnifiedServerEngine eng(cfg);
        const auto st = eng.open();
        CHECK(mem.refused == 2);
        CHECK(!st.ok());
    }
    mem.refuse = false;
    {
        engine::UnifiedServerEngine eng(cfg);
        CHECK(eng.open().ok());
        CHECK(kept_has(eng, "k2"));
    }
}

}  // namespace

int main() {
    test_host_halves();
    test_loop_answers_while_compiling();
    test_failed_keep_is_a_fail_stop();
    test_window_frame_never_compiles();
    test_window_frame_installs_ended_compile();
    return check::finish("app_engine_script_reload_test");
}
