// nexus-fake-driver: the scripted driver the server's tests start as an AI's driver (src/driver/scripted.cpp, whose
// top lists the script's steps). `nexus-fake-driver --mock ...` is the Mock provider's driver, as `nexus server
// mock-driver ...` runs it, for driver_fake_test's mock case.

#include <cstring>

#include "driver/scripted.h"

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--mock") == 0)
        return nexus::driver::mockDriverMain(argc - 1, argv + 1);
    return nexus::driver::scriptedDriverMain(argc, argv);
}
