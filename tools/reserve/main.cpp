#include "internal.h"
#include "reserve.h"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    int ppid = 0;
    int pgid = 0;
    std::string watch_scratch;
    std::string watch_err;
    const int watch_kind = nexus::reserve::watch_invocation(argc, argv, ppid, pgid, watch_scratch, watch_err);
    if (watch_kind == 2) {
        std::fputs(watch_err.c_str(), stderr);
        return 2;
    }
    if (watch_kind == 1) return nexus::reserve::watch_process(ppid, pgid, watch_scratch);

    std::string in;
    char buf[4096];
    while (in.size() <= 65536) {
        const std::size_t n = std::fread(buf, 1, sizeof buf, stdin);
        if (n == 0) break;
        in.append(buf, n);
    }
    std::string out;
    std::string err;
    const int code = nexus::reserve::mcp_main(argc, argv, in, out, err);
    std::fputs(out.c_str(), stdout);
    std::fputs(err.c_str(), stderr);
    return code;
}
