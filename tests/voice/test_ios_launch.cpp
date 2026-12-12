// Strict launch-argument integer parsing (src/ios_launch.h) and iOS main lifecycle/parser parity checks.
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

#include "ios_launch.h"

namespace {
int failures = 0;
void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

std::string readFile(const std::string& path) {
    std::ifstream in(std::string(NEXUS_SRC_ROOT) + "/" + path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}
} // namespace

int main() {
    int port = -1;
    CHECK(nexus::ios::parsePort("1", &port) && port == 1);
    CHECK(nexus::ios::parsePort("22", &port) && port == 22);
    CHECK(nexus::ios::parsePort("8080", &port) && port == 8080);
    CHECK(nexus::ios::parsePort("65535", &port) && port == 65535);
    CHECK(nexus::ios::parsePort("443", nullptr));

    port = 777;
    for (const char* bad : {"", "0", "00000", "65536", "999999", "-22", "+22", "22x", " 22", "22 ", "abc"}) {
        CHECK(!nexus::ios::parsePort(bad, &port));
        CHECK(port == 777);
    }

    std::size_t tab = 99;
    CHECK(nexus::ios::parseTabIndex("0", &tab) && tab == 0);
    CHECK(nexus::ios::parseTabIndex("1", &tab) && tab == 1);
    CHECK(nexus::ios::parseTabIndex("42", &tab) && tab == 42);
    const std::string maxStr = std::to_string(std::numeric_limits<std::size_t>::max());
    CHECK(nexus::ios::parseTabIndex(maxStr, &tab) && tab == std::numeric_limits<std::size_t>::max());
    CHECK(nexus::ios::parseTabIndex("3", nullptr));

    std::string overflowStr = maxStr;
    overflowStr.push_back('0');
    tab = 55;
    for (const char* bad : {"", "-1", "+0", "1x", "abc", " 1", "1 ", overflowStr.c_str()}) {
        CHECK(!nexus::ios::parseTabIndex(bad, &tab));
        CHECK(tab == 55);
    }

    // Source-parity invariants on src/main_ios.cpp (fail on pre-hardening origin/v2).
    const auto mainIos = readFile("src/main_ios.cpp");
    CHECK(!mainIos.empty());
    CHECK(mainIos.find("#include \"ios_launch.h\"") != std::string::npos);
    CHECK(mainIos.find("ios::parsePort(") != std::string::npos);
    CHECK(mainIos.find("ios::parseTabIndex(") != std::string::npos);
    CHECK(mainIos.find("std::atoi") == std::string::npos);
    CHECK(mainIos.find("std::strtol") == std::string::npos);
    CHECK(mainIos.find("notificationsStart([&a]") == std::string::npos);
    CHECK(mainIos.find("options.wake = [&a]") == std::string::npos);
    CHECK(mainIos.find("notificationsStart({});") != std::string::npos);
    CHECK(mainIos.find("if (system != nullptr) prFontSystemDestroy(system);") != std::string::npos);

    return failures == 0 ? 0 : 1;
}
