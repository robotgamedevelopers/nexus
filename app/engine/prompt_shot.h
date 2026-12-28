// v1.0.80 src/main.cpp imagePng, checkPng, imagePixels, encodePng: off the window thread.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::engine {

struct PromptShot {
    bool ok = false;
    std::vector<std::uint8_t> bytes;
    std::string failed;
};

PromptShot prompt_shot(const std::uint8_t* bytes, std::size_t size, const std::uint8_t* pixels,
                       std::uint32_t width, std::uint32_t height, std::size_t stride);

}  // namespace nexus::app::engine
