// A window for tests/server/merge_functional.py: it links to a real nexus-server (the CONNECT line `nexus-server new`
// printed, on its first line of standard input) and then takes one command a line, answering each with one line:
//
//   state                  the sessions the server's latest state holds, as one JSON line: each one's id, AI, names,
//                          activity, and its transcript's tail (kind, text, compaction mark)
//   send <id> <text>       a prompt to session <id> (the rest of the line, with \n for a newline), as the window sends one
//   create <ai>            a new session of <ai>, as Command-N makes one
//   archive <id>           Command-W's archive of session <id>
//   load <id>              Command-L's load of archived session <id>
//   wait                   the server has acknowledged every action sent
//   quit                   end
//
// Each answers "ok" (state: its JSON), or "error <why>". The link is served between commands and while one waits.

#include "link/bootstrap.h"
#include "link/mosh_link.h"
#include "sync/client.h"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus;

std::string json(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            out += buf;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

const char* kindName(EntryKind k) {
    switch (k) {
        case EntryKind::Person: return "person";
        case EntryKind::AI: return "ai";
        case EntryKind::Notice: return "notice";
        case EntryKind::Tool: return "tool";
        case EntryKind::Bus: return "bus";
    }
    return "other";
}

std::string stateJson(const sync::Sessions& state) {
    std::string out = "{\"sessions\":[";
    bool first = true;
    for (const auto& s : state.sessions()) {
        if (!first) out += ",";
        first = false;
        out += "{\"id\":" + std::to_string(s->id) + ",\"ai\":" + json(s->info.aiName) + ",\"name\":" + json(s->info.name) +
               ",\"harness_name\":" + json(s->info.harnessName) + ",\"activity\":" +
               std::to_string(static_cast<int>(s->activity)) + ",\"queue\":" + std::to_string(s->queue.size()) +
               ",\"entries\":[";
        bool firstEntry = true;
        for (const auto& e : s->entries) {
            if (!firstEntry) out += ",";
            firstEntry = false;
            out += "{\"k\":" + json(kindName(e->kind)) + ",\"t\":" + json(e->text) + ",\"c\":" +
                   (e->compaction ? "true" : "false") + "}";
        }
        out += "]}";
    }
    return out + "]}";
}

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'n') {
            out += '\n';
            ++i;
        } else {
            out += s[i];
        }
    }
    return out;
}

} // namespace

int main() {
    try {
        std::string line;
        link::Connect connect;
        if (!std::getline(std::cin, line) || !link::parseConnect(line, &connect))
            throw std::runtime_error("missing server CONNECT line");
        link::freezeClock();
        link::ClientSession client(connect.key, "127.0.0.1", connect.port, 1, connect.format);
        const auto serve = [&](int ms) {
            link::freezeClock();
            std::string why;
            if (!client.tick(&why)) throw std::runtime_error(why);
            std::vector<pollfd> fds;
            for (int fd : client.fds()) fds.push_back({fd, POLLIN, 0});
            fds.push_back({STDIN_FILENO, POLLIN, 0});
            const int ready = ::poll(fds.data(), fds.size(), std::clamp(std::min(client.waitMs(), ms), 0, 100));
            if (ready < 0 && errno != EINTR) throw std::runtime_error("poll failed");
            link::freezeClock();
            for (std::size_t i = 0; i + 1 < fds.size(); ++i)
                if ((fds[i].revents & POLLIN) && !client.receive(&why)) throw std::runtime_error(why);
            return (fds.back().revents & (POLLIN | POLLHUP)) != 0;
        };
        // Wait for the first state before taking commands.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!client.stateNum()) {
            if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("no state from the server");
            (void)serve(50);
        }
        std::cout << "ready" << std::endl;
        std::string buffer;
        for (;;) {
            if (!serve(50)) continue;
            char chunk[4096];
            const ssize_t got = ::read(STDIN_FILENO, chunk, sizeof chunk);
            if (got <= 0) return 0;
            buffer.append(chunk, static_cast<std::size_t>(got));
            std::size_t nl;
            while ((nl = buffer.find('\n')) != std::string::npos) {
                const std::string command = buffer.substr(0, nl);
                buffer.erase(0, nl + 1);
                const auto space = command.find(' ');
                const std::string verb = command.substr(0, space);
                const std::string rest = space == std::string::npos ? std::string() : command.substr(space + 1);
                if (verb == "quit") return 0;
                if (verb == "state") {
                    // A fresh look: what arrived meanwhile is read first.
                    for (int i = 0; i < 4; ++i) (void)serve(10);
                    std::cout << stateJson(client.state()) << std::endl;
                    continue;
                }
                if (verb == "wait") {
                    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                    while (!client.allAcknowledged() && std::chrono::steady_clock::now() < until) (void)serve(20);
                    std::cout << (client.allAcknowledged() ? "ok" : "error not acknowledged") << std::endl;
                    continue;
                }
                sync::Action a;
                if (verb == "send") {
                    const auto sp = rest.find(' ');
                    a.kind = sync::ActionKind::Send;
                    a.session = std::stoull(rest.substr(0, sp));
                    a.text = unescape(rest.substr(sp + 1));
                } else if (verb == "create") {
                    a.kind = sync::ActionKind::Create;
                    a.aiName = rest;
                } else if (verb == "load") {
                    a.kind = sync::ActionKind::Load;
                    a.session = std::stoull(rest);
                } else if (verb == "archive") {
                    a.kind = sync::ActionKind::Close;
                    a.session = std::stoull(rest);
                    a.text = std::string(sync::kArchiveClose);
                } else {
                    std::cout << "error unknown command " << verb << std::endl;
                    continue;
                }
                (void)client.add(std::move(a));
                std::cout << "ok" << std::endl;
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "merge_probe: " << e.what() << '\n';
        std::cout << "error " << e.what() << std::endl;
        return 1;
    }
}
