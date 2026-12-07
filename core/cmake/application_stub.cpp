// Minimal zero-Prax cutover application shared library (`application.{dylib,so,dll}`) loaded by `core app <role>`.
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
#define NEXUS_APP_EXPORT __declspec(dllexport)
#else
#define NEXUS_APP_EXPORT __attribute__((visibility("default")))
#endif

extern "C" NEXUS_APP_EXPORT int nexus_application_main(const char* role, const char* root, const char* build_id,
                                                       int argc, char** argv) {
    if (role == nullptr || root == nullptr || build_id == nullptr || role[0] == '\0' || root[0] == '\0' || build_id[0] == '\0') {
        return 2;
    }
    bool once = false;
    for (int i = 0; i < argc; ++i) {
        if (argv[i] != nullptr && std::strcmp(argv[i], "--once") == 0) once = true;
    }
    const std::string marker_path = std::string(root) + "/app_ran." + role;
    if (std::FILE* f = std::fopen(marker_path.c_str(), "wb")) {
        const std::string line = std::string(build_id) + "\n";
        (void)std::fwrite(line.data(), 1, line.size(), f);
        std::fclose(f);
    } else {
        return 1;
    }
    std::fprintf(stdout, "READY 1.0 %s %s\n", role, build_id);
    std::fflush(stdout);
    if (!once) {
        while (std::fgetc(stdin) != EOF) {}
    }
    return 0;
}
