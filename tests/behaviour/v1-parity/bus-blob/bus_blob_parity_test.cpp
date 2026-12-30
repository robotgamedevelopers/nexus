// v1 parity behaviour test, card bus-blob: bounded bus storage (v2 finding fable-whole.md H6, "Bus state is one blob
// that only grows"). Runs tests/fixtures/v1-parity/bus-blob/cases.txt (v1's retention behaviour as message volumes over
// time, with the retained set and a size bound; sources in that directory's README) against v2's A9 bus.
//
// Surface: BusEngine's public API (send, dispatch_session, tick, schedule, board_post, board_take, board, set_duty,
// delivery_status), the calls v2's engine ops `bus.send` / `bus.status` sit on (app/engine/engine.cpp). v2's MCP tools
// nexus_bus_send and nexus_bus_status do not reach A9 today (app/broker/mcp_server.cpp: a bridge to the nova-bus CLI),
// so there is no MCP path to this feature to drive. Sizes are the durable bus bytes in A9's store (MemoryStoreBackend,
// the keyed records A2 holds: meta plus each message, wake and board record). No real time, sockets or network.
//
// W1 and B1 in cases.txt are v1.0.80's refusals of the 51st wake and the 51st open board note
// (kMaxOpenPerAuthor = 50, src/sync/notes.cpp:283-284 and :510-512). overrides.json is the row 3.9
// difference: v2 accepts both. This suite has no generator. M1 and M2 stay the honest failures:
// delivered records keep their body (app/bus/bus.cpp:1355-1360).
//
// Usage: bus_blob_parity_test [cases.txt]   (default: the path compiled in as BUS_BLOB_CASES)

#include "bus.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "../common/overrides.h"
#include "../common/v1_check.h"
#include "../common/work_dir.h"

#include <filesystem>
#include <iostream>

#ifndef BUS_BLOB_CASES
#define BUS_BLOB_CASES "tests/fixtures/v1-parity/bus-blob/cases.txt"
#endif

namespace {

using namespace nexus::app::bus;

constexpr std::uint64_t kStartMs = 1'796'000'000'000ull;  // 2026-11-30T00:53:20Z, any fixed time
constexpr const char* kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";

class AcceptingSink final : public WakeSink {
public:
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

std::vector<std::string> words(const std::string& line) {
    std::istringstream in(line);
    std::vector<std::string> out;
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

// The text after the n-th word (0-based) and the spaces before it.
std::string rest_after(const std::string& line, std::size_t n) {
    std::size_t i = 0;
    for (std::size_t k = 0; k < n; ++k) {
        while (i < line.size() && line[i] == ' ') ++i;
        while (i < line.size() && line[i] != ' ') ++i;
    }
    while (i < line.size() && line[i] == ' ') ++i;
    return line.substr(i);
}

bool parse_ms(const std::string& text, std::uint64_t& out) {
    std::size_t i = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
    if (i == 0) return false;
    const std::uint64_t n = std::stoull(text.substr(0, i));
    const std::string unit = text.substr(i);
    if (unit == "ms") out = n;
    else if (unit == "s") out = n * 1000ull;
    else if (unit == "m") out = n * 60'000ull;
    else if (unit == "h") out = n * 3'600'000ull;
    else if (unit == "d") out = n * 86'400'000ull;
    else return false;
    return true;
}

// Whether `id` appears in `text` as a whole id: "nb-1" is not found inside "nb-11".
bool has_id(const std::string& text, const std::string& id) {
    const auto id_char = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    };
    for (std::size_t at = text.find(id); at != std::string::npos; at = text.find(id, at + 1)) {
        const bool left = at == 0 || !id_char(text[at - 1]);
        const bool right = at + id.size() == text.size() || !id_char(text[at + id.size()]);
        if (left && right) return true;
    }
    return false;
}

std::string kv(const std::vector<std::string>& w, const std::string& key) {
    for (const auto& x : w) {
        if (x.rfind(key + "=", 0) == 0) return x.substr(key.size() + 1);
    }
    return {};
}

std::string as_group(const std::vector<std::string>& w) {
    for (std::size_t i = 0; i + 1 < w.size(); ++i) {
        if (w[i] == "as") return w[i + 1];
    }
    return {};
}

struct Run {
    std::string case_id, case_title;
    std::unique_ptr<MemoryStoreBackend> store;
    std::unique_ptr<ManualClock> clock;
    std::unique_ptr<BuiltinSecretScanner> scanner;
    std::unique_ptr<AcceptingSink> sink;
    std::unique_ptr<BusEngine> bus;
    std::map<std::string, std::uint64_t> session;           // AI -> its session
    std::map<std::string, std::vector<std::string>> group;  // group -> ids, in order
    std::map<std::string, std::string> sender;              // message id -> sending AI
    std::set<std::string> taken;
    std::uint64_t mark_bytes = 0;
    std::map<std::string, bool> case_ok;
    std::vector<std::string> case_order;
    std::uint64_t nonce = 0;
    std::unique_ptr<v1p::Case> case_scope;  // the cases.txt case the checks belong to

    // Counted, in the current case.
    void check(bool ok, int line_no, const std::string& what) {
        if (!CHECK_V1(ok, "(cases.txt:" + std::to_string(line_no) + "): " + what)) case_ok[case_id] = false;
    }
    void fail(int line_no, const std::string& what) { check(false, line_no, what); }

    void begin(const std::string& id, const std::string& title) {
        case_id = id;
        case_title = title;
        case_order.push_back(id);
        case_ok[id] = true;
        case_scope.reset();
        case_scope = std::make_unique<v1p::Case>(id);
        bus.reset();
        store = std::make_unique<MemoryStoreBackend>();
        clock = std::make_unique<ManualClock>(kStartMs);
        scanner = std::make_unique<BuiltinSecretScanner>();
        sink = std::make_unique<AcceptingSink>();
        bus = std::make_unique<BusEngine>(*store, *clock, *scanner, *sink);
        session.clear();
        group.clear();
        sender.clear();
        taken.clear();
        mark_bytes = 0;
        SETUP(bus->init_home(kGuid).ok, id + ": init_home refused");
    }

    std::uint64_t durable_bytes() const {
        std::uint64_t n = 0;
        if (store->supports_keyed()) {
            KeyedSnapshot snap;
            if (!store->load_keyed(snap).ok) return 0;
            n += snap.meta_bytes.size() + snap.legacy_bytes.size();
            for (const auto* m : {&snap.messages, &snap.wakes, &snap.board}) {
                for (const auto& [k, v] : *m) n += k.size() + v.size();
            }
        } else {
            StoredState raw;
            if (!store->load(raw).ok) return 0;
            n = raw.encoded_bytes.size();
        }
        return n;
    }

    std::size_t inflight() const {
        std::size_t n = 0;
        for (const auto& m : bus->snapshot().messages) {
            switch (m.stage) {
                case MessageStage::Queued:
                case MessageStage::Held:
                case MessageStage::TakenPending:
                case MessageStage::WakeFailed:
                case MessageStage::Unknown:
                    ++n;
                    break;
                case MessageStage::Delivered:
                case MessageStage::Returned:
                case MessageStage::Refused:
                    break;
            }
        }
        return n;
    }

    void deliver(int line_no) {
        (void)bus->tick();
        for (const auto& [ai, sid] : session) {
            for (int i = 0; i < 100000; ++i) {
                const DispatchReport rep = bus->dispatch_session(sid);
                if (!rep.status.ok) {
                    if (rep.status.code != "not_live") fail(line_no, "dispatch " + ai + ": " + rep.status.message);
                    break;
                }
                if (rep.attempted_messages == 0) break;
            }
        }
    }

    std::string body(std::size_t bytes) {
        // A repeated word: plain text no secret scanner rule reads as a token.
        std::string b;
        while (b.size() < bytes) b += "lorem ";
        b.resize(bytes);
        return b;
    }

    void op(const std::string& line, int line_no);
};

void Run::op(const std::string& line, int line_no) {
    const auto w = words(line);
    const std::string& v = w[0];
    if (v == "ai") {
        SETUP(bus->add_ai(w.at(1)).ok, "cases.txt:" + std::to_string(line_no) + ": add_ai " + w.at(1));
        std::uint64_t sid = 0;
        SETUP(bus->open_session(w.at(1), sid, "main", "local", true).ok,
              "cases.txt:" + std::to_string(line_no) + ": open_session " + w.at(1));
        session[w.at(1)] = sid;
    } else if (v == "duty") {
        const Duty d = w.at(2) == "off" ? Duty::Off : Duty::On;
        SETUP(bus->set_duty(w.at(1), d).ok, "cases.txt:" + std::to_string(line_no) + ": set_duty " + w.at(1) + " " + w.at(2));
    } else if (v == "clock") {
        std::uint64_t ms = 0;
        SETUP(parse_ms(w.at(1), ms), "cases.txt:" + std::to_string(line_no) + ": bad duration " + w.at(1));
        clock->advance(ms);
    } else if (v == "mark") {
        mark_bytes = durable_bytes();
    } else if (v == "deliver") {
        deliver(line_no);
    } else if (v == "tick") {
        (void)bus->tick();
    } else if (v == "send" || v == "send-refused") {
        const std::string from = w.at(1), to = w.at(2);
        const int count = std::stoi(w.at(3));
        const std::string b = body(static_cast<std::size_t>(std::stoul(w.at(4))));
        for (int i = 0; i < count; ++i) {
            const SendReceipt rc = bus->send(SendRequest{session[from], {}, to, "s" + std::to_string(++nonce), b, {}, {}});
            if (v == "send") {
                check(rc.status.ok, line_no, "send " + from + "->" + to + " accepted: " + rc.status.message);
                if (rc.status.ok) {
                    group[as_group(w)].push_back(rc.message_id);
                    sender[rc.message_id] = from;
                }
            } else {
                check(!rc.status.ok, line_no, "send " + from + "->" + to + " refused");
            }
        }
    } else if (v == "wake" || v == "wake-refused") {
        const std::string author = w.at(1), to = w.at(2);
        const int count = v == "wake" ? std::stoi(w.at(3)) : 1;
        const std::size_t bytes_at = v == "wake" ? 5 : 4;
        const std::string b = body(static_cast<std::size_t>(std::stoul(w.at(bytes_at))));
        for (int i = 0; i < count; ++i) {
            const ScheduleReceipt rc = bus->schedule(ScheduleRequest{session[author], author, to,
                                                                     "w" + std::to_string(++nonce), b, "", kv(w, "in"),
                                                                     kv(w, "every"), kv(w, "key")});
            if (v == "wake") {
                check(rc.status.ok, line_no, "wake accepted: " + rc.status.message);
                if (rc.status.ok) group[as_group(w)].push_back(rc.id);
            } else {
                const std::string want = rest_after(line, 6);
                check(!rc.status.ok, line_no, "wake refused at the bound");
                check(rc.status.message == want, line_no,
                      "wake refusal text\n  v1: " + want + "\n  v2: " + rc.status.message);
            }
        }
    } else if (v == "post") {
        const int count = std::stoi(w.at(2));
        for (int i = 0; i < count; ++i) {
            const BoardPostReceipt rc = bus->board_post(BoardPostRequest{w.at(1), {}, "task " + std::to_string(++nonce), {}});
            check(rc.status.ok, line_no, "post accepted: " + rc.status.message);
            if (rc.status.ok) group[as_group(w)].push_back(rc.id);
        }
    } else if (v == "post-refused") {
        const BoardPostReceipt rc = bus->board_post(BoardPostRequest{w.at(1), {}, "task " + std::to_string(++nonce), {}});
        const std::string want = rest_after(line, 3);
        check(!rc.status.ok, line_no, "post refused at the bound");
        check(rc.status.message == want, line_no, "board refusal text\n  v1: " + want + "\n  v2: " + rc.status.message);
    } else if (v == "take") {
        int left = std::stoi(w.at(3));
        for (const auto& id : group[w.at(2)]) {
            if (left == 0) break;
            if (taken.count(id)) continue;
            const BoardTakeReceipt rc = bus->board_take(w.at(1), id);
            check(rc.status.ok, line_no, "take " + id + ": " + rc.status.message);
            taken.insert(id);
            group[as_group(w)].push_back(id);
            --left;
        }
        check(left == 0, line_no, "enough untaken notes in " + w.at(2));
    } else if (v == "expect") {
        const std::string& what = w.at(1);
        if (what == "inflight") {
            const std::size_t got = inflight();
            check(got == std::stoul(w.at(2)), line_no, "inflight " + w.at(2) + ", v2 has " + std::to_string(got));
        } else if (what == "wakes") {
            const std::size_t got = bus->snapshot().wakes.size();
            check(got == std::stoul(w.at(2)), line_no, "wakes " + w.at(2) + ", v2 has " + std::to_string(got));
        } else if (what == "board-records") {
            const std::size_t got = bus->snapshot().board.size();
            check(got == std::stoul(w.at(2)), line_no, "board records " + w.at(2) + ", v2 has " + std::to_string(got));
        } else if (what == "board-all") {
            const std::string text = bus->board(w.at(2), true);
            const bool want_has = w.at(3) == "has";
            std::size_t wrong = 0;
            for (const auto& id : group[w.at(4)]) {
                if (has_id(text, id) != want_has) ++wrong;
            }
            check(!group[w.at(4)].empty() && wrong == 0, line_no,
                  "board all " + w.at(3) + " " + w.at(4) + ": " + std::to_string(wrong) + " of " +
                      std::to_string(group[w.at(4)].size()) + " wrong");
        } else if (what == "status") {
            const std::string prefix = rest_after(line, 3);
            std::size_t wrong = 0;
            std::string example;
            for (const auto& id : group[w.at(2)]) {
                const std::string st = bus->delivery_status(sender[id], id);
                if (st.rfind(prefix, 0) != 0) {
                    if (wrong++ == 0) example = id + ": \"" + st + "\"";
                }
            }
            check(!group[w.at(2)].empty() && wrong == 0, line_no,
                  "status of " + w.at(2) + " starts \"" + prefix + "\": " + std::to_string(wrong) + " of " +
                      std::to_string(group[w.at(2)].size()) + " do not (first " + example + ")");
        } else if (what == "growth-max") {
            const std::uint64_t now = durable_bytes();
            const std::uint64_t grew = now > mark_bytes ? now - mark_bytes : 0;
            check(grew <= std::stoull(w.at(2)), line_no,
                  "growth at most " + w.at(2) + " bytes, v2 grew " + std::to_string(grew) + " (" +
                      std::to_string(now) + " now)");
        } else {
            SETUP(false, "cases.txt:" + std::to_string(line_no) + ": unknown expectation " + what);
        }
    } else {
        SETUP(false, "cases.txt:" + std::to_string(line_no) + ": unknown op " + v);
    }
}



// A case id is the whole second word. "case W1" does not select "case W10".
bool line_case_id(const std::string& line, std::string& id) {
    const auto w = words(line);
    if (w.size() < 2 || w[0] != "case") return false;
    id = w[1];
    return true;
}

bool case_line_is(const std::string& line, const std::string& id) {
    std::string got;
    return line_case_id(line, got) && got == id;
}

struct W1Recorded {
    int wake_count = 0;
    int expect_wakes = -1;
    int growth_max = -1;
    std::string refusal;
};

// The numbers and the refusal text are the fixture's recorded start, not a second copy.
bool recorded_w1(const std::vector<std::pair<int, std::string>>& lines, W1Recorded& out) {
    bool in = false;
    bool saw_wake = false;
    bool saw_expect = false;
    for (const auto& item : lines) {
        std::string id;
        if (line_case_id(item.second, id)) {
            if (in) break;
            in = id == "W1";
            continue;
        }
        if (!in) continue;
        const auto w = words(item.second);
        if (w.empty()) continue;
        if (!saw_wake && w[0] == "wake" && w.size() >= 4) {
            out.wake_count = std::stoi(w[3]);
            saw_wake = true;
        } else if (out.refusal.empty() && w[0] == "wake-refused") {
            out.refusal = rest_after(item.second, 6);
        } else if (!saw_expect && w[0] == "expect" && w.size() >= 3 && w[1] == "wakes") {
            out.expect_wakes = std::stoi(w[2]);
            saw_expect = true;
        } else if (out.growth_max < 0 && w[0] == "expect" && w.size() >= 3 && w[1] == "growth-max") {
            out.growth_max = std::stoi(w[2]);
        }
    }
    return saw_wake && saw_expect && out.expect_wakes >= 0 && out.growth_max >= 0 && !out.refusal.empty();
}

struct B1Recorded {
    std::string refusal;
    std::vector<std::int64_t> board_records;
    int growth_max = -1;
};

// B1's refusal text, its "expect board-records" counts in order and its growth bound, as recorded.
bool recorded_b1(const std::vector<std::pair<int, std::string>>& lines, B1Recorded& out) {
    bool in = false;
    for (const auto& item : lines) {
        std::string id;
        if (line_case_id(item.second, id)) {
            if (in) break;
            in = id == "B1";
            continue;
        }
        if (!in) continue;
        const auto w = words(item.second);
        if (w.empty()) continue;
        if (out.refusal.empty() && w[0] == "post-refused") {
            out.refusal = rest_after(item.second, 3);
        } else if (w[0] == "expect" && w.size() >= 3 && w[1] == "board-records") {
            out.board_records.push_back(std::stoll(w[2]));
        } else if (out.growth_max < 0 && w[0] == "expect" && w.size() >= 3 && w[1] == "growth-max") {
            out.growth_max = std::stoi(w[2]);
        }
    }
    return !out.refusal.empty() && !out.board_records.empty() && out.growth_max >= 0;
}

bool w1_id_does_not_match_w10() {
    if (!case_line_is("case W1 one-shot wakes", "W1")) return false;
    if (case_line_is("case W10 one-shot wakes", "W1")) return false;
    if (case_line_is("case W11 x", "W1")) return false;
    if (!case_line_is("case W10 x", "W10")) return false;
    using nexus::app::broker::JsonValue;
    JsonValue a = JsonValue::make_object();
    a.set("id", JsonValue::make_string("W1"));
    JsonValue b = JsonValue::make_object();
    b.set("id", JsonValue::make_string("W10"));
    if (!nexus::v1_parity::case_key_is(a, "W1")) return false;
    if (nexus::v1_parity::case_key_is(b, "W1")) return false;
    if (nexus::v1_parity::case_key_is(a, "W10")) return false;
    return true;
}

bool refused_override_fails_load() {
    const auto dir = nexus::v1_parity::v1_parity_work_dir("bus-blob-override-refuse");
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    ec.clear();
    if (!std::filesystem::create_directories(dir, ec) || ec) {
        std::cerr << "override refuse check: cannot make a work directory" << std::endl;
        return false;
    }
    const auto path = dir / "overrides.json";
    {
        std::ofstream out(path);
        out << R"OV({
  "about": "a refused override must fail the load",
  "overrides": [{
    "case": "W1",
    "reason": "a patch may not replace steps",
    "patch": {"steps": []}
  }]
}
)OV";
        if (!out) {
            std::filesystem::remove_all(dir, ec);
            std::cerr << "override refuse check: cannot write the bad file" << std::endl;
            return false;
        }
    }
    using nexus::app::broker::JsonValue;
    JsonValue cases = JsonValue::make_array();
    JsonValue w1 = JsonValue::make_object();
    w1.set("id", JsonValue::make_string("W1"));
    cases.array_val.push_back(std::move(w1));
    JsonValue w10 = JsonValue::make_object();
    w10.set("id", JsonValue::make_string("W10"));
    cases.array_val.push_back(std::move(w10));
    std::string err;
    int named = -1;
    const bool accepted = nexus::v1_parity::apply_case_overrides(
        cases, path, "v1-parity bus-blob", err, named, false);
    std::filesystem::remove_all(dir, ec);
    if (accepted || named != 0) {
        std::cerr << "a patch that replaces steps was accepted" << std::endl;
        return false;
    }
    if (err.find("may not replace steps") == std::string::npos) {
        std::cerr << "refused override: " << err << std::endl;
        return false;
    }
    std::string id;
    if (cases.array_val.size() != 2 || !cases.array_val[1].get_string("id", id) || id != "W10") {
        std::cerr << "refused override changed W10" << std::endl;
        return false;
    }
    return true;
}

} // namespace

// cases.txt keeps v1.0.80's W1 and B1. The loader is JSON, so this builds one case object for each
// from its recorded lines (not a second copy of those numbers), applies overrides.json to both in one
// call (an entry naming a case not given is refused), and rewrites those lines from the patched
// objects. The case id is the whole second word.
bool apply_b1_override(std::vector<std::pair<int, std::string>>& lines, const B1Recorded& start,
                       const nexus::app::broker::JsonValue& got);
bool apply_w1_override(std::vector<std::pair<int, std::string>>& lines, const std::string& cases_path, int& named) {
    using nexus::app::broker::JsonValue;
    W1Recorded start;
    if (!recorded_w1(lines, start)) {
        std::cerr << "W1 recorded start is missing from the fixture" << std::endl;
        return false;
    }
    JsonValue cases = JsonValue::make_array();
    JsonValue w1 = JsonValue::make_object();
    w1.set("id", JsonValue::make_string("W1"));
    w1.set("wake_count", JsonValue::make_int(start.wake_count));
    w1.set("refusal", JsonValue::make_string(start.refusal));
    w1.set("expect_wakes", JsonValue::make_int(start.expect_wakes));
    w1.set("growth_max", JsonValue::make_int(start.growth_max));
    cases.array_val.push_back(std::move(w1));
    B1Recorded b1_start;
    if (!recorded_b1(lines, b1_start)) {
        std::cerr << "B1 recorded start is missing from the fixture" << std::endl;
        return false;
    }
    JsonValue b1 = JsonValue::make_object();
    b1.set("id", JsonValue::make_string("B1"));
    b1.set("refusal", JsonValue::make_string(b1_start.refusal));
    JsonValue records = JsonValue::make_array();
    for (const std::int64_t n : b1_start.board_records) records.array_val.push_back(JsonValue::make_int(n));
    b1.set("board_records", std::move(records));
    b1.set("growth_max", JsonValue::make_int(b1_start.growth_max));
    cases.array_val.push_back(std::move(b1));
    std::string err;
    const auto ov = std::filesystem::path(cases_path).parent_path() / "overrides.json";
    if (!nexus::v1_parity::apply_case_overrides(cases, ov, "v1-parity bus-blob", err, named)) {
        std::cerr << err << std::endl;
        return false;
    }
    const JsonValue& got = cases.array_val[0];
    std::int64_t wake_count = start.wake_count;
    std::int64_t expect_wakes = start.expect_wakes;
    std::int64_t growth_max = start.growth_max;
    got.get_int("wake_count", wake_count);
    got.get_int("expect_wakes", expect_wakes);
    got.get_int("growth_max", growth_max);
    const bool drop_refusal = got.find("refusal") == nullptr;
    const std::string from_wake = " alpha " + std::to_string(start.wake_count) + " ";
    const std::string to_wake = " alpha " + std::to_string(wake_count) + " ";
    const std::string from_expect = "expect wakes " + std::to_string(start.expect_wakes);
    const std::string from_growth = "expect growth-max " + std::to_string(start.growth_max);
    bool in_w1 = false;
    std::vector<std::pair<int, std::string>> out;
    for (const auto& item : lines) {
        const std::string& line = item.second;
        std::string id;
        if (line_case_id(line, id)) {
            in_w1 = id == "W1";
            out.push_back(item);
            continue;
        }
        if (!in_w1) {
            out.push_back(item);
            continue;
        }
        if (drop_refusal && line.rfind("wake-refused ", 0) == 0) continue;
        if (line.rfind("wake ", 0) == 0) {
            std::string rewritten = line;
            const auto at = rewritten.find(from_wake);
            if (at != std::string::npos) rewritten.replace(at, from_wake.size(), to_wake);
            out.emplace_back(item.first, std::move(rewritten));
            continue;
        }
        if (line == from_expect) {
            out.emplace_back(item.first, "expect wakes " + std::to_string(expect_wakes));
            continue;
        }
        if (line == from_growth) {
            out.emplace_back(item.first, "expect growth-max " + std::to_string(growth_max));
            continue;
        }
        out.push_back(item);
    }
    lines.swap(out);
    return apply_b1_override(lines, b1_start, cases.array_val[1]);
}

// B1: with the patched refusal deleted, each post-refused line is one more accepted post (in its own
// group, so the takes stay on b1), and the board-records and growth-max lines take the patched counts.
bool apply_b1_override(std::vector<std::pair<int, std::string>>& lines, const B1Recorded& start,
                       const nexus::app::broker::JsonValue& got) {
    const bool drop_refusal = got.find("refusal") == nullptr;
    std::vector<std::int64_t> want_records = start.board_records;
    if (const auto* r = got.find("board_records"); r != nullptr && r->is_array()) {
        if (r->array_val.size() != want_records.size()) {
            std::cerr << "overrides.json: B1 board_records needs " << want_records.size() << " counts" << std::endl;
            return false;
        }
        for (std::size_t i = 0; i < want_records.size(); ++i) want_records[i] = r->array_val[i].int_val;
    }
    std::int64_t growth_max = start.growth_max;
    got.get_int("growth_max", growth_max);
    const std::string from_growth = "expect growth-max " + std::to_string(start.growth_max);
    bool in_b1 = false;
    std::size_t records_seen = 0;
    int extra = 0;
    std::vector<std::pair<int, std::string>> out;
    for (const auto& item : lines) {
        const std::string& line = item.second;
        std::string id;
        if (line_case_id(line, id)) {
            in_b1 = id == "B1";
            out.push_back(item);
            continue;
        }
        if (!in_b1) {
            out.push_back(item);
            continue;
        }
        if (drop_refusal && line.rfind("post-refused ", 0) == 0) {
            const auto w = words(line);
            out.emplace_back(item.first, "post " + w.at(1) + " 1 as b1r" + std::to_string(++extra));
            continue;
        }
        if (line.rfind("expect board-records ", 0) == 0 && records_seen < want_records.size()) {
            out.emplace_back(item.first, "expect board-records " + std::to_string(want_records[records_seen++]));
            continue;
        }
        if (line == from_growth) {
            out.emplace_back(item.first, "expect growth-max " + std::to_string(growth_max));
            continue;
        }
        out.push_back(item);
    }
    lines.swap(out);
    return true;
}

int main(int argc, char** argv) {
    v1p::card("v1_parity_bus_blob");
    // Delivered mail, wakes and timers keep their body (row 3.1).
    v1p::expected_fail({
        {"M1", "delivered mail keeps its body"},
        {"M2", "delivered mail keeps its body"},
        {"W1", "v1.0.80 refuses the 51st wake; overrides.json accepts it"},
        {"W2", "v1.0.80 refuses the 51st open note; overrides.json accepts it"},
    });
    // The card's own loader checks: a failure is the card's, so the rig's.
    SETUP(w1_id_does_not_match_w10(), "case W1 selected W10");
    SETUP(refused_override_fails_load(), "a refused override was loaded");
    {
    const std::string path = argc > 1 ? argv[1] : BUS_BLOB_CASES;
    std::ifstream in(path);
    SETUP(static_cast<bool>(in), "cannot read " + path);
    std::vector<std::pair<int, std::string>> lines;
    std::string raw;
    for (int n = 1; std::getline(in, raw); ++n) {
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\r')) raw.pop_back();
        if (raw.empty() || raw[0] == '#') continue;
        lines.emplace_back(n, raw);
    }
    int named = 0;
    SETUP(apply_w1_override(lines, path, named), "the W1 override could not be applied");
    Run run;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& [n, line] = lines[i];
        const auto w = words(line);
        if (w[0] == "case") {
            run.begin(w.at(1), rest_after(line, 2));
            continue;
        }
        if (w[0] == "repeat") {
            std::size_t end = i + 1;
            while (end < lines.size() && words(lines[end].second)[0] != "end") ++end;
            const int times = std::stoi(w.at(1));
            for (int t = 0; t < times; ++t) {
                for (std::size_t j = i + 1; j < end; ++j) run.op(lines[j].second, lines[j].first);
            }
            i = end;
            continue;
        }
        run.op(line, n);
    }
    std::printf("bus-blob v1 parity: %zu cases, %d named differences\n", run.case_order.size(), named);
    for (const auto& id : run.case_order) std::printf("  %s %s\n", run.case_ok[id] ? "PASS" : "FAIL", id.c_str());
    }
    return v1p::finish();
}
