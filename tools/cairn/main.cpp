#include "cli.hpp"

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool needs_stdin(const std::vector<std::string>& args) {
    if (args.empty()) return false;
    if (args[0] == "mcp-call") return true;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "-" || args[i] == "--file=-" || args[i] == "-file=-") return true;
    }
    return false;
}

std::string read_stdin() {
    std::string input;
    char buf[4096];
    while (true) {
        const std::size_t n = std::fread(buf, 1, sizeof(buf), stdin);
        if (n > 0) input.append(buf, buf + n);
        if (n < sizeof(buf)) break;
    }
    if (std::ferror(stdin)) return std::string((1U << 20) + 1, '\0');
    return input;
}

void write_all(FILE* fp, const std::string& s) {
    if (!s.empty()) std::fwrite(s.data(), 1, s.size(), fp);
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(argc > 1 ? argc - 1 : 0));
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    std::string stdin_data = needs_stdin(args) ? read_stdin() : "";
    std::ostringstream out, err;
    const int code = cairn::cairn_run(args, stdin_data, out, err);
    write_all(stdout, out.str());
    write_all(stderr, err.str());
    return code;
}
