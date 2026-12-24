// Trace walk for AppUnsentFile (app/sync/models/AppUnsentFileTrace.tla): a seeded walk over the real WindowSync,
// ServerSync and Store on a memory link. The file is the bytes WindowSync::save_handover gives, as the composer checkpoint
// keeps them, and the commands are gated as app/engine/engine.cpp gate_commands does. After each step both ends are pumped
// until the link is quiet and the code's own state is recorded.
//
//   app_sync_unsent_file_walk SEED STEPS OUT.tla [--faulty-sameline]
//
// --faulty-sameline lets commands go past a file that cannot be written without leaving its lineage (allow_checkpointed_
// commands to the last): a later start from the file gives their numbers out again, and the check must refuse it.
#include "sync.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

constexpr int kMost = 24;   // commands of one world, then a new one starts

struct File {
    store_ns::Bytes bytes;   // empty: none
    sync_ns::CommandCheckpointRange range;
    int line = 0;
    std::vector<int> pend;
};

struct World {
    std::unique_ptr<store_ns::MemFs> fs;
    std::unique_ptr<store_ns::Store> store;
    std::unique_ptr<sync_ns::MemoryChannelPair> link;
    std::unique_ptr<sync_ns::ServerSync> srv;
    std::unique_ptr<sync_ns::WindowSync> win;
    std::uint64_t conn = 1;
    File file;
    sync_ns::CommandCheckpointRange persisted;
    bool kept = true, saved = false, broken = false, unheard = false, faulty = false, fired = false;
    std::map<std::uint64_t, int> lines;               // lineage -> its number, as first seen
    std::map<std::uint64_t, int> pending;             // number -> command, of this window
    std::vector<int> ran = std::vector<int>(kMost, 0);
    std::set<int> lost;
    int pressed = 0;
    int generation = 0;
};

sync_ns::WindowOptions options() {
    sync_ns::WindowOptions o;
    o.client_id = "unsent-file-walk";   // one window's successors: the server keeps their lineages apart by epoch alone
    o.durable_commands = true;
    return o;
}

int line_of(World& w) {
    const auto [at, fresh] = w.lines.emplace(w.win->client_epoch(), static_cast<int>(w.lines.size()) + 1);
    (void)fresh;
    return at->second;
}

bool start(World& w) {
    w.win.reset();
    w.srv.reset();
    w.link.reset();
    w.store.reset();
    const int generation = w.generation + 1;
    const bool faulty = w.faulty, fired = w.fired;
    w = World{};
    w.generation = generation;
    w.faulty = faulty;
    w.fired = fired;
    w.fs = std::make_unique<store_ns::MemFs>();
    if (!store_ns::Store::open(*w.fs, "unsent-walk-" + std::to_string(generation), store_ns::OpenOptions{}, w.store).is_ok())
        return false;
    w.link = std::make_unique<sync_ns::MemoryChannelPair>();
    w.srv = std::make_unique<sync_ns::ServerSync>(*w.store, w.link->server_side());
    w.srv->set_command_handler([&w](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult&) {
        const int p = cmd.payload.at(0);
        ++w.ran.at(static_cast<std::size_t>(p) - 1);
        return tx.put("ran", std::to_string(p), store_ns::Bytes{1});
    });
    if (!w.srv->start().is_ok()) return false;
    w.srv->set_active_connection(w.conn);
    w.win = std::make_unique<sync_ns::WindowSync>(w.link->window_side(), options());
    return true;
}

// engine.cpp gate_commands.
void gate(World& w) {
    if (!w.kept) {
        if (!w.saved) return;
        w.win->rejoin_checkpoint();
        w.persisted = {0, w.win->command_checkpoint_range().acked_through};
        w.kept = true;
        return;
    }
    w.win->allow_checkpointed_commands(w.persisted);
    const auto range = w.win->command_checkpoint_range();
    if (!w.broken || range.last_sequence <= w.persisted.last_sequence) return;
    if (w.faulty) {
        w.win->allow_checkpointed_commands(range);
        w.fired = true;
        return;
    }
    w.kept = !w.win->leave_checkpoint();
    w.saved = false;
}

void take_answers(World& w) {
    for (const auto& result : w.win->take_command_results()) w.pending.erase(result.cmd_seq);
}

bool pump(World& w) {
    for (int i = 0; i < 12; ++i) {
        gate(w);
        if (!w.win->tick().is_ok() || !w.srv->tick().is_ok()) return false;
        take_answers(w);
    }
    if (!w.win->tick().is_ok()) return false;
    take_answers(w);
    if (w.pending.empty()) w.unheard = false;
    return true;
}

void new_link(World& w) {
    w.srv->unbind_connection(w.conn);
    w.srv->set_active_connection(++w.conn);
    for (const char* ch : {sync_ns::kChannelState, sync_ns::kChannelCmd, sync_ns::kChannelBlob}) w.link->drop_channel_queues(ch);
}

std::vector<int> waiting(const World& w) {
    std::vector<int> out;
    for (const auto& [n, p] : w.pending) out.push_back(p);
    return out;
}

bool save(World& w) {
    w.file = File{};
    w.saved = true;
    if (!w.kept) return true;
    if (!w.win->save_handover(w.file.bytes, false).is_ok()) return false;
    w.file.range = w.win->command_checkpoint_range();
    w.file.line = line_of(w);
    w.file.pend = waiting(w);
    w.persisted = w.file.range;
    return true;
}

// The next window, from the file.
bool crash(World& w) {
    std::set<int> had(w.file.pend.begin(), w.file.pend.end());
    for (const int p : waiting(w)) {
        if (had.count(p) == 0 && w.ran[static_cast<std::size_t>(p) - 1] == 0) w.lost.insert(p);
    }
    new_link(w);
    w.win = std::make_unique<sync_ns::WindowSync>(w.link->window_side(), options());
    w.kept = true;
    w.unheard = false;
    w.persisted = {};
    w.pending.clear();
    if (w.file.line == 0) return true;
    if (!w.win->restore_handover(w.file.bytes, true).is_ok()) return false;
    w.persisted = w.win->command_checkpoint_range();
    // The unanswered are the last ones the file has, but for any answered out of turn: their numbers are in its order.
    std::uint64_t n = w.file.range.acked_through;
    for (const int p : w.file.pend) w.pending[++n] = p;
    return true;
}

bool take_over(World& w) {
    store_ns::Bytes bytes;
    if (!w.win->save_handover(bytes, false).is_ok()) return false;
    new_link(w);
    w.win = std::make_unique<sync_ns::WindowSync>(w.link->window_side(), options());
    if (!w.win->restore_handover(bytes, true).is_ok()) return false;
    w.kept = true;
    w.unheard = false;
    w.persisted = {0, w.win->command_checkpoint_range().acked_through};
    return w.broken || save(w);
}

std::string list(const std::vector<int>& values) {
    std::string out = "<<";
    for (std::size_t i = 0; i < values.size(); ++i) out += (i != 0 ? ", " : "") + std::to_string(values[i]);
    return out + ">>";
}

const char* truth(bool value) { return value ? "TRUE" : "FALSE"; }

std::string record(World& w, const char* op) {
    std::string lost = "{";
    for (const int p : w.lost) lost += (lost.size() > 1 ? ", " : "") + std::to_string(p);
    const int line = line_of(w);
    return std::string("[op |-> \"") + op + "\", line |-> " + std::to_string(line) + ", lines |-> " +
           std::to_string(w.lines.size()) + ", last |-> " + std::to_string(w.win->command_checkpoint_range().last_sequence) +
           ", pend |-> " + list(waiting(w)) + ", kept |-> " + truth(w.kept) + ", broken |-> " + truth(w.broken) +
           ", unheard |-> " + truth(w.unheard) + ", pressed |-> " + std::to_string(w.pressed) + ", ran |-> " + list(w.ran) +
           ", lost |-> " + lost + "}, file |-> [line |-> " + std::to_string(w.file.line) + ", last |-> " +
           std::to_string(w.file.range.last_sequence) + ", pend |-> " + list(w.file.pend) + "]]";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: app_sync_unsent_file_walk SEED STEPS OUT.tla [--faulty-sameline]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)));
    const int steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];
    World w;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-sameline") != 0) return 2;
        w.faulty = true;
    }
    std::vector<std::string> records;
    std::map<std::string, int> done;
    if (!start(w) || !pump(w)) return 1;
    records.push_back(record(w, "start"));
    // A faulty walk does the least that shows it: a file, a command it has not, a start from it, and one more.
    std::vector<unsigned> script;
    if (w.faulty) script = {0, 9, 12, 0, 15, 0};
    while (w.faulty ? !script.empty() : static_cast<int>(records.size()) < steps + 1) {
        unsigned roll = static_cast<unsigned>(rng() % 20u);
        if (w.faulty) {
            roll = script.front();
            script.erase(script.begin());
        }
        const char* op = nullptr;
        if (w.pressed == kMost) {
            if (!start(w)) return 1;
            op = "start";
        } else if (roll < 9) {
            const bool deaf = !w.faulty && !w.unheard && rng() % 4u == 0;
            std::uint64_t seq = 0;
            const store_ns::Bytes payload{static_cast<std::uint8_t>(++w.pressed)};
            if (!w.win->send_command("press", payload, &seq).is_ok()) return 1;
            w.pending[seq] = w.pressed;
            if (deaf) {
                // It reaches the server, and the answer is lost on the way back.
                for (int i = 0; i < 3; ++i) {
                    gate(w);
                    if (!w.win->tick().is_ok() || !w.srv->tick().is_ok()) return 1;
                    w.link->drop_channel_queues(sync_ns::kChannelCmd);
                }
                w.unheard = w.ran[static_cast<std::size_t>(w.pressed) - 1] != 0;
            }
            op = "press";
        } else if (roll < 12) {
            if (w.broken) continue;
            if (!save(w)) return 1;
            op = "save";
        } else if (roll < 14) {
            w.broken = !w.broken;
            w.saved = false;
            op = w.broken ? "break" : "mend";
        } else if (roll == 14) {
            new_link(w);
            w.win->on_link_reconnected();
            w.unheard = false;
            op = "relink";
        } else if (roll < 18) {
            if (!crash(w)) return 1;
            op = "crash";
        } else {
            // engine.cpp save_handover: the file written, or left, or no handover.
            if (w.kept && !w.broken && !save(w)) return 1;
            if (w.kept && w.broken && !w.faulty) {
                w.win->allow_checkpointed_commands(w.persisted);
                w.kept = !w.win->leave_checkpoint();
            }
            if (w.kept && w.broken) continue;
            if (!take_over(w)) return 1;
            op = "takeover";
        }
        if (!pump(w)) return 1;
        ++done[op];
        records.push_back(record(w, op));
    }
    if (w.faulty && !w.fired) {
        std::fprintf(stderr, "unsent_file_walk: the fault never fired\n");
        return 1;
    }
    if (!w.faulty && steps >= 100) {
        for (const char* op : {"press", "save", "break", "mend", "relink", "crash", "takeover"}) {
            if (done[op] == 0) {
                std::fprintf(stderr, "unsent_file_walk: no %s in %d steps\n", op, steps);
                return 1;
            }
        }
    }
    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (f == nullptr) return 1;
    std::string mod = out_path;
    if (const auto slash = mod.find_last_of("/\\"); slash != std::string::npos) mod = mod.substr(slash + 1);
    if (const auto dot = mod.find('.'); dot != std::string::npos) mod = mod.substr(0, dot);
    std::fprintf(f, "---- MODULE %s ----\nEXTENDS Sequences, Integers\nTrace == <<\n", mod.c_str());
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) return 1;
    std::printf("unsent_file_walk: seed %s records %zu%s\n", argv[1], records.size(), w.faulty ? " (faulty)" : "");
    return 0;
}
