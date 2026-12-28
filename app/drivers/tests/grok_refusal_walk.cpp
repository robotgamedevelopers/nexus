// A seeded walk of the real session manager and Grok adapter over prompts Grok refuses, for models/GrokRefusalTrace.tla.
// Usage: walk <seed> <steps> <out.tla> [--faulty-<fault>]. Faults: late, an answer to a question given up on comes with
// the id of the one now out; mute, an answer never says that the credits are used up.
#include "grok_rig.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>

int main(int argc, char** argv) {
    using namespace nexus::app::drivers;
    if (argc < 4) return 2;
    std::uint64_t rng = std::strtoull(argv[1], nullptr, 10) * 0x9e3779b97f4a7c15ULL + 1;
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string faulty = argc > 4 ? std::string(argv[4]).substr(sizeof("--faulty-") - 1) : "";
    if (!faulty.empty() && faulty != "late" && faulty != "mute") return 2;
    const auto roll = [&rng](std::uint64_t n) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<int>(rng % n);
    };
    grok_rig::Rig r;
    if (!r.ok || !r.mgr->start_driver("s").is_ok()) return 1;
    for (int i = 0; i < 4; ++i) {
        if (!r.poll()) return 1;
    }

    struct Record {
        std::string op, told;
        bool open, waiting, asked;
    };
    std::vector<Record> trace;
    bool out = false;
    int turns = 0;
    std::size_t billed = 0;       // questions seen in r.written
    std::deque<std::string> ids;  // not answered, oldest first; the last is the one the code waits for, if it waits
    const auto adapter = [&]() -> const HarnessAdapter& { return *r.mgr->adapter("s"); };
    const auto see_questions = [&] {
        std::size_t n = 0;
        for (const auto& w : r.written) {
            // Only the refusal flow's questions (`nexus-billing-N`): the base driver's account check is ambient here.
            if (w.find("nexus-billing-") == std::string::npos || ++n <= billed) continue;
            JsonValue v;
            if (parse_json(w, v).is_ok()) ids.push_back(v.get_str("id").value_or(""));
        }
        billed = n;
    };
    see_questions();
    const auto answer = [&](const std::string& id) {
        const std::string body =
            out && faulty != "mute" ? R"({"config":{"creditUsagePercent":100,"currentPeriod":{"start":0,"end":604800}}})" : R"({"config":{}})";
        return r.say(R"({"jsonrpc":"2.0","id":")" + id + R"(","result":)" + body + "}");
    };
    for (std::size_t tries = 0; trace.size() < steps && tries < steps * 40; ++tries) {
        const char* op = nullptr;
        bool good = true;
        const bool open = r.snap().open_turn != 0;
        const bool waits = adapter().grok_refusal_waits();
        const std::size_t given_up = ids.size() - (adapter().grok_billing_asked() ? 1 : 0);
        switch (roll(10)) {
            case 0:
                out = !out;
                op = "provider";
                break;
            case 1:
                if (open) break;
                good = r.submit("turn " + std::to_string(++turns)) && r.snap().open_turn != 0;
                op = "open";
                break;
            case 2:
                if (!open || waits || roll(3) != 0) break;
                good = r.answer(R"({"stopReason":"end_turn"})");
                op = "works";
                break;
            case 3:
                if (!open || waits) break;
                if (roll(3) == 0) {
                    good = r.answer(R"({"stopReason":"cancelled","_meta":{"errorKind":"usage_limit_reached"}})");
                    op = "limited";
                } else {
                    good = r.refuse(R"({"code":-32603,"message":"Internal error"})");
                    op = "refused";
                }
                break;
            case 4: {
                if (!adapter().grok_billing_asked() || roll(2) != 0) break;
                const std::string id = ids.back();
                if (faulty == "late" && waits && given_up > 0) {
                    ids.pop_front();
                    good = answer(id);
                    op = "late";
                    break;
                }
                ids.pop_back();
                good = answer(id);
                op = "answered";
                break;
            }
            case 5: {
                if (given_up == 0) break;
                const std::string id = faulty == "late" ? ids.back() : ids.front();
                ids.pop_front();
                good = answer(id);
                op = "late";
                break;
            }
            case 6:
                if (!waits) break;
                r.now += HarnessAdapter::kGrokBillingWaitMs / 2;
                good = r.poll();
                op = "tick";
                break;
            case 7:
                if (!waits || roll(3) != 0) break;
                r.host.exit_all(1);
                for (int i = 0; i < 4 && good; ++i) good = r.poll();
                ids.clear();
                op = "exit";
                break;
            case 8:
                if (!waits || roll(2) != 0) break;
                good = r.mgr->blank_slate("s").is_ok() && r.poll();
                op = "stop";
                break;
        }
        if (!good) {
            std::fprintf(stderr, "step %s failed\n", op ? op : "?");
            return 1;
        }
        if (!op) continue;
        see_questions();
        const SessionSnapshot& s = r.snap();
        trace.push_back({op,
                         !s.last_turn_errored ? (s.stopped_by_person ? "stopped" : "ok") : s.last_error_code == "usage-limit" ? "out" : "failed",
                         s.open_turn != 0, adapter().grok_refusal_waits(), adapter().grok_billing_asked()});
    }

    std::ofstream f(argv[3]);
    const auto b = [](bool v) { return v ? "TRUE" : "FALSE"; };
    f << "------------------------ MODULE GrokRefusalTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/grok_refusal_walk.cpp, for GrokRefusalTrace.tla.\n"
         "EXTENDS TLC\n"
      << "TraceMaxTurns == " << turns + 1 << "\nTrace == <<\n";
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& t = trace[i];
        f << "    [op |-> \"" << t.op << "\", told |-> \"" << t.told << "\", open |-> " << b(t.open) << ", waiting |-> "
          << b(t.waiting) << ", asked |-> " << b(t.asked) << "]" << (i + 1 < trace.size() ? ",\n" : "\n");
        ++kinds[t.op + (t.open ? "" : ":" + t.told)];
    }
    f << ">>\n=============================================================================\n";
    for (const auto& [k, v] : kinds) std::printf("%s %d\n", k.c_str(), v);
    std::printf("records %zu\n", trace.size());
    return trace.empty() ? 1 : 0;
}
