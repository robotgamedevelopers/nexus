#include "nova.h"
#include "path_util.h"

#include <cerrno>
#include <cstdio>
#include <string>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace {

void writeAllStdout(std::string_view s) {
    std::size_t sent = 0;
    while (sent < s.size()) {
        const ssize_t n = ::write(STDOUT_FILENO, s.data() + sent, s.size() - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        sent += static_cast<std::size_t>(n);
    }
}

bool readStdinBounded(std::size_t maxBytes, std::string& out) {
    out.clear();
    char buf[4096];
    while (out.size() <= maxBytes) {
        const std::size_t want = (maxBytes + 1 - out.size() < sizeof(buf)) ? (maxBytes + 1 - out.size()) : sizeof(buf);
        const ssize_t n = ::read(STDIN_FILENO, buf, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return true;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc < 3 || std::string_view(argv[1]) != "mcp-call") {
        std::fprintf(stderr, "usage: nexus-nova mcp-call <fleet|sandbox|go-cache-clean> [<nexus-sandbox>] < arguments.json\n");
        return 2;
    }
    constexpr std::size_t kMaxInput = 1u << 20;
    std::string raw;
    if (!readStdinBounded(kMaxInput, raw) || raw.size() > kMaxInput) {
        writeAllStdout("nexus-nova: the arguments could not be read or exceed 1 MiB\n");
        return 2;
    }
    std::vector<std::string> context;
    for (int i = 3; i < argc; ++i) {
        context.emplace_back(argv[i]);
    }
    std::vector<std::string> env;
    if (environ != nullptr) {
        for (char** p = environ; *p != nullptr; ++p) {
            env.emplace_back(*p);
        }
    }
    const std::string self = nexus::nova::selfExecutablePath();
    return nexus::nova::mcpCall(argv[2], context, raw, self, env, nexus::nova::execRunner, writeAllStdout);
}
