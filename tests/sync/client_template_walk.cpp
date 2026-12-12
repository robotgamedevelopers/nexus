// A cross product of two fields (a scalar, and one nested path), receipts
// and publication histories. The executable also runs as a pure unit test.
#include "client_template_plan.h"

#include <cstdio>
#include <cstring>
#include <fstream>

namespace {
using namespace nexus;
const std::string keys[] = {"sounds", "phone.voice"};

int unit() {
    const ClientSettings mine{{keys[0], "false"}, {keys[1], "true"}, {"ui_style.local", "1"}};
    auto changed = mine;
    changed[keys[1]] = "false";
    server::ClientTemplate t{"", 3, {{keys[0], "true"}, {keys[1], "false"}}, {{keys[0], 1}, {keys[1], 3}}};
    if (withTemplate(mine, t, 1) != changed) return 1;
    if (withTemplate(mine, t, 3) != mine || withTemplate(mine, t, 4) != mine) return 1;
    t.leaves.clear();
    if (withTemplate(mine, t, 0) != mine) return 1;
    changed.erase(keys[1]);
    if (withTemplate(mine, t, 2) != changed) return 1;

    // An ordinary local document can exceed the wire limit. A small unrelated update
    // must still merge without copying that local override into a publication.
    const std::string large(server::kMaxTemplateBytes + 1, 'x');
    const auto local = R"({"version":1,"settings":{"command_help":{"extra":")" + large + R"("}}})";
    ClientSettings parsed;
    std::string why;
    if (server::templateLeaves(local, parsed, why)) return 1;
    if (!server::localConfigLeaves(local, parsed, why)) return 1;
    const server::ClientTemplate small{"", 1, {{"phone.voice", "true"}}, {{"phone.voice", 1}}};
    const auto result = server::templateConfig(withTemplate(parsed, small, 0));
    if (!server::localConfigLeaves(result, parsed, why) || parsed.size() != 2 ||
        parsed.at("command_help.extra") != "\"" + large + "\"" || parsed.at("phone.voice") != "true") return 1;
    if (server::localConfigLeaves(std::string(2 * 1024 * 1024 + 1, ' ') + local, parsed, why)) return 1;
    return 0;
}

int value(const ClientSettings& s, int k) {
    const auto it = s.find(keys[k]);
    return it == s.end() ? 0 : std::stoi(it->second);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) return unit();
    if (argc < 4 || argc > 5) return 2;
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-overwrite") == 0;
    if (argc == 5 && !faulty) return 2;
    std::ofstream out(argv[3]);
    out << "---- MODULE ClientTemplateTraceData ----\nEXTENDS Naturals\nTrace == <<\n";
    const int count = std::stoi(argv[2]);
    const int seed = std::stoi(argv[1]);
    for (int i = 0; i < count; ++i) {
        const int row = i + seed;
        const auto seen = static_cast<std::uint64_t>(row % 4);
        server::ClientTemplate t{};
        t.revision = 3;
        t.revisions = {{keys[0], 1}, {keys[1], 3}};
        for (int k = 0; k < 2; ++k) {
            const int v = (row / (k ? 12 : 4)) % 3;
            if (v) t.leaves[keys[k]] = std::to_string(v);
        }
        const ClientSettings before{{keys[0], "3"}, {keys[1], "3"}};
        const auto result = faulty ? t.leaves : withTemplate(before, t, seen);
        if (i) out << ",\n";
        out << "[before |-> <<3,3>>, seen |-> " << seen << ", vals |-> <<"
            << value(t.leaves, 0) << "," << value(t.leaves, 1)
            << ">>, changed |-> <<1,3>>, result |-> <<"
            << value(result, 0) << "," << value(result, 1) << ">>]";
    }
    out << "\n>>\n====\n";
    out.close();
    return out && count > 0 ? 0 : 2;
}
