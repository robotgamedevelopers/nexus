// Only the process and clock are substitutes. Observe steers on the driver's
// wire independently of delivery receipts and the session's transcript.
#include "app/engine/engine.h"
#include "walk.h"

#include <algorithm>
#include <filesystem>
#include <variant>

using namespace nexus::app;
namespace proto = nexus::app::drivers::proto;

namespace {
#define REQUIRE(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "engine turn walk line %d: %s\n", __LINE__, #expr); return 1; \
} } while (false)

struct Sequence {
    std::size_t size = 0;
    std::string items;
    void append(const std::string& value) {
        if (size++ != 0) items += ", ";
        items += value;
    }
    std::string tla() const { return "<<" + items + ">>"; }
};

std::string owner(bool peer) { return peer ? "\"peer\"" : "\"person\""; }
} // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random random(args.seed);
    bus::ManualClock clock;
    Sequence steers;
    bool valid = true;
    drivers::MockProcessHost host([&](std::string_view line) {
        proto::ServerMessage message;
        if (!proto::decode_server_message(line, message).is_ok()) valid = false;
        if (const auto* steer = std::get_if<proto::Steer>(&message)) {
            if (steer->person || steer->text.find("peer note") == std::string::npos) valid = false;
            steers.append(std::to_string(steer->turn));
        }
        return std::vector<std::string>{};
    });

    engine::EngineConfig cfg;
    cfg.state_dir = std::filesystem::absolute("turn-state").string();
    cfg.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    cfg.repo_root.clear();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    engine::UnifiedServerEngine server(cfg);
    REQUIRE(server.open().ok());
    vault::PqIdentity identity;
    REQUIRE(server.vault().create_seat_identity("beta", "beta", vault::Owner{"made-up-owner"}, identity, true, false).ok());
    auto& bus_engine = server.bus();
    std::uint64_t from = 0, to = 0;
    REQUIRE(bus_engine.add_ai("alpha").ok);
    REQUIRE(bus_engine.add_ai("beta").ok);
    REQUIRE(bus_engine.open_session("alpha", from, "main", "local", true).ok);
    REQUIRE(bus_engine.open_session("beta", to, "main", "local", true).ok);

    drivers::SessionConfig session;
    const auto sid = std::to_string(to);
    session.session_id = sid;
    session.ai_name = "beta";
    session.harness = drivers::Harness::Mock;
    session.binary = "/bin/mock";
    session.project_dir = cfg.state_dir;
    auto& manager = server.drivers();
    REQUIRE(manager.create_or_update_session(session).is_ok());
    REQUIRE(manager.start_driver(sid).is_ok());

    // Exercise both owners, both steer targets and deferred dispatch on every seed.
    const std::vector<std::string> prefix{
        "init", "person", "mail", "defer", "tick", "done", "mail", "done", "mail", "done"};
    std::vector<std::string> records;
    std::size_t queued = 0;
    for (int i = 0; i <= args.steps; ++i) {
        const auto* before = manager.session(sid);
        REQUIRE(before != nullptr);
        const auto turn = before->open_turn;
        std::string op;
        if (static_cast<std::size_t>(i) < prefix.size()) op = prefix[static_cast<std::size_t>(i)];
        else if (random.below(5) == 0) op = "tick";
        else if (turn == 0) op = random.below(2) ? "person" : "mail";
        else if (queued || random.below(2)) op = "done";
        else op = random.below(2) ? "mail" : "defer";

        clock.advance(100);
        if (op == "person") {
            REQUIRE(manager.submit_prompt(sid, "person question", nullptr, false, clock.now_ms()).is_ok());
        } else if (op == "mail" || op == "defer") {
            REQUIRE(bus_engine.set_duty("beta", op == "defer" ? bus::Duty::Available : bus::Duty::On).ok);
            bus::SendRequest request;
            request.from_session = from;
            request.to = "beta";
            request.subject = "question";
            request.body = "peer note " + std::to_string(i);
            REQUIRE(bus_engine.send(request).status.ok);
        } else if (op == "done") {
            proto::Done done;
            done.turn = turn;
            host.enqueue_stdout_all(proto::encode_driver_message(proto::Text{turn, "answer"}));
            host.enqueue_stdout_all(proto::encode_driver_message(done));
        }
        (void)server.tick_bus();
        const auto* snap = manager.session(sid);
        REQUIRE(snap && snap->driver_alive && !snap->driver_down && valid);
        Sequence owners, replies, delivered;
        using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
        for (const auto& entry : snap->transcript) {
            if (entry.kind == Kind::UserPrompt) {
                REQUIRE(entry.turn == owners.size + 1);
                REQUIRE(entry.text.find(entry.peer ? "peer note" : "person question") != std::string::npos);
                owners.append(owner(entry.peer));
            } else if (entry.kind == Kind::AiText) {
                REQUIRE(entry.turn == replies.size + 1 && entry.text == "answer");
                replies.append(owner(entry.peer));
            }
        }
        auto messages = bus_engine.messages_for_session(to);
        std::sort(messages.begin(), messages.end(), [](const auto& a, const auto& b) { return a.seq < b.seq; });
        queued = 0;
        for (const auto& message : messages) {
            if (message.stage == bus::MessageStage::Queued) {
                ++queued;
                continue;
            }
            REQUIRE(message.stage == bus::MessageStage::Delivered);
            const auto start = "turn-" + sid + "-";
            REQUIRE(message.vendor_turn.find(start) == 0);
            const auto number = message.vendor_turn.substr(start.size());
            REQUIRE(!number.empty() && number.find_first_not_of("0123456789") == std::string::npos);
            delivered.append(number);
        }
        const bool flip = args.faulty == "owner" && i == 2;
        records.push_back("[op |-> \"" + op + "\", active |-> " + std::to_string(snap->open_turn) +
            ", nextTurn |-> " + std::to_string(snap->next_turn) +
            ", peer |-> " + walk::boolean(snap->open_turn_is_peer != flip) +
            ", owners |-> " + owners.tla() + ", replies |-> " + replies.tla() +
            ", queued |-> " + std::to_string(queued) + ", delivered |-> " + delivered.tla() +
            ", steers |-> " + steers.tla() + "]");
    }
    return walk::write(args.out, "EngineTurnTraceData", records, "") ? 0 : 1;
}
