// The turns Grok begins itself to give the AI what its sub-agents finished, through the real session manager: on the
// recorded traffic of grok 1.0.88, then where one meets a prompt, a stop and a sub-agent's own words. Each states
// v1.0.80's behaviour (drivers/rpc/nexus_rpc/backends.py, the lines beside each).
#include "grok_rig.h"
#include "harness_wake.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace {

using namespace nexus::app::drivers;
using namespace nexus::app::drivers::grok_rig;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

constexpr const char* kEnd = R"({"stopReason":"end_turn"})";

std::string replaced(std::string in, const std::string& from, const std::string& to) {
    for (std::size_t at = in.find(from); at != std::string::npos; at = in.find(from, at + to.size()))
        in.replace(at, from.size(), to);
    return in;
}

// Feeds what the recorded Grok wrote between the recording's prompt number `from` and the one after it.
void feed_recorded(Rig& r, const char* name, int from) {
    std::ifstream f(std::string(NEXUS_RPC_FIXTURES) + "/" + name);
    std::stringstream all;
    all << f.rdbuf();
    JsonValue doc;
    CHECK(parse_json(all.str(), doc, 64u << 20).is_ok());
    const std::string sid = doc.get_str("session").value_or("");
    CHECK(!sid.empty());
    int prompt = 0;
    std::string prompt_id;
    std::size_t fed = 0;
    for (const auto& entry : *doc.get("wire")->as_array()) {
        const auto& e = *entry.as_array();
        const JsonValue& line = e[2];
        if (*e[1].as_string() == "out" && line.get_str("method") == std::string("session/prompt")) {
            ++prompt;
            prompt_id = line.get("id")->dump();
            continue;
        }
        if (*e[1].as_string() != "in" || prompt != from) continue;
        ++fed;
        if (!line.get("method") && line.get("id") && line.get("id")->dump() == prompt_id) {
            CHECK(r.answer(line.get("result")->dump()));
        } else {
            CHECK(r.say(replaced(line.dump(), sid, kSid)));
        }
    }
    CHECK(fed > 5);
}

// grok_idle 3061-3086 and _acp_prompt 2647-2662.
void the_recorded_answer_after_a_sub_agent_is_shown() {
    Rig r;
    CHECK(r.ok && r.submit("Start a sub-agent, then end your turn."));
    const std::uint64_t first = r.snap().open_turn;
    CHECK(first != 0);
    feed_recorded(r, "grok-1.0.88-subagent-after-turn.json", 1);
    // Grok's own turn has come and gone: a wake's turn of its own, its answer in the conversation, nothing written.
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
    CHECK(r.snap().next_turn == first + 2);
    CHECK(r.ai_text().find("parent-reply-7") != std::string::npos);
    CHECK(r.ai_text().find("parent-reply-12") != std::string::npos);
    CHECK(r.ai_text().find("SUBAGENT-RESULT") == std::string::npos);  // the sub-agent's words are its own
    std::size_t prompts = 0;
    for (const auto& w : r.written) prompts += w.find("\"session/prompt\"") != std::string::npos;
    CHECK(prompts == 1);
    CHECK(r.submit("Next turn: what did the sub-agent report?"));
    feed_recorded(r, "grok-1.0.88-subagent-after-turn.json", 2);
    CHECK(r.snap().open_turn == 0 && r.ai_text().find("parent-reply-14") != std::string::npos);
    std::printf("  PASS the_recorded_answer_after_a_sub_agent_is_shown\n");
}

// An interjection that comes after the turn is a prompt Grok runs by itself too (its id interject-fallback-).
void a_late_interjection_is_answered() {
    Rig r;
    CHECK(r.ok && r.submit("Start a sub-agent, then end your turn."));
    feed_recorded(r, "grok-1.0.88-interject-late.json", 1);
    CHECK(r.snap().open_turn == 0);
    CHECK(r.ai_text().find("parent-reply-11") != std::string::npos);  // the interjection's answer
    CHECK(r.ai_text().find("parent-reply-15") != std::string::npos);  // and the sub-agent's, after it
    CHECK(r.ai_text().find("SUBAGENT-RESULT") == std::string::npos);
    std::printf("  PASS a_late_interjection_is_answered\n");
}

// queued_wake 2554-2563, 2712-2716: it begins before the answer to the open turn's prompt is read.
void one_that_begins_before_the_answer_is_the_next_turn() {
    Rig r;
    CHECK(r.ok && r.submit("work"));
    const std::uint64_t turn = r.snap().open_turn;
    CHECK(r.say(spawned("c")) && r.say(text(kSid, "MINE.")) && r.say(finished("c", "all well")));
    CHECK(r.say(runs("subagent-completed-c")) && r.say(text(kSid, "OWN.")));
    CHECK(r.snap().open_turn == turn && r.ai_text().find("OWN.") == std::string::npos);
    CHECK(r.answer(kEnd));
    CHECK(r.snap().open_turn == turn + 1 && r.snap().open_turn_is_wake);
    CHECK(r.ai_text().find("OWN.") != std::string::npos);
    CHECK(r.say(turn_completed("subagent-completed-c")));
    CHECK(r.snap().open_turn == 0);
    // Its usage is the wake's, the cached input taken out (acp_usage 738-752).
    CHECK(r.snap().meter && r.snap().meter->tokens && r.snap().meter->tokens->input == 20u);
    std::printf("  PASS one_that_begins_before_the_answer_is_the_next_turn\n");
}

// _acp_prompt 2647-2662: nexus's prompt goes to Grok only when its own turn has ended.
void a_queued_prompt_waits_for_it() {
    Rig r;
    CHECK(r.ok && r.submit("work"));
    CHECK(r.say(spawned("c")) && r.say(finished("c", "all well")) && r.submit("and then this"));
    CHECK(r.say(runs("subagent-completed-c")) && r.say(text(kSid, "OWN.")));
    CHECK(r.answer(kEnd));
    CHECK(r.snap().open_turn != 0 && !r.snap().open_turn_is_wake && r.prompts.empty());
    CHECK(r.ai_text().find("OWN.") != std::string::npos);
    CHECK(r.say(turn_completed("subagent-completed-c")) && r.poll());
    CHECK(r.snap().open_turn != 0 && r.prompts.size() == 1);
    CHECK(r.say(text(kSid, "THEN.")) && r.answer(kEnd));
    CHECK(r.snap().open_turn == 0 && r.ai_text().find("THEN.") != std::string::npos);
    std::printf("  PASS a_queued_prompt_waits_for_it\n");
}

// The person has the AI stopped: it is told to stop, and none of it is shown.
void a_stopped_ai_runs_none() {
    Rig r;
    CHECK(r.ok && r.submit("work") && r.say(spawned("c")) && r.answer(kEnd));
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.say(finished("c", "all well")));
    const std::size_t before = r.written.size();
    CHECK(r.say(runs("subagent-completed-c")) && r.say(text(kSid, "OWN.")));
    CHECK(r.snap().open_turn == 0 && r.written.size() == before + 1);
    CHECK(r.written.back().find("session/cancel") != std::string::npos);
    CHECK(r.written.back().find("\"id\"") == std::string::npos);  // ACP's cancel is a notification (driver.py:2061)
    CHECK(r.say(turn_completed("subagent-completed-c", "cancelled")));
    CHECK(r.ai_text().find("OWN.") == std::string::npos);
    CHECK(r.submit("go on") && r.prompts.size() == 1);
    std::printf("  PASS a_stopped_ai_runs_none\n");
}

// A prompt already in Grok's queue when the person stops begins after the own turn the cancel ended: it is told again.
void a_stop_reaches_the_prompt_behind_it() {
    Rig r;
    CHECK(r.ok && r.submit("work") && r.say(spawned("c")) && r.say(finished("c", "all well")) && r.answer(kEnd));
    CHECK(r.submit("crossed") && r.say(runs("subagent-completed-c")) && r.say(text(kSid, "OWN.")));
    CHECK(r.prompts.size() == 1 && r.mgr->blank_slate("s").is_ok() && r.wrote("session/cancel") == 1);
    CHECK(r.say(turn_completed("subagent-completed-c", "cancelled")) && r.wrote("session/cancel") == 1);
    CHECK(r.say(runs("mine")) && r.wrote("session/cancel") == 2);
    CHECK(r.answer(R"({"stopReason":"cancelled"})") && r.snap().open_turn == 0);
    // Two results: the second own turn begins after the cancel ended the first, and is told too.
    Rig two;
    CHECK(two.ok && two.submit("work") && two.say(spawned("a")) && two.say(finished("a", "x")) &&
          two.say(spawned("b")) && two.say(finished("b", "y")));
    CHECK(two.say(runs("subagent-completed-a")) && two.mgr->blank_slate("s").is_ok());
    CHECK(two.wrote("session/cancel") == 1 && two.say(turn_completed("subagent-completed-a", "cancelled")));
    CHECK(two.say(runs("subagent-completed-b")) && two.wrote("session/cancel") == 2);
    std::printf("  PASS a_stop_reaches_the_prompt_behind_it\n");
}

// The turn before failed on a rate limit with a prompt waiting: the held words go into the turn that opens next.
void a_waiting_prompt_takes_what_is_held() {
    Rig r;
    CHECK(r.ok && r.submit("work") && r.submit("next") && r.say(spawned("c")) && r.say(finished("c", "all well")));
    CHECK(r.say(runs("subagent-completed-c")) && r.say(text(kSid, "OWN.")));
    CHECK(r.refuse(R"({"code":429,"message":"slow down"})") && r.poll());
    CHECK(r.snap().open_turn != 0 && r.ai_text().find("OWN.") != std::string::npos && r.prompts.empty());
    CHECK(r.say(turn_completed("subagent-completed-c")) && r.poll() && r.prompts.size() == 1);
    // What it used counts, beside the next turn's own (backends.py:2659).
    CHECK(r.answer(R"({"stopReason":"end_turn","_meta":{"usage":{"inputTokens":7,"outputTokens":1}}})"));
    const auto used = r.mgr->usage_book().session(r.snap().global_id);
    CHECK(used && used->input_tokens == 27 && used->output_tokens == 6);
    std::printf("  PASS a_waiting_prompt_takes_what_is_held\n");
}

// driver.py 1860-1965: a failed turn whose prompt has no answer ends the host; what waits goes to a fresh one.
void a_wake_that_fails_ends_the_host() {
    Rig r;
    CHECK(r.ok && r.submit("work") && r.say(spawned("c")) && r.say(finished("c", "all well")) && r.answer(kEnd));
    CHECK(r.say(runs("subagent-completed-c")) && r.say(text(kSid, "OWN.")) && r.snap().open_turn_is_wake);
    CHECK(r.say(R"({"jsonrpc":"2.0","id":null,"error":{"code":-32603,"message":"lost"}})"));
    CHECK(r.snap().open_turn == 0 && r.submit("the person's"));
    for (int i = 0; i < 4; ++i) CHECK(r.poll());
    CHECK(r.wrote("session/load") == 1 && r.prompts.size() == 1);
    CHECK(r.say(text(kSid, "ANSWER.")) && r.answer(kEnd) && r.snap().open_turn == 0);
    CHECK(r.ai_text().find("ANSWER.") != std::string::npos);
    // Also with a sub-agent still running, and with nobody prompting again.
    Rig busy;
    CHECK(busy.ok && busy.submit("work") && busy.say(spawned("c")) && busy.submit("next"));
    CHECK(busy.say(R"({"jsonrpc":"2.0","id":null,"error":{"code":-32603,"message":"lost"}})"));
    busy.prompts.clear();
    for (int i = 0; i < 4; ++i) CHECK(busy.poll());
    CHECK(busy.wrote("session/load") == 1 && busy.prompts.size() == 1 && busy.snap().child_count == 0);
    std::printf("  PASS a_wake_that_fails_ends_the_host\n");
}

// A stop while the prompt still waits never sends it; and one that waits for a dropped turn whose end never comes goes
// in the end.
void a_prompt_never_waits_for_good() {
    for (const bool stop : {true, false}) {
        Rig r;
        CHECK(r.ok && r.submit("work") && r.say(spawned("c")) && r.answer(kEnd) && r.mgr->blank_slate("s").is_ok());
        CHECK(r.say(finished("c", "all well")) && r.say(runs("subagent-completed-c")) && r.submit("go on"));
        CHECK(r.prompts.empty() && r.snap().open_turn != 0);
        if (stop) {
            CHECK(r.mgr->blank_slate("s").is_ok() && r.say(turn_completed("subagent-completed-c", "cancelled")));
            CHECK(r.poll() && r.snap().open_turn == 0 && r.wrote("go on") == 0);
        } else {
            CHECK(r.poll() && r.prompts.empty());
            r.now += 15'000;
            CHECK(r.poll() && r.poll() && r.prompts.size() == 1);
            CHECK(r.say(turn_completed("subagent-completed-c", "cancelled")) && r.snap().open_turn != 0);
            CHECK(r.answer(kEnd) && r.snap().open_turn == 0);
        }
    }
    {
        // Stopped again while its prompt waits, and the dropped turn's end never comes: the turn still ends.
        Rig r;
        CHECK(r.ok && r.submit("work") && r.say(spawned("c")) && r.answer(kEnd) && r.mgr->blank_slate("s").is_ok());
        CHECK(r.say(finished("c", "all well")) && r.say(runs("subagent-completed-c")) && r.submit("go on"));
        CHECK(r.mgr->blank_slate("s").is_ok() && r.submit("instead") && r.snap().open_turn != 0);
        r.now += 15'000;
        CHECK(r.poll() && r.poll() && r.prompts.size() == 1 && r.wrote("go on") == 0 && r.wrote("instead") == 1);
    }
    std::printf("  PASS a_prompt_never_waits_for_good\n");
}

// GrokAgents 1117-1151 and woke 3107-3117: what the wake says.
void the_wakes_words() {
    CHECK(wake_summary({}, 0) == "Sub-agents finished.");
    CHECK(wake_summary({"a: done"}, 1) == "1 sub-agent finished:\n- a: done");
    CHECK(wake_summary({"a: x", "b: y"}, 18) == "18 sub-agents finished:\n- a: x\n- b: y");
    CHECK(wake_sentence_cut("One. Two three", 8) == "One.");
    CHECK(wake_sentence_cut("One two three", 9) == "One two");
    CHECK(wake_sentence_cut("abcdef", 3) == "abc");
    CHECK(wake_sentence_cut("\xc3\xa9\xc3\xa9\xc3\xa9", 2) == "\xc3\xa9\xc3\xa9");
    CHECK(wake_sentence_cut("One two", 3) == "One");
    HarnessAdapter a(Harness::Grok);
    std::vector<proto::DriverMessage> evs;
    (void)a.encode_session_open(1, "/p", "", false);
    CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"grok-session"}})", 0, evs, 1).is_ok());
    CHECK(a.feed_vendor_line(spawned("c"), 0, evs, 1).is_ok() && a.feed_vendor_line(finished("c", "all well"), 0, evs, 1).is_ok());
    CHECK(a.feed_vendor_line(finished("c", "again"), 0, evs, 1).is_ok());
    CHECK(a.feed_vendor_line(runs("subagent-completed-c"), 0, evs, 1).is_ok());
    CHECK(evs.size() == 1 && std::get<proto::Wake>(evs[0]).prompt == "1 sub-agent finished:\n- c: all well");
    std::printf("  PASS the_wakes_words\n");
}

} // namespace

int main() {
    the_wakes_words();
    the_recorded_answer_after_a_sub_agent_is_shown();
    a_late_interjection_is_answered();
    one_that_begins_before_the_answer_is_the_next_turn();
    a_queued_prompt_waits_for_it();
    a_stopped_ai_runs_none();
    a_stop_reaches_the_prompt_behind_it();
    a_waiting_prompt_takes_what_is_held();
    a_wake_that_fails_ends_the_host();
    a_prompt_never_waits_for_good();
    std::printf("grok own turn: all passed\n");
    return 0;
}
