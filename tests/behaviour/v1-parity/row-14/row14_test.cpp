// PORTS row 14 (v1.0.21, PR #1005): the server writes nothing of its own into a conversation; a fresh harness for a
// moved or switched session is logged, not shown.
//
// v1 acceptance, driven on v2's home for the row (app/drivers/sessions.cpp, DriverSessionManager) with the fixture in
// tests/fixtures/v1-parity/row-14/cases.txt (v1 behaviour from main 01058c7a; the README there cites each line).
// Each driven case runs one step under a captured stderr (the server log of both v1 and v2's drivers layer) and checks:
//   - no server-authored transcript row (Notice) is added, and the transcript grows by no more than v1's;
//   - the log has exactly the line(s) v1 wrote, with v1's words;
//   - after a move or an account switch the harness session is not resumed (v1 starts afresh).
// Expected to FAIL on v2 at 2542e007f where v2 lacks the behaviour; see the README for which checks.
//
// Usage: row14_test [path/to/cases.txt]   (default: ROW14_FIXTURE, set by the CMakeLists beside this file)

#include "sessions.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#define ROW14_DUP _dup
#define ROW14_DUP2 _dup2
#define ROW14_CLOSE _close
#define ROW14_FILENO _fileno
#else
#include <unistd.h>
#define ROW14_DUP dup
#define ROW14_DUP2 dup2
#define ROW14_CLOSE close
#define ROW14_FILENO fileno
#endif

#ifndef ROW14_FIXTURE
#define ROW14_FIXTURE "tests/fixtures/v1-parity/row-14/cases.txt"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

struct Case {
    std::map<std::string, std::vector<std::string>> kv;
    std::string get(const std::string& k, const std::string& dflt = std::string()) const {
        auto it = kv.find(k);
        return it == kv.end() || it->second.empty() ? dflt : it->second.front();
    }
    const std::vector<std::string>& all(const std::string& k) const {
        static const std::vector<std::string> none;
        auto it = kv.find(k);
        return it == kv.end() ? none : it->second;
    }
    bool has(const std::string& k) const { return kv.count(k) != 0; }
};

std::vector<Case> load(const std::string& path, bool& ok) {
    std::vector<Case> out;
    std::ifstream in(path);
    ok = static_cast<bool>(in);
    if (!ok) return out;
    Case cur;
    bool open = false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line == "end") {
            if (open) out.push_back(cur);
            cur = Case{};
            open = false;
            continue;
        }
        const auto sp = line.find(' ');
        const std::string key = line.substr(0, sp);
        const std::string val = sp == std::string::npos ? std::string() : line.substr(sp + 1);
        if (key == "case") open = true;
        cur.kv[key].push_back(val);
    }
    return out;
}

// The server log during one step: stderr, captured through a temporary file.
class StderrCapture {
public:
    StderrCapture() {
        std::fflush(stderr);
        file_ = std::tmpfile();
        if (file_ == nullptr) return;
        saved_ = ROW14_DUP(ROW14_FILENO(stderr));
        if (saved_ < 0 || ROW14_DUP2(ROW14_FILENO(file_), ROW14_FILENO(stderr)) < 0) {
            std::fclose(file_);
            file_ = nullptr;
        }
    }
    bool ok() const { return file_ != nullptr; }
    std::vector<std::string> finish() {
        std::vector<std::string> lines;
        if (file_ == nullptr) return lines;
        std::fflush(stderr);
        (void)ROW14_DUP2(saved_, ROW14_FILENO(stderr));
        (void)ROW14_CLOSE(saved_);
        std::rewind(file_);
        std::string cur;
        for (int c = std::fgetc(file_); c != EOF; c = std::fgetc(file_)) {
            if (c == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(static_cast<char>(c));
            }
        }
        if (!cur.empty()) lines.push_back(cur);
        std::fclose(file_);
        file_ = nullptr;
        return lines;
    }
    ~StderrCapture() { (void)finish(); }

private:
    std::FILE* file_ = nullptr;
    int saved_ = -1;
};

// Each driven case is one counted check (CHECK_V1 in main); fail() notes why it differs from v1.
int g_failed = 0;

void fail(const Case& c, const std::string& what) {
    ++g_failed;
    std::printf("  FAIL %s: %s\n", c.get("case").c_str(), what.c_str());
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

std::string home_of(const std::string& account) { return account.empty() ? std::string() : "/homes/" + account; }

std::size_t notices(const SessionSnapshot& s) {
    std::size_t n = 0;
    for (const auto& t : s.transcript)
        if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice) ++n;
    return n;
}

void run(const Case& c) {
    const std::string id = "1";
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    SETUP(st::Store::open(mem, "row14", st::OpenOptions{}, store).is_ok(), c.get("case") + ": store did not open");
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    SETUP(DriverSessionManager::open(*store, host, "row14", "/srv", mgr).is_ok() && mgr,
          c.get("case") + ": manager did not open");
    mgr->set_wall_wrapper(pass_through_wall);

    SessionConfig cfg;
    cfg.session_id = id;
    cfg.ai_name = c.get("ai", "ada");
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    cfg.project_dir = c.get("from_dir");
    cfg.account = c.get("from_account");
    cfg.account_home = home_of(cfg.account);
    SETUP(mgr->create_or_update_session(cfg).is_ok(), c.get("case") + ": session not created");

    std::uint64_t now = 1000;
    const int turns = std::atoi(c.get("turns_before", "0").c_str());
    for (int t = 1; t <= turns; ++t) {
        std::uint64_t turn = 0;
        if (!mgr->submit_prompt(id, "turn " + std::to_string(t), &turn, false, now).is_ok() || turn == 0)
            return fail(c, "setup: turn " + std::to_string(t) + " did not open");
        if (t == 1) host.enqueue_stdout_all(proto::encode_driver_message(proto::Session{"vendor-s-1"}));
        proto::Done dn;
        dn.turn = turn;
        host.enqueue_stdout_all(proto::encode_driver_message(dn));
        if (!mgr->poll_session(id, 0, now += 10).is_ok()) return fail(c, "setup: poll failed");
        if (mgr->session(id)->open_turn != 0) return fail(c, "setup: turn " + std::to_string(t) + " did not end");
    }
    if (turns > 0 && mgr->session(id)->vendor_session_id.empty())
        return fail(c, "setup: the harness session was not recorded");

    const std::string kind = c.get("kind");
    std::uint64_t stop_turn = 0;
    if (kind == "stop") {
        if (!mgr->submit_prompt(id, "long work", &stop_turn, false, now += 10).is_ok() || stop_turn == 0)
            return fail(c, "setup: the turn to stop did not open");
    }

    const std::size_t rows_before = mgr->session(id)->transcript.size();
    const std::size_t notices_before = notices(*mgr->session(id));
    std::vector<std::string> log;
    Status step = Status::ok();
    {
        StderrCapture cap;
        SETUP(cap.ok(), c.get("case") + ": stderr could not be captured");
        if (kind == "move" || kind == "account") {
            SessionConfig next = cfg;
            next.project_dir = c.get("to_dir", cfg.project_dir);
            if (kind == "account") {
                next.account = c.get("to_account");
                next.account_home = home_of(next.account);
            }
            step = mgr->create_or_update_session(next);
        } else if (kind == "name") {
            step = mgr->submit_user_command(id, c.get("command"));
        } else if (kind == "stop") {
            step = mgr->stop_open_turn(id);
            proto::Done dn;
            dn.turn = stop_turn;
            dn.outcome = proto::Outcome::Stopped;
            host.enqueue_stdout_all(proto::encode_driver_message(dn));
            if (step.is_ok()) step = mgr->poll_session(id, 0, now += 10);
        } else {
            step = Status::refused("unknown kind " + kind);
        }
        log = cap.finish();
    }
    for (const auto& l : log) std::printf("    log| %s\n", l.c_str());
    if (!step.is_ok()) return fail(c, "the step failed: " + step.message());

    const SessionSnapshot& s = *mgr->session(id);
    if (c.has("expect_notice_rows")) {
        const std::size_t want = static_cast<std::size_t>(std::atoi(c.get("expect_notice_rows").c_str()));
        const std::size_t got = notices(s) - notices_before;
        if (got != want) {
            std::string shown;
            for (std::size_t i = rows_before; i < s.transcript.size(); ++i)
                if (s.transcript[i].kind == SessionSnapshot::TranscriptItem::Kind::Notice)
                    shown += " \"" + s.transcript[i].text + "\"";
            fail(c, "server-authored transcript rows added: " + std::to_string(got) + ", v1 adds " +
                        std::to_string(want) + ":" + shown);
        }
    }
    if (c.has("expect_transcript_delta")) {
        const std::size_t want = static_cast<std::size_t>(std::atoi(c.get("expect_transcript_delta").c_str()));
        const std::size_t got = s.transcript.size() - rows_before;
        if (got != want)
            fail(c, "transcript rows added: " + std::to_string(got) + ", v1 adds " + std::to_string(want));
    }
    if (c.has("expect_log_count")) {
        const auto& words = c.all("expect_log_contains");
        const std::size_t want = static_cast<std::size_t>(std::atoi(c.get("expect_log_count").c_str()));
        std::size_t got = 0;
        bool all_in_one = words.empty();
        for (const auto& l : log) {
            if (!words.empty() && l.find(words.front()) != std::string::npos) ++got;
            bool every = !words.empty();
            for (const auto& w : words) every = every && l.find(w) != std::string::npos;
            all_in_one = all_in_one || every;
        }
        if (got != want)
            fail(c, "log lines with \"" + (words.empty() ? std::string() : words.front()) + "\": " +
                        std::to_string(got) + ", v1 writes " + std::to_string(want) + " (v1: " + c.get("v1_log_line") +
                        ")");
        else if (want > 0 && !all_in_one)
            fail(c, "the log line lacks v1's words (v1: " + c.get("v1_log_line") + ")");
    }
    if (c.has("expect_fresh")) {
        const bool fresh = s.vendor_session_id.empty();
        if (c.get("expect_fresh") == "yes" && !fresh)
            fail(c, "the harness session \"" + s.vendor_session_id + "\" is kept, so the next start resumes it; v1 "
                    "starts afresh");
        if (c.get("expect_fresh") == "no" && turns > 0 && fresh)
            fail(c, "the harness session was dropped; v1 keeps it");
    }
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row14");
    // The server still writes into a conversation (row 3.7).
    v1p::expected_fail({
        {"move_after_turn", "the server still writes into a conversation"},
        {"account_switch_after_turn", "the server still writes into a conversation"},
        {"move_to_same_dir", "the server still writes into a conversation"},
        {"name_set_is_silent", "the server still writes into a conversation"},
        {"stop_writes_no_stopped_row", "the server still writes into a conversation"},
    });
    const std::string path = argc > 1 ? argv[1] : ROW14_FIXTURE;
    bool ok = false;
    const std::vector<Case> cases = load(path, ok);
    SETUP(ok && !cases.empty(), "row14_test: no fixture at " + path);
    int driven = 0;
    for (const auto& c : cases) {
        if (c.get("driven") != "yes") {
            std::printf("SKIP %s (recorded, not driven: v2 home is not the drivers layer)\n", c.get("case").c_str());
            continue;
        }
        ++driven;
        const int before = g_failed;
        v1p::Case one(c.get("case"));
        std::printf("RUN %s\n", c.get("case").c_str());
        run(c);
        CHECK_V1(g_failed == before, c.get("case") + " differs from v1");
    }
    std::printf("row-14: %d driven cases, %d failed checks\n", driven, g_failed);
    return v1p::finish();
}
