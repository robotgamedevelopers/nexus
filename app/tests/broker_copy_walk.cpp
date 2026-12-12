// Exercise the real broker copy with a deterministic interruption at each publication boundary.
#include "app/broker/confined_io.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace {
unsigned stop_at;
unsigned seen;
const std::string payload(40000, 'N');
std::string read_file(const fs::path& name) {
    std::ifstream f(name, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
}

namespace nexus::app::broker {
bool copy_interrupted(unsigned step) {
    seen = step;
    return stop_at == step;
}
}

int main(int argc, char** argv) {
    using nexus::app::broker::confined_commit_copy_from;
    const fs::path root = fs::absolute("broker-copy-fixture");
    if (!fs::create_directory(root)) return 1;
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { fs::remove_all(dir); }
    } cleanup{root};
    const auto source = root / "stage";
    fs::create_directory(root / "nested");
    const auto dest = root / "nested" / "file";
    if (!(std::ofstream(source, std::ios::binary) << payload)) return 1;
    std::string why;
#ifndef _WIN32
    // A reader already holding the previous file must retain its complete snapshot.
    std::ofstream(dest) << "old";
    std::ifstream reader(dest);
    if (!confined_commit_copy_from(source.string(), root.string(), "nested/file", why) ||
        std::string(std::istreambuf_iterator<char>(reader), std::istreambuf_iterator<char>()) != "old") {
        std::cerr << "previous snapshot modified in place: " << why << '\n';
        return 1;
    }
#endif
    std::vector<std::string> records;
    for (bool existing : {false, true}) {
        for (unsigned step = 1; step <= 5; ++step) {
            fs::remove(dest);
            if (existing) std::ofstream(dest) << "old";
            stop_at = step;
            seen = 0;
            if (confined_commit_copy_from(source.string(), root.string(), "nested/file", why) || seen != step) {
                std::cerr << "missed interruption " << step << ": " << why << '\n';
                return 1;
            }
            const bool published = fs::exists(dest) && read_file(dest) == payload;
            const bool original = existing ? read_file(dest) == "old" : !fs::exists(dest);
            if (step < 4 ? !original : !published) return 1;
            stop_at = 0;
            if (!confined_commit_copy_from(source.string(), root.string(), "nested/file", why) ||
                read_file(dest) != payload) return 1;
            const bool faulty = argc == 5 && std::string(argv[4]) == "--faulty-truncate" && step == 2;
            records.push_back("[step |-> " + std::to_string(step) + ", visible |-> " +
                              (faulty ? "2" : published ? "1" : "0") + "]");
        }
    }
    if (argc >= 4) {
        std::ofstream out(argv[3]);
        out << "---- MODULE BrokerCopyData ----\nTrace == <<\n";
        for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n" : "") << records[i];
        out << "\n>>\n====\n";
        if (!out.flush()) return 1;
    }
    std::cout << "records " << records.size() << '\n';
    return 0;
}
