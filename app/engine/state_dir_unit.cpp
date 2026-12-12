// engine_state_dir_unit: resolve_state_dir's order and refusals, on strings only (portable: no process, no pid, no
// environment). Windows-shaped roots ("C:\", "C:/") are refused on every OS: on Windows as a filesystem root, elsewhere
// as not absolute.

#include "app/engine/engine.h"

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
    // Embedded NUL byte, root-normalizing paths, and pre-populated `out` cleared on refusal / aliasing safety.
    {
        std::string with_nul = "/tmp/state";
        with_nul.push_back('\0');
        with_nul += "extra";
        SU_CHECK(has(refused(with_nul, nullptr, nullptr), "NUL"));
    }
    SU_CHECK(has(refused("/foo/..", nullptr, nullptr), "--state-dir must be"));
    SU_CHECK(has(refused("/.", nullptr, nullptr), "--state-dir must be"));
    {
        std::string pre = "/stale/value";
        const auto s = resolve_state_dir("", nullptr, nullptr, pre);
        SU_CHECK(!s.ok() && pre.empty());
    }
    {
        std::string alias = abs_given;
        SU_CHECK(resolve_state_dir(alias, nullptr, nullptr, alias).ok() && alias == abs_given);
    }

    std::printf("[PASS] resolve_state_dir: order, nothing set, relative and root refusals\n");
    return 0;
}
