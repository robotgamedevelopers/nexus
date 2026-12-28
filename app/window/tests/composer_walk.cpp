// Trace walk: one session's prompt through the real code (composer.h, SentPrompts, PressedPrompts and the handover's
// encoding), for TLC to check against models/AppComposer.tla (models/AppComposerTrace.tla).
//
//   app_window_composer_walk <seed> <steps> <out.tla> [--faulty-answerends]
//
// The walk plays the person (type, hold, release, clear), the server (take, refuse, apply), the window hearing its state
// (hear) and a new window from what the old one kept (reopen). Each text is "t<number>"; each record is the code's own
// draft, held text and sending bubbles, read back into numbers.
//
// --faulty-answerends takes a bubble away at the server's answer, before a state shows its message.
#include "composer.h"
#include "window_shell.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;
namespace sync = nexus::app::sync;

constexpr std::uint64_t kSession = 7;

[[noreturn]] void fail(const char* why) {
    std::fprintf(stderr, "composer_walk: %s\n", why);
    std::exit(1);
}

// "t1\n\nt2" as "<<1, 2>>".
std::string numbers(const std::string& text) {
    std::string out = "<<";
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find(kHeldJoin, at), text.size());
        if (text[at] != 't') fail("a text that is not the walk's");
        if (out.size() > 2) out += ", ";
        out += text.substr(at + 1, end - at - 1);
        at = end == text.size() ? end : end + kHeldJoin.size();
    }
    return out + ">>";
}

// How many of the held texts were sent and came back.
long came_back(const DraftState& draft) {
    std::size_t bytes = 0;
    for (const auto& message : draft.returned)
        if (message.bytes != 0) bytes += message.bytes + kHeldJoin.size();
    const auto part = draft.held_text.substr(0, bytes);
    return static_cast<long>(std::count(part.begin(), part.end(), 't'));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) fail("usage: <seed> <steps> <out.tla> [--faulty-answerends]");
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::string(argv[4]) == "--faulty-answerends";
    if (argc > 4 && !faulty) fail("an unknown fault");

    DraftState draft;
    SentPrompts sent;
    PressedPrompts pressed;
    std::deque<std::uint64_t> commands;     // on the link, oldest first
    std::uint64_t written = 0, next_id = 0, taken = 0, applied = 0, shown = 0;
    bool fault_fired = false;
    std::string upload;         // a message whose files are on their way, and when it was pressed
    std::uint64_t upload_order = 0;

    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE AppComposerTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    int records = 0;
    const auto record = [&](const char* op) {
        out << (records++ ? ",\n" : "") << "[op |-> \"" << op << "\", draft |-> "
            << (draft.text.empty() ? "0" : draft.text.substr(1)) << ", held |-> " << numbers(draft.held_text) << ", back |-> " << came_back(draft) << ", sent |-> <<";
        bool first = true;
        for (const auto& text : sent.bubbles(kSession)) {
            out << (first ? "" : ", ") << numbers(text);
            first = false;
        }
        if (!upload.empty()) out << (first ? "" : ", ") << numbers(upload);
        out << ">>]";
    };
    while (records < steps) {
        switch (rng() % 11) {
        case 0:
            if (!draft.text.empty()) break;
            draft.text = "t" + std::to_string(++written);
            record("type");
            break;
        case 1:
            if (composer::hold(draft)) record("hold");
            break;
        case 9:
            if (!upload.empty()) break;
            upload = composer::take(draft);
            upload_order = composer::pressed_after(next_id);
            if (!upload.empty()) record("upload");
            break;
        case 10:
            if (upload.empty()) break;
            if (rng() % 2 == 0) {
                sent.sent({++next_id, kSession, std::exchange(upload, {})});
                pressed.press(next_id);
                commands.push_back(next_id);
                record("land");
            } else {
                composer::hold_again(draft, upload_order, std::exchange(upload, {}));
                record("fail");
            }
            break;
        case 2: {
            if (!upload.empty()) break;
            auto text = composer::take(draft);
            if (text.empty()) break;
            sent.sent({++next_id, kSession, std::move(text), std::nullopt, false});
            pressed.press(next_id);
            commands.push_back(next_id);
            record("release");
            break;
        }
        case 3:
        case 4:
            if (commands.empty()) break;
            if (!sent.answered(commands.front(), true)) fail("the server's answer to nothing sent");
            {
                sync::SubmitPromptAck ack;
                ack.request_id = "r";
                ack.enqueue_seq = ++taken;
                pressed.answered({commands.front(), true, 0, sync::encode_submit_prompt_ack(ack)});
            }
            commands.pop_front();
            if (faulty) {
                sent.settle(kSession, {});
                fault_fired = true;
            }
            record("take");
            break;
        case 5: {
            if (commands.empty()) break;
            auto back = sent.answered(commands.front(), false);
            if (!back) fail("a refusal of nothing sent");
            pressed.answered({commands.front(), false, 0, {}});
            commands.pop_front();
            composer::take_back(draft, std::move(*back));
            record("refuse");
            break;
        }
        case 6:
            if (applied < taken) {
                ++applied;
                record("apply");
            } else if (rng() % 4 == 0 && composer::clear(draft)) {
                record("clear");
            }
            break;
        case 7:
            if (shown == applied) break;
            shown = applied;
            pressed.hear(applied);
            sent.settle(kSession, pressed.outgoing());
            record("hear");
            break;
        default: {
            if (rng() % 4 != 0) break;
            WindowHandoverState kept, read;
            composer::hold_again(draft, upload_order, std::exchange(upload, {}));
            kept.session_drafts[kSession] = draft;
            const auto waiting = sent.unanswered();
            if (!decode_window_handover(encode_window_handover(kept), read).is_ok()) fail("the handover does not read back");
            draft = read.session_drafts[kSession];
            sent = SentPrompts{};
            pressed = PressedPrompts{};
            for (const auto& prompt : waiting) {
                sent.sent(prompt);
                pressed.press(prompt.id);
            }
            record("reopen");
            break;
        }
        }
    }
    out << "\n>>\nTraceMaxText == " << written << "\n====\n";
    if (faulty && !fault_fired) fail("the fault never fired");
    if (!out) fail("the trace was not written");
    std::printf("composer walk: records %d\n", records);
    return 0;
}
