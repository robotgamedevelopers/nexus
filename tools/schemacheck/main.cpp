// schemacheck FILE...  Exit 0 when every schema is accepted, 1 on a problem, 2 on usage or a dump that does not read.
#include "check.h"

#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    std::string out;
    std::string err;
    const int rc = nexus::schemacheck::run(args, out, err);
    if (!out.empty() && std::fwrite(out.data(), 1, out.size(), stdout) != out.size()) return 1;
    if (!err.empty() && std::fwrite(err.data(), 1, err.size(), stderr) != err.size()) return 1;
    return rc;
}
