// v1 parity, PORTS row 11 (v1.0.23, PR #1037): Grok refusing a prompt with only a JSON-RPC "Internal error" on an
// account whose included credits are used up is out of credits, a usage-limit with the billing period's end as its
// reset time, never a plain harness failure. Grok's own `_x.ai/billing` answer decides; anything that does not say
// "used up, no on-demand billing" leaves the refusal as it was.
//
// Drives the v2 home, app/drivers/adapters.cpp (HarnessAdapter, Harness::Grok), with the vendor lines of each case in
// tests/fixtures/v1-parity/row-11/cases.json: the billing answer the turn read at its start, then the refusal. It
// compares the turn's error event (code and resets_at) with v1's. Each case runs twice on one adapter, as v1's test
// answers a second refused turn the same way.
//
// After a used-up reading, also try the same refusal without billing on a fresh turn. In v1 credits_out
// belongs to the turn, so the previous period must not carry across.
//
// Usage: v1_parity_row11_test [fixture-dir]  (default: V1_PARITY_ROW11_FIXTURE_DIR from the build)

#include "adapters.h"
#include "json.h"
#include "protocol.h"

#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#ifndef V1_PARITY_ROW11_FIXTURE_DIR
#define V1_PARITY_ROW11_FIXTURE_DIR "tests/fixtures/v1-parity/row-11"
#endif

namespace drv = nexus::app::drivers;
namespace proto = nexus::app::drivers::proto;

namespace {

const char* code_name(proto::ErrorCode c) {
    switch (c) {
        case proto::ErrorCode::Protocol: return "protocol";
        case proto::ErrorCode::NoCredential: return "no-credential";
        case proto::ErrorCode::SessionNotFound: return "session-not-found";
        case proto::ErrorCode::Harness: return "harness";
        case proto::ErrorCode::UsageLimit: return "usage-limit";
        case proto::ErrorCode::ModelLimit: return "model-limit";
        case proto::ErrorCode::RateLimit: return "rate-limit";
        case proto::ErrorCode::Unreachable: return "unreachable";
        case proto::ErrorCode::Other: return "other";
    }
    return "?";
}

std::string line(const drv::JsonValue& id, const char* member, const drv::JsonValue& body) {
    drv::JsonValue::Object o;
    o["jsonrpc"] = drv::JsonValue("2.0");
    o["id"] = id;
    o[member] = body;
    return drv::JsonValue(std::move(o)).dump();
}

std::string show(const std::optional<std::uint64_t>& v) {
    return v ? std::to_string(*v) : std::string("null");
}

bool check_billing_recheck(bool timeout) {
    drv::HarnessAdapter grok(drv::Harness::Grok);
    std::vector<proto::DriverMessage> events;
    grok.begin_turn_context(10, "hello", false, false, 1000);
    drv::JsonValue query;
    if (!drv::parse_json(grok.encode_grok_billing(), query).is_ok()) return false;
    const auto first = query.get_str("id").value_or("");
    if (!grok.feed_vendor_line(line(first, "result", drv::JsonValue::object()), 1, events, 1100).is_ok())
        return false;
    if (!grok.feed_vendor_line(R"({"id":10,"error":{"code":-32603,"message":"Internal error"}})",
                               1, events, 1200).is_ok() || events.size() != 1) return false;
    const auto* refusal = std::get_if<proto::Error>(&events.front());
    std::string request;
    if (!refusal || !grok.grok_defer_refusal(*refusal, 1200, request) ||
        !drv::parse_json(request, query).is_ok() || query.get_str("method") != "_x.ai/billing") return false;
    const auto second = query.get_str("id").value_or("");
    if (second.empty() || second == first || grok.grok_finish_refusal(6199)) return false;
    if (!timeout) {
        drv::JsonValue body;
        if (!drv::parse_json(R"({"config":{"creditUsagePercent":100,"currentPeriod":{"start":1,"end":7890}}})",
                             body).is_ok()) return false;
        if (!grok.feed_vendor_line(line(second, "result", body), 1, events, 6199).is_ok()) return false;
    }
    const auto closed = grok.grok_finish_refusal(6200);
    if (!closed || closed->turn != 1 || grok.grok_finish_refusal(6201)) return false;
    if (timeout) return closed->code == proto::ErrorCode::Harness && closed->cause == "Internal error";
    return closed->code == proto::ErrorCode::UsageLimit && closed->resets_at == 7890;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : V1_PARITY_ROW11_FIXTURE_DIR;
    std::ifstream in(dir + "/cases.json", std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot read %s/cases.json\n", dir.c_str());
        return 2;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    drv::JsonValue doc;
    if (!drv::parse_json(ss.str(), doc).is_ok() || !doc.get("cases") || !doc.get("cases")->as_array() ||
        doc.get("cases")->as_array()->empty()) {
        std::fprintf(stderr, "cases.json does not parse\n");
        return 2;
    }

    int failed = 0, passed = 0;
    if (!check_billing_recheck(false) || !check_billing_recheck(true)) {
        std::fprintf(stderr, "FAIL Grok billing recheck or deadline\n");
        ++failed;
    }
    for (const drv::JsonValue& c : *doc.get("cases")->as_array()) {
        const std::string name = c.get_str("name").value_or("?");
        const drv::JsonValue* billing = c.get("billing");
        const drv::JsonValue* refusal = c.get("refusal");
        const drv::JsonValue* expect = c.get("expect");
        const bool of_prompt = c.get_str("refused_method").value_or("") == "session/prompt";
        const std::string want_code = expect ? expect->get_str("code").value_or("") : "";
        const std::optional<std::uint64_t> want_reset = expect ? expect->get_u64("resets_at") : std::nullopt;

        drv::HarnessAdapter grok(drv::Harness::Grok);
        std::string previous_id;
        bool ok = true;
        std::string why;
        const std::uint64_t turns = want_code == "usage-limit" ? 3 : 2;
        for (std::uint64_t turn = 1; turn <= turns && ok; ++turn) {
            const bool missing_read = turn == 3;
            const std::string expected_code = missing_read ? "harness" : want_code;
            const auto expected_reset = missing_read ? std::nullopt : want_reset;
            const std::uint64_t p0 = 100 * turn + 1;  // the turn's session/prompt request
            const std::uint64_t now = 1796000000000ULL + turn * 1000;
            grok.begin_turn_context(p0, "hello", false, false, now);
            std::vector<proto::DriverMessage> evs;
            // The turn's start read of Grok's billing (v1: the `_x.ai/billing` answer grok_quota reads).
            drv::JsonValue query;
            if (!drv::parse_json(grok.encode_grok_billing(), query).is_ok() ||
                query.get_str("method") != "_x.ai/billing") {
                ok = false, why = "expected a Grok billing query";
                break;
            }
            const auto id = query.get_str("id").value_or("");
            if (id.empty() || id == previous_id) {
                ok = false, why = "missing or reused billing request id";
                break;
            }
            if (turn == 3 && billing &&
                !grok.feed_vendor_line(line(previous_id, "result", *billing), turn, evs, now).is_ok()) {
                ok = false, why = "late billing reply failed";
                break;
            }
            previous_id = id;
            if (!missing_read && billing && !billing->is_null()) {
                if (!grok.feed_vendor_line(line(id, "result", *billing), turn, evs, now).is_ok()) {
                    ok = false, why = "billing line refused by the adapter";
                    break;
                }
            }
            drv::JsonValue request;
            if (!drv::parse_json(grok.encode_turn_start(p0, turn, "test-session", "hello"), request).is_ok() ||
                request.get_str("method") != "session/prompt" || request.get_u64("id") != p0) {
                ok = false, why = "wrong Grok prompt request or id";
                break;
            }
            // The refusal: of the prompt itself (its id is p0), or of another request.
            const std::uint64_t refused_id = of_prompt ? p0 : p0 - 2;
            if (!refusal || !grok.feed_vendor_line(line(refused_id, "error", *refusal), turn, evs, now).is_ok()) {
                ok = false, why = "refusal line refused by the adapter";
                break;
            }
            const proto::Error* err = nullptr;
            for (const auto& e : evs) {
                if (std::holds_alternative<proto::Done>(e) || std::holds_alternative<proto::Text>(e)) {
                    ok = false, why = "refusal produced completion or transcript text";
                    break;
                }
                if (const auto* p = std::get_if<proto::Error>(&e)) {
                    if (err || p->turn != turn) {
                        ok = false, why = "duplicate or misattributed error";
                        break;
                    }
                    err = p;
                }
            }
            if (!ok) break;
            if (!err) {
                ok = false, why = "turn " + std::to_string(turn) + ": no error event";
            } else if (code_name(err->code) != expected_code || err->resets_at != expected_reset) {
                ok = false;
                why = "turn " + std::to_string(turn) + ": got code " + code_name(err->code) + " resets_at " +
                      show(err->resets_at) + ", want code " + expected_code + " resets_at " + show(expected_reset);
            }
        }
        if (ok) {
            ++passed;
            std::printf("  PASS row-11 %s\n", name.c_str());
        } else {
            ++failed;
            std::printf("  FAIL row-11 %s: %s\n", name.c_str(), why.c_str());
        }
    }
    std::printf("row-11: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
