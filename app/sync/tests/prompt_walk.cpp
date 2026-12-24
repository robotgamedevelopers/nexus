// Exercise the serial claim/complete protocol and publish independent
// driver queue snapshots. Only the inputs and callback logs live here.
#include "fs.h"
#include "prompt_outbox.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {
namespace db = nexus::app::store;
using namespace nexus::app::sync;
using Id = std::uint64_t;
using Prompts = std::vector<std::string>;

template<class T>
void sequence(std::ostream& out, const std::vector<T>& items) {
    out << "<<";
    for (std::size_t i = 0; i < items.size(); ++i) out << (i ? "," : "") << items[i];
    out << ">>";
}

bool valid(const PromptOutboxRecord& r) {
    return r.session_id == "1" && r.cmd_seq == r.enqueue_seq && r.prompt == std::to_string(r.cmd_seq)
        && r.request_id == make_prompt_request_id("window", 1, r.cmd_seq);
}

struct Walk {
    db::MemFs fs;
    std::unique_ptr<db::Store> store;
    std::vector<Id> claims, reports;
    std::optional<PromptOutboxRecord> claimed;
    Id sent = 0;
    bool retry = false;

    bool reopen() {
        store.reset();
        return db::Store::open(fs, "prompt", db::OpenOptions{}, store).is_ok();
    }

    bool apply(const std::string& op, const Prompts& input, bool silent) {
        if (op == "enqueue") {
            SyncCommand cmd;
            cmd.client_id = "window";
            cmd.client_epoch = 1;
            cmd.cmd_seq = ++sent;
            std::string request;
            return store->transact([&](db::Transaction& tx) {
                return enqueue_prompt_in_tx(tx, cmd, {"1", std::to_string(sent)}, request);
            }).is_ok();
        }
        if (op == "claim") {
            if (claimed || !claim_next_queued_prompt(*store, claimed).is_ok()) return false;
            if (claimed) {
                if (!valid(*claimed) || claimed->state != PromptOutboxState::Dispatching) return false;
                claims.push_back(claimed->cmd_seq);
            }
            return true;
        }
        if (op == "complete") {
            if (!claimed || !complete_dispatching_prompt(*store, claimed->store_key).is_ok()) return false;
            claimed.reset();
            return true;
        }
        if (op == "publish") {
            SessionProjectionInput projection;
            projection.session_id = 1;
            projection.queued_person_prompts = input;
            return publish_session_projection(*store, projection).is_ok();
        }
        if (!reopen()) return false;
        bool called = false;
        const auto status = recover_prompt_outbox(*store, [&](const PromptOutboxRecord& r) {
            called = true;
            if (!valid(r) || !store->get(kKindPromptOutbox, r.store_key)) return db::Status::failed("missing row");
            if (op == "fail") return db::Status::failed("status write failed");
            if (!silent) reports.push_back(r.cmd_seq);
            return db::Status::ok();
        });
        retry = op == "fail";
        if (retry) return called && !status.is_ok();
        claimed.reset();
        return status.is_ok();
    }

    // The engine's drainer over every waiting row: each row it gives out is a claim (after the first, the end of the
    // row before it too), and its return is the end of the last. With `refuse`, the outcome of the second row it gives
    // out (or the only one) cannot be stored: the drainer must stop there and leave that row for recovery.
    bool drain(std::ostream& out, bool refuse, int& records) {
        std::size_t waiting = 0;
        for (const auto& row : store->list(kKindPromptOutbox, "p/")) {
            PromptOutboxRecord r;
            if (!decode_prompt_outbox_record(row.value, r)) return false;
            waiting += r.state == PromptOutboxState::Queued ? 1u : 0u;
        }
        const std::size_t refused = !refuse ? 0 : waiting < 2 ? waiting : 2;
        std::size_t given = 0;
        bool good = true;
        const auto record = [&](const char* op) {
            out << ",\n";
            ++records;
            return observe(out, op, {});
        };
        const auto status = drain_prompt_outbox(*store, [&](const PromptOutboxRecord& r) {
            good = good && valid(r);
            claims.push_back(r.cmd_seq);
            good = record(given++ == 0 ? "claim" : "next") && good;
            return PromptDispatchOutcome{};
        }, [&](const PromptOutboxRecord& r, const PromptDispatchOutcome&) {
            // A drainer that gives out more rows than were waiting would never end.
            if (given > waiting) {
                good = false;
                return db::Status::failed("more rows than were waiting");
            }
            if (given != refused) return db::Status::ok();
            claimed = r;
            return db::Status::failed("the outcome was not stored");
        });
        if (!good || status.is_ok() != (refused == 0)) return false;
        if (given == 0) return true;
        retry = refused != 0;
        return record(retry ? "fail" : "complete");
    }

    bool observe(std::ostream& out, const std::string& op, const Prompts& input) const {
        std::vector<Id> pending;
        Id active = 0;
        for (const auto& row : store->list(kKindPromptOutbox, "p/")) {
            PromptOutboxRecord r;
            if (!decode_prompt_outbox_record(row.value, r) || !valid(r)) return false;
            if (r.state == PromptOutboxState::Queued) pending.push_back(r.cmd_seq);
            else if (active == 0) active = r.cmd_seq;
            else return false;
        }
        Prompts queue;
        if (const auto row = store->get(kKindSessionPromptQueue, "1")) {
            if (!decode_session_prompt_queue(row->value, queue) || queue.empty()) return false;
        }
        out << "[op |-> \"" << op << "\", input |-> ";
        sequence(out, input);
        out << ", observed |-> [pending |-> ";
        sequence(out, pending);
        out << ", active |-> " << active << ", retry |-> " << (retry ? "TRUE" : "FALSE")
            << ", claims |-> ";
        sequence(out, claims);
        out << ", reports |-> ";
        sequence(out, reports);
        out << ", queue |-> ";
        sequence(out, queue);
        out << "]]";
        return out.good();
    }
};
}  // namespace

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) return 1;
    const std::string fault = argc == 5 ? argv[4] : "";
    const bool silent = fault == "--faulty-silent";
    const bool early = fault == "--faulty-complete";
    if (argc == 5 && !silent && !early) return 1;
    std::mt19937 rng(static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    std::ofstream out(argv[3]);
    out << "---- MODULE AppPromptTraceData ----\nTrace == <<\n";
    Walk w;
    if (!w.reopen() || !w.observe(out, "start", {})) return 1;
    const std::vector<std::string> prefix{"enqueue", "enqueue", "claim", "publish", "fail", "recover",
                                          "claim", "complete", "publish", "claim"};
    const std::vector<Prompts> snapshots{{}, {"1"}, {"1", "2"}, {"2", "1"}, {"1", "1", "2"}};
    int records = 1;
    for (int n = 0; records <= steps; ++n) {
        if (n > steps * 10) return 1;
        const auto i = static_cast<std::size_t>(n);
        std::vector<std::string> choices{"enqueue", "enqueue", "publish", "recover"};
        if (w.retry) choices = {"recover", "fail"};
        else if (w.claimed) choices.insert(choices.end(), {"complete", "fail"});
        else choices.insert(choices.end(), {"claim", "claim", "drain", "drain_refused"});
        auto op = i < prefix.size() ? prefix[i] : choices[rng() % choices.size()];
        // Negative trace only: use the stale key to erase the uncertain row.
        if (early && w.retry) op = "complete";
        if (!early && w.retry && op != "recover" && op != "fail") return 1;
        if (op == "drain" || op == "drain_refused") {
            if (!w.drain(out, op == "drain_refused", records)) return 1;
            continue;
        }
        Prompts input;
        if (op == "publish") input = snapshots[i == 3 ? 4 : i == 8 ? 0 : rng() % snapshots.size()];
        out << ",\n";
        if (!w.apply(op, input, silent) || !w.observe(out, op, input)) return 1;
        ++records;
    }
    out << "\n>>\n====\n";
    out.close();
    if (!out) return 1;
    std::printf("prompt_walk: records %d\n", records);
    return 0;
}
