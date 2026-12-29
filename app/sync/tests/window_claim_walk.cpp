// Trace walk for WindowClaim (app/sync/models/WindowClaimTrace.tla): one window's client_id and epoch on up to three
// links, each a real ServerSync and WindowSync, over one real store and the real WindowClaims. A step attaches a link,
// lets one go, or says the window's next command there; a link just attached says them again from the first, as a window
// that came back does. Each record is what can be seen after a step: the links there are, the one that speaks, what each
// has said, and how often the handler ran each command.
//
//   app_sync_window_claim_walk SEED STEPS OUT.tla [--faulty-both]
//
// --faulty-both grants every claim and ends nobody. The trace check must refuse it.
#include "sync.h"
#include "window_claims.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>

namespace sn = nexus::app::sync;
namespace st = nexus::app::store;

namespace {

constexpr int kLinks = 3, kCmds = 6;

struct Link {
    sn::MemoryChannelPair pair;
    std::unique_ptr<sn::ServerSync> server;
    std::unique_ptr<sn::WindowSync> window;
    int said = 0;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937 rng(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    const bool both = argc > 4 && std::strcmp(argv[4], "--faulty-both") == 0;

    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(fs, "claim-walk", st::OpenOptions{}, store).is_ok()) return 1;
    std::map<std::uint64_t, std::unique_ptr<Link>> links;
    std::map<std::uint64_t, int> said;      // kept for a link that has gone, until it is attached again
    std::map<std::uint64_t, int> ran;
    std::uint64_t holder = 0;
    const auto end = [&](std::uint64_t name) {
        if (const auto it = links.find(name); it != links.end()) {
            it->second->server->stop();
            links.erase(it);
        }
        if (holder == name) holder = 0;
    };
    sn::WindowClaims claims([&](std::uint64_t name) { end(name); });

    std::string trace;
    int records = 0;
    const auto record = [&] {
        std::string live, told, runs;
        for (const auto& [name, link] : links) live += (live.empty() ? "" : ", ") + std::to_string(name);
        for (int l = 1; l <= kLinks; ++l) told += (l == 1 ? "" : ", ") + std::to_string(said[static_cast<std::uint64_t>(l)]);
        for (int c = 1; c <= kCmds; ++c) runs += (c == 1 ? "" : ", ") + std::to_string(ran[static_cast<std::uint64_t>(c)]);
        trace += std::string(records == 0 ? "" : ",\n") + "[live |-> {" + live + "}, holder |-> " + std::to_string(holder) +
                 ", said |-> <<" + told + ">>, ran |-> <<" + runs + ">>]";
        ++records;
    };
    record();
    while (records <= steps) {
        const std::uint64_t l = 1 + rng() % kLinks;
        const auto it = links.find(l);
        if (it == links.end()) {
            auto link = std::make_unique<Link>();
            sn::ServerOptions options;
            options.claim = [&, l](const std::string& id) {
                if (!both && !claims.claim(l, id)) return false;
                if (!both || holder == 0) holder = l;
                return true;
            };
            link->server = std::make_unique<sn::ServerSync>(*store, link->pair.server_side(), std::move(options));
            link->server->set_command_handler([&](const sn::SyncCommand& cmd, st::Transaction&, sn::CommandResult&) {
                ++ran[cmd.cmd_seq];
                return st::Status::ok();
            });
            if (!link->server->start().is_ok()) return 1;
            sn::WindowOptions window;
            window.client_id = "window-one";
            window.client_epoch = 77;
            link->window = std::make_unique<sn::WindowSync>(link->pair.window_side(), window);
            said[l] = 0;
            links.emplace(l, std::move(link));
        } else if (rng() % 6 == 0) {
            claims.forget(l);
            end(l);
        } else if (it->second->said < kCmds) {
            Link& link = *it->second;
            if (!link.window->send_command("walk", st::ByteSpan{}).is_ok()) return 1;
            said[l] = ++link.said;
            for (int i = 0; i < 6; ++i) {
                (void)link.window->tick();
                (void)link.server->tick();
            }
        } else {
            continue;   // it has said all it has to
        }
        record();
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE WindowClaimTraceData ----\nEXTENDS Naturals\nTraceLinks == 1 .. " << kLinks << "\nTraceCmds == " << kCmds
        << "\nTrace == <<\n" << trace << "\n>>\n====\n";
    std::printf("window_claim_walk: records %d\n", records);
    return out ? 0 : 1;
}
