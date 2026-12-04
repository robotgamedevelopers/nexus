// The swap record (docs/builds.md, "The swap"; models/handover/Handover.tla SrvSwap): what a nexus-server hands the
// build it execs in place of itself, so the new image adopts every driver and service as they were. The image
// before writes it to an unlinked file and passes its descriptor (`serve --swap <fd>`); the new image reads it before
// anything else, and refuses it whole, saying why, on anything malformed: then it execs the binary it came from back
// with the same record (`--swap-back`), which adopts it all again and drains.
//
// Versioned text: the first line is `nexus-swap <version>`; then one `<key> <value>` per line, in a fixed order, each value
// escaped (a backslash, a newline, any other control byte and DEL as \\, \n and \xHH; everything else as it is), so a
// prompt, a reply not yet whole and the bytes not yet written to a driver go through byte for byte. The last line is
// `end`, and nothing follows it.
//
// Pure: no descriptors are opened, read or checked here (that is the server's, server.cpp), and no clock.

#pragma once

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "driver/protocol.h"
#include "server/service_manifest.h"
#include "server/swap_format.h"
#include "server/supervisor.h"
#include "sync/hub.h"

namespace nexus::server {

// kSwapRecordVersion and the format a build states it in: server/swap_format.h.

// One driver process: its pipes (our ends), what is not yet written to it, and the line of its output read so far.
struct SwapProcess {
    pid_t pid = -1;
    int in = -1;                    // its standard input, our end (-1 once closed)
    int out = -1;                   // its standard output, our end (-1 once closed)
    bool nativeBus = false;
    std::string pending;            // bytes not yet written to it
    bool closeInput = false;        // close its input once `pending` is written
    driver::LineReader::State reader;
    std::optional<std::uint64_t> brokenSince;
    std::string broken;
    bool brokenTold = false;
    // One bus listener per AI (server/bus_listener_seat.h): it was started holding its AI's listener, and its hello
    // said it holds one. Written only when set; a record from before them reads both false.
    bool busListener = false;
    bool busListens = false;
    bool operator==(const SwapProcess&) const = default;
};

// One session's supervisor, and its driver process if one runs.
struct SwapSession {
    sync::SessionId id = 0;
    Supervisor::Snapshot sup;
    std::optional<SwapProcess> process;
    bool operator==(const SwapSession&) const = default;
};

// One managed service's slot (server/service_process.h): its helper and lifetime socket, and its schedule.
struct SwapService {
    std::string name;
    std::optional<ManagedService> desired;
    pid_t helper = -1;
    int control = -1;               // the lifetime socket, our end (-1: none)
    std::uint64_t next = 0;
    std::uint64_t started = 0;
    std::uint64_t dueWall = 0;
    std::uint64_t claim = 0;
    unsigned failures = 0;
    bool running = false;
    bool stopping = false;
    bool operator==(const SwapService&) const = default;
};

struct SwapRecord {
    std::string from;               // the build swapped from (its hash; empty for a server run from no placed build)
    // Its program (the one program's resolved path, or an older build's nexus-server), which a refusing image execs back
    // (--swap-back); swapArgv (server/swap.h) puts the server word before the verb unless the name is nexus-server, so
    // the exec back is the server and never the window (docs/builds.md, "Staging a build of the one program").
    std::string binary;
    int storeLock = -1;             // the store's lock: the open descriptor of the store's directory, flock held
    int dir = -1;                   // the server's directory, held (Server::dirFd_)
    std::vector<SwapSession> sessions;
    std::vector<SwapService> services;
    bool operator==(const SwapRecord&) const = default;

    // Every descriptor the record names, each once: what the image before clears close-on-exec on.
    std::vector<int> descriptors() const;
};

// Use the original wire format when every input is ordinary text. A marked goal needs v2.
std::uint32_t swapRecordVersion(const std::vector<SwapSession>& sessions);
std::string encodeSwapRecord(const SwapRecord& record);

// False, with why (naming the line), for an unsupported version, a key out of place, an unreadable value, a
// descriptor or session named twice, or anything after `end`. Leaves `out` unchanged on failure.
bool decodeSwapRecord(std::string_view text, SwapRecord* out, std::string* why);

// The binary a record names to go back to, read whatever the record's version: a new image that refuses a record, even
// one of a version it does not read, execs that binary back with it (--swap-back). Every version of the record keeps
// `nexus-swap <version>`, `from <hash>` and `binary <path>` as its first three lines. Empty when these do not read.
// `from`, when given, is set to the build the record says it came from.
std::string swapRecordBinary(std::string_view text, std::string* from = nullptr);

} // namespace nexus::server
