// Drive SwapCheck with a fake worker. Report actual outstanding tasks after each request, cancellation,
// completion and shutdown. models/SwapReadTrace.tla checks these against the single-reader scheduler.
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <memory>
#include <random>
#include <string>
#include <utility>

#include "server/swap.h"

using nexus::server::SwapCheck;

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    std::mt19937 rng(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    if (steps < 1) return 2;
    std::ofstream out(argv[3]);
    std::deque<std::packaged_task<std::string()>> jobs;
    std::string result;
    auto check = std::make_unique<SwapCheck>([&](SwapCheck::ReadBack read) {
        jobs.emplace_back(std::move(read));
        return jobs.back().get_future();
    });
    const auto record = [&](const std::string& op) {
        const char* state = "stopped";
        if (check) {
            switch (check->state()) {
                case SwapCheck::State::None: state = "none"; break;
                case SwapCheck::State::Running: state = "running"; break;
                case SwapCheck::State::Whole: state = "whole"; break;
                case SwapCheck::State::Damaged: state = "damaged"; break;
            }
        }
        out << ",\n[op |-> \"" << op << "\", state |-> \"" << state << "\", readers |-> " << jobs.size() << "]";
    };
    out << "---- MODULE SwapReadTraceData ----\nTrace == <<\n"
           "[op |-> \"init\", state |-> \"none\", readers |-> 0]";
    for (int i = 0; i < steps; ++i) {
        const auto action = rng() % 5;
        if (action < 2 || jobs.empty() || i == steps - 1) {
            check->start(std::to_string(i), [&, damaged = (rng() % 2) != 0] {
                result = damaged ? "damaged" : "whole";
                return damaged ? "bad build" : "";
            });
            record("ask");
        } else if (action == 2) {
            check->clear();
            record("clear");
        } else {
            jobs.front()();
            jobs.pop_front();
            check->look();
            record(result);
        }
    }
    check.reset();
    record("stop");
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
