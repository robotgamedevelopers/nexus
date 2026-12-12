#include "cli.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string read_stdin() {
    std::string input;
    char buf[4096];
    while (true) {
        const std::size_t n = std::fread(buf, 1, sizeof buf, stdin);
        if (n > 0) input.append(buf, buf + n);
        if (n < sizeof buf) break;
    }
    if (std::ferror(stdin)) return std::string(1024 * 1024 + 1, '\0');
    return input;
}

void write_all(FILE* fp, const std::string& s) {
    if (!s.empty()) std::fwrite(s.data(), 1, s.size(), fp);
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    if ((args.size() == 1 || args.size() == 2) && args[0] == "mcp-call") {
        const std::string project = args.size() == 2 ? args[1] : "";
        std::string out, err;
        const int code = roadmap_mcp(read_stdin(), out, err, project);
        write_all(stdout, out);
        write_all(stderr, err);
        return code;
    }
    std::string out, err;
    const int code = roadmap_run("", args, out, err);
    write_all(stdout, out);
    write_all(stderr, err);
    return code;
}
