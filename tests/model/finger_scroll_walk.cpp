// finger_scroll_walk SEED STEPS OUT.tla [--faulty-slot|--faulty-catch]
// Drive the phone list on the same 1/64 s grid as FingerScroll.tla. Event
// time starts again per contact. Frame time advances even during a catch.
#include "finger_scroll.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string_view>

namespace nexus {

struct FingerScrollWalk {
    FingerScroll list;
    std::ofstream out;
    std::mt19937 rng;
    std::string_view fault;
    int remaining;
    int tick = 0;
    double now = 0;
    bool wrapped = false, caught = false;

    void emit(const char* op, int y = 0, bool tap = false) {
        if (remaining-- <= 0) return;
        const auto used = std::min(list.samples_, list.times_.size());
        const auto write = [&](const auto& values, double scale) {
            out << "<<";
            for (std::size_t j = 0; j < used; ++j) out << (j ? "," : "") << std::lround(values[j] * scale);
            out << ">>";
        };
        const int zone = list.offset() < 0 ? -1 : list.offset() > list.max() ? 1 : 0;
        out << "[op |-> \"" << op << "\", tick |-> " << tick << ", pixel |-> " << y
            << ", phase |-> \"" << fingerPhaseName(list.phase()) << "\", zone |-> " << zone
            << ", tap |-> " << (tap ? "TRUE" : "FALSE") << ", caught |-> " << (list.caught_ ? "TRUE" : "FALSE")
            << ", n |-> " << list.samples_ << ", velocity |-> " << std::lround(list.speedAt(tick/64.0) * 60/64)
            << ", times |-> ";
        write(list.times_, 64);
        out << ", ys |-> ";
        write(list.ys_, 1);
        out << "]" << (remaining ? ",\n" : "\n");
    }

    void down() {
        tick = 0;
        list.down(0, 0, now);
        emit("down");
    }

    void move(int y, int dt = 1) {
        tick += dt;
        now += dt/64.0;
        list.move(y, tick/64.0);
        if (list.samples_ > list.times_.size()) {
            if (!wrapped && fault == "--faulty-slot") {
                // At first wrap, overwrite the successor instead of the oldest slot.
                std::swap(list.times_[0], list.times_[1]);
                std::swap(list.ys_[0], list.ys_[1]);
            }
            wrapped = true;
        }
        emit("move", y);
    }

    void lift(int wait = 0) {
        tick += wait;
        now += wait/64.0;
        emit("up", 0, list.up(tick/64.0, now));
    }

    void catchMotion() {
        down();
        caught = caught || list.caught_;
        if (fault == "--faulty-catch") list.caught_ = false;
        lift();
    }

    // Fixed opening cases force both trace defects even on a short walk.
    void contact(unsigned pass) {
        if (pass) {
            list = FingerScroll{};
            tick = 0;
            emit("reset");
        }
        list.setRange(64, 256);
        down();
        switch (pass % 8) {
            case 0:
                move(-10);
                for (int i = 1; i <= 18; ++i) move(-10 - 2*i);
                lift();
                catchMotion();
                break;
            case 1:
                move(-10);
                move(-74);
                lift();
                list.frame(now += 1.0/64);
                emit("hit");
                catchMotion();
                break;
            case 2:
                move(-10);
                move(-42);
                lift();
                list.setRange(0, 256);
                emit("shrink");
                list.setRange(512, 256);
                emit("grow");
                break;
            case 3:
                move(9);
                lift();
                break;
            case 4:
                move(10);
                move(80);
                list.cancel(now);
                emit("cancel");
                break;
            default: {
                const int count = 4 + int(rng() % 16);
                for (int k = 0; k < count; ++k) {
                    const int y = int(rng() % 193) - 128;
                    move(y, int(rng() % 9)); // simultaneous moves, pauses and window boundaries
                }
                lift(pass % 8 == 7 ? 7 : 0);
                break;
            }
        }
        if (list.moving()) {
            list.frame(now += 10);
            emit("settle");
        }
    }

    int run() {
        if (!out || remaining < 32) return 2;
        out << "---- MODULE FingerScrollTraceData ----\nEXTENDS Integers\nCapacity == " << list.times_.size() << "\nTrace == <<\n";
        for (unsigned i = 0; remaining > 0; ++i) contact(i);
        out << ">>\n====\n";
        out.close();
        return out && wrapped && caught ? 0 : 1;
    }
};

} // namespace nexus

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) return 2;
    const std::string_view fault = argc == 5 ? argv[4] : "";
    if (!fault.empty() && fault != "--faulty-slot" && fault != "--faulty-catch") return 2;
    nexus::FingerScrollWalk walk{{}, std::ofstream(argv[3]), std::mt19937(std::strtoul(argv[1], nullptr, 10)),
                                 fault, std::atoi(argv[2])};
    return walk.run();
}
