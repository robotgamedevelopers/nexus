#include "config.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

std::string read_stdin_all() {
    std::string out;
    char buf[4096];
    while (true) {
        const size_t n = std::fread(buf, 1, sizeof(buf), stdin);
        if (n > 0) out.append(buf, buf + n);
        if (n < sizeof(buf)) break;
    }
    return out;
}

void write_all(FILE* fp, const std::string& s) {
    if (!s.empty()) std::fwrite(s.data(), 1, s.size(), fp);
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    const std::string stdin_body = read_stdin_all();
    std::string stdout_out, stderr_out;
    const int rc = nexus::config::config_main(args, stdin_body, stdout_out, stderr_out);
    write_all(stdout, stdout_out);
    write_all(stderr, stderr_out);
    return rc;
}
