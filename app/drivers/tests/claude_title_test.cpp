// Claude Code names the session in its transcript, not on the stream the adapter reads.
// drivers/claude/src/session-title.ts. Files live under the test working directory.

#include "claude_title.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>

using namespace nexus::app::drivers;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(std::string(#expr) + " at line " + std::to_string(__LINE__)); } while (false)

namespace {

namespace fs = std::filesystem;

std::string ai(std::string_view name) {
    return std::string("{\"type\":\"ai-title\",\"aiTitle\":\"") + std::string(name) + "\"}\n";
}

std::string custom(std::string_view name) {
    return std::string("{\"type\":\"custom-title\",\"customTitle\":\"") + std::string(name) + "\"}\n";
}

const std::string kUser = "{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":\"hello\"}}\n";

void test_lines() {
    ClaudeTitleState state;
    state.session = "session-1";
    std::string say;
    take_claude_title_bytes(state, kUser + ai("Pong reply request"), say);
    CHECK(say == "Pong reply request");
    CHECK(state.said == say);
    const auto off = state.off;
    take_claude_title_bytes(state, std::string_view{}, say);
    CHECK(say.empty());
    CHECK(state.off == off);
    take_claude_title_bytes(state, custom("the release") + kUser + ai("Something else"), say);
    CHECK(say == "the release");
    take_claude_title_bytes(state, ai("Pong reply request") + custom("the release"), say);
    CHECK(say.empty());
}

void test_partial_line() {
    ClaudeTitleState state;
    state.session = "session-1";
    const std::string whole = ai("partial title");
    std::string say;
    const std::string torn = kUser + whole.substr(0, whole.size() - 7);
    take_claude_title_bytes(state, torn, say);
    CHECK(say.empty());
    CHECK(state.off == kUser.size());
    take_claude_title_bytes(state, torn.substr(state.off) + whole.substr(whole.size() - 7), say);
    CHECK(say == "partial title");
}

void test_ignored_lines() {
    ClaudeTitleState state;
    state.session = "session-1";
    std::string say;
    const std::string noise =
        std::string("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"my-title\\\"\"}]}}\n") +
        "{\"type\":\"ai-title\",\"aiTitle\":\"   \"}\n" +
        "{\"type\":\"ai-title\",\"aiTitle\":7}\n" +
        "not json -title\"\n" +
        ai("  found  ");
    take_claude_title_bytes(state, noise, say);
    CHECK(say == "found");
    ClaudeTitleState spaced;
    spaced.session = "session-1";
    take_claude_title_bytes(spaced, ai("Pong  reply"), say);
    CHECK(say == "Pong reply");
}

void test_learn_keeps_what_was_said() {
    ClaudeTitleMemory memory;
    claude_title_learn(memory, "session-1");
    memory.state.custom = "old work";
    memory.state.off = 12;
    memory.state.path = "kept";
    memory.state.said = "old work";
    const auto epoch = memory.epoch;
    claude_title_learn(memory, "session-1");
    CHECK(memory.state.custom == "old work");
    CHECK(memory.state.said == "old work");
    CHECK(memory.epoch == epoch + 1);
    claude_title_learn(memory, "session-2");
    CHECK(memory.state.session == "session-2");
    CHECK(memory.state.custom.empty());
    CHECK(memory.state.off == 0);
    CHECK(memory.state.path.empty());
    CHECK(memory.state.said.empty());
    CHECK(memory.due);
    std::string again;
    take_claude_title_bytes(memory.state, ai("old work"), again);
    CHECK(again == "old work");
    claude_title_learn(memory, "../session");
    CHECK(memory.state.session.empty());
    CHECK(!memory.due);
    CHECK(memory.state.said.empty());
}

struct Work {
    explicit Work(std::string name_in) : name(std::move(name_in)) {
        fs::remove_all(name);
        fs::create_directories(name);
    }
    ~Work() { std::error_code ec; fs::remove_all(name, ec); }
    std::string name;
    void write(const fs::path& path, std::string_view text) const {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out << text;
    }
};

ClaudeTitleRequest req(const Work& work, std::string session, std::string project) {
    ClaudeTitleRequest request;
    request.account_home = work.name;
    request.project_dir = std::move(project);
    request.state.session = std::move(session);
    return request;
}

void test_files() {
    Work work("claude-title-work-" + std::to_string(::getpid()));
    const std::string folder = claude_project_folder("/work/tree");
    CHECK(folder == "-work-tree");
    const fs::path projects = fs::path(work.name) / ".claude" / "projects";
    auto request = req(work, "session-1", "/work/tree");
    ClaudeTitleResult missing = read_claude_session_title(request);
    CHECK(missing.code == ClaudeTitleResult::Code::Absent);
    CHECK(missing.say.empty());
    CHECK(missing.state.off == 0);
    const fs::path own = projects / folder / "session-1.jsonl";
    work.write(own, kUser + ai("Pong reply request"));
    work.write(projects / "other" / "session-9.jsonl", ai("not this session"));
    ClaudeTitleResult read = read_claude_session_title(request);
    CHECK(read.code == ClaudeTitleResult::Code::Ready);
    CHECK(read.say == "Pong reply request");
    request.state = read.state;
    work.write(own, kUser + ai("Pong reply request") + custom("the release"));
    ClaudeTitleResult renamed = read_claude_session_title(request);
    CHECK(renamed.say == "the release");
    request.state = renamed.state;
    ClaudeTitleResult again = read_claude_session_title(request);
    CHECK(again.say.empty());
    auto half = req(work, "session-3", "/work/tree");
    const std::string line = ai("later");
    work.write(projects / folder / "session-3.jsonl", kUser + line.substr(0, line.size() - 4));
    ClaudeTitleResult torn = read_claude_session_title(half);
    CHECK(torn.code == ClaudeTitleResult::Code::Ready);
    CHECK(torn.say.empty());
    CHECK(torn.state.off == kUser.size());
    half.state = torn.state;
    work.write(projects / folder / "session-3.jsonl", kUser + line);
    ClaudeTitleResult whole = read_claude_session_title(half);
    CHECK(whole.say == "later");
    auto shortened = req(work, "session-4", "/work/tree");
    work.write(projects / "Users-someone-a-very-long-path" / "session-4.jsonl", ai("  found  "));
    ClaudeTitleResult found = read_claude_session_title(shortened);
    CHECK(found.say == "found");
    auto linked = req(work, "session-5", "/work/tree");
    const fs::path real = projects / folder / "real-session-5.jsonl";
    work.write(real, ai("hidden"));
    std::error_code ec;
    fs::create_symlink(real.filename(), projects / folder / "session-5.jsonl", ec);
    CHECK(!ec);
    ClaudeTitleResult refused = read_claude_session_title(linked);
    CHECK(refused.code == ClaudeTitleResult::Code::Refused);
    CHECK(refused.say.empty());
    CHECK(refused.state.said.empty());
    auto piece = req(work, "session-6", "/work/tree");
    piece.cap = 16;
    work.write(projects / folder / "session-6.jsonl",
               std::string(8, 'x') + "\n" + ai("kept going") + std::string(300, 'y') + "\n");
    ClaudeTitleResult big = read_claude_session_title(piece);
    CHECK(big.code == ClaudeTitleResult::Code::More);
    CHECK(big.say.empty());
    CHECK(big.state.off == 9);
    piece.state = big.state;
    piece.cap = kClaudeTitleChunk;
    ClaudeTitleResult rest = read_claude_session_title(piece);
    CHECK(rest.code != ClaudeTitleResult::Code::Huge);
    CHECK(rest.say == "kept going");
    CHECK(rest.state.off > 9);
    ClaudeTitleResult carried = rest;
    carried.code = ClaudeTitleResult::Code::More;
    ClaudeTitleResult round_more = decode_claude_title_result(encode_claude_title_result(carried));
    CHECK(round_more.code == ClaudeTitleResult::Code::More);
    CHECK(round_more.say == "kept going");
    CHECK(round_more.state.off == carried.state.off);
    auto bad = req(work, "../session", "/work/tree");
    ClaudeTitleResult escaped = read_claude_session_title(bad);
    CHECK(escaped.code == ClaudeTitleResult::Code::Refused);
    ClaudeTitleResult round = decode_claude_title_result(encode_claude_title_result(renamed));
    CHECK(round.code == renamed.code);
    CHECK(round.say == renamed.say);
    CHECK(round.state.off == renamed.state.off);
    CHECK(round.state.custom == renamed.state.custom);
}

void test_a_later_piece_does_not_say_an_old_title() {
    Work work("claude-title-pieces-" + std::to_string(::getpid()));
    const std::string folder = claude_project_folder("/work/tree");
    const fs::path projects = fs::path(work.name) / ".claude" / "projects";
    const std::string first = ai("old title");
    const std::string gap(64, 'q');
    const std::string second = ai("new title");
    work.write(projects / folder / "session-8.jsonl", first + gap + "\n" + second);
    auto piece = req(work, "session-8", "/work/tree");
    piece.cap = first.size() + gap.size() + 1;
    ClaudeTitleResult more = read_claude_session_title(piece);
    CHECK(more.code == ClaudeTitleResult::Code::More);
    CHECK(more.say.empty());
    CHECK(more.state.said.empty());
    CHECK(more.state.ai == "old title");
    piece.state = more.state;
    piece.cap = 0;
    ClaudeTitleResult ready = read_claude_session_title(piece);
    CHECK(ready.code == ClaudeTitleResult::Code::Ready);
    CHECK(ready.say == "new title");
    CHECK(ready.state.said == "new title");
    auto again = req(work, "session-8", "/work/tree");
    again.cap = first.size() + gap.size() + 1;
    ClaudeTitleResult replay = read_claude_session_title(again);
    CHECK(replay.code == ClaudeTitleResult::Code::More);
    CHECK(replay.say.empty());
    CHECK(replay.state.said.empty());
}

}  // namespace

int main() {
    try {
        test_lines();
        test_partial_line();
        test_ignored_lines();
        test_learn_keeps_what_was_said();
        test_files();
        test_a_later_piece_does_not_say_an_old_title();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "claude title: %s\n", ex.what());
        return 1;
    }
    return 0;
}
