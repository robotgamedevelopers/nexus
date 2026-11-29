#include "login_preparation.h"
#include <fstream>
#include <string>
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::ofstream out(argv[2]);
    const std::string fault = argv[1];
    const auto bit = [](bool v){ return v ? "TRUE" : "FALSE"; };
    out << "---- MODULE LoginPreparationTraceData ----\nTrace == <<\n";
    for (int i = -1; i < 8; ++i) {
        const bool needs = i < 0 || (i & 1), ack = i >= 0 && (i & 2), owns = i >= 0 && (i & 4);
        const auto state = nexus::slotEnrollment(needs && !(fault == "receipt" && i == 7),
            ack || (fault == "ack" && i == 1), owns);
        const auto name = state == nexus::SlotEnrollment::Pending ? "pending" :
            state == nexus::SlotEnrollment::Verified ? "verified" : "failed";
        if (i >= 0) out << ",\n";
        out << "[phase |-> \"" << name << "\", input |-> [needsLogin |-> " << bit(needs)
            << ", acknowledged |-> " << bit(ack) << ", ownsOffer |-> " << bit(owns) << "]]";
    }
    out << "\n>>\n====\n";
    return out ? 0 : 2;
}
