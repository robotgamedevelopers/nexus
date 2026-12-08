// Corrupt candidate `core` binary for T4 (`~/.nexus/core/boot` automatic fallback verification).
// Properly linked & Mach-O signed by the host toolchain so the OS loader starts it as `<core> run <root> <id>`,
// whereupon it either exits non-zero (3) before writing `good` or hangs past `deadline_ms` when requested.
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "run") == 0) {
        const char* mode = std::getenv("NEXUS_CORRUPT_CORE_MODE");
        if (mode != nullptr && std::strcmp(mode, "hang") == 0) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
        }
        return 3;
    }
    return 3;
}
