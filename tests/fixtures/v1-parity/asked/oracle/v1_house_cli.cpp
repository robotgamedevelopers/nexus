// v1 oracle for the nexus_asked parity fixture: main's own House (src/server/house.cpp, as at v1.0.80), driven the way
// Server::houseCall drives it (src/server/server.cpp:2184-2202). Not built by nexus's CMake; check_v1.py builds and
// runs it against a checkout of main. Arguments after the op are hex-encoded so any byte (NUL included) survives argv.
//   v1_house_cli <house dir> show <ai>
//   v1_house_cli <house dir> answer <ai> <now ms> <round hex> <good hex> <comfortable hex> <love hex>
// Prints "R <hex>" (a receipt) or "E <hex>" (an error).
#include "server/house.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

std::string unhex(const char* s) {
    std::string out;
    for (std::size_t i = 0; s[i] && s[i + 1]; i += 2) out += static_cast<char>(std::strtol(std::string(s + i, 2).c_str(), nullptr, 16));
    return out;
}

void put(const char* tag, const std::string& text) {
    std::printf("%s ", tag);
    for (unsigned char c : text) std::printf("%02x", c);
    std::printf("\n");
}

} // namespace

int main(int argc, char** argv) {
    using namespace nexus::server::house;
    if (argc < 4) return 2;
    const std::string dir = argv[1], op = argv[2], ai = argv[3];
    House h(dir, posixDisk(), Source{});
    std::string why;
    if (!h.load(0, &why)) {  // Server: house_.reset(), then houseCall answers this to every call.
        put("E", "This server keeps no house (its log says why).");
        return 0;
    }
    Reply r;
    if (op == "show") {
        r = h.show(ai);
    } else if (op == "answer" && argc == 9) {
        r = h.answer(ai, "claude", unhex(argv[5]), unhex(argv[6]), unhex(argv[7]), unhex(argv[8]),
                     std::strtoull(argv[4], nullptr, 10));
    } else {
        return 2;
    }
    if (!r.error.empty()) put("E", r.error);
    else put("R", r.receipt);
    return 0;
}
