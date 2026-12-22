// Refusals in apply_step_answers. A tiny cases array and a tiny answers array, no clock,
// no sockets, no network. The case passed in is the one element of the cases array.

#include "app/broker/json.h"
#include "tests/behaviour/v1-parity/common/overrides.h"
#include "tests/behaviour/v1-parity/common/parity_line.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using nexus::app::broker::JsonValue;
using nexus::app::broker::parse_json;
using nexus::v1_parity::apply_step_answers;
using nexus::v1_parity::overrides_equal;

int g_passed = 0;
int g_failed = 0;

[[noreturn]] void fatal(const std::string& why) {
    std::fprintf(stderr, "FATAL %s\n", why.c_str());
    std::exit(2);
}

struct Attempt {
    bool ok = false;
    std::string error;
    JsonValue target;
    JsonValue original;
};

Attempt apply(const char* cases_json, const char* answers_json) {
    Attempt out;
    std::string why;
    JsonValue cases;
    if (!parse_json(cases_json, cases, why, true) || !cases.is_array() || cases.array_val.size() != 1 ||
        !cases.array_val[0].is_object()) {
        fatal(std::string("cases: ") + why);
    }
    JsonValue answers;
    why.clear();
    if (!parse_json(answers_json, answers, why, true) || !answers.is_array()) {
        fatal(std::string("answers: ") + why);
    }
    out.original = cases.array_val[0];
    out.target = out.original;
    out.ok = apply_step_answers(out.target, answers, "tiny", out.error);
    return out;
}

void expect_refusal(const char* name, const char* cases_json, const char* answers_json, const char* want) {
    const Attempt got = apply(cases_json, answers_json);
    if (!got.ok && got.error == want && overrides_equal(got.target, got.original)) {
        ++g_passed;
        return;
    }
    ++g_failed;
    std::fprintf(stderr, "FAIL %s\n  ok %d\n  error: %s\n  want:  %s\n  unchanged %d\n", name, got.ok ? 1 : 0,
                 got.error.c_str(), want, overrides_equal(got.target, got.original) ? 1 : 0);
}

using Check = bool (*)(const JsonValue&);

void expect_applied(const char* name, const char* cases_json, const char* answers_json, Check check) {
    const Attempt got = apply(cases_json, answers_json);
    if (got.ok && got.error.empty() && check(got.target) && !overrides_equal(got.target, got.original)) {
        ++g_passed;
        return;
    }
    ++g_failed;
    std::fprintf(stderr, "FAIL %s\n  ok %d\n  error: %s\n", name, got.ok ? 1 : 0, got.error.c_str());
}

const JsonValue* step0(const JsonValue& item) {
    const JsonValue* steps = item.find("steps");
    if (steps == nullptr || !steps->is_array() || steps->array_val.empty()) return nullptr;
    return &steps->array_val[0];
}

bool same_keys_new_values(const JsonValue& item) {
    const JsonValue* step = step0(item);
    if (step == nullptr || step->find("isError") != nullptr || step->find("text") != nullptr) return false;
    const JsonValue* exp = step->find("expect");
    if (exp == nullptr || !exp->is_object() || exp->object_val.size() != 2) return false;
    bool flag = true;
    std::string text;
    if (!exp->get_bool("isError", flag) || flag) return false;
    return exp->get_string("text", text) && text == "new";
}

bool nested_value_may_differ(const JsonValue& item) {
    const JsonValue* step = step0(item);
    if (step == nullptr) return false;
    const JsonValue* exp = step->find("expect");
    if (exp == nullptr || !exp->is_object() || exp->object_val.size() != 2) return false;
    bool flag = false;
    if (!exp->get_bool("isError", flag) || !flag) return false;
    const JsonValue* content = exp->find("content");
    if (content == nullptr || !content->is_object() || content->find("a") != nullptr) return false;
    const JsonValue* b = content->find("b");
    return b != nullptr && b->is_int() && b->int_val == 2;
}

bool step_text_when_no_expect(const JsonValue& item) {
    const JsonValue* step = step0(item);
    if (step == nullptr || step->find("expect") != nullptr) return false;
    bool flag = true;
    std::string text;
    if (!step->get_bool("isError", flag) || flag) return false;
    return step->get_string("text", text) && text == "new";
}

}  // namespace

int main() {
    const char* with_expect =
        "[{\"steps\":[{\"expect\":{\"isError\":true,\"text\":\"old\"}}]}]";
    const char* no_expect = "[{\"steps\":[{\"call\":\"tool\"}]}]";
    const char* expect_null = "[{\"steps\":[{\"expect\":null}]}]";
    const char* expect_string = "[{\"steps\":[{\"expect\":\"old\"}]}]";
    const char* nested =
        "[{\"steps\":[{\"expect\":{\"content\":{\"a\":1},\"isError\":false}}]}]";
    const char* step_answer =
        "[{\"steps\":[{\"isError\":true,\"text\":\"old\"}]}]";
    const char* beside =
        "[{\"steps\":[{\"expect\":{\"isError\":true,\"text\":\"old\"},\"isError\":true}]}]";
    const char* by_id =
        "[{\"steps\":[{\"id\":\"s1\",\"expect\":{\"isError\":true,\"text\":\"old\"}}]}]";

    expect_refusal("no expect object", no_expect,
                   "[{\"index\":0,\"expect\":{\"isError\":false,\"text\":\"new\"}}]",
                   "tiny: step 0: the step has no expect");
    expect_refusal("expect null", expect_null,
                   "[{\"index\":0,\"expect\":{\"isError\":false,\"text\":\"hi\"}}]",
                   "tiny: step 0: the step has no expect");
    expect_refusal("expect not an object on the step", expect_string,
                   "[{\"index\":0,\"expect\":{\"isError\":false,\"text\":\"hi\"}}]",
                   "tiny: step 0: the step has no expect");
    expect_refusal("added expect key", with_expect,
                   "[{\"index\":0,\"expect\":{\"isError\":false,\"text\":\"new\",\"extra\":1}}]",
                   "tiny: step 0: expect must have the same keys as the recorded one");
    expect_refusal("missing expect key", with_expect, "[{\"index\":0,\"expect\":{\"isError\":false}}]",
                   "tiny: step 0: expect must have the same keys as the recorded one");
    expect_refusal("equal expect", with_expect,
                   "[{\"index\":0,\"expect\":{\"text\":\"old\",\"isError\":true}}]",
                   "tiny: step 0: expect equals the record");

    expect_refusal("isError beside expect", with_expect, "[{\"index\":0,\"isError\":false}]",
                   "tiny: step 0: the answer lives inside expect");
    expect_refusal("text beside expect", by_id, "[{\"id\":\"s1\",\"text\":\"new\"}]",
                   "tiny: step 0: the answer lives inside expect");
    expect_refusal("isError and text beside expect", with_expect,
                   "[{\"index\":0,\"isError\":false,\"text\":\"new\"}]",
                   "tiny: step 0: the answer lives inside expect");
    expect_refusal("step isError stays put", beside, "[{\"index\":0,\"isError\":false}]",
                   "tiny: step 0: the answer lives inside expect");
    expect_refusal("expect together with isError", with_expect,
                   "[{\"index\":0,\"expect\":{\"isError\":false,\"text\":\"new\"},\"isError\":false}]",
                   "tiny answer 1: expect is the whole answer, so isError and text stay out of it");

    expect_applied("same keys, different values", with_expect,
                   "[{\"index\":0,\"expect\":{\"text\":\"new\",\"isError\":false}}]", same_keys_new_values);
    expect_applied("nested keys are values", nested,
                   "[{\"index\":0,\"expect\":{\"isError\":true,\"content\":{\"b\":2}}}]",
                   nested_value_may_differ);
    expect_applied("isError and text with no expect", step_answer,
                   "[{\"index\":0,\"isError\":false,\"text\":\"new\"}]", step_text_when_no_expect);

    parity_line("v1_parity_answer_keys", g_passed, g_failed);
    return g_failed == 0 && g_passed > 0 ? 0 : 1;
}
