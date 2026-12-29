// PNG files for the window's referee, apart from it: Prax's image library is C++20 and the engine is C++17.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::test {

struct Picture {
    std::uint32_t w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
};

bool read_png(const std::string& bytes, Picture& out);
bool write_png(const Picture& p, const std::string& path);   // its directory is made

}  // namespace nexus::app::test
