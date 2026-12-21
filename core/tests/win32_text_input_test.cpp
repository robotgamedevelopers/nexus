#include "window/win32_text_input.h"

#include <cstdio>
#include <string_view>

int main() {
    nexus::core::window::Win32Utf16Decoder decoder;
    char output[4]{};
    const auto feed = [&](std::uint32_t unit) {
        const auto size = decoder.feed(unit, output);
        return std::string_view(output, size);
    };
    if (feed('A') != "A" || feed(0x00E9u) != "\xC3\xA9" ||
        feed(0x4E2Du) != "\xE4\xB8\xAD" || !feed(0xD83Du).empty() ||
        feed(0xDE00u) != "\xF0\x9F\x98\x80") {
        std::fputs("Win32 text must preserve complete Unicode characters\n", stderr);
        return 1;
    }
    if (!feed(0xDE00u).empty() || !feed(0xD83Du).empty() ||
        !feed(0x0Du).empty() || !feed(0xDE00u).empty() ||
        !feed(0x7Fu).empty() || !feed(0xD83Du).empty()) {
        std::fputs("Win32 text must discard controls and incomplete surrogates\n", stderr);
        return 1;
    }
    decoder.reset();
    if (!feed(0xDE00u).empty() || feed('Z') != "Z") {
        std::fputs("Win32 text must discard surrogate state on focus loss\n", stderr);
        return 1;
    }
}
