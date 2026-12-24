#include "sessions.h"

#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

// v1.0.80 tests/server/drivers_functional.cpp:2833-2843. With no person waiting
// to send another prompt, a server restart must itself continue the cut turn.
int main() {
    using namespace nexus::app::drivers;
    namespace st = nexus::app::store;
    st::MemFs mem;
    const std::string prompt = "Draft a picnic list";
    const std::string id = "42";
    {
        std::unique_ptr<st::Store> store;
        CHECK(st::Store::open(mem, "midturn", st::OpenOptions{}, store).is_ok());
        MockProcessHost host([](std::string_view) { return std::vector<std::string>{}; });
        std::unique_ptr<DriverSessionManager> manager;
        CHECK(DriverSessionManager::open(*store, host, "g", "/srv", manager).is_ok());
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = "fixture";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock";
        CHECK(manager->create_or_update_session(cfg).is_ok());
        CHECK(manager->submit_prompt(id, prompt).is_ok());
        CHECK(manager->session(id)->open_turn == 1 && manager->session(id)->queue.empty());
        store->abandon_lock_for_test();
    }

    mem.clean_reboot();
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "midturn", st::OpenOptions{}, store).is_ok());
    std::vector<proto::Send> sends;
    MockProcessHost host([&](std::string_view line) {
        proto::ServerMessage message;
        if (proto::decode_server_message(line, message).is_ok()) {
            if (const auto* send = std::get_if<proto::Send>(&message)) sends.push_back(*send);
        }
        return std::vector<std::string>{};
    });
    std::unique_ptr<DriverSessionManager> manager;
    CHECK(DriverSessionManager::open(*store, host, "g", "/srv", manager).is_ok());
    CHECK(manager->session(id) != nullptr);
    for (unsigned now = 0; now <= 10000; now += 100) {
        CHECK(manager->poll_session(id, 0, now).is_ok());
    }
    std::fprintf(stderr, "automatic sends after restart: %zu\n", sends.size());
    CHECK(sends.size() == 1);
    CHECK(sends.front().turn == 2);
    CHECK(sends.front().prompt.find("The session was interrupted. Please continue") != std::string::npos);
    CHECK(sends.front().prompt.find(prompt) == std::string::npos);
    const auto& transcript = manager->session(id)->transcript;
    CHECK(transcript.size() == 1);
    CHECK(transcript.front().kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt);
    CHECK(transcript.front().text == prompt);
    return 0;
}
