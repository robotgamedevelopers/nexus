// Unit test of where a private directory holding a Unix socket is made (src/socket_temp.h): every case of
// tests/build/socket_temp_cases.txt, which cmake/socket_temp.cmake answers too (tests/build/socket_temp_check.cmake).
// No real TMPDIR is read: each case's TMPDIR is an argument.
//
// Usage: socket_temp_unit <socket_temp_cases.txt>

#include "socket_temp.h"

#include <cstdio>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: socket_temp_unit <socket_temp_cases.txt>\n");
        return 2;
    }
    std::ifstream in(argv[1]);
    if (!in) {
        std::fprintf(stderr, "socket_temp_unit: cannot read %s\n", argv[1]);
        return 2;
    }
    int cases = 0, failures = 0;
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        const auto arrow = line.find(" => ");
        if (arrow == std::string::npos) {
            std::fprintf(stderr, "socket_temp_unit: a case without \" => \": %s\n", line.c_str());
            return 2;
        }
        const std::string given = line.substr(0, arrow), want = line.substr(arrow + 4);
        const bool unset = given == "<unset>";
        const std::string value = given == "<empty>" ? std::string() : given;
        const char* tmpdir = unset ? nullptr : value.c_str();
        ++cases;
        const std::string got = nexus::socketTempRootOnLinux(tmpdir);
        if (got != want) {
            ++failures;
            std::fprintf(stderr, "socket_temp_unit: TMPDIR %s: got %s, want %s\n", given.c_str(), got.c_str(), want.c_str());
        }
#if defined(__APPLE__)
        if (nexus::socketTempRoot(tmpdir) != "/tmp") {
            ++failures;
            std::fprintf(stderr, "socket_temp_unit: TMPDIR %s: Apple must answer /tmp\n", given.c_str());
        }
#else
        if (nexus::socketTempRoot(tmpdir) != got) {
            ++failures;
            std::fprintf(stderr, "socket_temp_unit: TMPDIR %s: socketTempRoot differs from the Linux rule\n", given.c_str());
        }
#endif
    }
    if (cases == 0) {
        std::fprintf(stderr, "socket_temp_unit: no cases in %s\n", argv[1]);
        return 1;
    }
    std::printf("socket_temp_unit: %d cases, %d failures\n", cases, failures);
    return failures == 0 ? 0 : 1;
}
