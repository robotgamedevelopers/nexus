// Trace walk: what the real window shows for a press, over the real sync, store, outbox and session cursor, for TLC to
// check against models/PressedLook.tla (models/PressedLookTrace.tla says what is real and what the walk plays).
//
//   app_window_pressed_look_walk <seed> <steps> <out.tla> [--faulty-ackends]
//
//   send, stop   the person's press: a command to the server, and for a send the look on the press
//   files        the press of a prompt with files, which are on their way: the look, and no command yet
//   arrive, fail the files arrived and the prompt goes as a command; or one did not, and it came to nothing
//   take         the server takes the command into its outbox and answers with its place
//   unplaced     the same, and the answer has no place (another version's server)
//   refuse       it refuses the command
//   apply        it applies the oldest one: the driver takes the prompt, or fails it; or the turn is stopped
//   ends, work   the turn ends, or the AI starts one by itself
//   hear         the window hears the server's state
//
// --faulty-ackends ends a press when its command is answered, not when a state has applied it.
#include "fs.h"
#include "session_cursor.h"
#include "window_shell.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>

namespace {

using namespace nexus::app;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "pressed_look_walk: %s\n", why.c_str());
    std::exit(1);
}
void need(bool ok, const char* why) {
    if (!ok) fail(why);
}

constexpr std::uint64_t kSession = 7;
constexpr const char* kRefused = "a prompt to refuse";
constexpr const char* kUnplaced = "a prompt answered with no place";

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_(seed), faulty_(faulty) {
        need(store::Store::open(fs_, "pressed_walk", store::OpenOptions{}, store_).is_ok(), "open the store");
        cursor_ = std::make_unique<sync::SessionCursorEngine>(*store_);
        need(cursor_->open(true).is_ok() && cursor_->register_session("ada", kSession, true).is_ok(), "open the cursor");
        server_ = std::make_unique<sync::ServerSync>(*store_, pair_.server_side());
        server_->set_command_handler(sync::make_submit_prompt_command_handler(
            [](const sync::SyncCommand&, const sync::SubmitPromptRequest& request, store::Transaction&) {
                return request.prompt == kRefused ? sync::Status::make(sync::Code::Refused, "no") : sync::Status::ok();
            }));
        need(server_->start().is_ok(), "start the server");
        sync::WindowOptions options;
        options.client_id = "win-walk";
        options.client_epoch = 1;
        window_ = std::make_unique<sync::WindowSync>(pair_.window_side(), options);
        need(window_->send_hello().is_ok(), "say hello");
        window::TabState tab;
        tab.tab_id = 1;
        tab.session_id = kSession;
        tab.group = window::TabGroup::Ai;
        tab.title = "ada";
        need(shell_.open_tab(tab).is_ok(), "open the tab");
        publish();
        for (int i = 0; i < 4; ++i) hear();
        need(window_->ready() && look() == "grey", "the walk starts with an idle AI, grey");
    }

    void step() {
        switch (rng_() % 10) {
        case 0:
        case 1: press(words()); return;
        case 9: files(); return;
        case 2: press("/stop"); return;
        case 3:
            if (taken_ < acts_) take();
            return;
        case 4:
            if (!waiting_.empty()) apply();
            return;
        case 5:
            if (turn_) {
                turn_ = false;
                publish();
                record("ends");
            }
            return;
        case 6:
            if (!turn_ && rng_() % 3 == 0) {
                turn_ = true;
                publish();
                record("work");
            }
            return;
        default:
            hear();
            record("hear");
        }
    }

    std::size_t records() const { return trace_.size(); }
    // A press was shown ahead of the server, one failed, one outlived the answer to its command, one was refused, one
    // had no place, and of those with files one arrived and one failed.
    bool fired() const {
        return faulty_ ? fault_ : ahead_ && failed_ && outlived_ && refused_ && unplaced_ && arrived_ && lost_;
    }

    void write(const std::string& path) const {
        std::ofstream out(path);
        out << "---- MODULE PressedLookTraceData ----\n\\* Written by app/window/tests/pressed_look_walk.cpp.\n"
            << "EXTENDS Naturals, Sequences\nTraceMaxAct == " << acts_ << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        out.close();
        need(static_cast<bool>(out), "write the trace");
        std::printf("app_window_pressed_look_walk records %zu\n", trace_.size());
    }

private:
    std::string words() {
        const auto one = rng_() % 6;
        return one == 0 ? kRefused : one == 1 ? kUnplaced : "a prompt";
    }

    // A prompt with files: pressed, then sent once they arrived, or not at all.
    void files() {
        auto& pressed = shell_.pressed_for_session(kSession);
        if (!uploading_) {
            shell_.press_prompt(kSession, window::PressedPrompts::kUnsent);
            uploading_ = true;
            record("files");
        } else if (rng_() % 3 == 0) {
            // The cell follows at the window's next frame, over the state it holds: heard first, so that it is the same.
            hear();
            record("hear");
            pressed.drop(window::PressedPrompts::kUnsent);
            uploading_ = false;
            lost_ = true;
            show();
            record("fail");
        } else {
            press(words(), true);
        }
    }

    void press(const std::string& text, bool with_files = false) {
        std::uint64_t seq = 0;
        need(window_->send_command(sync::kCmdSessionSubmitPrompt,
                                   sync::encode_submit_prompt_payload({std::to_string(kSession), text}), &seq).is_ok(), "send a command");
        ++acts_;
        if (seq != acts_) fail("the walk numbers commands as the window does");
        const bool send = text != "/stop";
        texts_.push_back(text);
        if (with_files) {
            need(shell_.pressed_for_session(kSession).sent(seq), "a press waited for its files");
            uploading_ = false;
            arrived_ = true;
        } else if (send) {
            shell_.press_prompt(kSession, seq);
        }
        ahead_ = ahead_ || (send && !hturn_);
        record(with_files ? "arrive" : send ? "send" : "stop");
    }

    // The server reads what the window has sent: every command, in order. The spec takes them one at a time.
    void take() {
        need(window_->tick().is_ok() && server_->tick().is_ok(), "the server takes the commands");
        while (taken_ < acts_) {
            ++taken_;
            const std::string& text = texts_[taken_ - 1];
            if (text == kRefused) {
                refused_ = true;
                record("refuse");
                continue;
            }
            waiting_.push_back(taken_);
            unplaced_ = unplaced_ || text == kUnplaced;
            record(text == kUnplaced ? "unplaced" : "take");
        }
    }

    // The outbox gives the driver every row it holds, oldest first; each is one step.
    void apply() {
        need(sync::drain_prompt_outbox(
                 *store_,
                 [&](const sync::PromptOutboxRecord& row) {
                     sync::PromptDispatchOutcome outcome;
                     outcome.ok = true;
                     if (row.prompt == "/stop") {
                         turn_ = false;
                     } else if (rng_() % 4 == 0) {
                         outcome.ok = false;
                         outcome.error_code = "dispatch_failed";
                         failed_ = true;
                     } else {
                         turn_ = true;
                     }
                     return outcome;
                 },
                 [&](const sync::PromptOutboxRecord& row, const sync::PromptDispatchOutcome&) {
                     publish();
                     need(!waiting_.empty(), "the outbox holds the commands the server took");
                     applied_ = waiting_.front();
                     waiting_.pop_front();
                     command_at_[row.enqueue_seq] = applied_;
                     record("apply");
                     return store::Status::ok();
                 }).is_ok(), "drain the outbox");
    }

    void publish() {
        sync::SessionActivityInputs state;
        state.session_id = kSession;
        state.ai = "ada";
        state.open_turn = turn_;
        need(cursor_->set_session_state(state).is_ok(), "publish the cursor");
    }

    // The window hears the state as it is; a command on its way stays there: only take() has the server read one.
    void hear() {
        if (taken_ < acts_) take();
        need(server_->tick().is_ok() && window_->tick().is_ok(), "the window hears the state");
        auto& pressed = shell_.pressed_for_session(kSession);
        for (auto result : window_->take_command_results()) {
            const std::string& text = texts_[result.cmd_seq - 1];
            need(result.accepted == (text != kRefused), "a command is answered as the walk had the server answer");
            if (text == kUnplaced) result.payload.clear();
            pressed.answered(result);
            const auto left = pressed.outgoing();
            if (faulty_ && result.cmd_seq > applied_ &&
                std::find(left.begin(), left.end(), result.cmd_seq) != left.end()) {
                pressed.drop(result.cmd_seq);
                fault_ = true;
            }
        }
        show();
        // What the window heard, from its own copy of the state; the model counts commands, the outbox its places.
        hturn_ = sync::replicated_cursor_of(*window_, kSession, sync::LinkPhase::Connected, 0) != sync::CursorState::Idle;
        const auto place = sync::read_prompts_applied(*window_, kSession);
        need(place == 0 || command_at_.count(place) == 1, "the state heard names a place the outbox gave");
        happlied_ = place == 0 ? 0 : command_at_[place];
        outlived_ = outlived_ || !shell_.pressed_for_session(kSession).empty();
    }

    void show() { shell_.sync_from_engine(*window_, sync::LinkPhase::Connected, 0, 0.016, window::AnimationPolicy{}); }

    std::string look() {
        const auto shown = shell_.cursor_for_session(kSession).state().look;
        if (shown == sync::CursorLook::Grey) return "grey";
        if (shown == sync::CursorLook::Pulse) return "pulse";
        fail("the cursor is neither grey nor a pulse");
    }

    void record(const char* op) {
        const auto b = [](bool v) { return v ? "TRUE" : "FALSE"; };
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", sTurn |-> " << b(turn_) << ", applied |-> " << applied_ << ", taken |-> " << taken_
          << ", n |-> " << acts_ << ", hTurn |-> " << b(hturn_) << ", hApplied |-> " << happlied_ << ", outgoing |-> {";
        bool first = true;
        for (const auto id : shell_.pressed_for_session(kSession).outgoing()) {
            r << (first ? "" : ", ") << id;
            first = false;
        }
        r << "}, look |-> \"" << look() << "\"]";
        trace_.push_back(r.str());
    }

    std::mt19937_64 rng_;
    bool faulty_;
    store::MemFs fs_;
    std::unique_ptr<store::Store> store_;
    sync::MemoryChannelPair pair_;
    std::unique_ptr<sync::SessionCursorEngine> cursor_;
    std::unique_ptr<sync::ServerSync> server_;
    std::unique_ptr<sync::WindowSync> window_;
    window::WindowShell shell_{window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false};
    std::uint64_t acts_ = 0, taken_ = 0, applied_ = 0, happlied_ = 0;
    bool turn_ = false, hturn_ = false;
    bool ahead_ = false, failed_ = false, outlived_ = false, fault_ = false;
    bool refused_ = false, unplaced_ = false, uploading_ = false, arrived_ = false, lost_ = false;
    std::vector<std::string> texts_;                            // each command's words, in order
    std::deque<std::uint64_t> waiting_;                         // the commands in the outbox, oldest first
    std::map<std::uint64_t, std::uint64_t> command_at_;         // an outbox place's command
    std::vector<std::string> trace_;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4 && !(argc == 5 && std::strcmp(argv[4], "--faulty-ackends") == 0)) {
        std::fprintf(stderr, "usage: app_window_pressed_look_walk <seed> <steps> <out.tla> [--faulty-ackends]\n");
        return 2;
    }
    const auto seed = std::strtoull(argv[1], nullptr, 10);
    const auto steps = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    for (std::uint64_t attempt = 0; attempt < 100; ++attempt) {
        Walk walk(seed * 100 + attempt, argc == 5);
        while (walk.records() < steps) walk.step();
        if (!walk.fired()) continue;
        walk.write(argv[3]);
        return 0;
    }
    fail("no walk from this seed did what its check is about");
}
