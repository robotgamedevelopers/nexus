// Trace walk for PairLink (app/engine/models/PairLinkTrace.tla): the real PairServerEnd and PairWindowEnd, with two
// queues standing in for core's relay and a clock of the walk's own. Each step is one of the model's; each record is the
// two ends as the code has them (whether the window's open was heard is asked of due(), long after any rest).
//
//   app_engine_pair_link_walk SEED STEPS OUT.tla [--faulty-keeps]
//
// --faulty-keeps has the server go on taking what the window sends after it ended the link. The check must refuse it.
#include "app/engine/pair_link.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <random>
#include <string>

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937 rng(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    const bool keeps = argc > 4 && std::strcmp(argv[4], "--faulty-keeps") == 0;

    nexus::app::engine::PairServerEnd server;
    nexus::app::engine::PairWindowEnd window;
    std::deque<std::string> to_server, to_window;
    std::int64_t now = 1000;
    int server_gen = 1, window_gen = 1, ends = 0;
    bool mixed = false;
    server.started(now);

    std::string trace;
    int records = 0;
    const auto flag = [](bool b) { return std::string(b ? "TRUE" : "FALSE"); };
    const auto queue = [](const std::deque<std::string>& q) {
        std::string out = "<<";
        for (std::size_t i = 0; i < q.size(); ++i) out += (i ? ", " : "") + q[i];
        return out + ">>";
    };
    const auto record = [&] {
        const bool asked = server.due(now + 1'000'000);
        trace += std::string(records++ ? ",\n" : "") + "<<" + flag(server.up()) + ", " + flag(asked) + ", " +
                 std::to_string(server_gen) + ", " + flag(window.up()) + ", " + std::to_string(window_gen) + ", " +
                 queue(to_server) + ", " + queue(to_window) + ", " + std::to_string(ends) + ", " + flag(mixed) + ">>";
    };
    record();
    const std::string close = "1000", open = "1001";    // PairLink.tla Close and Open
    while (records <= steps) {
        now += static_cast<std::int64_t>(rng() % 3000);
        switch (rng() % 10) {
            case 9:
                if (rng() % 3 != 0 || !window.end()) continue;
                ++ends;
                to_server.push_back(open);
                break;
            case 0:
                if (!server.up() || to_window.size() > 6) continue;
                to_window.push_back(std::to_string(server_gen));
                break;
            case 1:
                if (!window.up() || to_server.size() > 6) continue;
                to_server.push_back(std::to_string(window_gen));
                break;
            case 2:
                if (!server.end(now)) continue;
                ++ends;
                to_window.push_back(close);
                break;
            case 3:
                if (!window.end()) continue;
                ++ends;
                to_server.push_back(close);
                to_server.push_back(open);
                break;
            case 4:
            case 5: {
                if (to_server.empty()) continue;
                const std::string said = to_server.front();
                to_server.pop_front();
                if (said == close) {
                    if (server.end(now)) to_window.push_back(close);
                } else if (said == open) {
                    if (server.open_heard(now)) to_window.push_back(close);
                } else if (server.up() || keeps) {
                    mixed = mixed || said != std::to_string(server_gen) || !server.up();
                }
                break;
            }
            case 6:
            case 7: {
                if (to_window.empty()) continue;
                const std::string said = to_window.front();
                to_window.pop_front();
                if (said == close) {
                    if (window.close_heard()) to_server.push_back(open);
                } else if (said == open) {
                    if (window.open_heard()) ++window_gen;
                } else if (window.up()) {
                    mixed = mixed || said != std::to_string(window_gen);
                }
                break;
            }
            default:
                if (!server.due(now)) continue;
                server.started(now);
                ++server_gen;
                to_window.push_back(open);
                break;
        }
        record();
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE PairLinkTraceData ----\nTrace == <<\n" << trace << "\n>>\n====\n";
    std::printf("pair_link_walk: records %d\n", records);
    return out ? 0 : 1;
}
