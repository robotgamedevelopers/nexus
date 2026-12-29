// Both versions use the same stub with different ready strings. Simulate time spent
// loading the painter after IFACE. Target just the chosen build in this isolated home.
#define nexus_app_run_window day_window
#include "../cmake/application_stub.cpp"
#undef nexus_app_run_window

extern "C" NEXUS_APP_EXPORT int nexus_app_run_window(void* options) {
    std::string root, build, scenario;
    if (platform::environment_value("NEXUS_APP_ROOT", root) &&
        platform::environment_value("NEXUS_APP_BUILD_ID", build) &&
        platform::read_file(root + "/day-" + build, 64, scenario).ok()) {
        if (scenario == "nohello") return 1;
        if (scenario == "silent") std::this_thread::sleep_for(std::chrono::minutes(5));     // core gives it up long before
        if (scenario == "slow") std::this_thread::sleep_for(std::chrono::milliseconds(2600));
        if (scenario == "normal") std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (scenario == "dies") {
            // The daemon test signals the window only after observing probation.
            std::thread([root] {
                std::string signal;
                while (!platform::read_file(root + "/end-day-window", 64, signal).ok())
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                std::_Exit(7);
            }).detach();
        }
    }
    return day_window(options);
}
