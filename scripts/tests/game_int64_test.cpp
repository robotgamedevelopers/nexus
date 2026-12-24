// An int over 32 bits stays an exact int as a call argument in the game host (json_to_star made it a float, and a
// whole number above INT64_MAX a float through as_f64). The probe module lives in a directory of this test's own
// working directory, made and removed here.
#include "host_bridge.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

int main() {
    namespace fs = std::filesystem;
    using nexus::game::GameHostBridge;
    std::error_code ec;
    const fs::path root = fs::current_path() / "game_int64_exact_root";
    fs::remove_all(root, ec);
    fs::create_directories(root / "tools", ec);
    {
        std::ofstream out(root / "tools" / "int64_probe.star", std::ios::binary);
        out << "def echo(*xs):\n    return [list(xs), [type(x) for x in xs]]\n";
        if (!out) {
            std::fprintf(stderr, "cannot write the probe module under %s\n", root.string().c_str());
            return 1;
        }
    }
    int rc = 0;
    {
        GameHostBridge bridge;
        std::string err;
        if (!bridge.load(root.string(), err)) {
            std::fprintf(stderr, "probe bundle failed to load: %s\n", err.c_str());
            rc = 1;
        } else {
            const std::string xs = "[1800000006000,-1800000006000,9223372036854775807,9223372036854775808,"
                                   "18446744073709551615,9007199254740993]";
            const std::string want = "[" + xs + R"(,["int","int","int","int","int","int"]])";
            std::string res;
            if (!bridge.call_into("tools/int64_probe.star", "echo", xs, res, err)) {
                std::fprintf(stderr, "probe call failed: %s\n", err.c_str());
                rc = 1;
            } else if (res != want) {
                std::fprintf(stderr, "ints over 32 bits must arrive exactly as ints\n  want %s\n  got  %s\n",
                             want.c_str(), res.c_str());
                rc = 1;
            }
        }
    }
    fs::remove_all(root, ec);
    if (rc == 0) std::printf("[PASS] game_int64_exact: call arguments keep ints over 32 bits exact\n");
    return rc;
}
