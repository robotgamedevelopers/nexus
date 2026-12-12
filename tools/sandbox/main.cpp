#include "sandbox.hpp"

#include <cstdio>
#include <string>
#include <vector>

extern char** environ;

namespace {

void write_stream(FILE* fp, const std::string& s) {
    if (!s.empty()) {
        std::fwrite(s.data(), 1, s.size(), fp);
        std::fflush(fp);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    args.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    std::vector<std::string> env;
    if (environ != nullptr) {
        for (char** p = environ; *p != nullptr; ++p) {
            env.emplace_back(*p);
        }
    }
    return sandbox::sandbox_run(
        args,
        [](const std::string& s) { write_stream(stdout, s); },
        [](const std::string& s) { write_stream(stderr, s); },
        env);
}
