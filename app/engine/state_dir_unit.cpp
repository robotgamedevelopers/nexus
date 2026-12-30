// engine_state_dir_unit: resolve_state_dir's order and refusals, on strings only (portable: no process, no pid, no
// environment). Windows-shaped roots ("C:\", "C:/") are refused on every OS: on Windows as a filesystem root, elsewhere
// as not absolute.

#include "app/engine/engine.h"
#include "app/engine/login_item.h"
#include "app/engine/server_path.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#define SU_CHECK(cond)                                                                       \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "STATE DIR UNIT FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                    \
        }                                                                                    \
    } while (0)

namespace {

using nexus::app::engine::resolve_state_dir;

std::string ok(const std::string& given, const char* env_dir, const char* app_root) {
    std::string out;
    const auto s = resolve_state_dir(given, env_dir, app_root, out);
    if (!s.ok()) std::fprintf(stderr, "unexpected refusal: %s\n", s.what.c_str());
    SU_CHECK(s.ok());
    return out;
}

std::string refused(const std::string& given, const char* env_dir, const char* app_root) {
    std::string out;
    const auto s = resolve_state_dir(given, env_dir, app_root, out);
    SU_CHECK(!s.ok());
    SU_CHECK(out.empty());
    return s.what;
}

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

}  // namespace

int main() {
#if defined(_WIN32)
    const std::string abs_given = "C:\\state", abs_env = "D:\\override", app_root = "C:\\Users\\p\\.nexus\\core";
    const std::string home = "C:\\Users\\p\\.nexus\\";
#else
    const std::string abs_given = "/state", abs_env = "/override", app_root = "/home/p/.nexus/core";
    const std::string home = "/home/p/.nexus/";
#endif
    // Order: --state-dir, then NEXUS_ENGINE_STATE_DIR, then the parent of NEXUS_APP_ROOT.
    SU_CHECK(ok(abs_given, abs_env.c_str(), app_root.c_str()) == abs_given);
    SU_CHECK(ok("", abs_env.c_str(), app_root.c_str()) == abs_env);
    SU_CHECK(ok("", "", app_root.c_str()) == home);
    SU_CHECK(ok("", nullptr, app_root.c_str()) == home);

    // Nothing set: refused, never a throwaway store.
    SU_CHECK(has(refused("", nullptr, nullptr), "no durable state dir"));
    SU_CHECK(has(refused("", "", ""), "no durable state dir"));

    // Relative: refused, naming where it came from.
    SU_CHECK(has(refused("", "relative-state", app_root.c_str()), "NEXUS_ENGINE_STATE_DIR must be an absolute path"));
    SU_CHECK(has(refused("rel", nullptr, nullptr), "--state-dir must be an absolute path"));
    SU_CHECK(has(refused("", nullptr, "core"), "the parent of NEXUS_APP_ROOT must be an absolute path"));

    // Filesystem roots, POSIX- and Windows-shaped, as strings.
    for (const char* root : {"/", "//", "C:\\", "C:/", "c:\\"}) {
        SU_CHECK(has(refused("", root, nullptr), "NEXUS_ENGINE_STATE_DIR must be an absolute path that is not a filesystem root"));
        SU_CHECK(has(refused(root, nullptr, nullptr), "--state-dir must be"));
    }
#if defined(_WIN32)
    SU_CHECK(has(refused("", nullptr, "C:\\core"), "the parent of NEXUS_APP_ROOT must be"));
#else
    SU_CHECK(has(refused("", nullptr, "/core"), "the parent of NEXUS_APP_ROOT must be"));
#endif
    // The server's PATH (server_path.h): macOS's bare one or none gets v1's; a terminal's keeps its order and has the rest
    // after it; nothing twice.
    using nexus::app::engine::server_path;
    const std::string bare = "/usr/bin:/bin:/usr/sbin:/sbin";
    const std::string v1s = "/Users/p/.local/bin:/opt/homebrew/bin:/usr/local/bin:" + bare;
    SU_CHECK(server_path(bare, "/Users/p") == v1s);
    SU_CHECK(server_path("", "/Users/p") == v1s);
    SU_CHECK(server_path(v1s, "/Users/p") == v1s);
    SU_CHECK(server_path("/mine:/usr/local/bin:/usr/bin", "/Users/p") ==
             "/mine:/usr/local/bin:/usr/bin:/Users/p/.local/bin:/opt/homebrew/bin");
    for (const char* home : {"", "relative", "/a:b"})
        SU_CHECK(server_path(bare, home) == "/opt/homebrew/bin:/usr/local/bin:" + bare);

    // Started by the login item, a refused start is not tried again; started by anybody else it says that it failed.
    using namespace nexus::app::engine;
    SU_CHECK(opened_by_login_item(kLoginItem));
    for (const char* other : {static_cast<const char*>(nullptr), "", "0", "com.robotgamedevelopers.nexus", "com.robotgamedevelopers.nexus-client",
                              "application.com.robotgamedevelopers.nexus.123.456"}) SU_CHECK(!opened_by_login_item(other));
    // Opened with no option it is launchd's to start; with one (--no-overlay, --repo-root <dir>) it would lose it there.
    SU_CHECK(hands_to_login_item(1, false));
    SU_CHECK(!hands_to_login_item(2, false) && !hands_to_login_item(3, false) && !hands_to_login_item(1, true));
    SU_CHECK(refused_exit(2, true) == 0 && refused_exit(1, true) == 0 && refused_exit(2, false) == 2 && refused_exit(1, false) == 1);

    std::printf("[PASS] resolve_state_dir: order, nothing set, relative and root refusals\n");
    return 0;
}
