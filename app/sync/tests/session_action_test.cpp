// The person's acts on a session (session_action.h): what the handler lets in, their place among the prompts, and what a
// crash leaves. Memory stores and channels only.
#include "sync.h"
#include "session_action.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::sync;
namespace store_ns = nexus::app::store;

int g_checks = 0;

#define CHECK(expr)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(expr)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr);    \
            std::exit(1);                                                              \
        }                                                                              \
    } while (0)

struct Rig {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    MemoryChannelPair link;
    std::unique_ptr<ServerSync> server;
    std::unique_ptr<WindowSync> window;

    Rig() {
        CHECK(store_ns::Store::open(fs, "actions", store_ns::OpenOptions{}, store).is_ok());
        // This window may act in session 1 alone.
        const PromptSessionValidator may = [](const SyncCommand&, const SubmitPromptRequest& req, store_ns::Transaction&) {
            return req.session_id == "1" ? Status::ok() : Status::make(Code::Refused, "not this window's");
        };
        server = std::make_unique<ServerSync>(*store, link.server_side());
        server->set_command_handler(
            make_submit_prompt_command_handler(may, {}, make_session_action_command_handler(may)));
        CHECK(server->start().is_ok());
        window = std::make_unique<WindowSync>(link.window_side());
        pump();
        CHECK(window->ready());
    }
    void pump() {
        for (int i = 0; i < 8; ++i) {
            CHECK(server->tick().is_ok());
            CHECK(window->tick().is_ok());
        }
    }
    CommandResult ask(const char* command, const store_ns::Bytes& payload) {
        std::uint64_t seq = 0;
        CHECK(window->send_command(command, payload, &seq).is_ok());
        pump();
        const auto result = window->take_command_result(seq);
        CHECK(result.has_value());
        return *result;
    }
    CommandResult act(const char* command, const std::string& sid, const std::string& text = {}) {
        return ask(command, encode_session_action_payload({sid, text}));
    }
    // Every row, in the order it is carried out: "<action or prompt>:<text>".
    std::vector<std::string> drain() {
        std::vector<std::string> done;
        CHECK(drain_prompt_outbox(*store, [&](const PromptOutboxRecord& row) {
                  done.push_back((row.action.empty() ? "prompt" : row.action) + ":" + row.prompt);
                  return PromptDispatchOutcome{true, 0, {}, {}};
              }).is_ok());
        return done;
    }
};

void test_what_is_let_in() {
    Rig r;
    CHECK(r.act(kCmdSessionStop, "1").accepted);
    CHECK(!r.act(kCmdSessionStop, "2").accepted);                   // not this window's session
    CHECK(!r.act(kCmdSessionStop, "01").accepted);
    CHECK(!r.act(kCmdSessionStop, "1", "all").accepted);            // carries no text
    CHECK(!r.act(kCmdSessionTakeQueue, "1", "x").accepted);
    CHECK(r.act(kCmdSessionSetModel, "1", "").accepted);            // the harness's default
    CHECK(!r.act(kCmdSessionSetModel, "1", std::string(kMaxPromptBytes + 1, 'm')).accepted);
    CHECK(r.act(kCmdSessionSetAccount, "1", "work").accepted);
    CHECK(!r.act(kCmdSessionClose, "1", "archive").accepted);
    CHECK(!r.act(kCmdSessionLoad, "1", "2").accepted);
    CHECK(!r.act(kCmdSessionLoad, "2").accepted);
    CHECK(r.act(kCmdSessionClose, "1").accepted);
    CHECK(!r.act("session.no_such_act", "1").accepted);
    auto payload = encode_session_action_payload({"1", ""});
    payload.push_back(0);
    CHECK(!r.ask(kCmdSessionStop, payload).accepted);
    payload = encode_session_action_payload({"1", ""});
    payload.resize(payload.size() - 1);
    CHECK(!r.ask(kCmdSessionStop, payload).accepted);
    CHECK(r.drain() == (std::vector<std::string>{"session.stop:", "session.set_model:", "session.set_account:work",
                                                 "session.close:"}));
}

// A stop is done after the prompt sent before it and before the one sent after, though all three came in one tick.
void test_in_the_order_sent() {
    Rig r;
    CHECK(r.window->send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "a"})).is_ok());
    CHECK(r.window->send_command(kCmdSessionStop, encode_session_action_payload({"1", ""})).is_ok());
    CHECK(r.window->send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "b"})).is_ok());
    r.pump();
    CHECK(r.drain() == (std::vector<std::string>{"prompt:a", "session.stop:", "prompt:b"}));
}

// A crash while an act was carried out: it is done again, first, and told to no one as an unconfirmed prompt.
void test_a_crash_repeats_the_act() {
    Rig r;
    CHECK(r.act(kCmdSessionStop, "1").accepted);
    CHECK(r.ask(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({"1", "after"})).accepted);
    std::optional<PromptOutboxRecord> claimed;
    CHECK(claim_next_queued_prompt(*r.store, claimed).is_ok());
    CHECK(claimed && claimed->action == kCmdSessionStop);
    std::size_t uncertain = 9;
    CHECK(recover_prompt_outbox(*r.store, [](const PromptOutboxRecord&) { return store_ns::Status::failed("told"); },
                                &uncertain).is_ok());
    CHECK(uncertain == 0);
    CHECK(r.drain() == (std::vector<std::string>{"session.stop:", "prompt:after"}));
}

void test_the_row() {
    PromptOutboxRecord row;
    row.enqueue_seq = 3;
    row.request_id = "r";
    row.client_id = "w";
    row.cmd_seq = 1;
    row.session_id = "1";
    row.action = kCmdSessionTakeQueue;
    PromptOutboxRecord read;
    CHECK(decode_prompt_outbox_record(encode_prompt_outbox_record(row), read));
    CHECK(read.action == kCmdSessionTakeQueue && read.prompt.empty());
    row.action.clear();
    CHECK(!decode_prompt_outbox_record(encode_prompt_outbox_record(row), read));    // a prompt is never empty
    row.prompt = "p";
    const auto bytes = encode_prompt_outbox_record(row);
    CHECK(bytes.front() == kPromptOutboxFormatVersion);     // a prompt's row is as it was
    CHECK(decode_prompt_outbox_record(bytes, read) && read.action.empty() && read.prompt == "p");
}

}  // namespace

int main() {
    test_what_is_let_in();
    test_in_the_order_sent();
    test_a_crash_repeats_the_act();
    test_the_row();
    std::printf("app_sync_session_action: %d checks passed\n", g_checks);
    return 0;
}
