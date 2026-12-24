// An int over 32 bits stays an exact int through the sprint host's JSON store and bus: store_cas_tx and bus_send
// keep the value as JSON, and store_get and bus_messages give it back through alloc_json, which made every int over
// 32 bits a float (a stored millisecond time came back as 1800000006000.0).
#include "host_bridge.h"

#include <cstdio>
#include <string>

int main() {
    using nexus::sprint::SprintHostBridge;
    using nexus::sprint::SprintLimits;
    const std::string xs = "[1800000006000,-1800000006000,9223372036854775807,9223372036854775808,"
                           "18446744073709551615,9007199254740993]";
    const std::string kinds = R"(["int","int","int","int","int","int"])";
    const std::string script = "xs = " + xs + "\n"
                               "store_cas_tx({}, {\"probe/int64\": xs})\n"
                               "bus_send(\"probe\", \"int64\", xs)\n"
                               "got_store = store_get(\"probe/int64\")[\"value\"]\n"
                               "got_bus = bus_messages()[-1][\"body\"]\n"
                               "[got_store, [type(x) for x in got_store], got_bus, [type(x) for x in got_bus]]\n";
    std::string res;
    std::string err;
    if (!SprintHostBridge::eval_adhoc(script, res, err, SprintLimits{100000, 1024u * 1024u, 20})) {
        std::fprintf(stderr, "sprint int64 probe failed to run: %s\n", err.c_str());
        return 1;
    }
    const std::string want = "[" + xs + "," + kinds + "," + xs + "," + kinds + "]";
    if (res != want) {
        std::fprintf(stderr, "ints over 32 bits must round-trip exactly as ints\n  want %s\n  got  %s\n", want.c_str(),
                     res.c_str());
        return 1;
    }
    std::printf("[PASS] game_sprint_int64_exact: store_get and bus_messages keep ints over 32 bits exact\n");
    return 0;
}
