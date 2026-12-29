// Whether nexus v2 can read the settings it renews Claude's sign-ins by out of an installed Claude program: v2's own reader
// on the file named. Reads that one file; sends nothing and prints none of it. Exit 0: it can. 1: why not. 2: usage.
//   app_drivers_claude_settings_check ~/.local/bin/claude
#include "claude_renewal.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

namespace {
int times(const std::string& in, const std::string& what) {
    int n = 0;
    for (std::size_t at = in.find(what); at != std::string::npos; at = in.find(what, at + 1)) ++n;
    return n;
}
}  // namespace

int main(int argc, char** argv) {
    namespace renewal = nexus::app::drivers::claude_renewal;
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <the Claude program>\n", argv[0]);
        return 2;
    }
    if (const auto got = renewal::read_claude_oauth_settings_at(argv[1])) {
        std::printf("can be read%s\n", got->token_url == renewal::kKnownTokenUrl && got->client_id == renewal::kKnownClientId
                                           ? ", and they are the ones known"
                                           : ", and they are NOT the ones known");
        return 0;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::printf("cannot be read: the file does not open\n");
        return 1;
    }
    const std::string file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // As claude_renewal.cpp looks: one production object in source text, or none and each known value once.
    std::printf("cannot be read: %zu bytes; in it, times each: production object %d, TOKEN_URL key %d, CLIENT_ID key %d, "
                "known address %d, known client id %d\n",
                file.size(), times(file, "{BASE_API_URL:\"https://api.anthropic.com\""), times(file, "TOKEN_URL:\""),
                times(file, "CLIENT_ID:\""), times(file, std::string(renewal::kKnownTokenUrl)),
                times(file, std::string(renewal::kKnownClientId)));
    return 1;
}
