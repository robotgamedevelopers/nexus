// nexus-tools mcp-call: one JSON request on stdin, the answer on stdout, a refusal on stderr.
#include "app/toolkit/host_runner.h"
#include "app/toolkit/toolkit.h"

#include <cstdio>
#include <string>
#include <string_view>

int main(int argc, char** argv) {
    if (argc != 2 || argv == nullptr || argv[1] == nullptr || std::string_view(argv[1]) != "mcp-call") return 2;
    char buf[4097];
    const std::size_t n = std::fread(buf, 1, sizeof buf, stdin);
    if (std::ferror(stdin)) return 1;
    const std::string in(buf, n);
    std::string out;
    std::string err;
    nexus::app::toolkit::StandaloneHostRunner runner;
    const int rc = nexus::app::toolkit::mcp_main(argc, argv, in, out, err, &runner);
    if (!out.empty() && std::fwrite(out.data(), 1, out.size(), stdout) != out.size()) return 1;
    if (!err.empty() && std::fwrite(err.data(), 1, err.size(), stderr) != err.size()) return 1;
    return rc;
}
