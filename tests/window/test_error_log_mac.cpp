// Simulate the login item's stderr without launching an app. This process owns its descriptors and its working
// directory. Report on stdout because the test redirects stderr.
#include "platform.h"
#include "client_log_cases.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s failed\n", __LINE__, #x); return 1; } } while (false)

static std::string readLog(const char* name) {
    std::ifstream file(name);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int main() {
    const char* log = "nexus.log";
    std::ofstream(log) << "before\n";
    CHECK(std::freopen("/dev/null", "w", stderr));
    CHECK(nexus::startErrorLog("").empty());
    CHECK(nexus::startErrorLog(".") == "./nexus.log");
    std::fprintf(stderr, "nexus: client policy: took the server's UI bundle 410e575e\n");
    const std::string wanted = "before\nnexus: client policy: took the server's UI bundle 410e575e\n";
    CHECK(readLog(log) == wanted);  // visible while the window runs, without a flush or a frame

    // A restart inherits the log. A shell or test that chose a different destination keeps it, too.
    CHECK(nexus::startErrorLog(".").empty());
    CHECK(nexus::inheritedClientLog(log));
    std::fprintf(stderr, "after restart\n");
    CHECK(readLog(log) == wanted + "after restart\n");
    CHECK(std::freopen("redirected.log", "w", stderr));
    CHECK(nexus::startErrorLog(".").empty());
    CHECK(!nexus::inheritedClientLog(log));
    std::fprintf(stderr, "redirected\n");
    CHECK(std::fflush(stderr) == 0);
    CHECK(readLog("redirected.log") == "redirected\n");

    CHECK(close(STDERR_FILENO) == 0);
    CHECK(nexus::startErrorLog(".") == "./nexus.log");
    std::fprintf(stderr, "was closed\n");
    CHECK(readLog(log) == wanted + "after restart\nwas closed\n");
    CHECK(clientLogCases(log));
    return 0;
}
