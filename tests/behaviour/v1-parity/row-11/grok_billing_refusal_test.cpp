// v1 parity, PORTS row 11 (v1.0.23, PR #1037): Grok refusing a prompt with only a JSON-RPC "Internal error" on an
// account whose included credits are used up is out of credits, a usage-limit with the billing period's end as its
// reset time, never a plain harness failure. Grok's own `_x.ai/billing` answer decides; anything that does not say
// "used up, no on-demand billing" leaves the refusal as it was.
//
// Drives the v2 home, app/drivers/adapters.cpp (HarnessAdapter, Harness::Grok), with the vendor lines of each case in
// tests/fixtures/v1-parity/row-11/cases.json: the refusal, then the billing answer to the question v2 asks for it (v1
// read it at the turn's start; with none in the case, no answer comes and the wait runs out). It
// compares the turn's error event (code and resets_at) with v1's. Each case runs twice on one adapter, as v1's test
// answers a second refused turn the same way.
//
// Met since app/drivers/grok_billing.cpp.
//
// Usage: v1_parity_row11_test [fixture-dir]  (default: V1_PARITY_ROW11_FIXTURE_DIR from the build)

#include "adapters.h"
#include "json.h"
#include "protocol.h"
#include "../common/v1_check.h"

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
        case proto::ErrorCode::AccountVerification: return "account-verification";
        case proto::ErrorCode::Other: return "other";
    }
    return "?";
}

std::string line(std::uint64_t id, const char* member, const drv::JsonValue& body) {
    drv::JsonValue::Object o;
    o["jsonrpc"] = drv::JsonValue("2.0");
    o["id"] = drv::JsonValue(id);
    o[member] = body;
    return drv::JsonValue(std::move(o)).dump();
}

std::string show(const std::optional<std::uint64_t>& v) {
    return v ? std::to_string(*v) : std::string("null");
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row11");
    const std::string dir = argc > 1 ? argv[1] : V1_PARITY_ROW11_FIXTURE_DIR;
    std::ifstream in(dir + "/cases.json", std::ios::binary);
    SETUP(static_cast<bool>(in), "cannot read " + dir + "/cases.json");
    std::stringstream ss;
    ss << in.rdbuf();
    drv::JsonValue doc;
    SETUP(drv::parse_json(ss.str(), doc).is_ok() && doc.get("cases") && doc.get("cases")->as_array(),
          "cases.json does not parse");

    int failed = 0, passed = 0;
    for (const drv::JsonValue& c : *doc.get("cases")->as_array()) {
        const std::string name = c.get_str("name").value_or("?");
        const drv::JsonValue* billing = c.get("billing");
        const drv::JsonValue* refusal = c.get("refusal");
        const drv::JsonValue* expect = c.get("expect");
        const bool of_prompt = c.get_str("refused_method").value_or("") == "session/prompt";
        const std::string want_code = expect ? expect->get_str("code").value_or("") : "";
        const std::optional<std::uint64_t> want_reset = expect ? expect->get_u64("resets_at") : std::nullopt;

        drv::HarnessAdapter grok(drv::Harness::Grok);
        bool ok = true;
        std::string why;
        for (std::uint64_t turn = 1; turn <= 2 && ok; ++turn) {
            const std::uint64_t p0 = 100 * turn + 1;  // the turn's session/prompt request
            const std::uint64_t now = 1796000000000ULL + turn * 1000;
            grok.begin_turn_context(p0, "hello", false, false, now);
            std::vector<proto::DriverMessage> evs;
            // The refusal: of the prompt itself (its id is p0), or of another request.
            const std::uint64_t refused_id = of_prompt ? p0 : p0 - 2;
            if (!refusal || !grok.feed_vendor_line(line(refused_id, "error", *refusal), turn, evs, now).is_ok()) {
                ok = false, why = "refusal line refused by the adapter";
                break;
            }
            // v2's own question about the billing, answered with the case's reading.
            for (const std::string& asked : grok.take_agent_replies()) {
                drv::JsonValue q;
                if (!drv::parse_json(asked, q).is_ok() || q.get_str("method") != std::string("_x.ai/billing")) continue;
                std::vector<proto::DriverMessage> more;
                if (billing && !billing->is_null()) {
                    drv::JsonValue::Object o;
                    o["jsonrpc"] = drv::JsonValue("2.0");
                    o["id"] = *q.get("id");
                    o["result"] = *billing;
                    (void)grok.feed_vendor_line(drv::JsonValue(std::move(o)).dump(), turn, more, now + 10);
                } else {
                    grok.check_grok_refusal(turn, now + drv::HarnessAdapter::kGrokBillingWaitMs, false, more);
                }
                for (auto& e : more) evs.push_back(std::move(e));
            }
            const proto::Error* err = nullptr;
            for (const auto& e : evs) {
                if (const auto* p = std::get_if<proto::Error>(&e)) err = p;
            }
            if (!err) {
                ok = false, why = "turn " + std::to_string(turn) + ": no error event";
            } else if (code_name(err->code) != want_code || err->resets_at != want_reset) {
                ok = false;
                why = "turn " + std::to_string(turn) + ": got code " + code_name(err->code) + " resets_at " +
                      show(err->resets_at) + ", want code " + want_code + " resets_at " + show(want_reset);
            }
        }
        v1p::Case cs(name);
        if (CHECK_V1(ok, "row-11 " + name + ": " + why)) {
            ++passed;
            std::printf("  PASS row-11 %s\n", name.c_str());
        } else {
            ++failed;
        }
    }
    std::printf("row-11: %d passed, %d failed\n", passed, failed);
    return v1p::finish();
}
