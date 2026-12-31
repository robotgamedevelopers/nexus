// Trace walk: a seeded walk of /merge's durable record (app/engine/merge_close_all.cpp) through the real window,
// server, drivers and store, for TLC to check against app/engine/models/EngineMerge.tla (EngineMergeTrace.tla).
// One walk merges the AI's one session and follows one ending, chosen by the seed: 1, its summary completes;
// 2, /clear ends it; 3, archiving the merged session fails it; 4, a crash mid-merge resumes the pass. A second
// session has no model path to be made on, so every walk merges the one session the AI starts with; /close all
// has no model path either, and the desktop test (engine_desktop_merge_close_all_test.cpp) walks it instead.
//
//   app_engine_merge_walk <seed> <steps> <out.tla>
//
// The mock holds every prompt: nothing answers on its own. Releasing the hold answers the summary pass; the two
// prompts typed before the merge stay queued behind the open turn until a stop drops them. A restart that finds a
// driver queue behind (the held prompt requeued by a completion, the dropped prompt requeued by a failure) is
// checked by the walk itself instead of recorded: the engine's recovery may deliver the queue into a turn, which
// the record model does not track. Every other restart is a record TLC checks.
#include "desktop_test_harness.h"

#include "desktop_send.h"
#include "app/engine/merge_record.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"
#include "core/tests/walk.h"

#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;

constexpr char kResult[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
constexpr std::uint64_t kMaxId = 3;
constexpr int kAttempts = 20;
constexpr int kCutTries = 5;

class Walk {
public:
    Walk(walk::Args args, int saga)
        : rng_(args.seed)
        , saga_(saga)
        , host_{[this](const std::string&, std::string_view line) -> std::vector<std::string> {
            if (line.find("\"interrupt\"") != std::string_view::npos) {
                ++interrupts_;
                return {kResult};
            }
            if (line.find("--- the merged transcript ---") != std::string_view::npos) {
                if (released_) return {make_text_delta("Standing work stands thus."), kResult};
                return {make_text_delta("working ")};
            }
            if (line.find("\"role\":\"user\"") == std::string_view::npos) return {};
            prompts_.emplace_back(line);
            return {make_text_delta("working ")};
        }} {
        write_roster_fixtures(state_.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
        const auto dir = state_.path / "nexus-config";
        fs::create_directories(dir);
        write_fixture(dir / "accounts.json",
                      R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
        store_claude_fixture_tokens(dir);
        mem_.set_step_observer([this](const char* what, const std::string&) {
            if (std::strstr(what, "sync") == nullptr || armed_ == 0) return;
            if (--armed_ == 0) {
                mem_.fail_next_sync();
                fired_ = true;
            }
        });
        open_server();
        require(open_ids() == std::set<std::uint64_t>{1}, "the AI starts with session 1");
        record("start", 0);
    }

    bool run() {
        send("one");
        send("two");
        if (saga_ == 3) {
            for (int t = 0; t < kCutTries; ++t) {
                const int fate = cutmerge();
                if (fate == kRecorded) break;
                if (fate == kAbandon) return false;
            }
            if (!cutresumed_) return false;
            answer();
            restart();
            tick();
            tick();
            tick();
            return cutresumed_ && completed_ && kept2_;
        }
        merge();
        hold();
        if (saga_ == 0) {
            loadback(1);
            answer();
            tick();
            tick();
            restart();
            restart();
            return merged_ && held_ && loaded_ && completed_ && kept1_ && kept2_;
        }
        if (saga_ == 1) {
            clear_merge();
            restart();
            tick();
            tick();
            return merged_ && held_ && cleared_ && kept1_;
        }
        losenew();
        tick();
        tick();
        tick();
        restart();
        return merged_ && held_ && failed_ && gaveonce_ && stillonce_;
    }

    const std::vector<std::string>& records() const { return records_; }

private:
    void open_server() {
        config_.state_dir = state_.path.string();
        config_.game_dir = NEXUS_REPO_ROOT;
        config_.day1_bridge_nova_clis = false;
        config_.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d4";
        config_.clock_override = &clock_;
        config_.driver_process_host_override = &host_;
        config_.local_roster_window = true;
        config_.store_fs_override = &mem_;
        server_ = std::make_unique<engine::UnifiedServerEngine>(config_);
        const auto opened = server_->open();
        if (!opened.ok()) std::cerr << opened.what << '\n';
        require(opened.ok(), "open the server");
        desktop_ = std::make_unique<Desktop>(*server_, config_);
        desktop_->select(desktop_->tab("alpha"));
    }

    void teardown() {
        desktop_.reset();
        server_->close();
        server_.reset();
    }

    void reopen(bool crashed) {
        teardown();
        if (crashed) {
            mem_.clear_faults();
            mem_.clean_reboot();
        }
        ++restarts_;
        open_server();
        desktop_->pump();
    }

    const drivers::SessionSnapshot* snap(std::uint64_t id) const {
        return server_->drivers().session(std::to_string(id));
    }

    std::set<std::uint64_t> sessions(bool archived) const {
        std::set<std::uint64_t> out;
        for (const auto& s : server_->bus().snapshot().sessions) {
            if (s.archived == archived) out.insert(s.id);
        }
        return out;
    }

    std::set<std::uint64_t> open_ids() const { return sessions(false); }
    bool is_open(std::uint64_t id) const { return open_ids().count(id) != 0; }

    bool read_record(engine::MergeRecord& rec) const {
        const auto listed = server_->store().list(engine::kMergeRecordKind);
        if (listed.empty()) return false;
        require(listed.size() == 1, "one merge record at most");
        require(engine::decode_merge_record(store::ByteSpan(listed.front().value), rec),
                "the merge record decodes");
        return true;
    }

    std::string phase_now() const {
        engine::MergeRecord rec;
        if (!read_record(rec)) return "none";
        switch (rec.phase) {
            case engine::MergePhase::Merging: return "merging";
            case engine::MergePhase::Summarizing: return "summarizing";
            case engine::MergePhase::Done: return "done";
            case engine::MergePhase::Failed: return "failed";
        }
        return "none";
    }

    static std::string set_of(const std::set<std::uint64_t>& ids) {
        std::string out = "{";
        for (const auto id : ids) out += (out.size() > 1 ? ", " : "") + std::to_string(id);
        return out + "}";
    }

    // Everything record() reads, as text. Side-effect free: settling calls it until it stops changing.
    std::string describe() const {
        engine::MergeRecord rec;
        const bool has = read_record(rec);
        std::set<std::uint64_t> src;
        std::map<std::uint64_t, std::size_t> dropped;
        if (has) {
            for (const auto& source : rec.sources) {
                src.insert(source.id);
                dropped[source.id] = source.dropped.size();
            }
        }
        std::set<std::uint64_t> turn;
        std::string queued = "<<", dropped_text = "<<";
        for (std::uint64_t k = 1; k <= kMaxId; ++k) {
            const auto* s = snap(k);
            if (s != nullptr && s->open_turn != 0) turn.insert(k);
            const std::size_t q = (s == nullptr) ? 0 : s->queue.size();
            const std::size_t d = dropped.count(k) != 0 ? dropped[k] : 0;
            queued += (k > 1 ? ", " : "") + std::to_string(q);
            dropped_text += (k > 1 ? ", " : "") + std::to_string(d);
        }
        queued += ">>";
        dropped_text += ">>";
        const auto open = open_ids();
        return "phase |-> \"" + (has ? phase_now() : std::string("none")) + "\", open |-> " + set_of(open) +
               ", arch |-> " + set_of(sessions(true)) + ", src |-> " + set_of(src) +
               ", new |-> " + std::to_string(has ? rec.new_id : 0) +
               ", pass |-> " + std::to_string(has ? rec.pass_id : 0) + ", turn |-> " + set_of(turn) +
               ", stopped |-> " + set_of(stopped_) + ", dropped |-> " + dropped_text + ", queued |-> " + queued +
               ", held |-> " + std::to_string(has ? rec.held.size() : 0) +
               ", opened |-> " + walk::boolean(has && rec.opening_sent) + ", back |-> " + set_of(back_) +
               ", fresh |-> " + set_of(fresh_) + ", lives |-> " + std::to_string(1 + restarts_) +
               ", passruns |-> " + std::to_string(passruns_) + ", crashes |-> " + std::to_string(restarts_);
    }

    void settle() {
        std::string prev, prev2;
        for (int n = 0; n < 64; ++n) {
            desktop_->turn();
            const std::string now = describe();
            if (now == prev && now == prev2) return;
            prev2 = prev;
            prev = now;
        }
        require(false, "the engine never settled");
    }

    void update_tracked() {
        engine::MergeRecord rec;
        if (!read_record(rec)) return;
        if (rec.new_id != 0) fresh_.insert(rec.new_id);
        std::set<std::uint64_t> src;
        for (const auto& source : rec.sources) src.insert(source.id);
        for (const auto id : src) {
            if (!is_open(id)) stopped_.insert(id);
        }
        if (rec.pass_id != 0 && rec.pass_id != lastPass_) {
            lastPass_ = rec.pass_id;
            ++passruns_;
        }
    }

    void record(const std::string& op, std::uint64_t id) {
        settle();
        update_tracked();
        records_.push_back("[op |-> \"" + op + "\", id |-> " + std::to_string(id) + ", " + describe() + "]");
    }

    void send(const std::string& text) {
        desktop_->type_and_submit(desktop_->tab("alpha"), text);
        if (text == "one") {
            require(desktop_->pump_until([&] {
                        const auto* s = snap(1);
                        return s != nullptr && s->open_turn != 0;
                    }),
                    "the AI works");
        } else {
            require(desktop_->pump_until([&] {
                        const auto* s = snap(1);
                        return s != nullptr && s->queue.size() == 1;
                    }),
                    "one waits");
        }
        record("send", 1);
    }

    void merge() {
        desktop_->type_and_submit(desktop_->tab("alpha"), "/merge");
        require(desktop_->pump_until([&] { return phase_now() == "summarizing"; }), "merged");
        require(interrupts_ > 0, "the busy session was stopped first");
        merged_ = true;
        engine::MergeRecord rec;
        require(read_record(rec) && rec.new_id != 0 && rec.pass_id != 0, "the merge left a record");
        record("merge", 0);
    }

    std::string last_entry(std::uint64_t sid) const {
        const auto* s = snap(sid);
        if (s == nullptr || s->transcript.empty()) return "";
        return s->transcript.back().text;
    }

    void hold() {
        engine::MergeRecord rec;
        require(read_record(rec) && rec.new_id != 0, "one merged session is left");
        const auto merged = rec.new_id;
        require(desktop_->shell()
                    .select_session(desktop_->tab("alpha").tab_id, merged, 0)
                    .is_ok(),
                "the tab shows the merged session");
        desktop_->type_and_submit(desktop_->tab("alpha"), "later");
        require(desktop_->pump_until([&] {
                    return last_entry(merged).find("waits and will go after the opening") != std::string::npos;
                }),
                "the prompt waits, said");
        engine::MergeRecord waiting;
        require(read_record(waiting) && waiting.held.size() == 1, "the prompt waits in the record");
        held_ = true;
        record("hold", merged);
    }

    void act(const char* command, std::uint64_t sid, const std::string& text = {}) {
        require(desktop_->window().send_session_action(command, sid, text).is_ok(), "send the act");
        require(desktop_->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
        require(desktop_->pump_until([&] { return desktop_->window_sync()->pending_command_count() == 0; }),
                "it is answered");
        desktop_->pump();
    }

    void loadback(std::uint64_t sid) {
        act(sync::kCmdSessionLoad, sid);
        require(desktop_->pump_until([&] { return is_open(sid); }), "the source comes back");
        back_.insert(sid);
        loaded_ = true;
        record("loadback", sid);
    }

    std::uint64_t pass_session() const {
        for (const auto& sid : server_->drivers().session_ids()) {
            const auto held = server_->store().get(sync::kKindSessionName, sid);
            if (held && std::string(held->value.begin(), held->value.end()) == "merge summary") {
                if (const auto* s = server_->drivers().session(sid); s != nullptr && !s->closed) {
                    return std::stoull(sid);
                }
            }
        }
        return 0;
    }

    void answer() {
        engine::MergeRecord rec;
        require(read_record(rec) && rec.pass_id != 0, "the pass is running");
        const auto pass = rec.pass_id;
        const auto merged = rec.new_id;
        released_ = true;
        host_.enqueue_stdout("alpha", make_text_delta("Standing work stands thus."));
        host_.enqueue_stdout("alpha", kResult);
        require(desktop_->pump_until([&] { return phase_now() == "done"; }), "the pass answered and archived");
        engine::MergeRecord done;
        require(read_record(done) && done.opening_sent, "the opening went out");
        require(is_open(merged) && !is_open(pass), "one merged session is left, the pass archived");
        const auto* s = snap(merged);
        require(s != nullptr && s->queue.size() == done.held.size(), "what waited goes after the opening");
        completed_ = true;
        record("answer", pass);
    }

    void clear_merge() {
        engine::MergeRecord rec;
        require(read_record(rec) && rec.new_id != 0, "one merged session is left");
        const auto merged = rec.new_id;
        require(desktop_->shell()
                    .select_session(desktop_->tab("alpha").tab_id, merged, 0)
                    .is_ok(),
                "the tab shows the merged session");
        desktop_->type_and_submit(desktop_->tab("alpha"), "/clear");
        require(desktop_->pump_until([&] { return phase_now() == "done"; }), "the merge ends with no summary");
        engine::MergeRecord ended;
        require(read_record(ended) && !ended.opening_sent, "no opening went out");
        require(is_open(merged) && open_ids() == std::set<std::uint64_t>{merged}, "the session goes on alone");
        const auto* s = snap(merged);
        require(s != nullptr && s->transcript.empty(), "the session is cleared");
        cleared_ = true;
        record("clear", merged);
    }

    std::size_t two_count() const {
        std::size_t n = 0;
        for (const auto& line : prompts_) {
            if (line.find("two") != std::string_view::npos) ++n;
        }
        for (std::uint64_t k = 1; k <= kMaxId; ++k) {
            if (const auto* s = snap(k)) {
                for (const auto& q : s->queue) {
                    if (q.text == "two") ++n;
                }
            }
        }
        return n;
    }

    void losenew() {
        engine::MergeRecord rec;
        require(read_record(rec) && rec.new_id != 0, "one merged session is left");
        const auto merged = rec.new_id;
        act(sync::kCmdSessionClose, merged);
        require(desktop_->pump_until([&] { return phase_now() == "failed"; }),
                "archiving the merged session fails the merge");
        failed_ = true;
        require(open_ids() == std::set<std::uint64_t>{1}, "the source comes back");
        require(sessions(true) == (std::set<std::uint64_t>{2, 3}), "the merged session and the pass stay archived");
        require(two_count() == 1, "what its stop dropped is queued again");
        gaveonce_ = true;
        record("losenew", merged);
    }

    bool queues_empty() const {
        for (std::uint64_t k = 1; k <= kMaxId; ++k) {
            if (const auto* s = snap(k)) {
                if (!s->queue.empty()) return false;
            }
        }
        return true;
    }

    void restart() {
        const auto before = open_ids();
        const auto beforeArch = sessions(true);
        const auto beforePhase = phase_now();
        // Decided before the restart: recovery may deliver a queue left behind into a turn, which the
        // record model does not track, so only a restart with nothing queued behind it is recorded.
        const bool quiet = queues_empty();
        reopen(false);
        settle();
        require(open_ids() == before && sessions(true) == beforeArch, "a restart changes nothing open");
        require(phase_now() == beforePhase, "a restart changes nothing mid-merge");
        if (restarts_ == 1) kept1_ = true;
        if (restarts_ == 2) kept2_ = true;
        if (saga_ == 2) {
            require(two_count() == 1, "a restart gives nothing back a second time");
            stillonce_ = true;
        }
        if (quiet && queues_empty()) record("restart", 0);
    }

    void tick() {
        desktop_->pump(2);
        record("tick", 0);
    }

    void submit_nopump(const std::string& text) {
        namespace ci = nexus::core::interface;
        auto t = desktop_->tab("alpha");
        desktop_->select(t);
        ci::Input typed;
        typed.kind = ci::InputKind::text;
        typed.text = text;
        desktop_->window().route_input(typed);
        require(desktop_->shell().draft_for_session(t.session_id).text == text, "typed text reached draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        send_with_enter(desktop_->window(), enter);
    }

    static constexpr int kLost = 0;
    static constexpr int kRecorded = 1;
    static constexpr int kAbandon = 2;

    int cutmerge() {
        for (int t = 0; t < kCutTries; ++t) {
            // Armed before the submit: the fault must land in the merge's dispatch, and the window's own
            // writes run first.
            armed_ = 1 + rng_.below(24);
            fired_ = false;
            submit_nopump("/merge");
            for (int n = 0; n < 64 && !fired_; ++n) {
                desktop_->turn();
                const std::string ph = phase_now();
                if (ph == "summarizing" || ph == "failed" || ph == "done") break;
            }
            armed_ = 0;
            if (!fired_) {
                // No sync failed: the merge went through whole, not the crash this walk wants.
                merged_ = true;
                record("merge", 0);
                return kRecorded;
            }
            mem_.clear_faults();
            engine::MergeRecord pre;
            const bool hasPre = read_record(pre);
            std::set<std::uint64_t> orphans;
            if (hasPre) {
                for (const auto& sid : server_->drivers().session_ids()) {
                    const auto name = server_->store().get(sync::kKindSessionName, sid);
                    if (name && std::string(name->value.begin(), name->value.end()) == "merge summary") {
                        const auto* s = server_->drivers().session(sid);
                        if (s != nullptr && !s->closed) orphans.insert(std::stoull(sid));
                    }
                }
            }
            teardown();
            mem_.clean_reboot();
            ++restarts_;
            open_server();
            desktop_->pump();
            engine::MergeRecord post;
            require(read_record(post), "a cut merge leaves its record");
            // The cut took the record itself: merge again, unless the cut left the merged session behind
            // (its id would leak into the walk's three). An abandoned attempt starts clean instead.
            if (!hasPre) {
                if (open_ids() == std::set<std::uint64_t>{1}) continue;
                return kAbandon;
            }
            if (pre.phase == engine::MergePhase::Merging && post.phase == engine::MergePhase::Summarizing) {
                if (orphans.count(post.pass_id) != 0) return kAbandon;  // adopted: no model path
                cutresumed_ = true;
                merged_ = true;
                record("cutresume", post.pass_id);
                return kRecorded;
            }
            if (pre.phase == engine::MergePhase::Merging && post.phase == engine::MergePhase::Failed) {
                record("cutfail", 0);
                return kRecorded;
            }
            if (pre.phase == engine::MergePhase::Summarizing && post.phase == engine::MergePhase::Summarizing) {
                record("cutdone", post.pass_id);
                return kRecorded;
            }
            return kAbandon;
        }
        return kAbandon;
    }

    walk::Random rng_;
    int saga_;
    Scratch state_{"nexus-merge-walk"};
    store::MemFs mem_;
    bool released_ = false;
    std::vector<std::string> prompts_;
    std::size_t interrupts_ = 0;
    PerSessionMockHost host_;
    bus::ManualClock clock_;
    engine::EngineConfig config_;
    std::unique_ptr<engine::UnifiedServerEngine> server_;
    std::unique_ptr<Desktop> desktop_;
    unsigned armed_ = 0;
    bool fired_ = false;
    std::set<std::uint64_t> back_;
    std::set<std::uint64_t> fresh_;
    std::set<std::uint64_t> stopped_;
    std::uint64_t lastPass_ = 0;
    int passruns_ = 0;
    int restarts_ = 0;
    bool merged_ = false;
    bool held_ = false;
    bool loaded_ = false;
    bool completed_ = false;
    bool cleared_ = false;
    bool failed_ = false;
    bool gaveonce_ = false;
    bool stillonce_ = false;
    bool kept1_ = false;
    bool kept2_ = false;
    bool cutresumed_ = false;
    std::vector<std::string> records_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    try {
        // The seed picks the merge's ending: 1 completes, 2 is /clear, 3 fails on the archived merged session,
        // 4 crashes mid-merge. The attempt loop varies the crash's timing; a walk that never did what its check
        // is about would pass for the wrong reason, so only a seen walk is written out.
        const std::uint32_t seed0 = args.seed;
        if (seed0 < 1 || seed0 > 4) {
            std::cerr << "engine_merge_walk: the seed (1-4) picks the merge's ending\n";
            return 2;
        }
        const int saga = static_cast<int>(seed0) - 1;
        for (int attempt = 0; attempt < kAttempts; ++attempt) {
            args.seed = seed0 * 100 + static_cast<std::uint32_t>(attempt);
            Walk one(args, saga);
            if (!one.run()) continue;
            return walk::write(args.out, "EngineMergeTraceData", one.records(), "TraceMaxId == 3") ? 0 : 1;
        }
        std::cerr << "no walk from seed " << seed0 << " did what its check is about\n";
    } catch (const std::exception& error) {
        std::cerr << "engine_merge_walk: " << error.what() << '\n';
    }
    return 1;
}
