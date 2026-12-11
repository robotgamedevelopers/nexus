// nexus-tools mcp-call: one JSON request on stdin, the answer on stdout, a refusal on stderr.
#include "app/toolkit/toolkit.h"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    char buf[4097];
    const std::size_t n = std::fread(buf, 1, sizeof buf, stdin);
    const std::string in(buf, n);
    std::string out;
    std::string err;
    const int rc = nexus::app::toolkit::mcp_main(argc, argv, in, out, err);
    if (!out.empty() && std::fwrite(out.data(), 1, out.size(), stdout) != out.size()) return 1;
    if (!err.empty() && std::fwrite(err.data(), 1, err.size(), stderr) != err.size()) return 1;
    return rc;
}
