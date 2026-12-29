// Trace walk: a seeded random walk of the person's prompts, new sessions, closes and loads through the real engine, its
// bus, driver manager and store (app/engine/session_life.cpp), for TLC to check against engine/models/EngineSessionLife.tla
// (EngineSessionLifeTrace.tla). At random a sync of the store fails somewhere in a close or a load: the server is then
// opened again on what was durable, as after a crash, and the act is done again. Memory store, mock drivers, no clock.
//
//   app_engine_session_life_walk <seed> <steps> <out.tla> [--faulty-revive]
//
// The fault, which TLC must reject: a session is archived in the bus alone, its driver and queue left as they are.
#include "desktop_test_harness.h"
#include "app/sync/session_action.h"
#include "core/tests/walk.h"

#include <cstring>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr std::uint64_t kMaxId = 24;
constexpr std::size_t kMaxQueue = 3;

class Walk {
public:
    Walk(const walk::Args& args) : rng_(args.seed), faulty_(args.faulty == "revive") {
        write_roster_fixtures(state_.path, R"({"version":2,"ais":[{"name":"ada","accounts":["fixture"],"admin":true}]})");
        config_.state_dir = state_.path.string();
        config_.repo_root = NEXUS_REPO_ROOT;
        config_.day1_bridge_nova_clis = false;
        config_.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d3";
        config_.clock_override = &clock_;
        config_.driver_process_host_override = &host_;
        config_.store_fs_override = &mem_;
        config_.local_roster_window = true;
        // A sync fails when the countdown the walk armed runs out.
        mem_.set_step_observer([this](const char* what, const std::string&) {
            if (std::strstr(what, "sync") == nullptr || armed_ == 0) return;
            if (--armed_ == 0) {
                mem_.fail_next_sync();
                fired_ = true;
            }
        });
        open();
        require(open_ids().size() == 1 && *open_ids().begin() == 1, "the AI starts with session 1");
        record("start", 0, false);
    }

    void run(int steps) {
        while (static_cast<int>(records_.size()) <= steps) step();
        server_->stop_sync_channel();
    }

    // Closes of the last session, loads, and both cut short were seen; or the fault fired.
    bool seen() const { return faulty_ ? fault_fired_ : last_closed_ && cut_close_ && cut_load_ && said_ && handed_on_ && cut_new_; }
    const std::vector<std::string>& records() const { return records_; }

private:
    void open() {
        link_ = std::make_unique<sync::MemoryChannelPair>();
        server_ = std::make_unique<engine::UnifiedServerEngine>(config_);
        const auto opened = server_->open();
        if (!opened.ok()) throw std::runtime_error("open the server: " + opened.what);
        require(server_->start_sync_channel(link_->server_side()).ok(), "start the sync channel");
        window_ = std::make_unique<sync::WindowSync>(link_->window_side());
        pump();
        require(window_->ready(), "the window is ready");
    }
    void pump() {
        for (int n = 0; n < 8; ++n) {
            server_->pump_sync();
            require(window_->tick().is_ok(), "window tick");
        }
    }
    std::string sid(std::uint64_t id) const { return std::to_string(id); }
    const drivers::SessionSnapshot& snap(std::uint64_t id) const {
        const auto* s = server_->drivers().session(sid(id));
        require(s != nullptr, "the server holds the session");
        return *s;
    }
    std::set<std::uint64_t> sessions(bool archived) const {
        std::set<std::uint64_t> out;
        for (const auto& s : server_->bus().snapshot().sessions) {
            if (s.archived == archived) out.insert(s.id);
        }
        return out;
    }
    std::set<std::uint64_t> open_ids() const { return sessions(false); }
    std::uint64_t pick(const std::set<std::uint64_t>& ids) {
        auto it = ids.begin();
        std::advance(it, rng_.below(static_cast<unsigned>(ids.size())));
        return *it;
    }

    // Sends the command, has it stored, and carries it out; true when the server had to be opened again in between.
    bool act(const char* command, const store::Bytes& payload, bool may_cut) {
        require(window_->send_command(command, payload).is_ok(), "send");
        require(window_->tick().is_ok(), "window tick");
        require(server_->server_sync()->tick().is_ok(), "the command is stored");
        fired_ = false;
        if (may_cut && rng_.below(2) == 0) armed_ = 1 + rng_.below(9);
        (void)server_->tick_bus();
        armed_ = 0;
        if (!fired_) {
            pump();
            return false;
        }
        server_->stop_sync_channel();
        server_->close();
        server_.reset();
        mem_.clear_faults();
        mem_.clean_reboot();
        open();
        pump();
        return true;
    }

    void step() {
        const auto open = open_ids();
        const auto archived = sessions(true);
        const std::uint64_t made = open.size() + archived.size();
        switch (rng_.below(9)) {
            case 0:
                if (made >= kMaxId || open.size() > 3) return;
                {
                    // As Command-N: like one that is open, with an opening prompt.
                    const bool cut = act(sync::kCmdSessionNew,
                                         sync::encode_new_session_payload({"ada", sid(pick(open)), "", "begin"}), true);
                    cut_new_ = cut_new_ || cut;
                    return record("make", 0, cut);
                }
            case 1: case 2: case 3: {
                const auto id = pick(open);
                if (snap(id).queue.size() >= kMaxQueue) return;
                (void)act(sync::kCmdSessionSubmitPrompt,
                          sync::encode_submit_prompt_payload({sid(id), "p" + std::to_string(++prompts_)}), false);
                return record("send", id, false);
            }
            case 4: case 5: case 6: {
                const auto id = pick(open);
                const bool last = open.size() == 1;
                if (last && made >= kMaxId) return;
                bool waits = false, mail = false;
                for (const auto& p : snap(id).queue) (p.is_peer ? mail : waits) = true;
                if (faulty_ && waits && !last) {
                    require(server_->bus().archive_session(id).ok, "archive in the bus alone");
                    pump();
                    fault_fired_ = true;
                    return record("close", id, false);
                }
                const bool cut = act(sync::kCmdSessionClose, sync::encode_session_action_payload({sid(id), ""}), true);
                last_closed_ = last_closed_ || last;
                cut_close_ = cut_close_ || cut;
                said_ = said_ || waits;
                handed_on_ = handed_on_ || mail;
                return record("close", id, cut);
            }
            case 7: {
                // As the bus gives a driver at work another AI's message.
                const auto id = pick(open);
                if (snap(id).open_turn == 0 || snap(id).queue.size() >= kMaxQueue) return;
                require(server_->drivers().submit_prompt(sid(id), "mail " + std::to_string(++prompts_), nullptr, true).is_ok(),
                        "mail");
                pump();
                return record("mail", id, false);
            }
            default: {
                if (archived.empty()) return;
                const auto id = pick(archived);
                const bool cut = act(sync::kCmdSessionLoad, sync::encode_session_action_payload({sid(id), ""}), true);
                cut_load_ = cut_load_ || cut;
                return record("load", id, cut);
            }
        }
    }

    static std::string set_of(const std::set<std::uint64_t>& ids) {
        std::string out = "{";
        for (const auto id : ids) out += (out.size() > 1 ? ", " : "") + std::to_string(id);
        return out + "}";
    }

    void record(const std::string& op, std::uint64_t id, bool cut) {
        const auto open = open_ids();
        const auto archived = sessions(true);
        std::set<std::uint64_t> turn, down;
        std::string q = "<<", said = "<<";
        for (std::uint64_t k = 1; k <= kMaxId; ++k) {
            std::string waits = "<<";
            std::size_t listed = 0;
            if (open.count(k) != 0 || archived.count(k) != 0) {
                const auto& s = snap(k);
                if (s.open_turn != 0) turn.insert(k);
                if (s.driver_down) down.insert(k);
                for (const auto& p : s.queue) waits += std::string(waits.size() > 2 ? ", " : "") + (p.is_peer ? "\"m\"" : "\"p\"");
                for (const auto& t : s.transcript) {
                    if (t.text.rfind("Not sent:", 0) != 0) continue;
                    for (auto at = t.text.find("\n\u2022"); at != std::string::npos; at = t.text.find("\n\u2022", at + 1)) ++listed;
                }
            }
            q += (k > 1 ? ", " : "") + waits + ">>";
            said += (k > 1 ? ", " : "") + std::to_string(listed);
        }
        // What a window is shown is what is open.
        std::set<std::uint64_t> shown;
        for (const auto& r : window_->list("roster")) {
            if (r.key.rfind("session:", 0) == 0) shown.insert(std::strtoull(r.key.c_str() + 8, nullptr, 10));
        }
        // The cursor keeps a session's facts while it is open, and none after; and it agrees with the bus on a stop.
        for (const auto k : shown) {
            require(server_->store().get(sync::kKindSessionInfo, sid(k)).has_value() || faulty_, "an open session has its facts");
        }
        require(server_->cursor_engine().stopped("ada") == server_->bus().stopped("ada") || faulty_,
                "the cursor and the bus agree on whether the AI is stopped");
        for (const auto& r : server_->store().list(sync::kKindSessionInfo)) shown.insert(std::strtoull(r.key.c_str(), nullptr, 10));
        records_.push_back("[op |-> \"" + op + "\", id |-> " + std::to_string(id) + ", cut |-> " + walk::boolean(cut) +
                           ", open |-> " + set_of(open) + ", arch |-> " + set_of(archived) + ", listed |-> " + set_of(shown) +
                           ", turn |-> " + set_of(turn) + ", down |-> " + set_of(down) +
                           ", stopped |-> " + walk::boolean(server_->bus().stopped("ada")) + ", q |-> " + q +
                           ">>, said |-> " + said + ">>]");
    }

    walk::Random rng_;
    bool faulty_;
    Scratch state_{"nexus-session-life-walk"};
    store::MemFs mem_;
    drivers::MockProcessHost host_;
    bus::ManualClock clock_;
    engine::EngineConfig config_;
    std::unique_ptr<sync::MemoryChannelPair> link_;
    std::unique_ptr<engine::UnifiedServerEngine> server_;
    std::unique_ptr<sync::WindowSync> window_;
    unsigned armed_ = 0;
    bool fired_ = false;
    std::size_t prompts_ = 0;
    bool last_closed_ = false, cut_close_ = false, cut_load_ = false, said_ = false, handed_on_ = false, cut_new_ = false, fault_fired_ = false;
    std::vector<std::string> records_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    try {
        // A walk that never did what its check is about would pass for the wrong reason: the seed's next are tried.
        const auto seed = args.seed;
        for (std::uint32_t attempt = 0; attempt < 20; ++attempt) {
            args.seed = seed * 100 + attempt;
            Walk one(args);
            one.run(args.steps);
            if (!one.seen()) continue;
            const bool written = walk::write(args.out, "EngineSessionLifeTraceData", one.records(),
                                             "TraceMaxId == " + std::to_string(kMaxId));
            return written ? 0 : 1;
        }
        std::cerr << "no walk from seed " << seed << " did what its check is about\n";
    } catch (const std::exception& error) {
        std::cerr << "engine_session_life_walk: " << error.what() << '\n';
    }
    return 1;
}
