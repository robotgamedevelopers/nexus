#include "starlark.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::starlark;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(cond) check_impl((cond), #cond, __LINE__)

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char* tag) {
        path = std::filesystem::temp_directory_path() /
               (std::string("nexus_a13_tree_nul_") + tag);
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
        CHECK(!ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void write_file(const std::filesystem::path& p, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    CHECK(!ec);
    std::ofstream ofs(p, std::ios::binary);
    CHECK(static_cast<bool>(ofs));
    ofs << content;
    ofs.close();
    CHECK(static_cast<bool>(ofs));
}

void test_eval_ui_rejects_embedded_nul() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);
    const std::vector<ModuleSource> mods = {
        {"views/panel.star",
         "def render(ctx):\n"
         "    return {\"kind\": \"text\", \"text\": str(ctx)}\n"},
    };
    ReloadResult r = host.load_modules(mods);
    CHECK(r.ok);

    std::vector<uint8_t> arena;
    std::string nul_ctx = "{\"a\":1}";
    nul_ctx.push_back('\0');
    nul_ctx += "trailing_garbage";
    UiEvalResult res = host.eval_ui("views/panel.star", "render", nul_ctx, arena);
    CHECK(!res.ok);
    CHECK(res.error.find("NUL") != std::string::npos);

    std::string nul_mod = "views/panel.star";
    nul_mod.push_back('\0');
    nul_mod += "extra";
    UiEvalResult res_mod = host.eval_ui(nul_mod, "render", "{}", arena);
    CHECK(!res_mod.ok);
    CHECK(res_mod.error.find("NUL") != std::string::npos);

    std::string nul_fn = "render";
    nul_fn.push_back('\0');
    nul_fn += "extra";
    UiEvalResult res_fn = host.eval_ui("views/panel.star", nul_fn, "{}", arena);
    CHECK(!res_fn.ok);
    CHECK(res_fn.error.find("NUL") != std::string::npos);
}

void test_load_game_tree_stray_files_do_not_truncate() {
    TempDir tmp("stray");
    write_file(tmp.path / "game" / "policy" / "a_first.star", "def f1():\n    return 1\n");
    write_file(tmp.path / "game" / "policy" / "m_readme.txt", "not a starlark file\n");
    write_file(tmp.path / "game" / "policy" / ".hidden.star", "this is invalid starlark syntax (((\n");
    write_file(tmp.path / "game" / "policy" / "z_last.star", "def f2():\n    return 2\n");

#if !defined(_WIN32)
    // A broken non-.star symlink in the middle of the directory must NOT set ec and break
    // the scan before z_last.star is loaded (game.md M2).
    std::error_code sym_ec;
    std::filesystem::create_symlink(
        tmp.path / "does_not_exist_target",
        tmp.path / "game" / "policy" / "b_broken_stray.tmp",
        sym_ec);
    CHECK(!sym_ec);
#endif

    CapabilityHost cap_host;
    StarlarkHost host(cap_host);
    ReloadResult r = host.load_game_tree(tmp.path.string());
    CHECK(r.ok);
    CallResult c1 = host.call("game/policy/a_first.star", "f1", "[]");
    CHECK(c1.ok && c1.result_json == "1");
    CallResult c2 = host.call("game/policy/z_last.star", "f2", "[]");
    CHECK(c2.ok && c2.result_json == "2");

#if !defined(_WIN32)
    // Conversely, a broken .star symlink MUST fail closed rather than silently loading a partial tree.
    std::filesystem::create_symlink(
        tmp.path / "does_not_exist_star_target",
        tmp.path / "game" / "policy" / "c_broken.star",
        sym_ec);
    CHECK(!sym_ec);
    ReloadResult bad = host.load_game_tree(tmp.path.string());
    CHECK(!bad.ok);
    CHECK(bad.error.find("c_broken.star") != std::string::npos);
#endif
}

} // namespace

int main() {
    test_eval_ui_rejects_embedded_nul();
    test_load_game_tree_stray_files_do_not_truncate();
    std::printf("PASS starlark_tree_and_nul_test\n");
    return 0;
}
