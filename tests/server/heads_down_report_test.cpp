#include "server/heads_down_report.h"

#include <cstdio>
#include <memory>
#include <string>
#include <utility>

namespace {
using namespace nexus;
using server::headsDownReport;
int failed = 0;

void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "heads_down_report_test.cpp:%d failed\n", line);
        ++failed;
    }
}
#define CHECK(x) check((x), __LINE__)

std::shared_ptr<sync::SessionEntry> add(sync::StoredSession& s, EntryKind kind, std::string text) {
    auto e = std::make_shared<sync::SessionEntry>();
    e->kind = kind;
    e->text = std::move(text);
    s.transcript.push_back(e);
    return e;
}

void report() {
    constexpr auto heading = "Heads-down ended. You used /heads-down off.";
    sync::StoredSession s;
    add(s, EntryKind::AI, "Old question?");
    s.info.headsDownFromEntry = s.transcript.size();
    s.queue = {"held prompt"};
    CHECK(headsDownReport(s, 1, heading) == "Heads-down ended. You used /heads-down off.\nNo completed work was reported.\n1 prompt queued.");
    CHECK(headsDownReport(s, 0, heading, {.outOfCredits = true, .signedOut = true, .blockedPrompt = true}) ==
        "Heads-down ended. You used /heads-down off.\nNo completed work was reported.\nWaiting for you"
        "\nOut of credits. Wait for a reset or switch accounts."
        "\nSigned out. Sign in to continue.\nA prompt needs your response.");
    add(s, EntryKind::Notice, "timer armed")->answer = true;
    add(s, EntryKind::AI, "unfinished text");
    const std::string plain = "Build stopped because the disk was full.";
    add(s, EntryKind::Notice, plain + "\n\nprivate details")->detailStart = static_cast<std::uint32_t>(plain.size() + 2);
    CHECK(headsDownReport(s, 0, heading).find("unfinished") == std::string::npos);
    add(s, EntryKind::AI, "The rebuild finished.\n**Publish it?**\n");
    add(s, EntryKind::Person, "human text");
    add(s, EntryKind::Tool, "tool text");
    add(s, EntryKind::Bus, "peer text");
    add(s, EntryKind::AI, "peer reply?")->peer = true;
    add(s, EntryKind::AI, "draft question?")->closed = false;
    s.driver.modelLimitPending = true;
    const std::string expected = "Heads-down ended. You used /heads-down off.\nLatest reply\nThe rebuild finished.\nStopped or interrupted\n" +
        plain + "\nWaiting for you\nChoose a model to continue after the usage limit.\n**Publish it?**\n2 prompts queued.";
    CHECK(headsDownReport(s, 2, heading) == expected);
    const auto copy = s;
    CHECK(headsDownReport(copy, 2, heading) == expected);
    s.driver.openTurn = 7;
    CHECK(headsDownReport(s, 2, heading).find("A turn was still running.") != std::string::npos);
    CHECK(headsDownReport(s, 2, heading).find("Publish") == std::string::npos);
    s.driver.openTurn = 0;
    s.driver.modelLimitPending = false;
    add(s, EntryKind::Notice, "The reply was cut short after a restart.");
    CHECK(headsDownReport(s, 0, heading) == "Heads-down ended. You used /heads-down off.\nNo completed work was reported.\n"
        "2 interruptions. Most recent reason\nThe reply was cut short after a restart.");
    s.info.headsDownFromEntry = s.transcript.size();
    add(s, EntryKind::AI, std::string(199, 'a') + "\xe2\x82\xac" + std::string(8000, 'b'));
    CHECK(headsDownReport(s, 0, heading) == "Heads-down ended. You used /heads-down off.\nLatest reply\n" + std::string(199, 'a'));
    s.info.headsDownFromEntry = UINT64_MAX;
    CHECK(headsDownReport(s, 0, heading) == "Heads-down ended. You used /heads-down off.\nNo completed work was reported.");
}
} // namespace

int main() {
    report();
    return failed == 0 ? 0 : 1;
}
