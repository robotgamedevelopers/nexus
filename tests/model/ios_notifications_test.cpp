// Drive the same permission queue as the system centre, without asking for permission or sending notices.
// With the SIMPLEWALK arguments, emit the decisions and actual deliveries for IosNotificationsTrace.tla.
#include "ios_notifications.h"

#include <cstdio>
#include <fstream>
#include <random>
#include <string_view>
#include <vector>

using Queue = nexus::IosNotifications;
using Check = Queue::Check;

int main(int argc, char** argv) {
    Queue queue;
    if (argc == 1) {
        if (queue.post(1, {"old", false, false}) != Check::request ||
            queue.post(2, {"other", false, true}) != Check::pending ||
            queue.post(1, {"new", true, false}) != Check::pending) return 1;
        std::vector<std::string> shown;
        const auto deliver = [&](std::uint64_t session, const Queue::Notice& n) {
            shown.push_back(std::to_string(session) + n.title + (n.sound ? "+" : "-") + (n.whenActive ? "+" : "-"));
        };
        queue.complete(true, deliver);
        if (shown != std::vector<std::string>{"1new+-", "2other-+"}) return 1;
        if (queue.post(1, {}) != Check::settings) return 1;
        queue.withdraw(1);
        if (queue.post(2, {}) != Check::pending) return 1;
        queue.complete(false, deliver);
        if (queue.post(1, {}) != Check::settings) return 1;
        queue.withdraw(1);
        queue.complete(true, deliver);
        if (shown.size() != 2) return 1;
        std::puts("iOS notices: permission, replacement, withdrawal and per-notice preferences passed");
        return 0;
    }

    if (argc < 4 || argc > 5) return 2;
    const bool faulty = argc == 5 && std::string_view(argv[4]) == "--faulty-denied";
    if (argc == 5 && !faulty) return 2;
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    out << "---- MODULE IosNotificationsTraceData ----\nTrace == <<\n"
           "[op |-> \"init\", s |-> 0, check |-> \"none\", delivered |-> {}]";
    bool checking = false;
    for (int i = 0; i < steps; ++i) {
        // Start with an explicit refusal, then vary the mix and order.
        const unsigned pick = i == 0 ? 0 : i == 1 ? 3 : rng() % (checking ? 5 : 3);
        const unsigned session = 1 + rng() % 2;
        const char* op;
        const char* check = "none";
        std::string delivered;
        if (pick < 2) {
            op = "post";
            const auto action = queue.post(session, {});
            check = action == Check::request ? "request" : action == Check::settings ? "settings" : "pending";
            checking = true;
        } else if (pick == 2) {
            op = "withdraw";
            queue.withdraw(session);
        } else {
            const bool granted = pick == 4;
            op = granted ? "grant" : "deny";
            queue.complete(granted || faulty, [&](std::uint64_t id, const Queue::Notice&) {
                if (!delivered.empty()) delivered += ", ";
                delivered += std::to_string(id);
            });
            checking = false;
        }
        out << ",\n[op |-> \"" << op << "\", s |-> " << session << ", check |-> \"" << check
            << "\", delivered |-> {" << delivered << "}]";
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
