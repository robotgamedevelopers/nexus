#include "wire.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

class Rng {
public:
    explicit Rng(std::uint32_t seed) : eng_(seed) {}
    unsigned below(unsigned n) { return static_cast<unsigned>(eng_() % n); }
private:
    std::mt19937 eng_;
};

store_ns::Bytes bytes_of(const std::string& s) { return store_ns::Bytes(s.begin(), s.end()); }

bool verify_replica_matches(const store_ns::Store& store, const sync_ns::WindowSync& win) {
    if (win.applied_seq() != store.seq()) return false;
    for (const auto& [kind, sv] : store.disk_kinds()) {
        (void)sv;
        auto expected = store.list(kind);
        auto got = win.list(kind);
        if (expected.size() != got.size()) return false;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            if (expected[i].kind != got[i].kind || expected[i].key != got[i].key ||
                expected[i].version != got[i].version || expected[i].value != got[i].value) {
                return false;
            }
        }
    }
    return true;
}

bool write_trace(const std::string& path, const std::vector<std::string>& records) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "---- MODULE AppSyncTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), (i + 1 < records.size()) ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    bool ok = std::fclose(f) == 0;
    std::printf("records %zu\n", records.empty() ? 0 : records.size() - 1);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::uint32_t seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    int steps = std::atoi(argv[2]);
    std::string out_path = argv[3];
    std::string faulty = (argc > 4 && std::strncmp(argv[4], "--faulty-", 9) == 0) ? (argv[4] + 9) : "";
    bool faulty_dup = faulty == "dupcmd";
    if (!faulty.empty() && !faulty_dup) return 2;

    Rng rng(seed);
    store_ns::MemFs fs;
    store_ns::OpenOptions s_opt;
    s_opt.max_history_entries = 6;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "walk", s_opt, store).is_ok()) return 1;

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions srv_opt;
    srv_opt.max_chunk_bytes = 256;
    sync_ns::ServerSync server(*store, channels.server_side(), srv_opt);

    std::uint64_t exec_fault_offset = 0;
    server.set_command_handler([](const sync_ns::SyncCommand& cmd, store_ns::Store& st) {
        sync_ns::CommandResult res;
        res.cmd_seq = cmd.cmd_seq;
        auto status = st.transact([&](store_ns::Transaction& tx) {
            return tx.put("cmds", "k-" + std::to_string(cmd.cmd_seq), cmd.payload);
        });
        res.accepted = status.is_ok();
        res.code = status.is_ok() ? 0u : 1u;
        return res;
    });
    if (!server.start().is_ok()) return 1;

    sync_ns::WindowOptions win_opt;
    win_opt.client_id = "w-walk";
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);

    std::uint64_t ver_refused = 0;
    std::uint64_t oo_prior = 0;
    std::vector<std::string> records;
    auto emit = [&](const std::string& op) {
        records.push_back("[op |-> \"" + op +
                          "\", srvSeq |-> " + std::to_string(store->seq()) +
                          ", winApplied |-> " + std::to_string(win->applied_seq()) +
                          ", execCmds |-> " + std::to_string(server.executed_cmds() + exec_fault_offset) +
                          ", dedupCmds |-> " + std::to_string(server.deduped_cmds()) +
                          ", snapshots |-> " + std::to_string(server.snapshots_sent()) +
                          ", deltas |-> " + std::to_string(server.deltas_sent()) +
                          ", ooRefused |-> " + std::to_string(oo_prior + win->out_of_order_refusals()) +
                          ", verRefused |-> " + std::to_string(ver_refused) + "]");
    };

    auto pump_sync = [&]() -> bool {
        for (int i = 0; i < 6; ++i) {
            if (!win->tick().is_ok()) return false;
            if (!server.tick().is_ok()) return false;
            if (!win->tick().is_ok()) return false;
        }
        return true;
    };

    emit("start");
    if (!pump_sync()) return 1;
    emit("sync");

    std::uint64_t val_counter = 1;
    for (int s = 0; s < steps; ++s) {
        if (faulty_dup && s == 0) {
            win->send_command("bump", bytes_of("first"), nullptr);
            pump_sync();
            ++exec_fault_offset;  // faulty server fails to dedup retried cmd!
            emit("dedup");
            continue;
        }

        unsigned act = rng.below(10);
        if (act < 3) {
            std::string key = "k" + std::to_string(rng.below(4));
            if (!store->transact([&](store_ns::Transaction& tx) {
                    if (rng.below(5) == 0) return tx.erase("cards", key);
                    return tx.put("cards", key, bytes_of("v-" + std::to_string(val_counter++)));
                }).is_ok()) return 1;
            emit("commit");
        } else if (act < 5) {
            if (!pump_sync()) return 1;
            if (!verify_replica_matches(*store, *win)) return 1;
            emit("sync");
        } else if (act == 5) {
            if (!store->compact().is_ok()) return 1;
            emit("compact");
        } else if (act == 6) {
            std::uint64_t cmd_seq = 0;
            if (!win->send_command("cmd", bytes_of("arg-" + std::to_string(s)), &cmd_seq).is_ok()) return 1;
            if (!pump_sync()) return 1;
            emit("cmd");

            // Replay exact same cmd_seq frame over sync.cmd -> server must dedup!
            store_ns::Writer wr;
            wr.str(win_opt.client_id);
            wr.u64(cmd_seq);
            wr.str("cmd");
            wr.bytes(bytes_of("arg-" + std::to_string(s)));
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, wr.out());
            channels.inject_window_to_server(sync_ns::kChannelCmd, frame);
            if (!pump_sync()) return 1;
            emit("dedup");
        } else if (act == 7) {
            // Inject stale/gapped DeltaBatch -> window must refuse OutOfOrder
            store_ns::Writer wd;
            wd.u64(win->applied_seq() + 2);
            wd.u64(win->applied_seq() + 3);
            wd.u32(0);
            store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, wd.out());
            channels.inject_server_to_window(sync_ns::kChannelState, frame);
            if (!win->tick().is_ok()) return 1;
            emit("oo");
            if (!pump_sync()) return 1;
            emit("sync");
        } else if (act == 8) {
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            oo_prior += win->out_of_order_refusals();
            win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opt);
            if (!win->restore_handover(ho).is_ok()) return 1;
            emit("handover");
            if (!pump_sync()) return 1;
            emit("sync");
        } else {
            sync_ns::SyncVersion bad_ver;
            bad_ver.wire_major = 2;
            bad_ver.min_reader_major = 2;
            sync_ns::WindowOptions bad_opt;
            bad_opt.version = bad_ver;
            sync_ns::MemoryChannelPair tmp_pair;
            sync_ns::WindowSync tmp_win(tmp_pair.window_side(), bad_opt);
            store_ns::Bytes ho;
            if (!win->save_handover(ho).is_ok()) return 1;
            if (tmp_win.restore_handover(ho).code != sync_ns::Code::VersionMismatch) return 1;
            ++ver_refused;
            emit("verfail");
        }
    }

    if (!pump_sync()) return 1;
    if (!verify_replica_matches(*store, *win)) return 1;
    emit("sync");

    return write_trace(out_path, records) ? 0 : 1;
}
