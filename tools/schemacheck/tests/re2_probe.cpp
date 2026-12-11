// Reads hex-encoded patterns (one per line) on stdin and prints 1 (accepted) or 0 (refused) per line.
#include "re2_syntax.h"

#include <iostream>
#include <string>

namespace {

bool decodeHex(const std::string& line, std::string& out) {
    if (line.size() % 2 != 0) return false;
    out.clear();
    out.reserve(line.size() / 2);
    auto nib = [](unsigned char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < line.size(); i += 2) {
        const int hi = nib(static_cast<unsigned char>(line[i]));
        const int lo = nib(static_cast<unsigned char>(line[i + 1]));
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

}  // namespace

int main() {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    std::string line;
    std::string pattern;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!decodeHex(line, pattern)) return 2;
        std::cout << (nexus::schemacheck::re2Refusal(pattern).empty() ? "1\n" : "0\n");
    }
    std::cout.flush();
    return 0;
}
