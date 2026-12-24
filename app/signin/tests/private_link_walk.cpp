// Trace walk: the real PrivateWindow and PrivateServer (private_link.h), sealed frames and all, over a transport that
// lets one frame through at a time, driven by a seeded walk. After each step the code's own state is written as a
// record of PrivateLinkTraceData.tla, which TLC checks against models/PrivateLink.tla (models/PrivateLinkTrace.tla).
//
//   private_link_walk <seed> <steps> <out.tla> [--faulty-resend]
//
// The walk plays the person (an action, a secret's or a sign-in's), each end's reading of the next frame, a change of
// what the window is shown, a server that starts anew under the same link, and the link ending.
//
//   --faulty-resend  the window sends a sign-in's action again after a new exchange (inject_resend_fault)

#include "one_frame_transport.h"
#include "private_link.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::signin;
using nexus::app::signin::test::OneFrameLink;

std::uint64_t rng = 0;
std::size_t pick(std::size_t n) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return static_cast<std::size_t>((rng * 2685821657736338717ULL) % n);
}

const char* name_of(PrivateFrame t) {
    switch (t) {
        case PrivateFrame::Hello: return "hello";
        case PrivateFrame::Open: return "open";
        case PrivateFrame::Key: return "key";
        case PrivateFrame::Keyed: return "keyed";
        case PrivateFrame::Action: return "action";
        case PrivateFrame::State: return "state";
        case PrivateFrame::Answer: return "answer";
    }
    return "?";
}

std::string types(const OneFrameLink::Way& way) {
    std::string out = "<<";
    for (const auto& f : way.sent) out += (out.size() > 2 ? ", \"" : "\"") + std::string(name_of(OneFrameLink::type_of(f))) + "\"";
    return out + ">>";
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    bool faulty = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-resend") == 0) faulty = true;
        else args.emplace_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: private_link_walk <seed> <steps> <out.tla> [--faulty-resend]\n");
        return 2;
    }
    rng = std::strtoull(args[0].c_str(), nullptr, 10) * 0x9E3779B97F4A7C15ULL + 1;
    const std::size_t steps = std::strtoul(args[1].c_str(), nullptr, 10);
    const std::size_t max_actions = steps / 6 + 1;
    const std::size_t max_cuts = steps / 12 + 1;

    OneFrameLink link;
    std::map<std::uint64_t, int> taken;     // by the action's own number, which it carries as its request
    std::map<std::uint64_t, std::string> said;
    std::unique_ptr<PrivateServer> server;
    const auto start_server = [&] {
        PrivateServer::Hooks hooks;
        hooks.state = [](const std::string& window) {
            PrivateState s;
            s.self = window;
            return s;
        };
        hooks.act = [&](const std::string&, const PrivateAction& a) {
            ++taken[a.request];
            return std::string();
        };
        server.reset();
        server = std::make_unique<PrivateServer>(link.server, std::move(hooks));
    };
    PrivateWindow window(link.window);
    if (faulty) window.inject_resend_fault();
    start_server();

    std::vector<std::string> records;
    std::size_t made = 0, cuts = 0, resent = 0;
    const auto record = [&](const std::string& op, const std::string& more) {
        for (std::uint64_t n = 1; n <= made; ++n) {
            if (const auto a = window.take_answer(n)) said[n] = a->empty() ? "taken" : *a == kLinkLost ? "lost" : "?";
        }
        std::string r = "[op |-> \"" + op + "\"" + more + ", up |-> " + types(link.up) + ", down |-> " + types(link.down) +
                        ", live |-> " + (window.linked() ? "TRUE" : "FALSE") + ", linked |-> " +
                        (server->linked() ? "TRUE" : "FALSE") + ", pending |-> " + std::to_string(window.unanswered());
        std::string s = ", said |-> <<", t = ", taken |-> <<";
        for (std::uint64_t n = 1; n <= max_actions; ++n) {
            const auto it = said.find(n);
            s += (n > 1 ? ", \"" : "\"") + (it == said.end() ? std::string("none") : it->second) + "\"";
            t += (n > 1 ? ", " : "") + std::to_string(taken.count(n) != 0 ? taken[n] : 0);
        }
        records.push_back(r + s + ">>" + t + ">>]");
    };
    record("init", "");
    std::map<std::string, int> counts;
    while (records.size() < steps + 1) {
        const std::size_t c = pick(100);
        std::string op, more;
        if (c < 15) {
            if (made == max_actions) {
                if (link.up.sent.empty() && link.down.sent.empty()) break;
                continue;
            }
            op = "act";
            const bool flow = pick(2) == 0;
            PrivateAction a;
            a.kind = flow ? PrivateActionKind::SignInOpened : PrivateActionKind::SecretAnswer;
            a.request = ++made;
            if (!flow) a.secret = SecretValue("a made-up value");
            if (window.send(std::move(a)) != made) return 1;
            more = std::string(", k |-> \"") + (flow ? "flow" : "secret") + "\"";
        } else if (c < 50) {
            if (!OneFrameLink::let_one(link.down)) continue;
            op = "window";
            window.tick();
        } else if (c < 85) {
            if (!OneFrameLink::let_one(link.up)) continue;
            op = "server";
            server->tick();
        } else if (c < 90) {
            if (!server->linked() || link.down.sent.size() >= 2) continue;
            server->changed();
            record("changed", "");
            op = "state";
            server->tick();
        } else if (c < 95) {
            if (cuts == max_cuts) continue;
            ++cuts;
            op = "restart";
            start_server();
        } else {
            if (cuts == max_cuts) continue;
            ++cuts;
            op = "lost";
            resent += window.unanswered();
            server.reset();
            link.cut();
            start_server();
            window.lost();
        }
        record(op, more);
        ++counts[op];
    }

    std::ofstream out(args[2]);
    out << "---- MODULE PrivateLinkTraceData ----\n"
        << "\\* Written by app/signin/tests/private_link_walk: seed " << args[0] << ", " << steps << " steps"
        << (faulty ? ", faulty resend" : "") << ".\n"
        << "TraceMaxActions == " << max_actions << "\nTraceMaxCuts == " << max_cuts << "\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "  " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) return 1;
    std::string coverage;
    for (const auto& [n, k] : counts) coverage += " " + n + "=" + std::to_string(k);
    std::printf("private_link_walk: records %zu;%s; frames refused: %llu\n", records.size(), coverage.c_str(),
                static_cast<unsigned long long>(server->refused_frames()));
    if (faulty && resent == 0) {
        std::fprintf(stderr, "private_link_walk: the faulty walk never cut an action; try another seed\n");
        return 1;
    }
    return 0;
}
