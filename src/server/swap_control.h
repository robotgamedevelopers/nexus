// The swap branch of Server::control, without the socket. The loop owns these fields and writes the reply.
// The read-back worker receives only copies of the directory and hash, never references to the request or server.
#pragma once

#include <cstdio>
#include <cstdint>
#include <string>

#include "server/drain.h"
#include "server/swap.h"

namespace nexus::server {

struct SwapControl {
    std::string& target;
    std::string& binary;
    SwapCheck& check;
    std::uint64_t& deadline;
    Drain& drain;

    std::string request(const std::string& dir, const std::string& running, const std::string& hash,
                        std::uint32_t version, std::uint64_t (*nowMs)()) const {
        std::string path, why;
        // Answer from the manifest. Only the worker reads the files back (SwapPoint.tla ControlAnswered).
        if (!swapTargetAsked(dir, running, hash, &path, &why, version)) {
            const std::string before = target;
            check.clear();
            if (askSwap(&target, &binary, hash, std::string())) {
                std::fprintf(stderr, "nexus-server: the swap to build %s asked before is given up\n", before.c_str());
            }
            drain.request(nowMs());
            std::fprintf(stderr, "nexus-server: swap refused: %s; draining instead\n", why.c_str());
            return "ERROR " + why + "; draining instead\n";
        }
        askSwap(&target, &binary, hash, path);
        check.start(hash, [dir, hash] { return swapReadBack(dir, hash); });
        deadline = nowMs() + drain.limit();
        // The swap replaces a drain asked before. A swap given up at its deadline drains again.
        if (drain.draining()) {
            std::fprintf(stderr, "nexus-server: the drain asked before is set aside for the swap\n");
            drain.setAside();
        }
        std::fprintf(stderr, "nexus-server: swap to build %s asked: at the next swap point this server execs it in "
            "place, and every driver and service goes on\n", hash.c_str());
        return "OK\n";
    }
};

}  // namespace nexus::server
