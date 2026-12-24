// A Muse turn's reply text, as v1.0.80 shows it (drivers/rpc/nexus_rpc/backends.py muse_turn, 2962-2965):
//
//     if method == "item/completed":
//         item = params["item"]
//         if item.get("turnId") == tid and item.get("kind") == "agentMessage":
//             turn.block(item["text"])
//
// tid is the id the turn/start answer gave (muse_prompt, 3021: tid = result["turnId"]), and muse_turn reads only
// frames of its own session (2935). Turn.block (driver.py:1569-1571) is one text block: the text, then its end; an
// empty text writes nothing. item/delta is never reply text in v1 (it only ends a retry sequence, 2954-2958).
// v1's own test: test_driver.py test_roundtrip (372) expects the reply "Reply ✅" for muse, from the fake harness's
// item/completed agentMessage (fake_harness.py:595-599).
//
// The frames below have the shape of the recorded Muse 1.4.25 wire (drivers/rpc/fixtures/muse-1.4.25-steer-wait.json:
// the turn/start answer comes first, then turn/started, the userMessage item, then the agentMessage item's
// item/started, item/delta and item/completed, then turn/completed); every id and text is made up. No time, no
// sockets, no process: the adapter is fed lines, with the time an argument.
#include "adapters.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace nexus::app::drivers;

namespace {

int failures = 0;

void check(bool ok, const char* scenario, const char* what) {
    if (ok) return;
    std::printf("MUSE-REPLY FAIL %s: %s\n", scenario, what);
    ++failures;
}

struct Rig {
    HarnessAdapter adapter{Harness::Muse};
    std::vector<proto::DriverMessage> events;
    std::uint64_t now = 1000;

    bool feed(const std::string& line, std::uint64_t turn) {
        return adapter.feed_vendor_line(line, turn, events, now++).is_ok();
    }
    // The session/start answer. Both spellings of the id, so the rig binds it whichever one the adapter reads.
    bool open(const std::string& sid) {
        return feed(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":")" + sid + R"(","sessionId":")" + sid +
                    R"(","modelId":"muse-spark-1.3","status":"idle"}}})", 0);
    }
    // A nexus turn: the turn/start request is id req; its answer names turn tid.
    bool start(std::uint64_t req, const std::string& tid, std::uint64_t turn) {
        adapter.begin_turn_context(req, "fixture prompt", false, false, now);
        return feed(R"({"jsonrpc":"2.0","id":)" + std::to_string(req) + R"(,"result":{"status":"accepted",)"
                    R"("disposition":"started","startedNewTurn":true,"turnId":")" + tid + R"("}})", turn);
    }
};

std::string item_completed(const std::string& sid, const std::string& tid, const std::string& kind,
                           const std::string& text, const std::string& item_id = "msg-1") {
    std::string line = R"({"jsonrpc":"2.0","method":"item/completed","params":{)";
    if (!sid.empty()) line += R"("sessionId":")" + sid + R"(",)";
    line += R"("item":{"itemId":")" + item_id + R"(","kind":")" + kind +
            R"(","messagePhase":"finalAnswer","revision":2,"status":"completed","text":")" + text + R"(")";
    if (!tid.empty()) line += R"(,"turnId":")" + tid + R"(")";
    return line + "}}}";
}

std::string turn_started(const std::string& sid, const std::string& tid) {
    return R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":")" + sid + R"(","turnId":")" + tid +
           R"("}})";
}

std::string turn_completed(const std::string& sid, const std::string& tid) {
    return R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":")" + sid + R"(","turnId":")" + tid +
           R"(","terminal":"completed"}})";
}

// The text a batch of events shows, as "<turn>:<text>|" for each Text and "<turn>:end|" for each TextEnd.
std::string shown(const std::vector<proto::DriverMessage>& events) {
    std::string out;
    for (const auto& e : events) {
        if (const auto* t = std::get_if<proto::Text>(&e)) out += std::to_string(t->turn) + ":" + t->delta + "|";
        if (const auto* t = std::get_if<proto::TextEnd>(&e)) out += std::to_string(t->turn) + ":end|";
    }
    return out;
}

// The completed agentMessage of the turn is its reply, one block on the nexus turn; nothing else of the turn is.
void current_turn_reply() {
    const char* s = "current-turn-reply";
    Rig r;
    check(r.open("ses-a"), s, "session answer");
    check(r.start(2, "turn-a", 42), s, "turn/start answer");
    check(r.feed(turn_started("ses-a", "turn-a"), 42) && shown(r.events).empty(), s, "turn/started shows nothing");
    check(r.feed(item_completed("ses-a", "turn-a", "userMessage", "fixture prompt", "user-1"), 42) &&
          shown(r.events).empty(), s, "the prompt's own userMessage is not reply text");
    check(r.feed(R"({"jsonrpc":"2.0","method":"item/started","params":{"sessionId":"ses-a","item":{"itemId":"msg-1",)"
                 R"("kind":"agentMessage","messagePhase":"finalAnswer","revision":1,"status":"inProgress","text":"",)"
                 R"("turnId":"turn-a"}}})", 42) && shown(r.events).empty(), s, "item/started shows nothing");
    check(r.feed(R"({"jsonrpc":"2.0","method":"item/delta","params":{"sessionId":"ses-a","itemId":"msg-1",)"
                 R"("field":"text","delta":"reply-"}})", 42) && shown(r.events).empty(),
          s, "item/delta is not reply text (v1 streams none)");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "reply-one ✅"), 42), s, "feed completed");
    check(shown(r.events) == "42:reply-one ✅|42:end|", s, "the completed agentMessage is one block on turn 42");
    check(r.feed(item_completed("ses-a", "turn-a", "subagentResult", "SUBAGENT-RESULT", "result-1"), 42) &&
          shown(r.events).empty(), s, "a sub-agent's result item is not reply text");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "", "msg-2"), 42) && shown(r.events).empty(),
          s, "an empty agentMessage writes nothing, as Turn.block of an empty text");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "reply-two", "msg-3"), 42) &&
          shown(r.events) == "42:reply-two|42:end|", s, "a second agentMessage of the turn is its own block");
    check(r.feed(turn_completed("ses-a", "turn-a"), 42), s, "turn/completed");
    check(shown(r.events).empty() && r.events.size() == 1 && std::holds_alternative<proto::Done>(r.events.front()),
          s, "the turn ends with Done alone, no second end of a block already ended");
}

// History is never the reply: an agentMessage of any other turn, of no turn, of another session, of a turn already
// ended, or seen before the turn/start answer named this turn's id, shows nothing. The turn's own one still shows.
void other_turns_never_shown() {
    const char* s = "other-turns-never-shown";
    Rig r;
    check(r.open("ses-a"), s, "session answer");
    check(r.start(2, "turn-a", 42), s, "first turn/start answer");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "first-reply"), 42) &&
          shown(r.events) == "42:first-reply|42:end|", s, "the first turn's reply shows");
    check(r.feed(turn_completed("ses-a", "turn-a"), 42), s, "first turn/completed");

    // Between turns: nothing is a reply.
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "late-first"), 0) && shown(r.events).empty(),
          s, "the ended turn's agentMessage with no nexus turn open");

    // The next nexus turn, before its turn/start answer: a replay (an old turn's turn/started and items) shows nothing.
    r.adapter.begin_turn_context(3, "next prompt", false, false, r.now);
    check(r.feed(turn_started("ses-a", "turn-old"), 43) && shown(r.events).empty(), s, "replayed turn/started");
    check(r.feed(item_completed("ses-a", "turn-old", "agentMessage", "replayed-old"), 43) && shown(r.events).empty(),
          s, "a replayed agentMessage before the turn/start answer, even after a replayed turn/started");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "replayed-first"), 43) && shown(r.events).empty(),
          s, "the previous turn's agentMessage before the answer");
    check(r.feed(R"({"jsonrpc":"2.0","id":3,"result":{"status":"accepted","turnId":"turn-b"}})", 43),
          s, "second turn/start answer");

    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "replayed-first"), 43) && shown(r.events).empty(),
          s, "the previous turn's agentMessage during the next turn");
    check(r.feed(item_completed("ses-a", "turn-old", "agentMessage", "replayed-old"), 43) && shown(r.events).empty(),
          s, "an older turn's agentMessage during the next turn");
    check(r.feed(item_completed("ses-a", "", "agentMessage", "no-turn"), 43) && shown(r.events).empty(),
          s, "an agentMessage that names no turn");
    check(r.feed(item_completed("ses-other", "turn-b", "agentMessage", "other-session"), 43) &&
          shown(r.events).empty(), s, "another session's agentMessage, even with this turn's id");
    check(r.feed(item_completed("", "turn-b", "agentMessage", "no-session"), 43) && shown(r.events).empty(),
          s, "an agentMessage frame that names no session (v1 reads only its own session's frames)");
    check(r.feed(item_completed("ses-a", "turn-b", "agentMessage", "second-reply"), 43) &&
          shown(r.events) == "43:second-reply|43:end|", s, "the second turn's own reply shows, on turn 43");
    check(r.feed(turn_completed("ses-a", "turn-b"), 43), s, "second turn/completed");
    check(r.feed(item_completed("ses-a", "turn-b", "agentMessage", "after-end"), 43) && shown(r.events).empty(),
          s, "the turn's agentMessage after its turn/completed");
}

// A reply read before the turn/start answer is shown once the answer says it is this turn's (v1's Rpc.call queues what it
// reads while it waits, and muse_turn then reads it with the id known); another turn's is not.
void reply_before_the_answer() {
    const char* s = "reply-before-the-answer";
    Rig r;
    check(r.open("ses-a"), s, "session answer");
    r.adapter.begin_turn_context(2, "prompt", false, false, r.now);
    check(r.feed(item_completed("ses-a", "turn-old", "agentMessage", "replayed-old"), 42) && shown(r.events).empty(),
          s, "a replayed reply waits");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "early"), 42) && shown(r.events).empty(),
          s, "the turn's own waits for the answer");
    check(r.feed(R"({"jsonrpc":"2.0","id":2,"result":{"status":"accepted","turnId":"turn-a"}})", 42) &&
          shown(r.events) == "42:early|42:end|", s, "the answer shows this turn's alone");
}

// Until the session answer binds a session id, the turn id alone decides: the reply still shows (the session
// answer's id is row 2.3's, PR #2321), and an old turn's agentMessage still does not.
void unbound_session_id() {
    const char* s = "unbound-session-id";
    Rig r;
    check(r.start(2, "turn-a", 42), s, "turn/start answer");
    check(r.feed(item_completed("ses-a", "turn-old", "agentMessage", "replayed-old"), 42) && shown(r.events).empty(),
          s, "an old turn's agentMessage");
    check(r.feed(item_completed("ses-a", "turn-a", "agentMessage", "reply"), 42) &&
          shown(r.events) == "42:reply|42:end|", s, "the turn's reply shows");
}

}  // namespace

int main() {
    current_turn_reply();
    other_turns_never_shown();
    unbound_session_id();
    reply_before_the_answer();
    if (failures) return 1;
    std::puts("MUSE-REPLY 4 scenarios passed");
    return 0;
}
