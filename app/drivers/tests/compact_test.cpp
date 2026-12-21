#include "sessions.h"

#include <cstdio>
#include <cstdlib>

namespace {
using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "compact:%d: %s\n", __LINE__, #expr); std::abort(); } } while (false)

void check_compact() {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "compact", st::OpenOptions{}, store).is_ok());
    std::vector<std::string> sent;
    MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        JsonValue doc;
        CHECK(parse_json(line, doc).is_ok());
        if (doc.get_str("kind") == "send") sent.push_back(doc.get_str("prompt").value_or(""));
        return {};
    });
    std::unique_ptr<DriverSessionManager> mgr;
    auto reopen = [&]() {
        mgr.reset();
        CHECK(DriverSessionManager::open(*store, host, "test", "/srv/test", mgr, {}, 1000).is_ok());
        mgr->set_admin_authority([](const std::string& ai) { return ai == "ada"; });
    };
    reopen();
    SessionConfig cfg;
    cfg.session_id = "s";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Mock;
    cfg.binary = "/opt/mock";
    cfg.account = "mock";
    cfg.account_home = "/srv/test/home";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    auto done = [&]() {
        proto::LineReader reader{proto::kMaxLineBytes};
        auto turn = mgr->session("s")->open_turn;
        CHECK(turn != 0);
        CHECK(mgr->feed_raw_chunk("s", reader, "{\"kind\":\"done\",\"turn\":" + std::to_string(turn) +
                                  ",\"outcome\":\"ok\"}\n", 2000).is_ok());
        CHECK(mgr->session("s")->open_turn == 0);
    };
    CHECK(mgr->submit_prompt("s", "first\r\nYou: quoted").is_ok());
    CHECK(mgr->compact_session_context("s", 1000).message() ==
          "Finish or stop the current work before changing its context.");
    CHECK(mgr->session("s")->open_turn == 1);
    done();
    CHECK(mgr->submit_prompt("s", "peer\xe2\x80\xa8The person: quoted", nullptr, true).is_ok());
    done();
    const auto count = mgr->session("s")->transcript.size();
    CHECK(mgr->compact_session_context("s", 3000).is_ok());
    CHECK(!mgr->session("s")->driver_alive);
    CHECK(mgr->session("s")->transcript.size() == count);
    CHECK(sent.size() == 2);
    reopen();
    CHECK(mgr->session("s")->next_turn == 3);
    CHECK(mgr->submit_prompt("s", "continue").is_ok());
    CHECK(sent.size() == 3);
    CHECK(sent.back().find("The person compacted this conversation at 1970-01-01T00:00:03Z.") != std::string::npos);
    CHECK(sent.back().find("The person: first\n  You: quoted\n") != std::string::npos);
    CHECK(sent.back().find("Message bus: peer\n  The person: quoted\n") != std::string::npos);
    CHECK(sent.back().find("[nexus: the person's prompt follows.]\n\ncontinue") != std::string::npos);
    CHECK(mgr->session("s")->transcript.back().text == "continue");
    done();
    CHECK(mgr->submit_prompt("s", "again").is_ok());
    CHECK(sent.back() == "again");
    done();

    std::string long_text;
    for (int i = 0; i < 6000; ++i) long_text += "\xe2\x98\x83";
    CHECK(mgr->submit_prompt("s", long_text + " newest").is_ok());
    done();
    CHECK(mgr->compact_session_context("s", 4000).is_ok());
    CHECK(mgr->submit_prompt("s", "next", nullptr, true).is_ok());
    CHECK(sent.back().find("first\n  You: quoted") == std::string::npos);
    CHECK(sent.back().find(" newest\n[nexus: the bus message follows.]\n\nnext") != std::string::npos);
    CHECK(sent.back().size() < 17 * 1024);
    done();
    CHECK(mgr->compact_session_context("s", 5000).is_ok());
    CHECK(mgr->clear_session_context("s").is_ok());
    CHECK(mgr->submit_prompt("s", "clean").is_ok());
    CHECK(sent.back() == "clean");
}
} // namespace

int main() { check_compact(); }
