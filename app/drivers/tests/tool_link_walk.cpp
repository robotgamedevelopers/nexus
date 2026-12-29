// A seeded walk of the real ToolLink (tool_link.h) for models/MuseToolLinkTrace.tla. The walk is Muse: it forfeits its tool
// server and answers the requests the code writes. Usage: walk <seed> <steps> <out.tla> [--faulty-deaf]: a forfeit never
// reaches the code.
#include "tool_link.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace nexus::app::drivers;

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::uint64_t rng = std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL + 1;
    const std::size_t want = std::strtoull(argv[2], nullptr, 10);
    const bool deaf = argc > 4 && std::string(argv[4]) == "--faulty-deaf";
    if (argc > 4 && !deaf) return 2;
    const auto roll = [&rng](std::uint64_t n) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return rng % n;
    };
    ToolLink link;
    bool up = true;
    std::string note = "none";
    std::deque<std::string> hq;
    std::deque<std::uint64_t> dq;
    std::vector<std::string> trace;
    std::size_t forfeits = 0, reads = 0, replaced = 0, told = 0;
    std::size_t idle = 0;
    while (trace.size() < want) {
        // Never told, Muse has nothing more to do: the last state again, up to the length asked for.
        if (deaf && !trace.empty() && ++idle > 10'000) {
            trace.push_back(trace.back());
            continue;
        }
        std::string op, outcome;
        switch (roll(6)) {
            case 0:
                if (!up || hq.size() >= 3) continue;
                op = "forfeit";
                up = false;
                ++forfeits;
                hq.push_back(R"({"jsonrpc":"2.0","method":"mcpServer/forfeited","params":{"sessionId":"root","server":"nexus","reason":"operationTimeout"}})");
                break;
            case 1:
            case 2: {
                if (dq.empty() || hq.size() >= 3) continue;
                op = "take";
                const std::string id = R"({"jsonrpc":"2.0","id":"nexus-reconnect-)" + std::to_string(dq.front()) + "\",";
                dq.pop_front();
                outcome = up ? "up" : roll(3) == 0 ? "restart" : "refuse";
                if (outcome == "refuse") hq.push_back(id + R"("error":{"code":-32000,"message":"server failed to start"}})");
                else hq.push_back(id + R"("result":{"reconnected":)" + (up ? "false" : "true") + "}}");
                if (outcome == "restart") up = true;
                break;
            }
            case 3:
            case 4: {
                if (hq.empty() || dq.size() >= 3) continue;
                op = "read";
                ++reads;
                JsonValue doc;
                if (!parse_json(hq.front(), doc).is_ok()) return 1;
                hq.pop_front();
                if (deaf && doc.get("method") != nullptr) break;
                std::vector<std::string> replies, log;
                if (!link.on_line(doc, "root", 0, replies, log)) return 1;
                for (const auto& r : replies) {
                    JsonValue asked;
                    if (!parse_json(r, asked).is_ok() || asked.get_str("method") != "mcpServer/reconnect" ||
                        asked.get("params")->get_str("sessionId") != "root" || asked.get("params")->get_str("server") != "nexus")
                        return 1;
                    dq.push_back(std::strtoull(asked.get_str("id")->substr(ToolLink::kIdPrefix.size()).c_str(), nullptr, 10));
                }
                if (link.note() && !link.note()->given) note = "reconnected";
                break;
            }
            default:
                if (link.down()) {
                    op = "turn";
                    link = ToolLink();
                    up = true;
                    hq.clear();
                    dq.clear();
                    note = "new-host";
                    ++replaced;
                } else if (up && note != "none") {
                    op = "tells";
                    if (note == "reconnected" && (!link.note() || std::exchange(link.note()->given, true))) return 1;
                    note = "none";
                    ++told;
                } else {
                    continue;
                }
        }
        idle = 0;
        std::string asked;
        for (const auto n : dq) asked += (asked.empty() ? "" : ", ") + std::to_string(n);
        const char* state = link.state() == ToolLink::State::Up ? "up" : link.down() ? "down" : "reconnecting";
        trace.push_back("[op |-> \"" + op + "\", outcome |-> \"" + outcome + "\", conn |-> \"" + (up ? "up" : "closed") +
                        "\", link |-> \"" + state + "\", tries |-> " + std::to_string(link.tries()) + ", asked |-> " +
                        std::to_string(link.asked()) + ", note |-> \"" + note + "\", dq |-> <<" + asked + ">>, hq |-> " +
                        std::to_string(hq.size()) + "]");
    }
    if (!deaf && (reads == 0 || replaced == 0 || told == 0)) {
        std::fprintf(stderr, "the walk replaced no host or told the AI nothing: another seed\n");
        return 1;
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE MuseToolLinkTraceData ----\n\\* Written by app/drivers/tests/tool_link_walk.cpp.\nEXTENDS Naturals, Sequences\n"
        << "TraceMaxSteps == " << forfeits << "\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "    " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("records %zu\n", trace.size());
    return out.good() ? 0 : 1;
}
