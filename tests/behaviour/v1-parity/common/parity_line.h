// One last stdout line for every v1-parity test: PARITY <ctest-name> passed=<n> failed=<m>
// The inverse CI step reads that line (and, when NEXUS_PARITY_DIR is set, the sidecar file).
#pragma once

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

inline void parity_line(const char* suite, long long passed, long long failed) {
    std::cout << "PARITY " << suite << " passed=" << passed << " failed=" << failed << "\n";
    std::cout.flush();
    if (const char* dir = std::getenv("NEXUS_PARITY_DIR")) {
        std::ofstream out(std::string(dir) + "/" + suite);
        if (out) out << "PARITY " << suite << " passed=" << passed << " failed=" << failed << "\n";
    }
}
