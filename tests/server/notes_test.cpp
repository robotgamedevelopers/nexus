// Notes (docs/notes.md; sync/notes.h, server/note_store.h, Drivers' notes verbs): wakes, timed messages delivered
// once as a turn at their time and never into one, kept across a server's restart; and the board, put on and taken
// off, with files, where of two takers exactly one wins. Time is an argument (the wall clock is the rig's); the
// drivers are a fake host's; files only under this test's working directory. No socket, no network.

#include <errno.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "policy/host.h"
#include "driver/protocol.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "server/note_store.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/client.h"
#include "sync/hub.h"
#include "sync/bus_peer.h"
#include "sync/notes.h"

namespace {

using namespace nexus;
using namespace nexus::server;
namespace fs = std::filesystem;

int failures = 0;
std::vector<std::string> lastLog;
// The hub's session limit for the next Rig.
std::size_t gSessionLimit = sync::Limits{}.sessions;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The id after `word ` in text ("Scheduled nw-…-1 for …"): a store's ids carry its epoch (sync::Notes::epoch).
std::string idAfter(const std::string& text, const std::string& word) {
    const auto at = text.find(word + " ");
    if (at == std::string::npos) return {};
    const auto from = at + word.size() + 1;
    const auto end = text.find_first_not_of("abcdefnw0123456789-", from);
    return text.substr(from, (end == std::string::npos ? text.size() : end) - from);
}
// An id of a store begun here: the prefix, 16 hex digits, the number.
bool storeId(const std::string& id, const std::string& prefix, const std::string& number) {
    return id.size() == prefix.size() + 17 + number.size() && id.starts_with(prefix) && id.ends_with("-" + number) &&
           id.substr(prefix.size(), 16).find_first_not_of("0123456789abcdef") == std::string::npos;
}

constexpr std::uint64_t kT0 = 1'796'200'000'000;   // 2026-12-02, about 08:26 UTC
constexpr std::uint64_t kMin = 60'000;

void times() {
    CHECK(sync::utcTime(0).empty());
    const auto t = sync::parseUtc("2026-12-02T16:45Z");
    CHECK(t && sync::utcTime(*t) == "2026-12-02T16:45:00Z");
    CHECK(sync::parseUtc("2026-12-02T16:45:30Z") == *t + 30'000);
    CHECK(sync::parseUtc("2028-02-29T00:00Z").has_value());
    for (const char* bad : {"2026-12-02T16:45", "2026-12-02T16:45+01:00", "2026-02-29T00:00Z", "2026-12-02T24:00Z",
                            "2026-13-01T00:00Z", "tomorrow", ""})
        CHECK(!sync::parseUtc(bad));
    CHECK(sync::parseDuration("40m") == 40 * kMin);
    CHECK(sync::parseDuration("1h30m") == 90 * kMin);
    CHECK(sync::parseDuration("2d") == 2 * 24 * 60 * kMin);
    for (const char* bad : {"", "40", "m", "2w", "0m", "1 h", "-5m", "99999999999999999999s1m"}) CHECK(!sync::parseDuration(bad));
    {
        std::string huge;
        huge.reserve(220000 * 8);
        for (int i = 0; i < 220000; ++i) huge += "1000000d";
        CHECK(!sync::parseDuration(huge));
    }
    std::string why;
    CHECK(sync::wakeTime("", "40m", kT0, &why) == kT0 + 40 * kMin);
    CHECK(!sync::wakeTime("2026-12-02T16:45Z", "40m", kT0, &why) && has(why, "not both"));
    CHECK(!sync::wakeTime("2020-01-01T00:00Z", "", kT0, &why) && has(why, "has passed"));
    CHECK(sync::wakeTime("", "30d", kT0, &why).has_value());
    CHECK(!sync::wakeTime("", "31d", kT0, &why) && has(why, "30 days"));
    CHECK(!sync::wakeTime("", "soon", kT0, &why) && has(why, "duration"));
}

void wakes() {
    sync::Notes n;
    std::string why;
    // To oneself, or to one AI of this nexus; never to a name that is not one.
    CHECK(sync::postWake(n, "ada", "ada", "Profile", "ends 16:40", kT0 + 40 * kMin, kT0, false, &why) == "nw-1");
    CHECK(sync::postWake(n, "ada", "bo", "Your review", "due", kT0 + 20 * kMin, kT0, true, &why) == "nw-2");
    CHECK(sync::postWake(n, "ada", "zed", "x", "y", kT0 + kMin, kT0, false, &why).empty() && has(why, "zed"));
    // Characters, not bytes: 4000 two-byte characters are within the limit, one more is not.
    std::string wide;
    for (int i = 0; i < 3999; ++i) wide += "\xC3\xA9";
    CHECK(!sync::postWake(n, "cy", "cy", "s", wide, kT0 + kMin, kT0, false, &why).empty());
    CHECK(sync::postWake(n, "cy", "cy", "s", wide + "\xC3\xA9", kT0 + kMin, kT0, false, &why).empty());
    // The earliest first; nothing before its time.
    CHECK(sync::dueWakes(n, kT0 + 10 * kMin).size() == 1);
    const auto due = sync::dueWakes(n, kT0 + 40 * kMin);
    CHECK(due.size() == 3 && due[1].id == "nw-2" && due[2].id == "nw-1");
    // Waiting: only on a wake one set for oneself.
    CHECK(sync::waitingUntil(n, "ada") == kT0 + 40 * kMin);
    CHECK(sync::waitingUntil(n, "bo") == 0);
    const std::string prompt = sync::wakePrompt(n.wakes[0]);
    CHECK(prompt.starts_with("Note from ada, set for " + sync::utcTime(kT0 + 40 * kMin) + " (posted " +
                             sync::utcTime(kT0) + "; id nw-1)\nWhat ada wrote is between the two lines"));
    CHECK(has(prompt, "\nSubject: Profile\n\nends 16:40\n--- "));
    const std::string listed = sync::scheduledText(n, "bo");
    CHECK(has(listed, "Pending 1") && has(listed, "nw-2") && has(listed, "from ada"));
    CHECK(has(sync::scheduledText(n, "ada"), "to yourself") && has(sync::scheduledText(n, "ada"), "to bo"));
    // Cancelled by its author or its recipient, by no one else.
    CHECK(!sync::cancelWake(n, "cy", "nw-2", &why) && has(why, "No pending"));
    CHECK(sync::cancelWake(n, "bo", "nw-2", &why));
    CHECK(!sync::cancelWake(n, "ada", "nw-2", &why));
    CHECK(sync::removeWake(n, "nw-1") && !sync::removeWake(n, "nw-1"));
    // dropWakeGone: removed; its author told by a note from nexus due now, in the same notes, only when asked and only
    // for another AI's wake; never a note about a note from nexus.
    {
        sync::Notes d;
        const std::string toBo = sync::postWake(d, "ada", "bo", "Review", "due", kT0 + kMin, kT0, true, &why);
        const std::string own = sync::postWake(d, "bo", "bo", "Mine", "x", kT0 + kMin, kT0, false, &why);
        bool removed = false;
        const std::string notice = sync::dropWakeGone(d, toBo, kT0 + 2 * kMin, true, &removed);
        CHECK(removed && !notice.empty() && d.wakes.size() == 2);
        CHECK(d.wakes[1].id == notice && d.wakes[1].author == sync::kNexusAuthor && d.wakes[1].to == "ada" &&
              d.wakes[1].due == kT0 + 2 * kMin && d.wakes[1].every == 0);
        CHECK(has(d.wakes[1].body, toBo) && has(d.wakes[1].body, "bo is no longer an AI"));
        CHECK(sync::dropWakeGone(d, own, kT0 + 2 * kMin, true, &removed).empty() && removed && d.wakes.size() == 1);
        CHECK(sync::dropWakeGone(d, notice, kT0 + 2 * kMin, true, &removed).empty() && removed && d.wakes.empty());
        CHECK(sync::dropWakeGone(d, notice, kT0 + 2 * kMin, true, &removed).empty() && !removed);
        const std::string untold = sync::postWake(d, "ada", "bo", "R", "d", kT0 + kMin, kT0, true, &why);
        CHECK(sync::dropWakeGone(d, untold, kT0 + 2 * kMin, false, &removed).empty() && removed && d.wakes.empty());
    }
    CHECK(sync::waitingUntil(n, "ada") == 0);
    // No count of pending wakes per author (owner, 2026-12-20: "There is only one limit, 1024 max child agents."): the
    // 50 that were refused past are all taken, and as many more.
    sync::Notes full;
    for (int i = 0; i < 500; ++i)
        CHECK(!sync::postWake(full, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why).empty());
    CHECK(full.wakes.size() == 500);
    CHECK(!sync::postWake(full, "bo", "bo", "s", "b", kT0 + kMin, kT0, false, &why).empty());
}

// A key (Emma, 2026-12-02): a wake posted again with the key of one its author has pending replaces it, never stacks;
// another author's same key, or another key, is a wake of its own.
void wakeKeys() {
    sync::Notes n;
    std::string why, replaced;
    const std::string first = sync::postWake(n, "ada", "ada", "CI", "check run 1", kT0 + 10 * kMin, kT0, false, &why,
                                             "ci-watch", &replaced);
    CHECK(first == "nw-1" && replaced.empty());
    CHECK(has(sync::scheduledText(n, "ada"), "key ci-watch"));
    const std::string again = sync::postWake(n, "ada", "ada", "CI", "check run 2", kT0 + 20 * kMin, kT0, false, &why,
                                             "ci-watch", &replaced);
    CHECK(again == "nw-2" && replaced == "nw-1" && n.wakes.size() == 1 && n.wakes[0].body == "check run 2");
    replaced.clear();
    CHECK(sync::postWake(n, "bo", "bo", "CI", "bo's", kT0 + kMin, kT0, false, &why, "ci-watch", &replaced) == "nw-3" &&
          replaced.empty());
    CHECK(sync::postWake(n, "ada", "ada", "x", "y", kT0 + kMin, kT0, false, &why, "other", &replaced) == "nw-4" &&
          replaced.empty() && n.wakes.size() == 3);
    CHECK(sync::postWake(n, "ada", "ada", "x", "y", kT0 + kMin, kT0, false, &why, "Bad Key").empty() &&
          has(why, "slug"));
    CHECK(sync::postWake(n, "ada", "ada", "x", "y", kT0 + kMin, kT0, false, &why, "-x").empty());
    CHECK(sync::postWake(n, "ada", "ada", "x", "y", kT0 + kMin, kT0, false, &why, std::string(65, 'a')).empty());
    CHECK(sync::decodeNotes(sync::encodeNotes(n)) == n);
    sync::Notes full;
    for (int i = 0; i < 49; ++i) sync::postWake(full, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why);
    CHECK(!sync::postWake(full, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "k").empty());
    CHECK(!sync::postWake(full, "ada", "ada", "s", "b2", kT0 + kMin, kT0, false, &why, "k").empty() &&
          full.wakes.size() == 50);
    // A new key past 50 is a wake of its own, never refused for the count.
    CHECK(!sync::postWake(full, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "k2").empty() &&
          full.wakes.size() == 51);
}

void board() {
    sync::Notes n;
    std::string why;
    const std::string shared = sync::postNote(n, "ada", "", "Who takes the build?\nIt is red.", {}, kT0, false, &why);
    const std::string forBo = sync::postNote(n, "ada", "bo", "For you", {{"log.txt", 10}}, kT0 + 1, true, &why);
    const std::string mine = sync::postNote(n, "ada", "ada", "Remember the profile", {}, kT0 + 2, false, &why);
    CHECK(shared == "nb-1" && forBo == "nb-2" && mine == "nb-3");
    CHECK(sync::postNote(n, "ada", "zed", "x", {}, kT0, false, &why).empty() && has(why, "zed"));
    CHECK(sync::postNote(n, "ada", "", " \n", {}, kT0, false, &why).empty());
    CHECK(sync::postNote(n, "ada", "", "x", {{"big", sync::kMaxFileBytes + 1}}, kT0, false, &why).empty());
    CHECK(sync::postNote(n, "ada", "", "x", {{"a", 9 << 20}, {"b", 9 << 20}, {"c", 9 << 20}, {"d", 9 << 20},
                                            {"e", 9 << 20}, {"f", 9 << 20}}, kT0, false, &why).empty() &&
          has(why, "50 MB"));
    // Who sees what: shared to all; a note to bo to bo and ada; a private one to ada alone.
    const std::string ab = sync::boardText(n, "ada"), bb = sync::boardText(n, "bo"), cb = sync::boardText(n, "cy");
    CHECK(ab.find("Shared") < ab.find("For you") && ab.find("For you") < ab.find("Private"));
    CHECK(has(ab, "nb-1") && has(ab, "nb-2") && has(ab, "nb-3") && has(ab, "Posted by you for others"));
    CHECK(has(bb, "nb-1") && has(bb, "nb-2") && !has(bb, "nb-3") && has(bb, "[1 file]"));
    CHECK(has(cb, "nb-1") && !has(cb, "nb-2") && !has(cb, "nb-3"));
    CHECK(has(cb, "Who takes the build?") && !has(cb, "It is red."));
    CHECK(sync::noteFor(n, "cy", "nb-2", &why) == nullptr && has(why, "No note"));
    CHECK(has(sync::readText(*sync::noteFor(n, "bo", "nb-2", &why)), "log.txt"));
    // Take: one taker wins; the next is told who took it and when.
    CHECK(sync::takeNote(n, "bo", "nb-1", kT0 + 5, &why));
    CHECK(!sync::takeNote(n, "cy", "nb-1", kT0 + 6, &why) && has(why, "already taken by bo at " + sync::utcTime(kT0 + 5)));
    CHECK(!sync::takeNote(n, "cy", "nb-2", kT0 + 6, &why) && has(why, "No note"));
    CHECK(sync::takeNote(n, "ada", "nb-2", kT0 + 7, &why));
    CHECK(!has(sync::boardText(n, "cy"), "nb-1"));
    // Taken records go after 30 days.
    sync::dropOldTaken(n, kT0 + sync::kTakenKeptMs + 10);
    CHECK(n.board.size() == 1 && n.board[0].id == "nb-3");
    // No count of open notes per author (owner, 2026-12-20: "There is only one limit, 1024 max child agents.").
    sync::Notes full;
    for (int i = 0; i < 500; ++i) CHECK(!sync::postNote(full, "ada", "", "x", {}, kT0, false, &why).empty());
    CHECK(full.board.size() == 500);
    CHECK(sync::takeNote(full, "bo", "nb-1", kT0, &why));
    CHECK(!sync::postNote(full, "ada", "", "x", {}, kT0, false, &why).empty());
}

// board lists the newest 20 open notes, one line each, and how many more are open; board all lists every note, the
// taken ones with who took them and when (Emma, 2026-12-02).
void boardListing() {
    sync::Notes n;
    std::string why;
    for (int i = 1; i <= 25; ++i)
        sync::postNote(n, "ada", "", "note " + std::to_string(i) + "\nsecond line", {}, kT0 + i, false, &why);
    CHECK(sync::takeNote(n, "bo", "nb-25", kT0 + 30, &why));
    const std::string listed = sync::boardText(n, "cy");
    CHECK(!has(listed, "nb-25 ") && has(listed, "nb-24 ") && has(listed, "nb-5 ") && !has(listed, "nb-4 "));
    CHECK(listed.find("nb-24 ") < listed.find("nb-5 ") && !has(listed, "second line"));
    CHECK(has(listed, "4 more open notes not shown; board all"));
    const std::string all = sync::boardText(n, "cy", true);
    CHECK(has(all, "nb-25 ") && has(all, "taken by bo at " + sync::utcTime(kT0 + 30)) && has(all, "nb-1 ") &&
          !has(all, "more open"));
}

void stored() {
    sync::Notes n;
    std::string why;
    sync::postWake(n, "ada", "ada", "Line one", "two\nlines: and 12:34", kT0 + kMin, kT0, false, &why);
    sync::postNote(n, "ada", "", "shared", {{"a b.txt", 3}, {"c", 0}}, kT0, false, &why);
    sync::postNote(n, "ada", "bo", "for bo", {}, kT0, true, &why);
    sync::takeNote(n, "bo", "nb-3", kT0 + 9, &why);
    const std::string text = sync::encodeNotes(n);
    CHECK(sync::decodeNotes(text) == n);
    CHECK(!sync::decodeNotes("junk"));
    CHECK(!sync::decodeNotes(text.substr(0, text.size() - 3)));
    CHECK(!sync::decodeNotes(text + "5:other"));
    CHECK(sync::decodeNotes(sync::encodeNotes({})) == sync::Notes{});
    // An epoch is in every id after the prefix, and kept.
    sync::Notes e;
    e.epoch = "0123456789abcdef";
    CHECK(sync::postWake(e, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why) == "nw-0123456789abcdef-1");
    CHECK(sync::postNote(e, "ada", "", "t", {}, kT0, false, &why) == "nb-0123456789abcdef-2");
    CHECK(sync::decodeNotes(sync::encodeNotes(e)) == e);
    // A wake set for oneself keeps the session it was set in (a "wake-session" record after it); one for another AI
    // keeps none; a wake-session with no wake before it is not read.
    sync::Notes s;
    sync::postWake(s, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, {}, nullptr, 7);
    sync::postWake(s, "ada", "bo", "s", "b", kT0 + kMin, kT0, true, &why, {}, nullptr, 7);
    CHECK(s.wakes.size() == 2 && s.wakes[0].session == 7 && s.wakes[1].session == 0);
    const std::string withSession = sync::encodeNotes(s);
    CHECK(has(withSession, "wake-session"));
    CHECK(sync::decodeNotes(withSession) == s);
    CHECK(!has(text, "wake-session"));
    // A key names one wake per session it comes back to: ada's "ci" timer in session 7 and in session 8 are two; set
    // again in 7, it replaces 7's only.
    sync::Notes k;
    std::string replaced;
    const std::string in7 = sync::postWake(k, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "ci", &replaced, 7);
    const std::string in8 = sync::postWake(k, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "ci", &replaced, 8);
    CHECK(!in7.empty() && !in8.empty() && replaced.empty() && k.wakes.size() == 2);
    CHECK(!sync::postWake(k, "ada", "ada", "s", "b2", kT0 + kMin, kT0, false, &why, "ci", &replaced, 7).empty());
    CHECK(replaced == in7 && k.wakes.size() == 2 && k.wakes[0].id == in8);
    // `scheduled` asked in session 8 says which of ada's own wakes come back to another session: 7's, not 8's; asked
    // from no known session it says nothing of sessions. Plant: drop the "set in another session" clause.
    sync::postWake(k, "bo", "ada", "s", "from bo", kT0 + kMin, kT0, true, &why);
    const std::string from8 = sync::scheduledText(k, "ada", 8);
    const auto lineOf = [&](const std::string& text, const std::string& id) {
        const auto at = text.find(id);
        return at == text.npos ? std::string() : text.substr(at, text.find('\n', at) - at);
    };
    CHECK(has(lineOf(from8, k.wakes[1].id), "set in another session"));
    CHECK(!has(lineOf(from8, in8), "set in another session"));
    CHECK(!has(lineOf(from8, k.wakes[2].id), "set in another session"));     // from bo: it goes where messages go
    CHECK(!has(sync::scheduledText(k, "ada"), "another session"));
}

// Refused at posting, never at delivery (cold review 2026-12-02): text that is not UTF-8; and a stored note with more
// files than a note may carry is not read.
void refusals() {
    sync::Notes n;
    std::string why;
    const std::string bad = std::string("ok") + char(0xff) + "?";
    CHECK(sync::postWake(n, "ada", "ada", bad, "b", kT0 + kMin, kT0, false, &why).empty() && has(why, "UTF-8"));
    CHECK(sync::postWake(n, "ada", "ada", "s", bad, kT0 + kMin, kT0, false, &why).empty() && has(why, "UTF-8"));
    CHECK(sync::postNote(n, "ada", "", bad, {}, kT0, false, &why).empty() && has(why, "UTF-8"));
    CHECK(n.wakes.empty() && n.board.empty());
    sync::Notes many;
    many.board.push_back(sync::BoardNote{"nb-1", "ada", "", kT0, "t", {}, {}, 0});
    for (std::size_t i = 0; i <= sync::kMaxFilesPerNote; ++i)
        many.board[0].files.push_back(sync::NoteFile{"f" + std::to_string(i), 1});
    CHECK(!sync::decodeNotes(sync::encodeNotes(many)));
    many.board[0].files.pop_back();
    CHECK(sync::decodeNotes(sync::encodeNotes(many)) == many);

    // BUG-01: unsigned wrap in Fields::str(), overflowing numbers/takenAt, and unsafe note/file names are refused.
    CHECK(!sync::decodeNotes("nexus-notes 2\n18446744073709551589:abc"));
    CHECK(!sync::decodeNotes("nexus-notes 2\n4:next20:99999999999999999999"));
    auto fieldStr = [](std::string_view v) { return std::to_string(v.size()) + ":" + std::string(v); };
    const std::string badTakenAt = std::string("nexus-notes 1\n") + fieldStr("note") + fieldStr("nb-1") +
        fieldStr("ada") + fieldStr("") + fieldStr("1") + fieldStr("hello") + fieldStr("bo") +
        fieldStr("99999999999999999999") + fieldStr("0");
    CHECK(!sync::decodeNotes(badTakenAt));
    const std::string badTakenAtSuffix = std::string("nexus-notes 1\n") + fieldStr("note") + fieldStr("nb-1") +
        fieldStr("ada") + fieldStr("") + fieldStr("1") + fieldStr("hello") + fieldStr("bo") +
        fieldStr("123x") + fieldStr("0");
    CHECK(!sync::decodeNotes(badTakenAtSuffix));
    for (const char* badId : {"../etc", "a/b", ".", "..", ""}) {
        const std::string badNoteId = std::string("nexus-notes 1\n") + fieldStr("note") + fieldStr(badId) +
            fieldStr("ada") + fieldStr("") + fieldStr("1") + fieldStr("hello") + fieldStr("") +
            fieldStr("") + fieldStr("0");
        CHECK(!sync::decodeNotes(badNoteId));
        const std::string badFile = std::string("nexus-notes 1\n") + fieldStr("note") + fieldStr("nb-1") +
            fieldStr("ada") + fieldStr("") + fieldStr("1") + fieldStr("hello") + fieldStr("") +
            fieldStr("") + fieldStr("1") + fieldStr(badId) + fieldStr("10");
        CHECK(!sync::decodeNotes(badFile));
    }
}

// Timers (docs/notes.md, "Timers"; models/RepeatWakes.tla): a wake with `every` and a key repeats on its cadence.
// Which wakes are overdue, and a batch's one receipt naming each of its wakes (sync::overdue, batchId, receiptNames).
void overdueParts() {
    sync::Wake a{"nw-e-1", "ada", "ada", kT0, kT0 + kMin, "One", "first"};
    sync::Wake b{"nw-e-2", "bo", "ada", kT0, kT0 + 2 * kMin, "Two", "second"};
    sync::Wake t{"nw-e-3", "ada", "ada", kT0, kT0 + kMin, "Timer", "t", "k", 0, 30 * kMin, kT0 + kMin};
    CHECK(!sync::overdue(a, kT0));                                   // not due
    CHECK(!sync::overdue(a, kT0 + kMin + sync::kOverdueMs - 1));     // due, not a minute late: live
    CHECK(sync::overdue(a, kT0 + kMin + sync::kOverdueMs));
    CHECK(!sync::overdue(t, kT0 + 100 * kMin));                      // a timer's missed times are one delivery already
    const std::string id = sync::batchId({a, b, t});
    CHECK(id == "nw-e-1+nw-e-2+nw-e-3@" + std::to_string(kT0 + kMin));
    CHECK(sync::receiptNames(id, "nw-e-1") && sync::receiptNames(id, "nw-e-2") &&
          sync::receiptNames(id, sync::deliveryId(t)));
    CHECK(!sync::receiptNames(id, "nw-e-") && !sync::receiptNames(id, "nw-e-3") && !sync::receiptNames(id, ""));
    CHECK(sync::receiptNames("nw-e-1", "nw-e-1") && !sync::receiptNames("nw-e-11", "nw-e-1"));
    const std::string prompt = sync::overduePrompt({a, b}, kT0 + 3 * 24 * 60 * kMin);
    const std::string set = "; set " + sync::utcTime(kT0) + ")";
    CHECK(has(prompt, "2 timed messages came due while you were away or busy"));
    CHECK(has(prompt, "[1 of 2] OVERDUE: due " + sync::utcTime(kT0 + kMin) + " (2d23h59m ago" + set +
                      "\nNote from ada"));
    CHECK(has(prompt, "[2 of 2] OVERDUE: due " + sync::utcTime(kT0 + 2 * kMin) + " (2d23h58m ago" + set +
                      "\nNote from bo"));
    // The authors' words only inside their envelopes (BUS-1): the subject is in the envelope, never in nexus's line.
    CHECK(!has(prompt, set + ", subject"));
    const std::string shown = sync::overdueDisplay({a, b}, kT0 + 3 * 24 * 60 * kMin);
    CHECK(has(shown, "[2 of 2] OVERDUE: due " + sync::utcTime(kT0 + 2 * kMin) + " (2d23h58m ago" + set +
                     ", from bo (id nw-e-2)\n\nTwo\n\nsecond"));
    // One overdue alone (re-63d6d9b1): its lateness and when it was set stated, with no "[1 of 1]" and no count.
    const std::string one = sync::overduePrompt({b}, kT0 + 2 * 24 * 60 * kMin + 2 * kMin);
    CHECK(has(one, "A timed message came due while you were away or busy"));
    CHECK(has(one, "\n\nOVERDUE: due " + sync::utcTime(kT0 + 2 * kMin) + " (2d ago" + set + "\nNote from bo"));
    CHECK(!has(one, "[1 of 1]") && !has(one, "timed messages came due"));
    const std::string oneShown = sync::overdueDisplay({b}, kT0 + 2 * kMin + 90 * kMin);
    CHECK(has(oneShown, "\n\nOVERDUE: due " + sync::utcTime(kT0 + 2 * kMin) + " (1h30m ago" + set +
                        ", from bo (id nw-e-2)\n\nTwo\n\nsecond"));
}

void timers() {
    std::string why;
    CHECK(sync::durationText(30 * kMin) == "30m" && sync::durationText(24 * 60 * kMin) == "1d");
    CHECK(sync::durationText(150 * kMin) == "2h30m" && sync::durationText(90'000) == "1m30s");
    CHECK(sync::parseDuration(sync::durationText(7 * 24 * 60 * kMin + 61'000)) == 7 * 24 * 60 * kMin + 61'000);
    // First at at or in when given, else one period from now.
    auto t = sync::wakeSchedule("", "", "1d", "daily", kT0, &why);
    CHECK(t && t->due == kT0 + 24 * 60 * kMin && t->every == 24 * 60 * kMin);
    t = sync::wakeSchedule("", "10m", "1h", "k", kT0, &why);
    CHECK(t && t->due == kT0 + 10 * kMin && t->every == 60 * kMin);
    t = sync::wakeSchedule("2026-12-03T08:00Z", "", "1d", "standup", kT0, &why);
    CHECK(t && t->due == *sync::parseUtc("2026-12-03T08:00Z") && t->every == 24 * 60 * kMin);
    t = sync::wakeSchedule("", "40m", "", "", kT0, &why);
    CHECK(t && t->due == kT0 + 40 * kMin && t->every == 0);
    // Every refusal, in words.
    CHECK(!sync::wakeSchedule("", "", "1d", "", kT0, &why) && has(why, "needs a key"));
    CHECK(!sync::wakeSchedule("", "", "4m59s", "k", kT0, &why) && has(why, "every 5m at the least") && has(why, "shorter"));
    CHECK(sync::wakeSchedule("", "", "5m", "k", kT0, &why).has_value());
    CHECK(sync::wakeSchedule("", "", "30d", "k", kT0, &why).has_value());
    CHECK(!sync::wakeSchedule("", "", "30d1s", "k", kT0, &why) && has(why, "30d at the most") && has(why, "longer"));
    CHECK(!sync::wakeSchedule("", "", "daily", "k", kT0, &why) && has(why, "Give `every` as a duration"));
    CHECK(!sync::wakeSchedule("2026-12-03T08:00Z", "1h", "1d", "k", kT0, &why) && has(why, "not both"));
    CHECK(!sync::wakeSchedule("2020-01-01T00:00Z", "", "1d", "k", kT0, &why) && has(why, "has passed"));
    CHECK(!sync::wakeSchedule("", "31d", "1d", "k", kT0, &why) && has(why, "30 days"));
    // The cadence: the first slot strictly after now.
    CHECK(sync::nextDue(kT0, 10 * kMin, kT0) == kT0 + 10 * kMin);
    CHECK(sync::nextDue(kT0, 10 * kMin, kT0 + 10 * kMin) == kT0 + 20 * kMin);
    CHECK(sync::nextDue(kT0, 10 * kMin, kT0 + 10 * kMin - 1) == kT0 + 10 * kMin);
    CHECK(sync::nextDue(kT0, 10 * kMin, kT0 - 1) == kT0);
    CHECK(sync::nextDue(kT0, 10 * kMin, kT0 + 1000 * kMin + 1) == kT0 + 1010 * kMin);

    sync::Notes n;
    std::string replaced;
    // postWake itself refuses a timer with no key, or a period out of range.
    CHECK(sync::postWake(n, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, {}, nullptr, 0, 10 * kMin).empty() &&
          has(why, "needs a key"));
    CHECK(sync::postWake(n, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "k", nullptr, 0, 4 * kMin).empty());
    CHECK(sync::postWake(n, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "k", nullptr, 0, 31 * 24 * 60 * kMin)
              .empty());
    CHECK(n.wakes.empty());
    const std::string t1 = sync::postWake(n, "ada", "ada", "Review", "the day's PRs", kT0 + 10 * kMin, kT0, false, &why,
                                          "review", &replaced, 0, 10 * kMin);
    CHECK(t1 == "nw-1" && n.wakes[0].every == 10 * kMin && n.wakes[0].start == kT0 + 10 * kMin);
    // Not waiting: a timer would keep its AI's pip glowing for good.
    CHECK(sync::waitingUntil(n, "ada") == 0);
    CHECK(has(sync::scheduledText(n, "ada"), "  every 10m  key review"));
    const std::string prompt = sync::wakePrompt(n.wakes[0]);
    CHECK(prompt.starts_with("Timer from ada, due " + sync::utcTime(kT0 + 10 * kMin) + ", repeating every 10m (key "
                             "review; set " + sync::utcTime(kT0) + "; id nw-1, which cancel takes to stop it)\n"));
    // Each delivery has its own receipt id; a wake delivered once keeps its own id.
    const std::string d1 = sync::deliveryId(n.wakes[0]);
    CHECK(d1 == "nw-1@" + std::to_string(kT0 + 10 * kMin));
    // Delivered on time: the next slot.
    CHECK(sync::wakeDelivered(n, t1, kT0 + 10 * kMin));
    CHECK(n.wakes.size() == 1 && n.wakes[0].due == kT0 + 20 * kMin && sync::deliveryId(n.wakes[0]) != d1);
    CHECK(sync::dueWakes(n, kT0 + 19 * kMin).empty() && sync::dueWakes(n, kT0 + 20 * kMin).size() == 1);
    // A long gap (the AI busy, the server down): the slots missed are this one delivery, and the next is on the
    // cadence, after now; never a burst.
    CHECK(sync::wakeDelivered(n, t1, kT0 + 125 * kMin));
    CHECK(n.wakes[0].due == kT0 + 130 * kMin && sync::dueWakes(n, kT0 + 125 * kMin).empty());
    // Set again with its key: replaced, never stacked; a timer and a wake of one key replace each other.
    const std::string t2 = sync::postWake(n, "ada", "ada", "Review", "v2", kT0 + 5 * kMin, kT0, false, &why, "review",
                                          &replaced, 0, 60 * kMin);
    CHECK(!t2.empty() && replaced == t1 && n.wakes.size() == 1 && n.wakes[0].every == 60 * kMin);
    replaced.clear();
    const std::string once = sync::postWake(n, "ada", "ada", "Review", "just once", kT0 + 5 * kMin, kT0, false, &why,
                                            "review", &replaced);
    CHECK(!once.empty() && replaced == t2 && n.wakes.size() == 1 && n.wakes[0].every == 0);
    CHECK(sync::wakeDelivered(n, once, kT0 + 5 * kMin) && n.wakes.empty());
    // Cancel is final: by its author or its recipient, and nothing of it is left.
    const std::string t3 = sync::postWake(n, "ada", "bo", "Standup", "notes", kT0 + kMin, kT0, true, &why, "standup",
                                          nullptr, 0, 24 * 60 * kMin);
    CHECK(has(sync::scheduledText(n, "bo"), "from ada") && has(sync::scheduledText(n, "bo"), "every 1d"));
    CHECK(sync::cancelWake(n, "bo", t3, &why) && n.wakes.empty() && !sync::wakeDelivered(n, t3, kT0 + 2 * kMin));
    // Timers have no count either.
    sync::Notes full;
    for (int i = 0; i < 200; ++i)
        CHECK(!sync::postWake(full, "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &why, "k" + std::to_string(i),
                              nullptr, 0, 10 * kMin).empty());
    CHECK(full.wakes.size() == 200);
}

// A timer in the file: version 2 only while one is pending, so a store with none stays version 1, which a build from
// before timers reads; version 1 files are read as they are (the upgrade: no timer in them); a wake-every record is
// read only in version 2, after its wake, with a period this build takes and a due on its cadence.
void storedTimers() {
    std::string why;
    sync::Notes n;
    n.epoch = "0123456789abcdef";
    sync::postWake(n, "ada", "ada", "once", "b", kT0 + kMin, kT0, false, &why, {}, nullptr, 7);
    CHECK(sync::encodeNotes(n).starts_with("nexus-notes 1\n"));
    const std::string t = sync::postWake(n, "ada", "ada", "daily", "b", kT0 + 10 * kMin, kT0, false, &why, "daily",
                                         nullptr, 7, 24 * 60 * kMin);
    sync::wakeDelivered(n, t, kT0 + 3 * 24 * 60 * kMin);
    const std::string v2 = sync::encodeNotes(n);
    CHECK(v2.starts_with("nexus-notes 2\n") && has(v2, "10:wake-every"));
    CHECK(sync::decodeNotes(v2) == n);
    CHECK(n.wakes[1].due == kT0 + 10 * kMin + 3 * 24 * 60 * kMin && n.wakes[1].session == 7);
    // The timer gone: version 1 again.
    sync::cancelWake(n, "ada", t, &why);
    CHECK(sync::encodeNotes(n).starts_with("nexus-notes 1\n") && sync::decodeNotes(sync::encodeNotes(n)) == n);
    // A version 1 file as a build before timers wrote it: read whole, every wake delivered once.
    const std::string v1 = "nexus-notes 1\n4:next1:24:wake4:nw-13:ada3:ada13:179620000000013:1796200060000"
                           "1:s1:b0:";
    const auto old = sync::decodeNotes(v1);
    CHECK(old && old->wakes.size() == 1 && old->wakes[0].every == 0 && old->wakes[0].start == 0 &&
          old->wakes[0].due == kT0 + kMin);
    // wake-every in a version 1 file, before any wake, naming another, off its cadence or out of range: not read.
    const std::string rec = "10:wake-every4:nw-17:6000000" + std::string("13:1796200060000");
    CHECK(sync::decodeNotes("nexus-notes 2\n4:next1:24:wake4:nw-13:ada3:ada13:179620000000013:1796200060000"
                            "1:s1:b0:" + rec));
    CHECK(!sync::decodeNotes(v1 + rec));
    CHECK(!sync::decodeNotes("nexus-notes 2\n4:next1:2" + rec));
    CHECK(!sync::decodeNotes("nexus-notes 2\n4:next1:24:wake4:nw-13:ada3:ada13:179620000000013:1796200060000"
                             "1:s1:b0:10:wake-every4:nw-27:600000013:1796200060000"));
    CHECK(!sync::decodeNotes("nexus-notes 2\n4:next1:24:wake4:nw-13:ada3:ada13:179620000000013:1796200060000"
                             "1:s1:b0:10:wake-every4:nw-17:600000013:1796200000001"));
    CHECK(!sync::decodeNotes("nexus-notes 2\n4:next1:24:wake4:nw-13:ada3:ada13:179620000000013:1796200060000"
                             "1:s1:b0:10:wake-every4:nw-15:6000013:1796200060000"));
    CHECK(!sync::decodeNotes("nexus-notes 3\n4:next1:2"));
}

// ---- The store's files: under this test's working directory only.

void writeFile(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// The notes' own directory only, never a parent: a server directory moved or removed while it runs is not made again
// at its old name (server_lock_functional, 2026-12-03). The notes are not opened there, and say why.
void storeNeverMakesItsParent() {
    const fs::path here = fs::current_path() / "store-parent";
    fs::remove_all(here);
    NoteStore book((here / "srv" / "notes").string());
    std::string why;
    CHECK(!book.open(&why) && why.find("cannot make") != std::string::npos);
    CHECK(!fs::exists(here));
}

void storeFiles() {
    const fs::path here = fs::current_path() / "store-files";
    fs::remove_all(here);
    const fs::path work = here / "work", outside = here / "outside";
    writeFile(work / "log.txt", "log");
    writeFile(work / "sub" / "plan.md", "plan");
    writeFile(outside / "secret.txt", "no");
    fs::create_directory_symlink(outside, work / "escape");
    NoteStore book((here / "notes").string());
    std::string why;
    CHECK(book.open(&why) && why.empty());
    NoteStore::Staged staged;
    const std::vector<sync::NoteFile>& files = staged.files;
    // Inside the work directory, a relative path under it: taken.
    CHECK(book.check({"log.txt", (work / "sub" / "plan.md").string()}, ImageScope{{work.string()}, {}}, &staged,
                     &why));
    CHECK(files.size() == 2 && files[0].name == "log.txt" && files[0].size == 3);
    const auto refused = [&](const std::vector<std::string>& paths) {
        NoteStore::Staged none;
        return !book.check(paths, ImageScope{{work.string()}, {}}, &none, &why);
    };
    // Outside it, also through a symbolic link inside it: refused.
    CHECK(refused({(outside / "secret.txt").string()}) && has(why, "outside"));
    CHECK(refused({"escape/secret.txt"}) && has(why, "symbolic link"));
    CHECK(refused({"../outside/secret.txt"}) && has(why, "outside"));
    CHECK(refused({"missing"}) && has(why, "no such file"));
    CHECK(refused({"log.txt", "log.txt"}) && has(why, "Two files"));
    // Over 10 MB: refused (a sparse file; nothing is written).
    std::ofstream(work / "big.bin").close();
    fs::resize_file(work / "big.bin", sync::kMaxFileBytes + 1);
    CHECK(refused({"big.bin"}) && has(why, "10 MB"));
    // In, then out into a reader's directory, never over a file there.
    CHECK(book.copyIn("nb-1", staged, &why));
    sync::BoardNote note{"nb-1", "ada", "", kT0, "t", files, {}, 0};
    const fs::path reader = here / "reader";
    fs::create_directories(reader);
    writeFile(reader / "plan.md", "mine");
    std::vector<std::string> copied;
    CHECK(!book.copyOut(note, "", ImageScope{{reader.string()}, {}}, &copied, &why) && has(why, "plan.md is already"));
    CHECK(copied.empty() && !fs::exists(reader / "log.txt") && readFile(reader / "plan.md") == "mine");
    CHECK(book.copyOut(note, "log.txt", ImageScope{{reader.string()}, {}}, &copied, &why) && readFile(reader / "log.txt") == "log");
    book.removeFiles("nb-1");
    CHECK(!fs::exists(here / "notes" / "files" / "nb-1"));
    // Saved and read again; a file it cannot read is put aside, said, and the notes start empty.
    std::string w;
    sync::postWake(book.notes(), "ada", "ada", "s", "b", kT0 + kMin, kT0, false, &w);
    CHECK(book.save(&why));
    NoteStore again((here / "notes").string());
    CHECK(again.open(&why) && again.notes() == book.notes());
    writeFile(here / "notes" / "notes", "not notes");
    NoteStore broken((here / "notes").string());
    why.clear();
    CHECK(broken.open(&why) && has(why, "moved aside") && broken.notes().wakes.empty() &&
          broken.notes().board.empty() && broken.notes().epoch.size() == 16 && broken.notes().epoch != book.notes().epoch);
    CHECK(fs::exists(here / "notes" / "notes.unreadable"));
    fs::remove_all(here);
}

// Outside the roots, a path is refused by its text before anything is opened: the same words whether it exists, is
// missing, or sits in a folder no one may read (no privacy prompt, no hang on a dead mount, nothing said about what is
// there); a link to a folder outside is never followed; over 20 paths is refused before any is opened (second review
// 2026-12-02: every path was opened as the server's user first).
void storeOutsideUnopened() {
    const fs::path here = fs::current_path() / "store-outside";
    fs::remove_all(here);
    const fs::path work = here / "work", outside = here / "outside";
    writeFile(work / "a.txt", "a");
    writeFile(outside / "there.txt", "x");
    writeFile(outside / "shut" / "in.txt", "x");
    fs::permissions(outside / "shut", fs::perms::none);
    fs::create_directory_symlink(outside, work / "link");
    NoteStore book((here / "notes").string());
    std::string why;
    CHECK(book.open(&why));
    const ImageScope scope{{work.string()}, {}};
    const auto said = [&](const std::string& path) {
        NoteStore::Staged none;
        why.clear();
        CHECK(!book.check({path}, scope, &none, &why));
        return why.compare(0, path.size(), path) == 0 ? why.substr(path.size()) : why;
    };
    const std::string outsideWords = " is outside your work directory and your own temporary directory; attach only "
                                     "files from those (nexus's file rule).";
    CHECK(said((outside / "there.txt").string()) == outsideWords);
    CHECK(said((outside / "missing.txt").string()) == outsideWords);
    CHECK(said((outside / "nowhere" / "missing.txt").string()) == outsideWords);
    CHECK(said((outside / "shut" / "in.txt").string()) == outsideWords);
    CHECK(said((work / ".." / "outside" / "there.txt").string()) == outsideWords);
    CHECK(said("link/there.txt") == " goes through a symbolic link; attach the file by its own path.");
    std::vector<std::string> many(sync::kMaxFilesPerNote + 1, "a.txt");
    many[0] = (outside / "missing.txt").string();
    NoteStore::Staged none;
    CHECK(!book.check(many, scope, &none, &why) && has(why, "at most 20") && none.fds.empty());
    fs::permissions(outside / "shut", fs::perms::owner_all);
    fs::remove_all(here);
}

// A file swapped after its check, a hard link, a file grown: what is copied in is what was checked (cold review
// 2026-12-02: check-then-copy by path let a symbolic link put in place after the check carry a file from outside in).
void storeRaces() {
    const fs::path here = fs::current_path() / "store-races";
    fs::remove_all(here);
    const fs::path work = here / "work", outside = here / "outside";
    writeFile(work / "a.txt", "mine");
    writeFile(work / "grows.txt", "1234");
    writeFile(outside / "secret.txt", "secret");
    NoteStore book((here / "notes").string());
    std::string why;
    CHECK(book.open(&why));
    {
        // Swapped for a symbolic link to a file outside between the check and the copy: the checked file goes in.
        NoteStore::Staged staged;
        CHECK(book.check({"a.txt"}, ImageScope{{work.string()}, {}}, &staged, &why));
        fs::remove(work / "a.txt");
        fs::create_symlink(outside / "secret.txt", work / "a.txt");
        CHECK(book.copyIn("nb-race", staged, &why));
        CHECK(readFile(here / "notes" / "files" / "nb-race" / "a.txt") == "mine");
        // A symbolic link at the last step is refused outright.
        NoteStore::Staged link;
        CHECK(!book.check({"a.txt"}, ImageScope{{work.string()}, {}}, &link, &why) && has(why, "symbolic link"));
    }
    {
        // A hard link to a file outside: inside by path, outside by content; refused.
        std::error_code ec;
        fs::create_hard_link(outside / "secret.txt", work / "hard.txt", ec);
        CHECK(!ec);
        NoteStore::Staged staged;
        CHECK(!book.check({"hard.txt"}, ImageScope{{work.string()}, {}}, &staged, &why) && has(why, "hard links"));
    }
    {
        // Grown after its check: no more than the checked size goes in (and the note's size stays true).
        NoteStore::Staged staged;
        CHECK(book.check({"grows.txt"}, ImageScope{{work.string()}, {}}, &staged, &why) && staged.files[0].size == 4);
        std::ofstream(work / "grows.txt", std::ios::app) << "5678";
        CHECK(book.copyIn("nb-grow", staged, &why));
        CHECK(readFile(here / "notes" / "files" / "nb-grow" / "grows.txt") == "1234");
    }
    {
        // Out: a link put where the copy goes is never written through.
        const fs::path reader = here / "reader";
        fs::create_directories(reader);
        fs::create_symlink(outside / "planted.txt", reader / "a.txt");
        sync::BoardNote note{"nb-race", "ada", "", kT0, "t", {sync::NoteFile{"a.txt", 4}}, {}, 0};
        std::vector<std::string> copied;
        CHECK(!book.copyOut(note, "", ImageScope{{reader.string()}, {}}, &copied, &why) && copied.empty());
        CHECK(!fs::exists(outside / "planted.txt"));
        // The work directory itself swapped for a link to a folder outside: refused, nothing written there (second
        // review 2026-12-02: only the last name was pinned).
        const fs::path linked = here / "linked";
        fs::create_directory_symlink(outside, linked);
        copied.clear();
        CHECK(!book.copyOut(note, "", ImageScope{{linked.string()}, {}}, &copied, &why) && has(why, "symbolic link"));
        CHECK(copied.empty() && !fs::exists(outside / "a.txt"));

        // Pinned descriptor for caller undo stays anchored to the copied directory even if paths later swap.
        const fs::path pinnedDir = here / "pinned-reader";
        fs::create_directories(pinnedDir);
        NoteStore::PinnedDir pd;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> inodes;
        copied.clear();
        CHECK(book.copyOut(note, "", ImageScope{{pinnedDir.string()}, {}}, &copied, &why, &pd, &inodes));
        CHECK(pd.fd >= 0 && copied.size() == 1 && inodes.size() == 1);
        fs::rename(pinnedDir, here / "pinned-moved");
        fs::create_directory_symlink(outside, pinnedDir);
        ::unlinkat(pd.fd, copied[0].c_str(), 0);
        pd.reset();
        CHECK(!fs::exists(here / "pinned-moved" / "a.txt") && !fs::exists(outside / "a.txt"));
        // Verify outside/secret.txt wasn't touched through the swapped symlink!
        CHECK(readFile(outside / "secret.txt") == "secret");
    }
    fs::remove_all(here);
}

// ---- Through the server's drivers: a fake host running a driver per session, in order.

constexpr Millis kNow = 5000;
constexpr Millis kFar = 1000000000;

class Host : public Drivers::Host {
public:
    struct Proc {
        int in = 0, out = 0;
        bool alive = true, inOpen = true;
        std::string toDriver, fromDriver;
    };
    std::map<pid_t, Proc> procs;
    pid_t next = 100;
    pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) override {
        // As the real spawn: no program (no driver resolved), no process.
        if (argv.empty()) {
            *why = "no program is configured";
            return -1;
        }
        const pid_t pid = next++;
        *in = 2 * pid;
        *out = 2 * pid + 1;
        procs[pid] = Proc{*in, *out, true, true, {}, {}};
        return pid;
    }
    Proc* byFd(int fd) {
        for (auto& [pid, p] : procs)
            if (p.in == fd || p.out == fd) return &p;
        return nullptr;
    }
    ssize_t write(int fd, const char* data, std::size_t size, int* err) override {
        Proc* p = byFd(fd);
        if (p == nullptr || !p->alive || !p->inOpen) {
            *err = EPIPE;
            return -1;
        }
        p->toDriver.append(data, size);
        *err = 0;
        return static_cast<ssize_t>(size);
    }
    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        Proc* p = byFd(fd);
        if (p == nullptr) {
            *err = EBADF;
            return -1;
        }
        if (!p->fromDriver.empty()) {
            const std::size_t n = std::min(size, p->fromDriver.size());
            std::memcpy(data, p->fromDriver.data(), n);
            p->fromDriver.erase(0, n);
            *err = 0;
            return static_cast<ssize_t>(n);
        }
        if (p->alive) {
            *err = EAGAIN;
            return -1;
        }
        *err = 0;
        return 0;
    }
    void close(int fd) override {
        if (Proc* p = byFd(fd); p != nullptr && p->in == fd) {
            p->inOpen = false;
            p->alive = false;
        }
    }
    void killGroup(pid_t pid, int) override {
        if (auto it = procs.find(pid); it != procs.end()) it->second.alive = false;
    }
    bool exited(pid_t pid) override { return !procs.contains(pid) || !procs[pid].alive; }
    std::string reap(pid_t) override { return "exited 0"; }
};

struct Rig {
    store::MemFs& fs;
    Host host;
    DurableStore store;
    std::vector<std::string> logged;
    std::unique_ptr<Drivers> drivers;
    std::unique_ptr<sync::Hub> hub;
    std::map<std::string, sync::SessionId> ids;
    std::uint64_t wall = kT0;
    Millis mono = kNow;   // the drivers' clock (Options::clock, serve's now): kNow unless a test moves it
    std::uint64_t& num;
    std::set<std::string> noWakes;   // AIs that take no wakes from others
    fs::path root;
    // The board's file copies, held until runHeld() when holdFiles is set (else run after each query).
    std::vector<std::function<void()>> heldFiles;
    bool holdFiles = false;
    std::string lastNonce;
    bool tableBroken = false;   // the drivers file does not read (a cause that passes)

    Rig(store::MemFs& shared, const fs::path& r, std::uint64_t& counter,
        const std::function<void(accounts::Registry&)>& setup = {}, bool brokenTable = false)
        : fs(shared), num(counter), root(r), tableBroken(brokenTable) {
        std::string why;
        CHECK(store.open(fs, "/store", &why));
        Drivers::Options o;
        o.table = "/drivers";
        o.home = (root / "home").string();
        o.timing = Timing{kFar, kFar, kFar, 1000};
        o.clock = [this] { return mono; };
        o.wall = [this] { return wall; };
        o.machine = "box";
        o.host = &host;
        // The server's directory, which is there while the server runs: the notes make their own directory in it and
        // never a missing parent (NoteStore::open).
        std::filesystem::create_directories(root);
        o.notesDir = (root / "notes").string();
        o.wakesFromOthers = [this](const std::string& ai) { return !noWakes.contains(ai); };
        o.runFiles = [this](std::function<void()> work) { heldFiles.push_back(std::move(work)); };
        const std::string table = "driver claude /fake/driver\nai ada claude " + (root / "work-ada").string() +
                                  "\nai bo claude " + (root / "work-bo").string() + "\nai cy claude " +
                                  (root / "work-cy").string() + "\n";
        o.readTable = [this, table](std::string* text, std::string* problem) {
            if (tableBroken) {
                *problem = "the drivers file did not read";
                return false;
            }
            *text = table;
            return true;
        };
        o.quiet = true;
        o.logged = [this](const std::string& line) {
            logged.push_back(line);
            lastLog = logged;
        };
        drivers = std::make_unique<Drivers>(store, std::move(o));
        sync::Limits limits;
        limits.sessions = gSessionLimit;
        hub = std::make_unique<sync::Hub>(store, limits, drivers.get());
        drivers->attach(*hub);
        accounts::Registry reg;
        for (const char* name : {"ada", "bo", "cy"}) reg.ais.push_back(accounts::AI{name, {}, std::string()});
        if (setup) setup(reg);
        hub->useAccounts(reg, nullptr);
        CHECK(drivers->start(kNow));
        for (const char* name : {"ada", "bo", "cy"}) {
            // An AI the setup took out of the AIs list (gone for good) has no session made for it.
            if (std::none_of(reg.ais.begin(), reg.ais.end(), [&](const accounts::AI& a) { return a.name == name; }))
                continue;
            sync::Action ensure;
            ensure.num = num++;
            ensure.kind = sync::ActionKind::Ensure;
            ensure.aiName = name;
            CHECK(hub->apply(ensure, &why, "window"));
            serve();
            ids[name] = hub->noteSession(name);
            CHECK(ids[name] != 0);
        }
    }
    // Every driver process each session has had, in order: the person's stop ends a session's driver at its first idle
    // point (the blank slate: Supervisor::retire), and the next prompt starts a fresh one (toDriver reads them all).
    std::map<sync::SessionId, std::vector<pid_t>> pids;
    void notePids() {
        for (const auto& v : hub->state().sessions()) {
            const pid_t pid = drivers->pid(v->id);
            auto& seen = pids[v->id];
            if (pid > 0 && std::find(seen.begin(), seen.end(), pid) == seen.end()) seen.push_back(pid);
        }
    }
    void serve() {
        bool changed = false;
        notePids();
        CHECK(drivers->serve(mono, &changed));
        notePids();
        // As the server's pass does after its drivers (server.cpp): what nexus holds goes once it can.
        if (hub->deliverHeld()) CHECK(drivers->serve(mono, &changed));
        notePids();
    }
    void runHeld() {
        std::vector<std::function<void()>> work;
        work.swap(heldFiles);
        for (auto& w : work) w();
        serve();
    }
    Host::Proc* proc(const std::string& ai) {
        notePids();
        const pid_t pid = drivers->pid(ids[ai]);
        return pid > 0 && host.procs.contains(pid) ? &host.procs[pid] : nullptr;
    }
    void says(const std::string& ai, const driver::DriverMessage& m) {
        if (Host::Proc* p = proc(ai)) p->fromDriver += driver::encode(m).line;
        serve();
    }
    std::uint64_t turnOf(const std::string& ai) {
        const Supervisor* sup = drivers->supervisor(ids[ai]);
        return sup == nullptr ? 0 : sup->state().openTurn;
    }
    // A prompt from the person, to its open turn: a started driver says hello and its credential.
    void prompt(const std::string& ai, const std::string& text) {
        std::string why;
        sync::Action a;
        a.num = num++;
        a.kind = sync::ActionKind::Send;
        a.session = ids[ai];
        a.text = text;
        CHECK(hub->apply(a, &why, "window"));
        serve();
        opened(ai);
    }
    // A turn nexus began (a delivered wake): the driver, started for it if need be, takes it.
    void opened(const std::string& ai) {
        const Supervisor* sup = drivers->supervisor(ids[ai]);
        if (sup != nullptr && sup->phase() == Phase::Starting) {
            // As the Claude driver says it (driver.ts kFeatures): with steer, a message could go into an open turn.
            says(ai, driver::Hello{1, "claude", {"limit", "native-bus", "steer", "settled"}});
            says(ai, driver::Credential{driver::Billing::Subscription, "max"});
        }
    }
    void done(const std::string& ai) {
        const std::uint64_t turn = turnOf(ai);
        says(ai, driver::Settled{turn, false});
        says(ai, driver::Done{turn, driver::Outcome::Ok, std::nullopt, std::nullopt});
    }
    // The driver's last answer to a bus query or send, by nonce.
    std::string answer(const std::string& ai, const std::string& nonce) {
        Host::Proc* p = proc(ai);
        if (p == nullptr) return "(no driver)";
        std::string last;
        std::istringstream lines(p->toDriver);
        for (std::string line; std::getline(lines, line);)
            if (has(line, "\"bus-result\"") && has(line, nonce)) last = line;
        return last;
    }
    std::string query(const std::string& ai, driver::BusQuery q) {
        static int n = 0;
        q.turn = turnOf(ai);
        char nonce[33];
        std::snprintf(nonce, sizeof nonce, "%032x", ++n);
        q.nonce = nonce;
        lastNonce = nonce;
        says(ai, q);
        if (!holdFiles) runHeld();
        return answer(ai, nonce);
    }
    std::string sendTimed(const std::string& ai, const std::string& to, const std::string& at, const std::string& in,
                          const std::string& subject, const std::string& body, const std::string& key = {},
                          const std::string& every = {}) {
        static int n = 1000;
        driver::BusSend m;
        m.turn = turnOf(ai);
        char nonce[33];
        std::snprintf(nonce, sizeof nonce, "%032x", ++n);
        m.nonce = nonce;
        m.to = to;
        m.subject = subject;
        m.body = body;
        m.at = at;
        m.in = in;
        m.key = key;
        m.every = every;
        says(ai, m);
        return answer(ai, nonce);
    }
    std::string askLedger(const std::string& ai, const std::string& action, const std::string& what = {},
                          const std::string& id = {}, const std::string& until = {},
                          const std::string& howToStop = {}) {
        static int n = 5000;
        driver::LedgerQuery q;
        q.turn = turnOf(ai);
        char nonce[33];
        std::snprintf(nonce, sizeof nonce, "%032x", ++n);
        q.nonce = nonce;
        q.action = action;
        q.id = id;
        q.what = what;
        q.until = until;
        q.howToStop = howToStop;
        says(ai, q);
        return answer(ai, nonce);
    }
    sync::Activity shown(const std::string& ai) { return hub->state().find(ids[ai])->activity; }
    std::string toDriver(const std::string& ai) {
        notePids();
        std::string all;
        for (const pid_t pid : pids[ids[ai]])
            if (host.procs.contains(pid)) all += host.procs[pid].toDriver;
        return all;
    }
};

std::size_t count(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
    return n;
}

void wakeForOneself() {
    const fs::path root = fs::current_path() / "wake-self";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::string notesBefore;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "watch the profile");
        CHECK(g.turnOf("ada") != 0);
        const std::string receipt = g.sendTimed("ada", "ada", "", "40m", "Profile", "It ends at 16:40; read it.");
        const std::string w1 = idAfter(receipt, "Scheduled");
        CHECK(storeId(w1, "nw-", "1") &&
              has(receipt, "Scheduled " + w1 + " for " + sync::utcTime(kT0 + 40 * kMin) + ", to yourself"));
        // Both at once, past, over 30 days, and to no AI: refused, nothing kept.
        CHECK(has(g.sendTimed("ada", "ada", "2026-12-02T16:45Z", "40m", "s", "b"), "not both"));
        CHECK(has(g.sendTimed("ada", "ada", "", "31d", "s", "b"), "30 days"));
        CHECK(has(g.sendTimed("ada", "zed", "", "5m", "s", "b"), "zed is not one"));
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "scheduled"}), "Pending 1"));
        g.done("ada");
        // Idle, with a wake of its own pending: waiting, not stopped (the pip glows).
        CHECK(g.turnOf("ada") == 0);
        CHECK(g.shown("ada") == sync::Activity::Working);
        // Another AI's `who` says until when.
        g.prompt("bo", "who is about");
        CHECK(has(g.query("bo", driver::BusQuery{0, {}, "who"}), "ada\\twaiting\\tuntil " +
                                                                    sync::utcMinute(kT0 + 40 * kMin)));
        g.done("bo");
        // Its time comes while ada is in a turn: never delivered into it.
        g.prompt("ada", "something else");
        g.wall = kT0 + 41 * kMin;
        g.serve();
        g.serve();
        CHECK(!has(g.toDriver("ada"), "Note from ada"));
        notesBefore = readFile(root / "notes" / "notes");
        // At the turn's end, it is: one turn, its prompt the note.
        g.done("ada");
        g.serve();
        g.opened("ada");
        const std::string in = g.toDriver("ada");
        CHECK(count(in, "Note from ada, set for " + sync::utcTime(kT0 + 40 * kMin)) == 1);
        CHECK(has(in, "It ends at 16:40; read it."));
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "scheduled"}), "No timed messages pending"));
        g.done("ada");
        g.serve();
        CHECK(g.shown("ada") == sync::Activity::Idle);
    }
    // A crash between the delivery and the notes' write: the next server finds the old notes, with the wake, and
    // the delivery's receipt in the store; it is never delivered twice (models/Notes.tla FiresOnce).
    writeFile(root / "notes" / "notes", notesBefore);
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 42 * kMin;
        g.serve();
        g.serve();
        g.opened("ada");
        CHECK(!has(g.toDriver("ada"), "Note from ada"));
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.empty());
    }
    fs::remove_all(root);
}

void wakeSurvivesRestartAndGoesToAFriend() {
    const fs::path root = fs::current_path() / "wake-friend";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "plan");
        CHECK(storeId(idAfter(g.sendTimed("ada", "nexus/bo", "", "1h", "Review", "Please look at the build."),
                              "Scheduled"), "nw-", "1"));
        const std::string w2 = idAfter(g.sendTimed("ada", "ada", "", "2h", "Mine", "later"), "Scheduled");
        CHECK(storeId(w2, "nw-", "2"));
        // Cancelled by its author; then not listed.
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "cancel", {}, {}, w2}), "Cancelled " + w2));
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "cancel", {}, {}, w2}), "No pending"));
        g.done("ada");
        // A wake for another is not ada's waiting.
        CHECK(g.shown("ada") == sync::Activity::Idle);
    }
    {
        // A new server (a restart, a swap, an install) over the same store and notes: still pending; delivered once.
        Rig g(shared, root, num);
        g.serve();
        CHECK(!has(g.toDriver("bo"), "Note from ada"));
        g.wall = kT0 + 61 * kMin;
        g.serve();
        g.opened("bo");
        CHECK(count(g.toDriver("bo"), "Note from ada, set for") == 1);
        CHECK(has(g.toDriver("bo"), "Please look at the build."));
        g.done("bo");
    }
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 120 * kMin;
        g.serve();
        g.serve();
        CHECK(!has(g.toDriver("bo"), "Note from ada"));
    }
    fs::remove_all(root);
}

// A due wake refused for a cause that passes (the drivers file does not read, a config reload under way): kept, timer
// or not, said once in the log, and delivered once the cause has passed, a minute on (cold audit 2026-12-05: any
// refusal removed it for good).
void wakeKeptThroughATransientRefusal() {
    const fs::path root = fs::current_path() / "wake-transient";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "ask bo");
        CHECK(has(g.sendTimed("ada", "bo", "", "1m", "Later", "kept through a bad drivers file", "later", "1h"),
                  "Scheduled"));
        g.done("ada");
        g.serve();
        g.tableBroken = true;
        g.wall = kT0 + 2 * kMin;
        g.serve();
        g.serve();
        CHECK(!has(g.toDriver("bo"), "kept through a bad drivers file"));
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.size() == 1);
        std::size_t said = 0;
        for (const std::string& l : g.logged) said += has(l, "could not be delivered now") ? 1 : 0;
        CHECK(said == 1);
        // The cause passes; tried again a minute after the refusal, not on every pass before it.
        g.tableBroken = false;
        g.wall = kT0 + 2 * kMin + 30 * 1000;
        g.serve();
        CHECK(!has(g.toDriver("bo"), "kept through a bad drivers file"));
        g.wall = kT0 + 3 * kMin + 1000;
        g.serve();
        g.opened("bo");
        CHECK(count(g.toDriver("bo"), "kept through a bad drivers file") == 1);
        g.done("bo");
        // A timer: moved on, still pending.
        const auto left = sync::decodeNotes(readFile(root / "notes" / "notes"));
        CHECK(left && left->wakes.size() == 1 && left->wakes[0].due > kT0 + 3 * kMin);
    }
    fs::remove_all(root);
}

// A wake whose recipient is no longer an AI of this nexus: dropped, and its author, another AI still here, told once by
// a note from nexus delivered as a turn of its own; a wake of the gone AI's own goes with no one to tell.
void wakeToAGoneAIDroppedAndItsAuthorTold() {
    const fs::path root = fs::current_path() / "wake-gone";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "ask bo");
        CHECK(has(g.sendTimed("ada", "bo", "", "1h", "Review", "please review", "review", "1h"), "Scheduled"));
        g.done("ada");
        g.prompt("bo", "mine");
        CHECK(has(g.sendTimed("bo", "bo", "", "1h", "Mine", "my own"), "Scheduled"));
        g.done("bo");
    }
    {
        Rig g(shared, root, num, [](accounts::Registry& reg) {
            std::erase_if(reg.ais, [](const accounts::AI& a) { return a.name == "bo"; });
        });
        g.wall = kT0 + 61 * kMin;
        g.serve();
        g.serve();
        g.opened("ada");
        const std::string in = g.toDriver("ada");
        CHECK(count(in, "was dropped, undelivered: bo is no longer an AI of this nexus") == 1);
        CHECK(has(in, "Note from nexus"));
        CHECK(has(in, "please review") == false);
        g.done("ada");
        g.serve();
        g.wall = kT0 + 200 * kMin;
        g.serve();
        g.serve();
        CHECK(count(g.toDriver("ada"), "was dropped, undelivered") == 1);
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.empty());
    }
    fs::remove_all(root);
}

// The journal's record boundaries in the log's bytes [from, to): each offset a whole record ends at (store/journal.cpp:
// a 16-byte header, its first word the payload's length).
std::vector<std::size_t> recordEnds(const store::Bytes& log, std::size_t from, std::size_t to) {
    std::vector<std::size_t> out;
    for (std::size_t at = 0; at + 16 <= log.size();) {
        const std::size_t n = std::size_t(log[at]) | std::size_t(log[at + 1]) << 8 | std::size_t(log[at + 2]) << 16 |
                              std::size_t(log[at + 3]) << 24;
        at += 16 + n;
        if (at > from && at <= to) out.push_back(at);
    }
    return out;
}

// A copy of the store's disk as it was with its log cut at `size` bytes, made durable: a server that died there.
void cutLog(store::MemFs& copy, std::size_t size) {
    CHECK(copy.truncate("/store/log", size).is_ok());
    CHECK(copy.sync("/store/log").is_ok());
}

// A restart cuts bo's turn at every record boundary of the steps that opened it with two messages batched and wrote a
// third into it, and of the delivered marks after them (Stella's review of #1012: the turn's record and the marks were
// separate records, so a prefix between them lost the mail). Each of the three reaches bo's next driver, at least once,
// under its own id; one given again says so to bo.
void cutTurnGivenAgainAtEveryBoundary() {
    const fs::path root = fs::current_path() / "cut-turn-boundaries";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "write to bo");
    CHECK(has(g.sendTimed("ada", "bo", "", "", "One", "message one for bo"), "nx-"));
    CHECK(has(g.sendTimed("ada", "bo", "", "", "Two", "message two for bo"), "nx-"));
    const std::size_t before = shared.data("/store/log").size();
    g.opened("bo");
    CHECK(count(g.toDriver("bo"), "message one for bo") == 1 && count(g.toDriver("bo"), "message two for bo") == 1);
    CHECK(has(g.sendTimed("ada", "bo", "", "", "Three", "message three for bo"), "nx-"));
    CHECK(count(g.toDriver("bo"), "message three for bo") == 1);
    const store::Bytes log = shared.data("/store/log");
    const std::vector<std::size_t> ends = recordEnds(log, before, log.size());
    CHECK(ends.size() >= 3);
    std::vector<std::size_t> cuts{before};
    cuts.insert(cuts.end(), ends.begin(), ends.end());
    for (const std::size_t at : cuts) {
        store::MemFs copy(shared);
        cutLog(copy, at);
        const fs::path again = root / ("at-" + std::to_string(at));
        // The window's next action number as that store holds it (the actions after the cut never happened there).
        std::uint64_t next = 1;
        {
            DurableStore look;
            std::string why;
            CHECK(look.open(copy, "/store", &why));
            next = look.applied("window") + 1;
        }
        Rig h(copy, again, next);
        // bo's driver after the restart: its own prompt to go on first, then what waits.
        for (int turns = 0; turns < 4; ++turns) {
            h.opened("bo");
            if (h.turnOf("bo") != 0) h.done("bo");
            h.serve();
        }
        const std::string in = h.toDriver("bo");
        for (const char* body : {"message one for bo", "message two for bo"}) {
            if (count(in, body) < 1) std::fprintf(stderr, "cut at %zu: %s not given again\n", at, body);
            CHECK(count(in, body) >= 1);
        }
        // The third was sent after the turn opened: in every prefix that took its send, it reaches bo.
        if (at == log.size()) {
            CHECK(count(in, "message three for bo") >= 1);
            CHECK(has(in, "you may already have read it and acted on it"));
        }
    }
    fs::remove_all(root);
}

// A cut turn's messages to an AI whose driver does not resolve at the restart (the drivers file did not read): kept,
// held with the session, never dropped though they were given; once the drivers file reads at the next restart, given.
void cutTurnKeptThroughAnUnresolvedDriver() {
    const fs::path root = fs::current_path() / "cut-turn-unresolved";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "write to bo");
        CHECK(has(g.sendTimed("ada", "bo", "", "", "Kept", "kept through a broken drivers file"), "nx-"));
        g.opened("bo");
        CHECK(g.turnOf("bo") != 0);
    }
    {
        Rig g(shared, root, num, {}, true);
        CHECK(g.proc("bo") == nullptr || !has(g.toDriver("bo"), "kept through a broken drivers file"));
        const sync::StoredSession* bo = g.store.find(g.ids["bo"]);
        CHECK(bo != nullptr && bo->driver.openTurn == 0);
        bool waits = false;
        for (const auto& w : bo->driver.waiting) waits = waits || has(w, "kept through a broken drivers file");
        CHECK(waits);
    }
    {
        Rig g(shared, root, num);
        for (int turns = 0; turns < 3; ++turns) {
            g.opened("bo");
            if (g.turnOf("bo") != 0) g.done("bo");
            g.serve();
        }
        CHECK(count(g.toDriver("bo"), "kept through a broken drivers file") == 1);
    }
    fs::remove_all(root);
}

// The returns ada's friend notes hold for its next turn about `to`, an AI removed: how many messages they count.
std::size_t returnsNoted(const sync::Hub& hub, const std::string& sender, const std::string& to) {
    const auto& held = hub.friendNotes().held();
    const auto it = held.find(sender);
    if (it == held.end()) return 0;
    for (const auto& e : it->second.events)
        if (e.kind == sync::NoteKind::AiRemoved && e.about == to) return e.returned;
    return 0;
}

std::string idIn(const std::string& receipt) {
    const auto at = receipt.find("nx-");
    return at == std::string::npos ? std::string()
                                   : receipt.substr(at, receipt.find_first_not_of("0123456789abcdefnx-", at) - at);
}

// The window's next action number as a store on `fs` holds it.
std::uint64_t nextAction(store::MemFs& fs) {
    DurableStore look;
    std::string why;
    CHECK(look.open(fs, "/store", &why));
    return look.applied("window") + 1;
}

// ada sends bo two messages, given to bo in one turn (a batch), and the server stops with that turn open. Their ids.
std::vector<std::string> twoInACutTurn(store::MemFs& shared, const fs::path& root, std::uint64_t& num,
                                       sync::SessionId* ada) {
    Rig g(shared, root, num);
    g.prompt("ada", "write to bo");
    const std::string one = idIn(g.sendTimed("ada", "bo", "", "", "One", "the first to bo"));
    const std::string two = idIn(g.sendTimed("ada", "bo", "", "", "Two", "the second to bo"));
    g.opened("bo");
    CHECK(g.turnOf("bo") != 0 && has(g.toDriver("bo"), "the first to bo") && has(g.toDriver("bo"), "the second to bo"));
    *ada = g.ids["ada"];
    g.done("ada");
    return {one, two};
}

const auto withoutBo = [](accounts::Registry& reg) {
    std::erase_if(reg.ais, [](const accounts::AI& a) { return a.name == "bo"; });
};

// A cut turn's messages to an AI removed before the restart: each marked RETURNED, in one record, and that is the whole
// return. Reopened at every record boundary the returning restart wrote: what each id says to ada is RETURNED; ada's
// friend notes count each message once, the two of one batch as two, and never again at a restart after.
void cutTurnReturnedAtEveryBoundary() {
    const fs::path root = fs::current_path() / "cut-turn-returned";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    sync::SessionId ada = 0;
    const auto ids = twoInACutTurn(shared, root, num, &ada);
    CHECK(ids.size() == 2 && !ids[0].empty() && !ids[1].empty());
    const std::size_t before = shared.data("/store/log").size();
    store::MemFs ran(shared);
    {
        std::uint64_t next = num;
        Rig g(ran, root / "ran", next, withoutBo);
        for (const auto& id : ids) CHECK(g.hub->busDelivery(ada, id).starts_with("RETURNED: "));
        CHECK(returnsNoted(*g.hub, "ada", "bo") == 2);
    }
    {
        // A restart after: still RETURNED, counted no more.
        std::uint64_t next = nextAction(ran);
        Rig g(ran, root / "again", next, withoutBo);
        for (const auto& id : ids) CHECK(g.hub->busDelivery(ada, id).starts_with("RETURNED: "));
        CHECK(returnsNoted(*g.hub, "ada", "bo") == 0);
    }
    const store::Bytes log = ran.data("/store/log");
    std::vector<std::size_t> cuts{before};
    for (const std::size_t at : recordEnds(log, before, log.size())) cuts.push_back(at);
    for (const std::size_t at : cuts) {
        store::MemFs copy(ran);
        cutLog(copy, at);
        // What that prefix already marked was counted by the run that marked it; the rest, by this one: once each.
        std::size_t marked = 0;
        {
            DurableStore look;
            std::string why;
            CHECK(look.open(copy, "/store", &why));
            for (const auto& id : ids) marked += look.appliedFrom("nexus:mail-returned:" + id + ":").size();
        }
        std::uint64_t next = nextAction(copy);
        Rig g(copy, root / ("cut-" + std::to_string(at)), next, withoutBo);
        for (const auto& id : ids) {
            const std::string says = g.hub->busDelivery(ada, id);
            if (!says.starts_with("RETURNED: ")) std::fprintf(stderr, "cut at %zu: %s says %s\n", at, id.c_str(), says.c_str());
            CHECK(says.starts_with("RETURNED: "));
        }
        CHECK(marked + returnsNoted(*g.hub, "ada", "bo") == 2);
    }
    fs::remove_all(root);
}

// A store full at the restart (no place for a new conversation): the server starts, the messages are RETURNED with no
// session made, and the cut session closes at that same capacity; what the ids say stays RETURNED after.
void cutTurnReturnedWithAFullStore() {
    const fs::path root = fs::current_path() / "cut-turn-full";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    sync::SessionId ada = 0;
    const auto ids = twoInACutTurn(shared, root, num, &ada);
    gSessionLimit = 3;      // ada's, bo's and cy's: full
    {
        Rig g(shared, root, num, withoutBo);    // its start CHECKs the server started
        CHECK(g.store.size() == 3);
        for (const auto& id : ids) CHECK(g.hub->busDelivery(ada, id).starts_with("RETURNED: "));
        const sync::SessionId bo = [&] {
            for (const auto sid : g.store.ids())
                if (g.store.find(sid)->info.aiName == "bo") return sid;
            return sync::SessionId{0};
        }();
        CHECK(bo != 0);
        sync::Action close;
        close.num = num++;
        close.kind = sync::ActionKind::Close;
        close.session = bo;
        close.text = std::string(sync::kArchiveClose);     // Command-W: the window's close, the AI's turn cut or not
        std::string why;
        CHECK(g.hub->apply(close, &why, "window"));
        CHECK(g.store.closed(bo) && g.store.size() == 2);
        for (const auto& id : ids) CHECK(g.hub->busDelivery(ada, id).starts_with("RETURNED: "));
    }
    {
        Rig g(shared, root, num, withoutBo);
        for (const auto& id : ids) CHECK(g.hub->busDelivery(ada, id).starts_with("RETURNED: "));
    }
    gSessionLimit = sync::Limits{}.sessions;
    fs::remove_all(root);
}

// The conversation a returned message was sent from, closed before the restart: another conversation of the same AI
// reads RETURNED by the original id (its mark names the AI that sent it); a different AI reads nothing of it (Stella's
// review of #1012: the lookup went through the sending session, which a closed one is not).
void cutTurnReturnedReadFromAnotherConversation() {
    const fs::path root = fs::current_path() / "cut-turn-other-conversation";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    sync::SessionId ada1 = 0;
    const auto ids = twoInACutTurn(shared, root, num, &ada1);
    {
        DurableStore ds;
        std::string why;
        CHECK(ds.open(shared, "/store", &why));
        CHECK(ds.commit(ada1, {sync::closeChange()}, "", 0, &why));
    }
    {
        Rig g(shared, root, num, withoutBo);
        const sync::SessionId ada2 = g.ids["ada"];
        CHECK(ada2 != 0 && ada2 != ada1 && g.store.closed(ada1));
        for (const auto& id : ids) {
            CHECK(g.hub->busDelivery(ada2, id).starts_with("RETURNED: "));
            CHECK(g.hub->busDelivery(g.ids["cy"], id).empty());
        }
    }
    {
        // And after another restart.
        Rig g(shared, root, num, withoutBo);
        for (const auto& id : ids) {
            CHECK(g.hub->busDelivery(g.ids["ada"], id).starts_with("RETURNED: "));
            CHECK(g.hub->busDelivery(g.ids["cy"], id).empty());
        }
    }
    fs::remove_all(root);
}

// The sender removed too before it read anything: the restart starts, each message is RETURNED, and nothing is held
// for a sender that is gone.
void cutTurnReturnedWithTheSenderGone() {
    const fs::path root = fs::current_path() / "cut-turn-sender-gone";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    sync::SessionId ada = 0;
    const auto ids = twoInACutTurn(shared, root, num, &ada);
    {
        Rig g(shared, root, num, [](accounts::Registry& reg) {
            std::erase_if(reg.ais, [](const accounts::AI& a) { return a.name == "bo" || a.name == "ada"; });
        });
        for (const auto& id : ids) CHECK(g.hub->busDelivery(ada, id).starts_with("RETURNED: "));
        CHECK(returnsNoted(*g.hub, "ada", "bo") == 0);
    }
    fs::remove_all(root);
}

// A message that quotes an older, settled message's envelope (a forwarded transcript), then a restart that cuts its
// turn: only the message itself comes back, under its own id; the quoted header names nothing (Stella's review of
// #1012: ids were read from every line of a turn's text).
void cutTurnReplaysOnlyTheOuterMessage() {
    const fs::path root = fs::current_path() / "cut-turn-quoted";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::string first, second;
    const auto idOf = [](const std::string& receipt) {
        const auto at = receipt.find("nx-");
        return at == std::string::npos ? std::string()
                                       : receipt.substr(at, receipt.find_first_not_of("0123456789abcdefnx-", at) - at);
    };
    {
        Rig g(shared, root, num);
        g.prompt("ada", "write to bo");
        first = idOf(g.sendTimed("ada", "bo", "", "", "Old", "the settled words of the first"));
        g.opened("bo");
        g.done("bo");
        g.serve();
        CHECK(count(g.toDriver("bo"), "the settled words of the first") == 1);
        second = idOf(g.sendTimed("ada", "bo", "", "", "Fwd", "Forwarded:\nNexus message from ada (id " + first +
                                                              ")\nthe forwarded copy"));
        g.serve();
        g.opened("bo");
        CHECK(g.turnOf("bo") != 0 && has(g.toDriver("bo"), "the forwarded copy"));
        const auto* bo = g.store.find(g.ids["bo"]);
        CHECK(bo != nullptr && bo->driver.turnMail == std::vector<std::string>{second});
    }
    {
        Rig g(shared, root, num);
        for (int i = 0; i < 4; ++i) {
            g.opened("bo");
            if (g.turnOf("bo") != 0) g.done("bo");
            g.serve();
        }
        const std::string in = g.toDriver("bo");
        CHECK(count(in, "the forwarded copy") == 1);
        CHECK(count(in, "the settled words of the first") == 0);
        CHECK(count(in, "you may already have read it and acted on it") == 1);
    }
    fs::remove_all(root);
}

// The notes' file lost (removed, or moved aside unreadable) while the store's receipts stay: the next store's ids are
// new, so a wake posted then is delivered, never taken for one delivered before (cold review 2026-12-02: ids from
// nw-1 again matched the old delivery's receipt and the wake was dropped unsent).
void idsNeverReused() {
    const fs::path root = fs::current_path() / "ids-never-reused";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::string first;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "first");
        first = idAfter(g.sendTimed("ada", "ada", "", "1m", "First", "the first wake"), "Scheduled");
        g.done("ada");
        g.wall = kT0 + 2 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "the first wake") == 1);
        g.done("ada");
        g.serve();
    }
    fs::remove(root / "notes" / "notes");
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 3 * kMin;
        g.prompt("ada", "second");
        const std::string second = idAfter(g.sendTimed("ada", "ada", "", "1m", "Second", "the second wake"),
                                           "Scheduled");
        CHECK(!second.empty() && second != first);
        g.done("ada");
        g.wall = kT0 + 5 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "the second wake") == 1);
        g.done("ada");
    }
    fs::remove_all(root);
}

// An AI that takes no wakes from others (the notify filter's wake-from-others kind): one due for it waits, starting
// nothing, until a driver of its own runs; then it arrives at that turn's end. Its own wakes still wake it.
void wakeFromOthersFiltered() {
    const fs::path root = fs::current_path() / "wake-from-others";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        g.noWakes = {"bo"};
        g.prompt("ada", "ask bo");
        CHECK(has(g.sendTimed("ada", "bo", "", "1m", "Later", "from ada, when you are up"), "Scheduled"));
        g.done("ada");
        g.wall = kT0 + 2 * kMin;
        g.serve();
        g.serve();
        CHECK(g.proc("bo") == nullptr);
        g.prompt("bo", "something of its own");
        g.serve();
        CHECK(!has(g.toDriver("bo"), "from ada, when you are up"));
        g.done("bo");
        g.serve();
        g.opened("bo");
        CHECK(count(g.toDriver("bo"), "from ada, when you are up") == 1);
        g.done("bo");
    }
    fs::remove_all(root);
}

// A key through the server: set again, the timer is replaced and said so; a key with no time is refused.
void keyThroughTheServer() {
    const fs::path root = fs::current_path() / "wake-key";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "watch CI");
        const std::string first = idAfter(g.sendTimed("ada", "ada", "", "10m", "CI", "run 1", "ci-watch"), "Scheduled");
        const std::string again = g.sendTimed("ada", "ada", "", "20m", "CI", "run 2", "ci-watch");
        CHECK(!first.empty() && has(again, "replacing " + first + " (key ci-watch)"));
        const std::string listed = g.query("ada", driver::BusQuery{0, {}, "scheduled"});
        CHECK(has(listed, "Pending 1") && has(listed, "key ci-watch") && !has(listed, first));
        CHECK(has(g.sendTimed("ada", "ada", "", "", "CI", "now", "ci-watch"), "give at, in or every"));
        g.done("ada");
    }
    fs::remove_all(root);
}

void theBoard() {
    const fs::path root = fs::current_path() / "the-board";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::string b1, b2;
    writeFile(root / "work-ada" / "build.log", "red at step 4");
    fs::create_directories(root / "work-bo");
    fs::create_directories(root / "work-cy");
    {
        Rig g(shared, root, num);
        g.prompt("ada", "post it");
        driver::BusQuery post{0, {}, "board post"};
        post.text = "Who takes the red build?\nLog attached.";
        post.attach = {"build.log"};
        const std::string posted = g.query("ada", post);
        b1 = idAfter(posted, "Posted");
        CHECK(storeId(b1, "nb-", "1") && has(posted, "Posted " + b1 + " on the shared board, with 1 file(s)"));
        driver::BusQuery away = post;
        // A path outside the work directory and the temporary directory, wherever the checkout is: a folder beside
        // the work directory is inside /tmp when the checkout is (macOS /tmp is /private/tmp), and attach takes /tmp.
        // It is refused by its text alone, never opened (storeOutsideUnopened), so it need not exist.
        const fs::path outside = "/nexus-notes-test-outside/x.txt";
        away.attach = {outside.string()};
        CHECK(has(g.query("ada", away), "outside your work directory"));
        driver::BusQuery priv{0, {}, "board post"};
        priv.to = "ada";
        priv.text = "Note to self: check " + b1 + " tomorrow";
        const std::string privately = g.query("ada", priv);
        b2 = idAfter(privately, "Posted");
        CHECK(storeId(b2, "nb-", "2") && has(privately, "on your private board"));
        g.done("ada");
        // Posting woke no one and put nothing in a turn.
        CHECK(g.proc("bo") == nullptr && g.proc("cy") == nullptr);
        // bo and cy both take it: bo first wins, with its file; cy is told who and when.
        g.prompt("bo", "look at the board");
        g.prompt("cy", "look at the board");
        const std::string seen = g.query("bo", driver::BusQuery{0, {}, "board"});
        CHECK(has(seen, b1) && !has(seen, b2));
        CHECK(has(g.query("bo", driver::BusQuery{0, {}, "board read", {}, {}, b1}), "build.log"));
        CHECK(has(g.query("bo", driver::BusQuery{0, {}, "board take", {}, {}, b1}), "Took " + b1 + " off the board (1 file(s)"));
        CHECK(readFile(root / "work-bo" / "build.log") == "red at step 4");
        CHECK(has(g.query("cy", driver::BusQuery{0, {}, "board take", {}, {}, b1}),
                  "already taken by bo at " + sync::utcTime(kT0)));
        CHECK(!fs::exists(root / "work-cy" / "build.log"));
        CHECK(!fs::exists(root / "notes" / "files" / b1));
        CHECK(has(g.query("cy", driver::BusQuery{0, {}, "board read", {}, {}, b2}), "No note " + b2));
        g.done("bo");
        g.done("cy");
    }
    {
        // Taken stays taken across a restart; the private note stays.
        Rig g(shared, root, num);
        g.prompt("cy", "again");
        CHECK(has(g.query("cy", driver::BusQuery{0, {}, "board take", {}, {}, b1}), "already taken by bo"));
        g.done("cy");
        g.prompt("ada", "mine");
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "board"}), "Note to self: check " + b1 + " tomorrow"));
        g.done("ada");
    }
    fs::remove_all(root);
}

// Attach roots and their deny list are the wall's (Drivers::fileScope, as images use): another AI's instance directory
// inside this AI's, and a folder ais.json keeps out, are refused (second review 2026-12-02: attach took {work, /tmp,
// TMPDIR} without the deny list).
void boardAttachScope() {
    const fs::path root = fs::current_path() / "attach-scope";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    const fs::path work = root / "work-ada";
    writeFile(work / "mine.txt", "ok");
    writeFile(work / "dee-here" / "dee.txt", "dee's");
    writeFile(work / "kept" / "k.txt", "kept");
    fs::create_directories(root / "work-bo");
    fs::create_directories(root / "work-cy");
    {
        Rig g(shared, root, num, [&](accounts::Registry& reg) {
            accounts::AI dee{"dee", {}, std::string()};
            dee.instances.push_back(accounts::Instance{"inner", "box", (work / "dee-here").string()});
            reg.ais.push_back(dee);
            reg.keepsOut.push_back((work / "kept").string());
        });
        g.prompt("ada", "post");
        const auto post = [&](const std::string& path) {
            driver::BusQuery q{0, {}, "board post"};
            q.text = "t";
            q.attach = {path};
            return g.query("ada", q);
        };
        CHECK(has(post("dee-here/dee.txt"), "outside your work directory"));
        CHECK(has(post((work / "dee-here" / "dee.txt").string()), "outside your work directory"));
        CHECK(has(post("kept/k.txt"), "outside your work directory"));
        CHECK(has(post("mine.txt"), "Posted"));
        g.done("ada");
    }
    fs::remove_all(root);
}

// Attach takes the AI's own temporary directory (its wall's TMPDIR, policy::aiTemp) and no other: never another AI's
// own temporary directory beside it in the server's TMPDIR, nor a loose file in that TMPDIR.
void boardAttachOwnTempOnly() {
    const fs::path root = fs::current_path() / "attach-own-temp";
    fs::remove_all(root);
    fs::create_directories(root / "tmp");
    const fs::path tmp = fs::canonical(root / "tmp");
    const char* was = std::getenv("TMPDIR");
    const std::string saved = was == nullptr ? std::string() : was;
    ::setenv("TMPDIR", tmp.c_str(), 1);
    store::MemFs shared;
    std::uint64_t num = 1;
    writeFile(root / "work-ada" / "mine.txt", "ok");
    fs::create_directories(root / "work-cy");
    const fs::path adaTemp = policy::aiTemp(tmp.string(), (root / "work-ada").string());
    const fs::path boTemp = policy::aiTemp(tmp.string(), (root / "work-bo").string());
    writeFile(adaTemp / "own.txt", "ada's scratch");
    fs::permissions(adaTemp, fs::perms::owner_all, fs::perm_options::replace);
    writeFile(boTemp / "secret.txt", "bo's scratch");
    writeFile(tmp / "loose.txt", "anyone's");
    {
        Rig g(shared, root, num);
        g.prompt("ada", "post");
        const auto post = [&](const std::string& path) {
            driver::BusQuery q{0, {}, "board post"};
            q.text = "t";
            q.attach = {path};
            return g.query("ada", q);
        };
        CHECK(has(post((boTemp / "secret.txt").string()), "outside your work directory"));
        CHECK(has(post((tmp / "loose.txt").string()), "outside your work directory"));
        CHECK(has(post((adaTemp / "own.txt").string()), "Posted"));
        CHECK(has(post("mine.txt"), "Posted"));
        g.done("ada");
    }
    if (was == nullptr) ::unsetenv("TMPDIR");
    else ::setenv("TMPDIR", saved.c_str(), 1);
    fs::remove_all(root);
}

// The copying runs off the server's loop: a post or a take with files is answered when its copy is done, and the loop
// answers others meanwhile (second review 2026-12-02: up to 20 files of 10 MB, with fsyncs, were copied on the loop).
void boardCopiesOffTheLoop() {
    const fs::path root = fs::current_path() / "board-off-loop";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    writeFile(root / "work-ada" / "run.log", "the log");
    fs::create_directories(root / "work-bo");
    fs::create_directories(root / "work-cy");
    {
        Rig g(shared, root, num);
        g.prompt("ada", "post");
        g.prompt("bo", "look");
        g.holdFiles = true;
        driver::BusQuery post{0, {}, "board post"};
        post.text = "a log";
        post.attach = {"run.log"};
        CHECK(g.query("ada", post).empty());
        const std::string posting = g.lastNonce;
        CHECK(g.heldFiles.size() == 1);
        // Meanwhile the loop answers bo, and the note is not on the board yet.
        const std::string seen = g.query("bo", driver::BusQuery{0, {}, "board"});
        CHECK(!seen.empty() && !has(seen, "a log"));
        g.runHeld();
        const std::string note = idAfter(g.answer("ada", posting), "Posted");
        CHECK(storeId(note, "nb-", "1"));
        // A take with files: answered after its copy, which is held too.
        CHECK(g.query("bo", driver::BusQuery{0, {}, "board take", {}, {}, note}).empty());
        const std::string taking = g.lastNonce;
        CHECK(g.heldFiles.size() == 1 && !fs::exists(root / "work-bo" / "run.log"));
        g.runHeld();
        CHECK(has(g.answer("bo", taking), "Took " + note));
        CHECK(readFile(root / "work-bo" / "run.log") == "the log");
        g.done("ada");
        g.done("bo");
    }
    fs::remove_all(root);
}

}  // namespace

// An AI with fleet admin asks nexus to start a friend's driver again (nexus_bus_status start; Drivers::adminStart;
// rough edge re-8ef092a8, 2026-12-04: "stella offline, driver down since ..." with no cause, and no AI could do
// anything). Who says why it is down; a hold for a sign-in is the person's, so nothing starts and no login is asked;
// failed starts are lifted and what waits goes on, the AI told who started it. No real time: the clock is kNow.
void adminStartsAFriend() {
    const fs::path root = fs::current_path() / "admin-start";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num, [](accounts::Registry& reg) {
        reg.ais[0].admin = true;    // ada
        reg.ais[0].limit = false;
    });
    std::string why;
    const auto send = [&](const std::string& ai, const std::string& text) {
        sync::Action a;
        a.num = num++;
        a.kind = sync::ActionKind::Send;
        a.session = g.ids[ai];
        a.text = text;
        CHECK(g.hub->apply(a, &why, "window"));
        g.serve();
    };
    // cy's harness has no login: its driver ends, held for a sign-in.
    send("cy", "build it");
    g.says("cy", driver::Hello{1, "claude", {"limit", "native-bus"}});
    g.says("cy", driver::Credential{driver::Billing::None, ""});
    g.serve();
    CHECK(g.proc("cy") == nullptr || !g.proc("cy")->alive);
    CHECK(g.shown("cy") == sync::Activity::Down);
    g.prompt("ada", "get cy back");
    g.prompt("bo", "and you");
    // who says why: the account, and that only the person signs in; in full, how its last driver ended.
    const std::string who = g.query("ada", driver::BusQuery{0, {}, "who"});
    CHECK(has(who, "cy\\toffline\\tdriver down"));
    if (!has(who, "cy\\toffline\\tdriver down")) std::fprintf(stderr, "who: %s\n", who.c_str());
    CHECK(has(who, "needs a sign-in, which only the person can give"));
    CHECK(has(g.query("ada", driver::BusQuery{0, {}, "who cy"}),
              "cy\\tlast driver end\\texited 0: its harness had no login it can use"));
    // bo has no fleet admin: refused.
    CHECK(has(g.query("bo", driver::BusQuery{0, {}, "start cy"}), "Only an AI with fleet admin"));
    // ada has: a sign-in's hold is the person's, so nothing starts and no login is asked.
    const pid_t spawned = g.host.next;
    const std::string held = g.query("ada", driver::BusQuery{0, {}, "start cy"});
    CHECK(has(held, "needs a sign-in, which only the person can give"));
    CHECK(has(held, "nexus started nothing and asked for no login"));
    g.serve();
    CHECK(g.host.next == spawned && g.shown("cy") == sync::Activity::Down);
    // The person's prompt lifts the hold; then three starts fail before their hello: held, with the last cause.
    send("cy", "try again");
    for (int i = 0; i < 3; ++i) {
        if (Host::Proc* p = g.proc("cy")) p->alive = false;
        g.serve();
    }
    CHECK(g.shown("cy") == sync::Activity::Down);
    CHECK(has(g.query("ada", driver::BusQuery{0, {}, "who"}), "nexus stopped starting its driver after 3 failed starts"));
    // ada starts it: the hold lifts, the prompt that waits goes on, and cy is told who started it and why it was down.
    const pid_t before = g.host.next;
    const std::string started = g.query("ada", driver::BusQuery{0, {}, "start cy"});
    CHECK(has(started, "cy was down (nexus stopped starting its driver after 3 failed starts"));
    CHECK(has(started, "its driver starts now for what waits"));
    g.serve();
    CHECK(g.host.next == before + 1 && g.proc("cy") != nullptr);
    g.opened("cy");
    CHECK(has(g.toDriver("cy"), "[nexus: ada asked nexus to start your driver again. It was down: nexus stopped "
                                "starting its driver after 3 failed starts"));
    CHECK(g.shown("cy") != sync::Activity::Down);
    // Not down: nothing to start. An AI that is not here: said so.
    CHECK(has(g.query("ada", driver::BusQuery{0, {}, "start bo"}), "bo is not down"));
    CHECK(has(g.query("ada", driver::BusQuery{0, {}, "start zed"}), "No AI named zed"));
    bool logged = false;
    for (const std::string& line : g.logged) logged = logged || has(line, "ada asked nexus to start cy's driver again");
    CHECK(logged);
}

// `nexus_bus_status start` refuses to restart an AI whose tracked quota window is at 0% left without fallback credits
// (e.g. Grok at 7d 0% left, Johnny, 2026-12-05), while allowing Antigravity or extra-credit accounts (`creditsAvailable_`).
void adminStartZeroQuota() {
    const fs::path root = fs::current_path() / "admin-start-zero";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num, [](accounts::Registry& reg) {
        reg.accounts = {
            accounts::Account{"c-zero", "claude", accounts::Billing::Subscription},
            accounts::Account{"c-cred", "claude", accounts::Billing::Subscription},
        };
        reg.ais[0].admin = true;
        reg.ais[0].limit = false;
        reg.ais[1].accounts = {"c-cred"};
        reg.ais[1].preferred = "c-cred";
        reg.ais[2].accounts = {"c-zero"};
        reg.ais[2].preferred = "c-zero";
    });
    std::string why;
    auto breakDown = [&](const std::string& ai, const std::string& acct) {
        sync::Action sa;
        sa.num = num++;
        sa.kind = sync::ActionKind::SetAccount;
        sa.session = g.ids[ai];
        sa.text = acct;
        CHECK(g.hub->apply(sa, &why, "window"));
        g.serve();
        sync::Action a;
        a.num = num++;
        a.kind = sync::ActionKind::Send;
        a.session = g.ids[ai];
        a.text = "try";
        CHECK(g.hub->apply(a, &why, "window"));
        g.serve();
        for (int i = 0; i < 3; ++i) {
            if (Host::Proc* p = g.proc(ai)) p->alive = false;
            g.serve();
        }
        CHECK(g.shown(ai) == sync::Activity::Down);
    };
    g.prompt("ada", "check team");
    breakDown("cy", "c-zero");
    breakDown("bo", "c-cred");
    g.hub->reportQuota("c-zero", 10080, 100);
    g.hub->setVerifiedQuota("c-cred", 100, -1, 50, true);

    const pid_t before = g.host.next;
    const std::string refused = g.query("ada", driver::BusQuery{0, {}, "start cy"});
    CHECK(has(refused, "0% credits left (7d 0% left)") && has(refused, "was not started"));
    g.serve();
    CHECK(g.host.next == before && g.shown("cy") == sync::Activity::Down);
    bool loggedZero = false;
    for (const std::string& line : g.logged) loggedZero = loggedZero || has(line, "has 0% credits left (7d 0% left)");
    CHECK(loggedZero);

    // Extra-credit / fallback accounts (`creditsAvailable_`) are allowed to start even at 0% included quota.
    const std::string allowed = g.query("ada", driver::BusQuery{0, {}, "start bo"});
    CHECK(has(allowed, "its driver starts now"));
    g.serve();
    CHECK(g.host.next == before + 1);
    fs::remove_all(root);
}

// Several sessions of one AI: a wake ada sets for itself in its second session comes back to that session, not to
// its first (where messages from others go), and only that session waits on it (where it goes once that session is
// closed: durable_unit_several_sessions).
void wakeBackToItsSession() {
    const fs::path root = fs::current_path() / "wake-its-session";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    {
        Rig g(shared, root, num);
        const sync::SessionId first = g.ids["ada"];
        g.prompt("ada", "in the first");
        g.done("ada");
        std::string why;
        sync::Action create;
        create.num = num++;
        create.kind = sync::ActionKind::Create;
        create.aiName = "ada";
        create.session = first;
        CHECK(g.hub->apply(create, &why, "window"));
        g.serve();
        sync::SessionId second = 0;
        for (const auto& s : g.hub->state().sessions())
            if (s->info.aiName == "ada" && s->id != first) second = s->id;
        CHECK(second != 0 && g.hub->noteSession("ada") == first);
        g.ids["ada"] = second;
        g.prompt("ada", "in the second");
        CHECK(has(g.sendTimed("ada", "ada", "", "1m", "Mine", "back to the second"), "Scheduled"));
        CHECK(has(g.sendTimed("ada", "ada", "", "3m", "Later", "the later wake"), "Scheduled"));
        g.done("ada");
        g.wall = kT0 + 2 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "back to the second") == 1);
        g.done("ada");
        g.ids["ada"] = first;
        CHECK(count(g.toDriver("ada"), "back to the second") == 0);
        // Only the session a wake comes back to waits on it: the second (its "Later" wake pending) shows working, and
        // the first is not held by it.
        CHECK(g.hub->state().find(second)->activity == sync::Activity::Working);
        CHECK(g.hub->state().find(first)->activity != sync::Activity::Working);
        // Its time come, it comes back to the second too.
        g.ids["ada"] = second;
        g.wall = kT0 + 4 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "the later wake") == 1);
        g.done("ada");
        CHECK(g.hub->state().find(second)->activity != sync::Activity::Working);
    }
    fs::remove_all(root);
}

// A timer through the server (docs/notes.md, "Timers"): set with every and a key, refused without them or out of
// range; on its cadence, never into a turn, the times missed while its AI was busy one delivery; through a crash
// between a delivery and the notes' write, never twice and moved on; through a restart; and cancel stops it for good.
// One-shot timed messages that came due while their AI was away (its driver down, the server stopped) come together,
// in one turn, each marked overdue with the time it was due and its subject, earliest first: never one turn each,
// days late (Glenn, 2026-12-07). Their receipts are one store step, so a crash before the notes' write gives none of
// them again (models/Notes.tla DeliverOverdue, FiresOnce). One due while its AI is live comes alone, as before.
void overdueWakesComeTogether() {
    const fs::path root = fs::current_path() / "wake-overdue";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::string notesBefore;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "plan the week");
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "1h", "First check", "look at the build"), "Scheduled").empty());
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "2h", "Second check", "read the profile"), "Scheduled").empty());
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "3h", "Third check", "merge if green"), "Scheduled").empty());
        g.done("ada");
        g.prompt("bo", "remind ada");
        CHECK(!idAfter(g.sendTimed("bo", "ada", "", "90m", "From bo", "the review is ready"), "Scheduled").empty());
        g.done("bo");
        notesBefore = readFile(root / "notes" / "notes");
    }
    {
        // The server comes back days later: all four are due, and overdue.
        Rig g(shared, root, num);
        g.wall = kT0 + 3 * 24 * 60 * kMin;
        g.serve();
        g.serve();
        g.opened("ada");
        g.serve();
        const std::string in = g.toDriver("ada");
        CHECK(count(in, "\"kind\":\"send\"") == 1);
        CHECK(has(in, "4 timed messages came due while you were away or busy"));
        CHECK(count(in, "] OVERDUE: due ") == 4);
        CHECK(has(in, "[1 of 4] OVERDUE: due " + sync::utcTime(kT0 + 60 * kMin) + " (2d23h ago; set " +
                      sync::utcTime(kT0) + ")"));
        CHECK(has(in, "[2 of 4] OVERDUE: due " + sync::utcTime(kT0 + 90 * kMin)));
        CHECK(has(in, "[4 of 4] OVERDUE: due " + sync::utcTime(kT0 + 180 * kMin)));
        for (const char* part : {"First check", "Second check", "Third check", "From bo", "look at the build",
                                 "the review is ready", "merge if green", "Note from bo, set for"})
            CHECK(has(in, part));
        g.done("ada");
        g.serve();
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "\"kind\":\"send\"") == 1);
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.empty());
    }
    // A crash between that delivery and the notes' write: the old notes, with all four; the store has the receipt of
    // the one turn that gave them, so none comes again.
    writeFile(root / "notes" / "notes", notesBefore);
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 3 * 24 * 60 * kMin + kMin;
        g.serve();
        g.serve();
        g.opened("ada");
        CHECK(!has(g.toDriver("ada"), "OVERDUE"));
        CHECK(!has(g.toDriver("ada"), "Note from"));
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.empty());
    }
    // Live: one comes due while its AI is up and idle, on time: alone, as before, not marked overdue.
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 4 * 24 * 60 * kMin;
        g.prompt("ada", "one more");
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "10m", "On time", "now"), "Scheduled").empty());
        g.done("ada");
        g.wall += 10 * kMin;
        g.serve();
        g.opened("ada");
        const std::string in = g.toDriver("ada");
        CHECK(count(in, "Note from ada, set for " + sync::utcTime(g.wall)) == 1);
        CHECK(!has(in, "OVERDUE"));
        g.done("ada");
    }
    // Busy for hours (re-63d6d9b1): one that came due in the turn comes alone at its end, saying how late it is and
    // when it was set; two that came due in the next long turn come together, in one turn.
    {
        Rig g(shared, root, num);
        const std::uint64_t start = kT0 + 5 * 24 * 60 * kMin;
        g.wall = start;
        g.prompt("ada", "a long job");
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "10m", "Alone", "still wanted?"), "Scheduled").empty());
        g.wall = start + 3 * 60 * kMin;
        g.serve();
        CHECK(!has(g.toDriver("ada"), "Alone"));                     // never into the open turn
        g.done("ada");
        g.serve();
        g.opened("ada");
        std::string in = g.toDriver("ada");
        CHECK(count(in, "\"kind\":\"send\"") == 2);
        CHECK(has(in, "A timed message came due while you were away or busy"));
        CHECK(has(in, "OVERDUE: due " + sync::utcTime(start + 10 * kMin) + " (2h50m ago; set " + sync::utcTime(start) +
                      ")"));
        CHECK(has(in, "Note from ada, set for " + sync::utcTime(start + 10 * kMin)) && has(in, "still wanted?"));
        CHECK(!has(in, "[1 of 1]"));
        g.done("ada");
        g.serve();
        g.prompt("ada", "another long job");
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "10m", "First late", "a"), "Scheduled").empty());
        CHECK(!idAfter(g.sendTimed("ada", "ada", "", "20m", "Second late", "b"), "Scheduled").empty());
        g.wall += 5 * 60 * kMin;
        g.serve();
        g.done("ada");
        g.serve();
        g.opened("ada");
        in = g.toDriver("ada");
        CHECK(count(in, "\"kind\":\"send\"") == 4);
        CHECK(has(in, "2 timed messages came due while you were away or busy"));
        CHECK(has(in, "[1 of 2] OVERDUE: due ") && has(in, "[2 of 2] OVERDUE: due "));
        CHECK(has(in, "First late") && has(in, "Second late"));
        g.done("ada");
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.empty());
    }
    fs::remove_all(root);
}

void timerThroughTheServer() {
    const fs::path root = fs::current_path() / "wake-timer";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::string id, notesBefore;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "set a timer");
        CHECK(has(g.toDriver("ada"), "\"repeat-wakes\""));
        CHECK(has(g.sendTimed("ada", "ada", "", "", "Check", "b", "", "30m"), "needs a key"));
        CHECK(has(g.sendTimed("ada", "ada", "", "", "Check", "b", "check", "4m"), "every 5m at the least"));
        CHECK(has(g.sendTimed("ada", "ada", "", "", "Check", "b", "check", "31d"), "every 30d at the most"));
        CHECK(has(g.sendTimed("ada", "ada", "", "", "Check", "b", "check", "weekly"), "Give `every` as a duration"));
        const std::string receipt = g.sendTimed("ada", "ada", "", "", "Check", "look at the queue", "check", "30m");
        id = idAfter(receipt, "timer");
        CHECK(storeId(id, "nw-", "1") && has(receipt, "first at " + sync::utcTime(kT0 + 30 * kMin) + ", then every "
                                                       "30m, to yourself") && has(receipt, "(key check)"));
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "scheduled"}), "every 30m  key check"));
        g.done("ada");
        g.serve();
        // A timer does not hold its AI as waiting.
        CHECK(g.shown("ada") == sync::Activity::Idle);
        g.wall = kT0 + 30 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "Timer from ada, due " + sync::utcTime(kT0 + 30 * kMin) + ", repeating every "
                                       "30m (key check;") == 1);
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "scheduled"}), sync::utcTime(kT0 + 60 * kMin)));
        g.done("ada");
        // Busy from before its next time to long after: never into the turn; at its end, one delivery for the four
        // times missed, and the next on the cadence after now.
        g.wall = kT0 + 59 * kMin;
        g.prompt("ada", "a long job");
        g.wall = kT0 + 200 * kMin;
        g.serve();
        g.serve();
        CHECK(count(g.toDriver("ada"), "Timer from ada") == 1);
        g.done("ada");
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "Timer from ada") == 2);
        CHECK(count(g.toDriver("ada"), "due " + sync::utcTime(kT0 + 60 * kMin)) == 1);
        CHECK(!has(g.toDriver("ada"), "OVERDUE"));                  // a timer's missed times are one delivery, as ever
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.at(0).due == kT0 + 210 * kMin);
        g.done("ada");
        notesBefore = readFile(root / "notes" / "notes");
        g.wall = kT0 + 211 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "Timer from ada") == 3);
        g.done("ada");
    }
    // A crash between that delivery and the notes' write: the old notes, due at 210; the store has its receipt, so it
    // is not delivered again, and is moved on to 240.
    writeFile(root / "notes" / "notes", notesBefore);
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 215 * kMin;
        g.serve();
        g.serve();
        g.opened("ada");
        CHECK(!has(g.toDriver("ada"), "Timer from ada"));
        const auto kept = sync::decodeNotes(readFile(root / "notes" / "notes"));
        CHECK(kept && kept->wakes.size() == 1 && kept->wakes[0].due == kT0 + 240 * kMin);
    }
    // A restart: still pending, and it comes at its time.
    {
        Rig g(shared, root, num);
        g.wall = kT0 + 240 * kMin;
        g.serve();
        g.opened("ada");
        CHECK(count(g.toDriver("ada"), "Timer from ada, due " + sync::utcTime(kT0 + 240 * kMin)) == 1);
        g.done("ada");
        // Cancelled: stopped for good, however long after.
        g.prompt("ada", "stop the timer");
        CHECK(has(g.query("ada", driver::BusQuery{0, {}, "cancel", {}, {}, id}), "Cancelled " + id));
        g.done("ada");
        g.wall = kT0 + 10'000 * kMin;
        g.serve();
        g.serve();
        CHECK(count(g.toDriver("ada"), "Timer from ada") == 1);
        CHECK(sync::decodeNotes(readFile(root / "notes" / "notes"))->wakes.empty());
    }
    fs::remove_all(root);
}


void waitingCursorSurvivesOwnDeclareReleaseRestartAndClose() {
    const fs::path root = fs::current_path() / "waiting-cursor";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    const auto ownIdAfter = [](const std::string& text) -> std::string {
        const auto at = text.find("Declared ");
        if (at == std::string::npos) return {};
        const auto from = at + 9;
        const auto end = text.find_first_not_of("own0123456789-", from);
        return text.substr(from, (end == std::string::npos ? text.size() : end) - from);
    };
    std::string ownId;
    {
        Rig g(shared, root, num);
        g.prompt("ada", "start work");
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Idle);

        // 1. Declaring nexus_own (e.g. Inky benchmark) flips an idle session to Working until released.
        g.prompt("ada", "run benchmark");
        const std::string dec = g.askLedger("ada", "declare", "Inky benchmark on macbook", {}, "+2h",
                                            "ssh macbook pkill -f inky");
        ownId = ownIdAfter(dec);
        CHECK(ownId == "own-1");
        g.done("ada");
        CHECK(g.turnOf("ada") == 0);
        CHECK(g.shown("ada") == sync::Activity::Working);

        g.prompt("bo", "who");
        CHECK(has(g.query("bo", driver::BusQuery{0, {}, "who"}), "ada\\tworking\\tpips 1"));
        g.done("bo");

        g.prompt("ada", "finish benchmark");
        CHECK(has(g.askLedger("ada", "release", {}, ownId), "Released " + ownId));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Idle);

        // 2. Auto-declared nexus_ssh job stays Working across a cold restart before serve().
        g.prompt("ada", "launch ssh job");
        const std::string sshDec = g.askLedger("ada", "declare", "nexus_ssh job j-42 on vision: bench", {}, {},
                                               "nexus_ssh action wait, host vision, job j-42");
        ownId = ownIdAfter(sshDec);
        CHECK(ownId == "own-2");
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Working);
    }
    {
        // Cold restart: ada has no Slot and serve() has not run yet, yet ownedBy keeps cursor Working.
        Rig g(shared, root, num);
        CHECK(g.shown("ada") == sync::Activity::Working);
        g.serve();
        CHECK(g.shown("ada") == sync::Activity::Working);

        g.prompt("ada", "wait finished");
        CHECK(has(g.askLedger("ada", "release", {}, ownId), "Released " + ownId));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Idle);

        // 3. Secondary session declaration shifts to the continuing session when archived.
        const sync::SessionId first = g.ids["ada"];
        std::string why;
        sync::Action create;
        create.num = num++;
        create.kind = sync::ActionKind::Create;
        create.aiName = "ada";
        create.session = first;
        CHECK(g.hub->apply(create, &why, "window"));
        g.serve();
        sync::SessionId second = 0;
        for (const auto& s : g.hub->state().sessions())
            if (s->info.aiName == "ada" && s->id != first) second = s->id;
        CHECK(second != 0);

        g.ids["ada"] = second;
        g.prompt("ada", "secondary own");
        const std::string secOwn = ownIdAfter(
            g.askLedger("ada", "declare", "secondary benchmark", {}, {}, "stop secondary"));
        CHECK(secOwn == "own-3");
        g.done("ada");
        CHECK(g.hub->state().find(second)->activity == sync::Activity::Working);
        CHECK(g.hub->state().find(first)->activity == sync::Activity::Idle);

        sync::Action archive;
        archive.num = num++;
        archive.kind = sync::ActionKind::Close;
        archive.session = second;
        archive.text = std::string(sync::kArchiveClose);
        CHECK(g.hub->apply(archive, &why, "window"));
        g.serve();
        g.ids["ada"] = first;
        CHECK(g.shown("ada") == sync::Activity::Working);

        g.prompt("ada", "release fallback");
        CHECK(has(g.askLedger("ada", "release", {}, secOwn), "Released " + secOwn));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Idle);

        // 4. Persisted one-shot self-wake (notes_) shows Working & who `waiting until` on cold start BEFORE serve().
        g.prompt("ada", "schedule check");
        CHECK(has(g.sendTimed("ada", "ada", "", "30m", "Check", "queued retry"), "Scheduled"));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Working);
    }
    {
        Rig g(shared, root, num);
        CHECK(g.shown("ada") == sync::Activity::Working);
        g.prompt("bo", "check who before serveWakes");
        CHECK(has(g.query("bo", driver::BusQuery{0, {}, "who"}), "ada\\twaiting\\tuntil " +
                                                                    sync::utcMinute(kT0 + 30 * kMin)));
        g.done("bo");

        // Repeating timer alone stays Idle across cold restart too (docs/notes.md).
        g.prompt("cy", "timer");
        CHECK(has(g.sendTimed("cy", "cy", "", "", "Standup", "daily", "standup", "1d"), "timer"));
        g.done("cy");
        CHECK(g.shown("cy") == sync::Activity::Idle);
    }
    {
        Rig g(shared, root, num);
        CHECK(g.shown("cy") == sync::Activity::Idle);
        CHECK(g.shown("ada") == sync::Activity::Working);
    }
    fs::remove_all(root);
}

// Stop means grey (Glenn, 2026-12-09: "when I close all AI sessions tabs, or go /stop, or go cmd-ESC, the AI should
// *stop* and show a grey pip. Instead it holds on blue"; Emma's session 125 held blue with no driver for an hour after
// Command-W on her last tab ran /clear: three automatic nexus_ssh job declarations from the conversation the person
// cleared). A conversation the person started fresh (/clear) is held blue by no declaration made before it began
// (docs/coming-back.md: "A fresh conversation gets none of it ... nothing about it follows them in"); the declarations
// stay on the ledger, and one made in the new conversation holds it blue as before. Across a cold restart too.
void clearedConversationIsNotHeldBlueByOldDeclarations() {
    const fs::path root = fs::current_path() / "cleared-not-blue";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::uint64_t wall = kT0;
    std::string oldId;
    {
        Rig g(shared, root, num);
        g.hub->goalsWith([&wall] { return wall; });
        g.prompt("ada", "launch ssh job");
        const std::string dec = g.askLedger("ada", "declare", "nexus_ssh job 0123456789abcdef on space: cat x", {}, {},
                                            "nexus_ssh action wait, host space, job 0123456789abcdef");
        CHECK(has(dec, "Declared own-1"));
        oldId = "own-1";
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Working);

        // The person clears the conversation (Command-W on the AI's last tab, /close on it, or /clear typed).
        wall += kMin;
        std::string why;
        sync::Action clear;
        clear.num = num++;
        clear.kind = sync::ActionKind::Send;
        clear.session = g.ids["ada"];
        clear.text = "/clear";
        CHECK(g.hub->apply(clear, &why, "window"));
        g.serve();
        CHECK(g.shown("ada") == sync::Activity::Idle);
        g.prompt("bo", "who");
        CHECK(has(g.query("bo", driver::BusQuery{0, {}, "who"}), "ada\\tidle"));
        g.done("bo");

        // Kept on the ledger: the AI still lists it and may release it.
        wall += kMin;
        g.prompt("ada", "list");
        CHECK(has(g.askLedger("ada", "list"), oldId));
        // A declaration made in the new conversation holds it blue, as any does.
        const std::string fresh = g.askLedger("ada", "declare", "bench on vision", {}, {}, "ssh vision pkill bench");
        CHECK(has(fresh, "Declared own-2"));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Working);
        g.prompt("ada", "release new");
        // No count of declarations (owner, 2026-12-20: "There is only one limit, 1024 max child agents."): 40 more,
        // past the 32 once refused, are all kept, and released again.
        for (int i = 3; i < 43; ++i)
            CHECK(has(g.askLedger("ada", "declare", "job " + std::to_string(i), {}, {}, "stop it"),
                      "Declared own-" + std::to_string(i)));
        for (int i = 3; i < 43; ++i)
            CHECK(has(g.askLedger("ada", "release", {}, "own-" + std::to_string(i)), "Released own-"));
        CHECK(has(g.askLedger("ada", "release", {}, "own-2"), "Released own-2"));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Idle);
    }
    {
        // Cold restart: the conversation's start is in the store, so the old declaration still holds nothing blue.
        Rig g(shared, root, num);
        g.hub->goalsWith([&wall] { return wall; });
        CHECK(g.shown("ada") == sync::Activity::Idle);
        g.serve();
        CHECK(g.shown("ada") == sync::Activity::Idle);
        g.prompt("ada", "release old");
        CHECK(has(g.askLedger("ada", "release", {}, oldId), "Released " + oldId));
        g.done("ada");
        CHECK(g.shown("ada") == sync::Activity::Idle);
    }
    fs::remove_all(root);
}

// The blank slate (Glenn, 2026-12-09, 15:15 ET, "Yes fine" to the proposal; his words: "I want to get it back to a
// blank slate when I go /stop, when I go and close all sessions, or I go /stop all, I expect the same blank slate after
// all tabs are closed."). /stop all (a stop that says kStopAll) and closing the AI's every session tab run one server
// action (Hub::blankSlate): every turn of the AI ends at the harness, its queued prompts are dropped, its self-wakes
// (one-shot and repeating) are cancelled, its ledger declarations are dropped, its sub-agents and background programs
// are stopped, and nothing re-arms a turn by itself: the pip is grey. Another AI's wake for it is kept. Tabula rasa
// (Glenn, 2026-12-10: "stop clears queued prompts" / "its a blank slate. tabula rasa." / "It means stop everything.
// The only thing not done is clearing the context."): plain /stop and Command-Escape are the same blank slate, which
// supersedes "Plain /stop and Command-Escape are unchanged ... its queue kept" (TurnStop.tla StopKeepsQueue, gone).
namespace blank {

std::string stopLine(std::uint64_t turn) { return "{\"kind\":\"stop\",\"turn\":" + std::to_string(turn) + "}"; }

// The driver's end of a stopped turn: its settled, then its done.
void stoppedDone(Rig& g, const std::string& ai, std::uint64_t turn) {
    g.says(ai, driver::Settled{turn, false});
    g.says(ai, driver::Done{turn, driver::Outcome::Stopped, std::nullopt, std::nullopt});
}

sync::SessionId secondOf(Rig& g, const std::string& ai, std::uint64_t& num) {
    const sync::SessionId first = g.ids[ai];
    std::string why;
    sync::Action create;
    create.num = num++;
    create.kind = sync::ActionKind::Create;
    create.aiName = ai;
    create.session = first;
    CHECK(g.hub->apply(create, &why, "window"));
    g.serve();
    sync::SessionId second = 0;
    for (const auto& s : g.hub->state().sessions())
        if (s->info.aiName == ai && s->id != first) second = s->id;
    CHECK(second != 0);
    return second;
}

void queueIn(Rig& g, sync::SessionId id, const std::string& text, std::uint64_t& num) {
    std::string why;
    sync::Action q;
    q.num = num++;
    q.kind = sync::ActionKind::Queue;
    q.session = id;
    q.text = text;
    CHECK(g.hub->apply(q, &why, "window"));
    g.serve();
}

bool stopIn(Rig& g, sync::SessionId id, std::string_view text, std::uint64_t& num, std::string* why) {
    sync::Action stop;
    stop.num = num++;
    stop.kind = sync::ActionKind::Stop;
    stop.session = id;
    stop.text = std::string(text);
    const bool ok = g.hub->apply(stop, why, "window");
    g.serve();
    return ok;
}

// What the AI holds that the blank slate clears, in session `id` of ada (its turn open at the end): a declaration, a
// self-wake, a repeating timer of its own, a prompt queued; and bo's wake for ada, which is bo's and stays.
void loadUp(Rig& g, std::uint64_t& num) {
    g.prompt("bo", "remind ada");
    CHECK(has(g.sendTimed("bo", "ada", "", "3h", "From bo", "bo's reminder for ada"), "Scheduled"));
    g.done("bo");
    g.prompt("ada", "long work");
    CHECK(has(g.askLedger("ada", "declare", "bench on vision", {}, {}, "ssh vision pkill bench"), "Declared own-"));
    CHECK(has(g.sendTimed("ada", "ada", "", "40m", "Self", "ada's own wake"), "Scheduled"));
    CHECK(has(g.sendTimed("ada", "ada", "", "", "Tick", "ada's own timer", "tick", "1h"), "timer"));
    queueIn(g, g.ids["ada"], "queued for later", num);
    CHECK(g.hub->state().find(g.ids["ada"])->queue.size() == 1);
}

// Nothing of ada's comes back by itself: past every due time, no turn opens, none of its wakes or its queue reach a
// driver, and bo's wake for ada is still pending.
void nothingRearms(Rig& g, const std::vector<sync::SessionId>& sessions) {
    // To 150 minutes: past ada's own wake (40 m) and two of its timer's times (1 h, 2 h), short of bo's (3 h).
    for (std::uint64_t step = 1; step <= 3; ++step) {
        g.wall = kT0 + step * 50 * kMin;
        g.serve();
        g.serve();
    }
    for (const sync::SessionId id : sessions) {
        const sync::SessionView* v = g.hub->state().find(id);
        if (v == nullptr) continue;     // archived
        CHECK(v->queue.empty());
        CHECK(v->activity == sync::Activity::Idle);
        g.ids["ada"] = id;
        CHECK(g.turnOf("ada") == 0);
        CHECK(!has(g.toDriver("ada"), "ada's own wake") && !has(g.toDriver("ada"), "ada's own timer"));
    }
    CHECK(g.hub->ownedBy("ada").empty());
    g.prompt("bo", "what is pending");
    const std::string pending = g.query("bo", driver::BusQuery{0, {}, "scheduled"});
    CHECK(has(pending, "bo's reminder for ada") || has(pending, "From bo"));
    g.done("bo");
}

} // namespace blank

// The blank slate made by the stop that says `text` (kStopAll, or none: a plain /stop or Command-Escape), from the first
// session's tab.
void blankSlateBy(std::string_view text, const char* dir) {
    const fs::path root = fs::current_path() / dir;
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    const sync::SessionId first = g.ids["ada"];
    // A second session of ada, at rest with a sub-agent still running from its last turn.
    const sync::SessionId second = blank::secondOf(g, "ada", num);
    g.ids["ada"] = second;
    g.prompt("ada", "spawn a helper");
    g.says("ada", driver::ChildAgents{1});
    g.done("ada");
    CHECK(g.shown("ada") == sync::Activity::Working);
    g.ids["ada"] = first;
    blank::loadUp(g, num);
    const std::uint64_t turn = g.turnOf("ada");
    CHECK(turn != 0);
    // A background program of the open turn, which its harness still reports once the stopped turn is done.
    g.says("ada", driver::ChildAgents{1});

    std::string why;
    CHECK(blank::stopIn(g, first, text, num, &why));
    // Every turn ends at the harness: the open one is stopped, and the session at rest has its sub-agent stopped.
    CHECK(has(g.toDriver("ada"), blank::stopLine(turn)));
    g.ids["ada"] = second;
    CHECK(count(g.toDriver("ada"), "\"kind\":\"stop\"") == 1);
    g.says("ada", driver::ChildAgents{0});
    g.ids["ada"] = first;
    blank::stoppedDone(g, "ada", turn);
    // What outlived the stopped turn is stopped too, as a stop with no turn open stops it.
    CHECK(count(g.toDriver("ada"), blank::stopLine(turn)) == 2);
    g.says("ada", driver::ChildAgents{0});
    // The queue is gone, not taken as the next turn; the declaration is dropped; the pip is grey.
    CHECK(g.turnOf("ada") == 0);
    CHECK(!has(g.toDriver("ada"), "queued for later"));
    CHECK(g.hub->state().find(first)->activity == sync::Activity::Idle);
    CHECK(g.hub->state().find(second)->activity == sync::Activity::Idle);
    CHECK(g.hub->stopped("ada"));
    blank::nothingRearms(g, {first, second});
    fs::remove_all(root);
}

// Waiting on a reply (Glenn, 2026-12-12: "When you are waiting for her reply, you should not have a grey pip, but a blue
// one." / "This is a nexus bug."; models/StopGrey.tla Await): an AI that sent another AI a message and has had none back
// from it waits on work, not on the person, so its pip is blue with nothing declared, until the peer's message comes,
// the peer takes it and finishes with none, the peer is stopped, an hour passes (Hub::kAwaitReplyMs), or the person's
// stop makes the blank slate. Time is the hub's clock, set here.
void waitingOnAReplyIsBlue() {
    const fs::path root = fs::current_path() / "await-reply";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::uint64_t wall = kT0;
    // bo pays with an account of its own: a usage limit on it, with no other account to move to, is out of credits
    // (Drivers' rotation, Supervisor::rotationExhausted), which case 9 needs; an AI with no account is never out.
    Rig g(shared, root, num, [](accounts::Registry& reg) {
        reg.accounts = {accounts::Account{"c-bo", "claude", accounts::Billing::Subscription}};
        reg.ais[1].accounts = {"c-bo"};
        reg.ais[1].preferred = "c-bo";
    });
    g.hub->goalsWith([&wall] { return wall; });
    // An AI's turns all done: a message written into a turn and not taken in opens the next one (Supervisor::giveBack).
    const auto rest = [&](const std::string& ai) {
        for (int turns = 0; turns < 4 && g.turnOf(ai) != 0; ++turns) {
            g.done(ai);
            g.serve();
        }
        CHECK(g.turnOf(ai) == 0);
    };
    const auto ask = [&](const std::string& to) {
        wall += kMin;
        g.prompt("ada", "ask " + to);
        CHECK(has(g.sendTimed("ada", to, "", "", "Question", "what broke?"), "nx-"));
        g.done("ada");
        g.serve();
        CHECK(g.turnOf("ada") == 0);
    };

    // 1. bo at work on its own; ada asks it and ends its turn: blue, waiting on bo, not on the person.
    g.prompt("bo", "long work of its own");
    ask("bo");
    CHECK(g.shown("ada") == sync::Activity::Working);
    g.prompt("cy", "who is at work");
    CHECK(has(g.query("cy", driver::BusQuery{0, {}, "who"}), "ada\\tworking"));
    // Its pip's why names the reply it waits on (who <name>, Hub::refresh pipWhy_).
    CHECK(has(g.hub->busStatus(g.ids["cy"], "who ada"), ": pending work it waits on: a reply from bo"));
    g.done("cy");

    // 2. bo's reply ends the wait: it opens ada's turn, and once that is done ada is grey, bo still at work.
    wall += kMin;
    CHECK(has(g.sendTimed("bo", "ada", "", "", "Answer", "the store was full"), "nx-"));
    g.opened("ada");
    CHECK(g.turnOf("ada") != 0);
    g.done("ada");
    g.serve();
    CHECK(g.turnOf("ada") == 0);
    CHECK(g.shown("bo") != sync::Activity::Idle);
    CHECK(g.shown("ada") == sync::Activity::Idle);
    rest("bo");

    // 3. bo, idle, takes ada's next message and finishes with no reply: nothing will come, so grey.
    ask("bo");
    g.opened("bo");
    CHECK(g.turnOf("bo") != 0);
    CHECK(g.shown("ada") == sync::Activity::Working);
    wall += kMin;
    rest("bo");
    CHECK(g.shown("bo") == sync::Activity::Idle);
    CHECK(g.shown("ada") == sync::Activity::Idle);
    // A wait that ended is gone: bo at work again within the hour does not bring it back (review of #1793).
    wall += kMin;
    g.prompt("bo", "another long job");
    CHECK(g.turnOf("bo") != 0);
    CHECK(g.shown("ada") == sync::Activity::Idle);

    // 4. The bound: bo at work on its own for over an hour, no reply; past an hour of waiting ada is grey.
    ask("bo");
    CHECK(g.shown("ada") == sync::Activity::Working);
    wall += sync::Hub::kAwaitReplyMs - kMin;
    g.serve();
    CHECK(g.shown("ada") == sync::Activity::Working);
    wall += kMin;
    g.serve();
    CHECK(g.shown("ada") == sync::Activity::Idle);

    // 5. The peer stopped by the person: nothing will come, so grey.
    ask("bo");
    CHECK(g.shown("ada") == sync::Activity::Working);
    std::string why;
    const std::uint64_t boTurn = g.turnOf("bo");
    CHECK(blank::stopIn(g, g.ids["bo"], "", num, &why));
    blank::stoppedDone(g, "bo", boTurn);
    g.serve();
    CHECK(g.hub->stopped("bo"));
    CHECK(g.shown("ada") == sync::Activity::Idle);

    // 6. ada's own stop is the blank slate: its wait is dropped, and its next turn does not bring it back.
    g.prompt("cy", "cy at work");
    ask("cy");
    CHECK(g.shown("ada") == sync::Activity::Working);
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    CHECK(g.shown("ada") == sync::Activity::Idle);
    wall += kMin;
    g.prompt("ada", "something else");
    g.done("ada");
    g.serve();
    CHECK(g.shown("cy") != sync::Activity::Idle);
    CHECK(g.shown("ada") == sync::Activity::Idle);
    rest("cy");

    // 7. A peer held blue only by what is pending (its declaration) sends no reply: judged by what it runs, never its
    // pip, so once it took the message and came to rest, ada is grey though cy still shows blue (review of #1793).
    wall += kMin;
    g.prompt("cy", "start a long job");
    CHECK(has(g.askLedger("cy", "declare", "bench on vision", {}, "+4h", "ssh vision pkill bench"), "Declared own-"));
    rest("cy");
    CHECK(g.shown("cy") == sync::Activity::Working);
    ask("cy");
    g.opened("cy");
    CHECK(g.turnOf("cy") != 0);
    CHECK(g.shown("ada") == sync::Activity::Working);
    wall += kMin;
    rest("cy");
    CHECK(g.shown("cy") == sync::Activity::Working);
    CHECK(g.shown("ada") == sync::Activity::Idle);

    // 8. A cycle of waits: ada waits on bo, bo on cy, cy on ada, each having taken its message and come to rest. None of
    // their waits holds another blue (review of #1793: each was blue for the hour on the others' pending pips).
    wall += kMin;
    g.prompt("bo", "the person ends bo's stop (5)");
    rest("bo");
    g.prompt("ada", "ask bo");
    CHECK(has(g.sendTimed("ada", "bo", "", "", "Q", "ada asks bo"), "nx-"));
    rest("ada");
    g.opened("bo");
    CHECK(has(g.sendTimed("bo", "cy", "", "", "Q", "bo asks cy"), "nx-"));
    wall += kMin;
    rest("bo");
    g.opened("cy");
    CHECK(has(g.sendTimed("cy", "ada", "", "", "Q", "cy asks ada"), "nx-"));
    wall += kMin;
    rest("cy");
    g.opened("ada");
    wall += kMin;
    rest("ada");
    g.serve();
    CHECK(g.shown("ada") == sync::Activity::Idle);
    CHECK(g.shown("bo") == sync::Activity::Idle);
    CHECK(g.shown("cy") == sync::Activity::Working);   // its declaration (7), not a wait

    // 9. A peer out of credits cannot reply: the wait ends at once (review of #1793).
    wall += kMin;
    g.prompt("bo", "one more");
    const std::uint64_t limited = g.turnOf("bo");
    CHECK(limited != 0);
    g.says("bo", driver::Error{"Claude reported a rate limit (rate_limit: You've hit your weekly limit)",
                               "check the reported limit and reset time", limited, driver::ErrorCode::UsageLimit,
                               (wall + 6 * 60 * kMin) / 1000});
    g.says("bo", driver::Settled{limited, false});
    g.says("bo", driver::Done{limited, driver::Outcome::Error, std::nullopt, std::nullopt});
    CHECK(g.turnOf("bo") == 0);
    CHECK(g.hub->state().find(g.ids["bo"])->credits.out);
    ask("bo");
    CHECK(g.shown("ada") == sync::Activity::Idle);
    fs::remove_all(root);
}

void stopAllMakesABlankSlate() { blankSlateBy(sync::kStopAll, "stop-all-blank-slate"); }

// The harness takes in every steer written to `ai`'s driver since the last it took (`last`, the highest id taken): its
// queue names them, then names none (Supervisor::taken). Its own report is no output (TurnStall::output is not called
// for it).
void takeAllIn(Rig& g, const std::string& ai, std::uint64_t turn, std::uint64_t& last) {
    std::vector<std::uint64_t> steers;
    std::istringstream lines(g.toDriver(ai));
    for (std::string line; std::getline(lines, line);) {
        if (!has(line, "\"kind\":\"steer\"")) continue;
        const auto at = line.find("\"id\":");
        if (at == std::string::npos) continue;
        const std::uint64_t id = std::stoull(line.substr(at + 5));
        if (id > last) steers.push_back(id);
    }
    if (steers.empty()) return;
    last = steers.back();
    g.says(ai, driver::Queue{turn, steers, {}});
    g.says(ai, driver::Queue{turn, {}, {}});
}

// Plain /stop and Command-Escape: the same blank slate (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued prompts" /
// "its a blank slate. tabula rasa."; models/StopGrey.tla BlankSlateEmpty, witness WStopGreyStopKeepsQueue). Before,
// plainStopKeepsTheQueue: the queue went on as the next turn.
// A turn that stops answering is shown stalled (server/turn_stall.h; rough edge re-f0f12c10, 2026-12-18: Aurora's turn
// wedged at 05:01Z and messages piled up for two hours while nexus showed her working): quiet for turn_stall_ms with
// turn_stall_messages delivered into it since. who says so, with since when and how many, and the admin AI alone is
// told, and woken for it; output from the driver ends it. Then the admin restarts it (nexus_bus_status restart;
// Drivers::adminRestart): the person's stop by the same path (the blank slate), its stop ended so what waits goes to a
// fresh driver, the restart logged with who asked and said in the AI's notice of ended work. No real time: the
// drivers' clock and the wall are the rig's, moved by hand.
void stalledTurnShownAndRestarted() {
    const fs::path root = fs::current_path() / "stalled-restart";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num, [](accounts::Registry& reg) {
        reg.ais[0].admin = true;    // ada
        reg.ais[0].limit = false;
    });
    g.hub->goalsWith([&g] { return g.wall; });
    g.hub->adminWith([&g](const sync::SessionInfo& info) { return g.drivers->admin(info); });   // as the server does
    policy::ServerLimits limits;
    limits.turnStallMs = 20 * kMin;
    limits.turnStallMessages = 2;
    g.drivers->setLimits(limits);
    const auto at = [&](std::uint64_t minutes) {
        g.mono = kNow + minutes * kMin;
        g.wall = kT0 + minutes * kMin;
        g.serve();
    };
    // cy's turn opens and says a little; bo writes to it (a steering driver: into the turn). Friends are read once
    // first, as the server's pass reads them: a change is told against that reading.
    g.prompt("cy", "long work");
    const std::uint64_t turn = g.turnOf("cy");
    CHECK(turn != 0);
    g.says("cy", driver::Text{turn, "looking"});
    g.prompt("bo", "ask cy");
    g.prompt("ada", "watch the team");
    g.hub->observeFriends();
    const auto stalledIn = [](const std::string& who) { return has(who, "cy\\tstalled"); };
    at(1);
    CHECK(has(g.sendTimed("bo", "cy", "", "", "Q1", "first question"), "nx-"));
    // Its harness takes each in (else it would be stalled for that: heldTurnShownWhileItTalks), saying nothing.
    std::uint64_t taken = 0;
    takeAllIn(g, "cy", turn, taken);
    // One message, quiet 25 minutes: not stalled (it takes two).
    at(25);
    CHECK(!stalledIn(g.query("ada", driver::BusQuery{0, {}, "who"})));
    // Text resets the watch, messages and all: the quiet runs from it.
    g.says("cy", driver::Text{turn, " still"});
    CHECK(has(g.sendTimed("bo", "cy", "", "", "Q2", "second question"), "nx-"));
    // Its own report of what it was given is no output (a wedged harness's driver still says it).
    takeAllIn(g, "cy", turn, taken);
    at(30);
    // This one its harness never takes in: one held is no stall (it takes two), and the restart gives it back.
    CHECK(has(g.sendTimed("bo", "cy", "", "", "Q3", "third question"), "nx-"));
    at(44);
    CHECK(!stalledIn(g.query("ada", driver::BusQuery{0, {}, "who"})));   // 19 minutes since its text
    at(45);
    const std::string who = g.query("ada", driver::BusQuery{0, {}, "who"});
    CHECK(has(who, "cy\\tstalled\\tpips 1\\tfor 1200s\\tquiet since " + sync::utcTime(kT0 + 25 * kMin)));
    CHECK(has(who, "\\tunconsumed 2"));
    if (!has(who, "unconsumed 2")) std::fprintf(stderr, "who: %s\n", who.c_str());
    bool logged = false;
    for (const std::string& line : g.logged) logged = logged || has(line, "cy's turn " + std::to_string(turn) + " is stalled");
    CHECK(logged);
    // The admin is told, and only the admin.
    g.hub->observeFriends();
    const auto& held = g.hub->friendNotes().held();
    const auto told = [&](const std::string& to) {
        const auto it = held.find(to);
        return it != held.end() && std::any_of(it->second.events.begin(), it->second.events.end(), [](const auto& e) {
            return e.kind == sync::NoteKind::Stalled && e.about == "cy" && has(e.line, "Cy is stalled") &&
                   has(e.line, "restart with name cy");
        });
    };
    CHECK(told("ada"));
    CHECK(!told("bo"));
    // The restart: refused for an AI without admin, for oneself and for an AI not here.
    CHECK(has(g.query("bo", driver::BusQuery{0, {}, "restart cy"}), "Only an AI with fleet admin"));
    CHECK(has(g.query("ada", driver::BusQuery{0, {}, "restart ada"}), "You cannot restart yourself"));
    CHECK(has(g.query("ada", driver::BusQuery{0, {}, "restart zed"}), "No AI named zed"));
    // ada restarts cy: what it ends is said, and logged with who asked.
    const pid_t before = g.drivers->pid(g.ids["cy"]);
    const std::string restarted = g.query("ada", driver::BusQuery{0, {}, "restart cy"});
    CHECK(has(restarted, "Restarting cy as the person's stop does"));
    CHECK(has(restarted, "turn " + std::to_string(turn) + " stopped (stalled"));
    CHECK(has(restarted, "Its stop ends with the restart"));
    if (!has(restarted, "Restarting cy")) std::fprintf(stderr, "restart: %s\n", restarted.c_str());
    g.serve();
    bool asked = false, done = false;
    for (const std::string& line : g.logged) {
        asked = asked || has(line, "ada asked nexus to restart cy (nexus_bus_status restart)");
        done = done || has(line, "ada restarted cy (nexus_bus_status restart): the blank slate");
    }
    CHECK(asked && done);
    // The person's stop's path: a stop written for the open turn, and cy not left stopped.
    CHECK(has(g.toDriver("cy"), blank::stopLine(turn)));
    CHECK(!g.hub->stopped("cy"));
    // The wedged turn ends (here its driver answers the stop); its driver is ended at that idle point, and a fresh one
    // starts for what waits: the messages from bo, opened by its notice of ended work saying who restarted it.
    blank::stoppedDone(g, "cy", turn);
    for (int pass = 0; pass < 3; ++pass) g.serve();
    g.opened("cy");
    const pid_t after = g.drivers->pid(g.ids["cy"]);
    CHECK(after > 0 && after != before);
    const std::string fresh = after > 0 && g.host.procs.contains(after) ? g.host.procs[after].toDriver : std::string();
    CHECK(has(fresh, "ada restarted you (nexus_bus_status restart) at "));
    CHECK(has(fresh, "second question") || has(fresh, "third question"));
    if (!has(fresh, "ada restarted you")) std::fprintf(stderr, "fresh driver: %s\n", fresh.c_str());
    // Its new turn is watched afresh: not stalled.
    CHECK(!has(g.query("ada", driver::BusQuery{0, {}, "who"}), "cy\\tstalled"));
    fs::remove_all(root);
}

// A turn whose harness takes in nothing written into it while its driver talks on (rough edge re-ad3be78a,
// 2026-12-18: Emma's Antigravity took a session/prompt at 20:44:00Z and never ran it; she kept working and sending,
// and 64 receipts said DELIVERED for messages she never read). The receipt says WRITTEN, not read, while the driver
// holds it; who shows the AI stalled once two are held, the oldest for turn_stall_ms, though its driver talks; the
// admin is told. Once the harness takes them in, DELIVERED, and no longer stalled. No real time: the rig's clocks.
void heldTurnShownWhileItTalks() {
    const fs::path root = fs::current_path() / "stalled-held";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num, [](accounts::Registry& reg) {
        reg.ais[0].admin = true;    // ada
        reg.ais[0].limit = false;
    });
    g.hub->goalsWith([&g] { return g.wall; });
    g.hub->adminWith([&g](const sync::SessionInfo& info) { return g.drivers->admin(info); });
    policy::ServerLimits limits;
    limits.turnStallMs = 20 * kMin;
    limits.turnStallMessages = 2;
    g.drivers->setLimits(limits);
    const auto at = [&](std::uint64_t minutes) {
        g.mono = kNow + minutes * kMin;
        g.wall = kT0 + minutes * kMin;
        g.serve();
    };
    g.prompt("cy", "long work");
    const std::uint64_t turn = g.turnOf("cy");
    CHECK(turn != 0);
    g.says("cy", driver::Text{turn, "working"});
    g.prompt("bo", "ask cy");
    g.prompt("ada", "watch the team");
    g.hub->observeFriends();
    const auto idOf = [](const std::string& receipt) {
        const auto at = receipt.find("nx-");
        return at == std::string::npos ? std::string() : receipt.substr(at, receipt.find_first_not_of(
            "0123456789abcdef-nx", at) - at);
    };
    at(1);
    const std::string first = idOf(g.sendTimed("bo", "cy", "", "", "Q1", "first question"));
    at(2);
    const std::string second = idOf(g.sendTimed("bo", "cy", "", "", "Q2", "second question"));
    CHECK(!first.empty() && !second.empty() && first != second);
    // Written into the turn; its driver holds both, untaken. The receipt says so, never DELIVERED.
    const auto delivery = [&](const std::string& id) {
        return g.query("bo", driver::BusQuery{0, {}, "delivery " + id});
    };
    CHECK(has(delivery(first), "WRITTEN ") && has(delivery(first), "into cy's running turn, but cy's harness has not "
          "taken it in") && !has(delivery(first), "DELIVERED"));
    if (!has(delivery(first), "WRITTEN ")) std::fprintf(stderr, "delivery: %s\n", delivery(first).c_str());
    // Its driver talks every few minutes: never quiet.
    for (std::uint64_t m = 5; m <= 20; m += 5) {
        at(m);
        g.says("cy", driver::Text{turn, "."});
    }
    CHECK(!has(g.query("ada", driver::BusQuery{0, {}, "who"}), "cy\\tstalled"));   // the oldest held 19 minutes
    at(21);
    g.says("cy", driver::Text{turn, "."});
    const std::string who = g.query("ada", driver::BusQuery{0, {}, "who"});
    CHECK(has(who, "cy\\tstalled") && has(who, "\\tnot taken in since " + sync::utcTime(kT0 + 1 * kMin)) &&
          has(who, "\\tunconsumed 2"));
    if (!has(who, "not taken in since")) std::fprintf(stderr, "who: %s\n", who.c_str());
    bool logged = false;
    for (const std::string& line : g.logged)
        logged = logged || has(line, "cy's turn " + std::to_string(turn) + " is stalled: its harness has not taken in 2");
    CHECK(logged);
    CHECK(has(delivery(first), "held by its driver for 20 min, 2 message(s) so held"));
    g.hub->observeFriends();
    const auto& notes = g.hub->friendNotes().held();
    const auto told = [&](const std::string& to) {
        const auto it = notes.find(to);
        return it != notes.end() && std::any_of(it->second.events.begin(), it->second.events.end(), [](const auto& e) {
            return e.kind == sync::NoteKind::Stalled && e.about == "cy" &&
                   has(e.line, "Cy is stalled: its harness has taken in none of the 2 message(s)") &&
                   has(e.line, "restart with name cy");
        });
    };
    CHECK(told("ada"));
    CHECK(!told("bo"));
    // The harness takes them in (its driver's queue: named, then gone): DELIVERED, and the turn no longer stalled.
    std::uint64_t taken = 0;
    takeAllIn(g, "cy", turn, taken);
    at(22);
    CHECK(has(delivery(first), "DELIVERED ") && has(delivery(second), "DELIVERED "));
    CHECK(!has(g.query("ada", driver::BusQuery{0, {}, "who"}), "cy\\tstalled"));
    fs::remove_all(root);
}

// The person had stopped the AI: an admin's restart is the blank slate all the same, and leaves it stopped (only the
// person's prompt ends that stop).
void adminRestartKeepsThePersonsStop() {
    const fs::path root = fs::current_path() / "restart-person-stopped";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num, [](accounts::Registry& reg) {
        reg.ais[0].admin = true;
        reg.ais[0].limit = false;
    });
    g.prompt("cy", "work");
    const std::uint64_t turn = g.turnOf("cy");
    std::string why;
    CHECK(blank::stopIn(g, g.ids["cy"], "", num, &why));
    CHECK(g.hub->stopped("cy"));
    blank::stoppedDone(g, "cy", turn);
    g.prompt("ada", "restart cy");
    const std::string answer = g.query("ada", driver::BusQuery{0, {}, "restart cy"});
    CHECK(has(answer, "The person had stopped cy, so it stays stopped"));
    g.serve();
    CHECK(g.hub->stopped("cy"));
    bool kept = false;
    for (const std::string& line : g.logged) kept = kept || has(line, "left stopped, as the person had stopped it");
    CHECK(kept);
    fs::remove_all(root);
}

void plainStopMakesABlankSlate() { blankSlateBy("", "plain-stop-blank-slate"); }

// The person's words written into the open turn that the harness never took in, then the person's stop: dropped with
// the queue, never given back as the next turn's prompt (Glenn, 2026-12-10: "stop clears queued prompts"; models/
// StopGrey.tla StopClearsQueue). Nothing of the person's runs after the stop until the person types again; then only
// what they type goes.
void stopDropsGivenBackSteers() {
    const fs::path root = fs::current_path() / "stop-drops-given-back-steers";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "long work");
    const std::uint64_t turn = g.turnOf("ada");
    CHECK(turn != 0);
    // A steering driver (Rig::opened's hello): typed while the turn works, the words go into the open turn.
    g.prompt("ada", "the person's steer");
    CHECK(count(g.toDriver("ada"), "the person's steer") == 1);
    CHECK(has(g.toDriver("ada"), "\"kind\":\"steer\""));
    g.says("ada", driver::Queue{turn, {1}, {}});      // queued in the harness, never taken in
    blank::queueIn(g, g.ids["ada"], "queued for later", num);
    std::string why;
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    CHECK(has(g.toDriver("ada"), blank::stopLine(turn)));
    blank::stoppedDone(g, "ada", turn);
    // Neither the steer nor the queue opens a turn or reaches the driver again.
    for (int pass = 0; pass < 3; ++pass) g.serve();
    CHECK(g.turnOf("ada") == 0);
    CHECK(count(g.toDriver("ada"), "the person's steer") == 1);
    CHECK(!has(g.toDriver("ada"), "queued for later"));
    CHECK(g.hub->state().find(g.ids["ada"])->queue.empty());
    {
        const Supervisor* sup = g.drivers->supervisor(g.ids["ada"]);
        CHECK(sup != nullptr && sup->state().waiting.empty());
    }
    CHECK(g.hub->stopped("ada"));
    CHECK(g.shown("ada") == sync::Activity::Idle);
    // The person types again: that alone goes; the context (the session and its history) is the same session's.
    const std::size_t before = g.toDriver("ada").size();
    g.prompt("ada", "fresh words");
    CHECK(!g.hub->stopped("ada"));
    CHECK(g.turnOf("ada") != 0);
    const std::string after = g.toDriver("ada").substr(before);
    CHECK(has(after, "fresh words"));
    CHECK(!has(after, "the person's steer") && !has(after, "queued for later"));
    g.done("ada");
    fs::remove_all(root);
}

// The empty-Enter nudge after a stop (the locked contract: an empty Enter delivers what waits, and nothing if nothing
// does): the stop left nothing queued, so it takes nothing, opens no turn and sends nothing; it ends the stop, the
// person's own act, and the next prompt goes as any.
void nudgeAfterStopTakesNothing() {
    const fs::path root = fs::current_path() / "nudge-after-stop";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "long work");
    const std::uint64_t turn = g.turnOf("ada");
    blank::queueIn(g, g.ids["ada"], "queued for later", num);
    std::string why;
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    CHECK(g.hub->state().find(g.ids["ada"])->queue.empty());
    const auto nudge = [&] {
        sync::Action take;
        take.num = num++;
        take.kind = sync::ActionKind::TakeQueue;
        take.session = g.ids["ada"];
        std::string refused;
        CHECK(g.hub->apply(take, &refused, "window"));
        g.serve();
    };
    // While the stopped turn still ends: nothing to take; the empty Enter is the person's own act and ends the stop.
    nudge();
    CHECK(!g.hub->stopped("ada"));
    blank::stoppedDone(g, "ada", turn);
    // After its done, again: nothing to take, nothing sent.
    const std::size_t before = g.toDriver("ada").size();
    nudge();
    for (int pass = 0; pass < 3; ++pass) g.serve();
    CHECK(!g.hub->stopped("ada"));
    CHECK(g.turnOf("ada") == 0);
    CHECK(g.toDriver("ada").size() == before);
    CHECK(g.hub->state().find(g.ids["ada"])->queue.empty());
    CHECK(g.shown("ada") == sync::Activity::Idle);
    g.prompt("ada", "next");
    CHECK(g.turnOf("ada") != 0 && has(g.toDriver("ada").substr(before), "next"));
    CHECK(!has(g.toDriver("ada"), "queued for later"));
    g.done("ada");
    fs::remove_all(root);
}

// The race: a self-wake set by the stopped turn's last tool call, landing after the blank slate ran, is cancelled, never
// held (the coordinator's ruling, against Glenn's "It means stop everything."). It is never made: a turn being stopped
// sends nothing (the hub's own rule, "not while it is being stopped"), and after its done no turn of the AI runs until
// the person's prompt. Nothing comes back later, then or after that prompt.
void selfWakeFromTheStoppedTurnIsCancelled() {
    const fs::path root = fs::current_path() / "self-wake-stopped-turn";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "long work");
    const std::uint64_t turn = g.turnOf("ada");
    std::string why;
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    // The turn is still ending; its last tool call lands now.
    const std::string answer = g.sendTimed("ada", "ada", "", "40m", "Self", "ada's late wake");
    CHECK(!has(answer, "Scheduled") && has(answer, "not while it is being stopped"));
    blank::stoppedDone(g, "ada", turn);
    for (std::uint64_t step = 1; step <= 2; ++step) {
        g.wall = kT0 + step * 50 * kMin;
        g.serve();
        g.serve();
    }
    CHECK(g.turnOf("ada") == 0);
    CHECK(!has(g.toDriver("ada"), "ada's late wake"));
    // The person's prompt: no late wake follows it.
    g.prompt("ada", "back");
    for (int turns = 0; turns < 3; ++turns) {
        if (g.turnOf("ada") != 0) g.done("ada");
        g.serve();
        g.opened("ada");
    }
    CHECK(!has(g.toDriver("ada"), "ada's late wake"));
    fs::remove_all(root);
}

// A native goal is cleared by the stop (the coordinator's ruling of 2026-12-10, against Glenn's "It means stop
// everything. The only thing not done is clearing the context."), and no turn opens for it: nexus shows no goal at once;
// Claude's /goal clear goes right before the person's next prompt, exactly once, and what Claude says of it is no reply.
// A message from another AI after the stop does not take it along. The transcript keeps the record that a goal was set.
void stopClearsTheGoal() {
    const fs::path root = fs::current_path() / "stop-clears-goal";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "work on the port");
    const std::uint64_t turn = g.turnOf("ada");
    CHECK(g.hub->goalReported(g.ids["ada"], "set", "ship the port", ""));
    CHECK(g.hub->state().find(g.ids["ada"])->info.goal == "ship the port");
    std::string why;
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    CHECK(g.hub->state().find(g.ids["ada"])->info.goal.empty());
    blank::stoppedDone(g, "ada", turn);
    for (int pass = 0; pass < 3; ++pass) g.serve();
    // No turn opened for the clear; the pip is grey.
    CHECK(g.turnOf("ada") == 0);
    CHECK(!has(g.toDriver("ada"), "/goal clear"));
    CHECK(g.shown("ada") == sync::Activity::Idle);
    // bo writes to ada: held while ada is stopped, and it takes no clear along.
    g.prompt("bo", "tell ada");
    CHECK(has(g.sendTimed("bo", "ada", "", "", "Results", "bo's results for ada"), "nx-"));
    g.done("bo");
    CHECK(!has(g.toDriver("ada"), "/goal clear"));
    // The person's next prompt: the clear first, once, then their words; Claude's answer to it is no reply.
    const std::size_t before = g.toDriver("ada").size();
    g.prompt("ada", "something else");
    CHECK(has(g.toDriver("ada").substr(before), "\"prompt\":\"/goal clear\""));
    g.says("ada", driver::Text{g.turnOf("ada"), "Goal cleared."});
    g.says("ada", driver::TextEnd{g.turnOf("ada")});
    g.done("ada");
    g.opened("ada");
    const std::string after = g.toDriver("ada").substr(before);
    CHECK(count(after, "/goal clear") == 1);
    CHECK(has(after, "something else") && after.find("/goal clear") < after.find("something else"));
    for (const auto& e : g.hub->state().find(g.ids["ada"])->entries) CHECK(e->text != "Goal cleared.");
    if (g.turnOf("ada") != 0) g.done("ada");
    fs::remove_all(root);
}

void closingEveryTabMakesABlankSlate() {
    const fs::path root = fs::current_path() / "close-every-blank-slate";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    const sync::SessionId first = g.ids["ada"];
    const sync::SessionId second = blank::secondOf(g, "ada", num);
    blank::loadUp(g, num);
    g.done("ada");
    CHECK(g.shown("ada") != sync::Activity::Idle);  // the queued prompt's turn, the wake, the declaration
    const auto archive = [&](sync::SessionId id) {
        std::string why;
        sync::Action stop;
        stop.num = num++;
        stop.kind = sync::ActionKind::Stop;
        stop.session = id;
        stop.text = std::string(sync::kArchiveClose);     // the archive's own stop (sync::closeActions)
        CHECK(g.hub->apply(stop, &why, "window"));
        sync::Action close;
        close.num = num++;
        close.kind = sync::ActionKind::Close;
        close.session = id;
        close.text = std::string(sync::kArchiveClose);
        CHECK(g.hub->apply(close, &why, "window"));
        sync::Action ensure;
        ensure.num = num++;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(g.hub->apply(ensure, &why, "window"));
        g.serve();
    };
    // One tab closed, another still open: nothing of the AI's is cleared yet (the declaration moves to the session
    // still open, as before).
    archive(second);
    CHECK(!g.hub->ownedBy("ada").empty());
    // The last one: the blank slate. The ensure leaves one fresh session, grey, and nothing comes back into it.
    archive(first);
    CHECK(g.hub->ownedBy("ada").empty());
    sync::SessionId fresh = 0;
    for (const auto& s : g.hub->state().sessions())
        if (s->info.aiName == "ada") fresh = s->id;
    CHECK(fresh != 0 && fresh != first && fresh != second);
    g.ids["ada"] = fresh;
    CHECK(g.shown("ada") == sync::Activity::Idle);
    blank::nothingRearms(g, {fresh});
    fs::remove_all(root);
}

// The last tab closed with another AI's message waiting for the AI's next turn (Johnny's review of #1223, 2026-12-09):
// the blank slate carries it onto the session that remains, the fresh one; friends' mail is never lost on either path
// (models/BusMail.tla NoLoss). The person's queued prompt stays dropped. Stay stopped (Glenn, 2026-12-09 evening: "I
// don't want other AIs to wake up that AI on messaging", which supersedes #1223's "given there as any message is"):
// it is held there, its sender told why, and given only once the person prompts the AI, after their prompt.
void closingEveryTabCarriesFriendsMail() {
    const fs::path root = fs::current_path() / "close-every-carries-mail";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    const sync::SessionId only = g.ids["ada"];
    g.prompt("ada", "go available");
    {
        driver::LedgerQuery q;
        q.turn = g.turnOf("ada");
        q.nonce = "0000000000000000000000000000d07e";
        q.action = "duty";
        q.state = "available";
        g.says("ada", q);
        CHECK(has(g.answer("ada", q.nonce), "available"));
    }
    // Available: bo's message, sent while ada works, waits for ada's next turn.
    g.prompt("bo", "tell ada");
    CHECK(has(g.sendTimed("bo", "ada", "", "", "Results", "bo's results for ada"), "nx-"));
    g.done("bo");
    blank::queueIn(g, only, "queued for later", num);
    {
        const Supervisor* sup = g.drivers->supervisor(only);
        CHECK(sup != nullptr && sup->state().waiting.size() == 1 && sync::busPrompt(sup->state().waiting.front()) &&
              has(sup->state().waiting.front(), "bo's results for ada"));
    }
    // ada's only tab closed (Command-W: the archive's stop, the archive, an ensure).
    std::string why;
    CHECK(blank::stopIn(g, only, sync::kArchiveClose, num, &why));
    sync::Action close;
    close.num = num++;
    close.kind = sync::ActionKind::Close;
    close.session = only;
    close.text = std::string(sync::kArchiveClose);
    CHECK(g.hub->apply(close, &why, "window"));
    sync::Action ensure;
    ensure.num = num++;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(g.hub->apply(ensure, &why, "window"));
    g.serve();
    sync::SessionId fresh = 0;
    for (const auto& v : g.hub->state().sessions())
        if (v->info.aiName == "ada") fresh = v->id;
    CHECK(fresh != 0 && fresh != only);
    // bo's message is carried to the fresh session and held there: ada is stopped, and no turn opens for it.
    g.ids["ada"] = fresh;
    g.serve();
    g.opened("ada");
    CHECK(g.hub->stopped("ada"));
    CHECK(g.turnOf("ada") == 0);
    CHECK(!has(g.toDriver("ada"), "bo's results for ada"));
    CHECK(!has(g.toDriver("ada"), "queued for later"));
    CHECK(g.hub->state().find(fresh)->queue.empty());
    CHECK(g.shown("ada") == sync::Activity::Idle);
    // The person's prompt ends the stop and opens the turn; bo's message follows it, never ahead of it.
    g.prompt("ada", "back to work");
    CHECK(!g.hub->stopped("ada"));
    const std::string sent = g.toDriver("ada");
    CHECK(has(sent, "back to work"));
    if (has(sent, "bo's results for ada")) CHECK(sent.find("back to work") < sent.find("bo's results for ada"));
    g.done("ada");
    g.opened("ada");
    CHECK(has(g.toDriver("ada"), "bo's results for ada"));
    CHECK(!has(g.toDriver("ada"), "queued for later"));
    fs::remove_all(root);
}

// Stay stopped (Glenn, 2026-12-09 evening ET: "When I go /stop I want everything to end. No timers. Don't wake up
// unless I talk to you. Also, I don't want other AIs to wake up that AI on messaging. I want to be able to say -- stop
// this AI now." / "stay stopped."; re-91ee85d2, re-98c75c88). After a plain stop (Command-Escape, /stop) the AI is
// stopped until the person's own prompt: another AI's message and another AI's wake for it open no turn and are held,
// never lost; the sender is told it is held because the AI is stopped; the pip is grey; the person's prompt opens the
// next turn, ahead of what was held, which then goes (models/StopGrey.tla NoTurnWhileStopped, StoppedGreyIffNotLive,
// MailKept, HeldMailGiven). Its own wake and timer and its declaration are not held but gone: the plain stop is the
// blank slate (Glenn, 2026-12-10: "its a blank slate. tabula rasa."), which supersedes "its own wakes and timers are
// held".
void stopStaysStopped() {
    const fs::path root = fs::current_path() / "stop-stays-stopped";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "long work");
    const std::uint64_t turn = g.turnOf("ada");
    CHECK(has(g.sendTimed("ada", "ada", "", "40m", "Self", "ada's own wake"), "Scheduled"));
    CHECK(has(g.sendTimed("ada", "ada", "", "", "Tick", "ada's own timer", "tick", "1h"), "timer"));
    CHECK(has(g.askLedger("ada", "declare", "bench on vision", {}, {}, "ssh vision pkill bench"), "Declared own-"));
    std::string why;
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    CHECK(g.hub->stopped("ada"));
    blank::stoppedDone(g, "ada", turn);
    CHECK(g.turnOf("ada") == 0);
    // Grey; its own wake, its timer and its declaration are gone (the blank slate).
    CHECK(g.shown("ada") == sync::Activity::Idle);
    CHECK(g.hub->ownedBy("ada").empty());
    // bo writes to ada: held, and bo is told why. bo sets a wake for ada too.
    g.prompt("bo", "tell ada");
    const std::string receipt = g.sendTimed("bo", "ada", "", "", "Results", "bo's results for ada");
    CHECK(has(receipt, "nx-") && has(receipt, "STOPPED") && has(receipt, "once the person prompts ada"));
    CHECK(has(g.sendTimed("bo", "ada", "", "10m", "Ping", "bo's wake for ada"), "Scheduled"));
    g.done("bo");
    const std::size_t sentBefore = g.toDriver("ada").size();
    // Past every due time: past ada's wake (40 m), two of its timer's times, bo's wake (10 m). Nothing opens a turn.
    for (std::uint64_t step = 1; step <= 3; ++step) {
        g.wall = kT0 + step * 50 * kMin;
        g.serve();
        g.serve();
        CHECK(g.turnOf("ada") == 0);
        CHECK(g.shown("ada") == sync::Activity::Idle);
    }
    CHECK(g.toDriver("ada").size() == sentBefore);
    CHECK(g.hub->stopped("ada"));
    // The person's prompt ends the stop and opens the turn, the person's words first.
    g.prompt("ada", "I am back");
    CHECK(!g.hub->stopped("ada"));
    CHECK(g.turnOf("ada") != 0);
    const std::string after = g.toDriver("ada").substr(sentBefore);
    CHECK(has(after, "I am back"));
    for (const char* held : {"bo's results for ada", "bo's wake for ada"})
        if (has(after, held)) CHECK(after.find("I am back") < after.find(held));
    // What was held goes from here, none of it lost.
    for (int turns = 0; turns < 6; ++turns) {
        if (g.turnOf("ada") != 0) g.done("ada");
        g.wall += 2 * kMin;
        g.serve();
        g.opened("ada");
    }
    const std::string all = g.toDriver("ada").substr(sentBefore);
    CHECK(has(all, "bo's results for ada"));
    CHECK(has(all, "bo's wake for ada"));
    CHECK(!has(all, "ada's own wake") && !has(all, "ada's own timer"));
    fs::remove_all(root);
}

// The refinement (Glenn, 2026-12-10, re-d52e8105: "if an AI is waiting on a process or some job actively, they should
// stay blue for the duration of that wait."): after a stop, what still runs (a sub-agent or background program its
// harness reports) keeps the pip at work, and the pip goes grey when it ends. The stop drops the declaration (the blank
// slate; Glenn, 2026-12-10: "its a blank slate. tabula rasa.").
void stopKeepsLiveWorkBlue() {
    const fs::path root = fs::current_path() / "stop-live-work-blue";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    g.prompt("ada", "start a helper");
    const std::uint64_t turn = g.turnOf("ada");
    CHECK(has(g.askLedger("ada", "declare", "bench on vision", {}, {}, "ssh vision pkill bench"), "Declared own-"));
    std::string why;
    CHECK(blank::stopIn(g, g.ids["ada"], "", num, &why));
    // The harness reports a background program while the stopped turn ends: live, at work.
    g.says("ada", driver::ChildAgents{1});
    CHECK(g.hub->stopped("ada"));
    CHECK(g.shown("ada") == sync::Activity::Working);
    // The turn's done: what outlives it is stopped, and the driver is ended with its process groups (the harness's own
    // tasks and timers with it; Glenn, 2026-12-10: "If the AI has any tasks or timers set in their own harness for the
    // session being stopped, they are cleared on /stop"). Grey once it is gone; no declaration is left on the ledger.
    const pid_t before = g.drivers->pid(g.ids["ada"]);
    blank::stoppedDone(g, "ada", turn);
    CHECK(count(g.toDriver("ada"), blank::stopLine(turn)) == 2);
    g.serve();
    g.serve();
    CHECK(g.drivers->pid(g.ids["ada"]) != before);
    CHECK(g.shown("ada") == sync::Activity::Idle);
    CHECK(g.hub->ownedBy("ada").empty());
    fs::remove_all(root);
}

// Closing one session tab of several stops no AI: the archive's own stop (sync::closeActions: a stop that says
// kArchiveClose, the close, an ensure) stops that session's turn alone. Closing the last one stops it (the blank
// slate), as /stop does.
void closingOneTabOfSeveralStopsNoAI() {
    const fs::path root = fs::current_path() / "close-one-tab-no-stop";
    fs::remove_all(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, root, num);
    const sync::SessionId first = g.ids["ada"];
    const sync::SessionId second = blank::secondOf(g, "ada", num);
    const auto archive = [&](sync::SessionId id) {
        std::string why;
        CHECK(blank::stopIn(g, id, sync::kArchiveClose, num, &why));
        sync::Action close;
        close.num = num++;
        close.kind = sync::ActionKind::Close;
        close.session = id;
        close.text = std::string(sync::kArchiveClose);
        CHECK(g.hub->apply(close, &why, "window"));
        sync::Action ensure;
        ensure.num = num++;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(g.hub->apply(ensure, &why, "window"));
        g.serve();
    };
    archive(second);
    CHECK(!g.hub->stopped("ada"));
    // A stop the person made before stays: Command-Escape, then one tab of several closed.
    std::string why;
    CHECK(blank::stopIn(g, first, "", num, &why));
    CHECK(g.hub->stopped("ada"));
    const sync::SessionId third = blank::secondOf(g, "ada", num);
    archive(third);
    CHECK(g.hub->stopped("ada"));
    g.ids["ada"] = first;
    g.prompt("ada", "hello");
    CHECK(!g.hub->stopped("ada"));
    g.done("ada");
    archive(first);
    CHECK(g.hub->stopped("ada"));
    fs::remove_all(root);
}

void outOfCreditsReturnsFromBlueDespiteWaitingWakesAndLedger() {
    const fs::path root = fs::current_path() / "waiting-credits-return";
    fs::remove_all(root);
    fs::create_directories(root);
    store::MemFs shared;
    std::uint64_t num = 1;
    std::uint64_t wall = kT0;
    const std::uint64_t resetSec = (kT0 + 6 * 60 * kMin) / 1000;

    struct Box {
        Host& host;
        DurableStore store;
        std::unique_ptr<Drivers> drivers;
        std::unique_ptr<sync::Hub> hub;
        sync::SessionId alpha = 0;
        sync::SessionId beta = 0;

        Box(Host& hostRef, store::MemFs& fs, const fs::path& dir, std::uint64_t& counter, std::uint64_t& wallRef,
            const std::vector<SwapSession>* swap = nullptr)
            : host(hostRef) {
            fs::create_directories(dir / "home");
            fs::create_directories(dir / "work-alpha");
            fs::create_directories(dir / "work-beta");
            std::string why;
            CHECK(store.open(fs, "/store", &why));
            Drivers::Options o;
            o.table = "/drivers";
            o.home = (dir / "home").string();
            o.timing = Timing{kFar, kFar, kFar, 1000};
            o.clock = [] { return kNow; };
            o.wall = [&wallRef] { return wallRef; };
            o.machine = "box";
            o.host = &host;
            o.notesDir = (dir / "notes").string();
            o.creditsBook = (dir / "credits").string();
            o.quiet = true;
            const std::string table = "driver claude /fake/driver\nai alpha claude " + (dir / "work-alpha").string() +
                                      "\nai beta claude " + (dir / "work-beta").string() + "\n";
            o.readTable = [table](std::string* text, std::string*) {
                *text = table;
                return true;
            };
            drivers = std::make_unique<Drivers>(store, std::move(o));
            hub = std::make_unique<sync::Hub>(store, sync::Limits{}, drivers.get());
            hub->goalsWith([&wallRef] { return wallRef; });
            hub->probeSignInWith([](const accounts::Account&) { return true; });
            drivers->attach(*hub);
            accounts::Registry reg;
            accounts::Account a1{"acct-1", "claude", accounts::Billing::Subscription};
            a1.label = "user@example.test";
            accounts::Account a2{"acct-2", "claude", accounts::Billing::Subscription};
            a2.label = "peer@example.test";
            reg.accounts = {a1, a2};
            reg.ais = {
                accounts::AI{"alpha", {"acct-1"}, "acct-1"},
                accounts::AI{"beta", {"acct-2"}, "acct-2"},
            };
            hub->useAccounts(reg, nullptr);
            hub->reportSignedIn("acct-1", true);
            hub->reportSignedIn("acct-2", true);
            if (swap != nullptr) {
                CHECK(drivers->adopt(*swap, &why, "prev-build"));
            } else {
                CHECK(drivers->start(kNow));
            }
            for (const char* ai : {"alpha", "beta"}) {
                if (hub->noteSession(ai) == 0) {
                    sync::Action ensure;
                    ensure.num = counter++;
                    ensure.kind = sync::ActionKind::Ensure;
                    ensure.aiName = ai;
                    CHECK(hub->apply(ensure, &why, "window"));
                    serve();
                }
            }
            alpha = hub->noteSession("alpha");
            beta = hub->noteSession("beta");
            CHECK(alpha != 0 && beta != 0);
            if (const auto* s = store.find(alpha); s != nullptr && (s->info.account != "acct-1" || s->info.autoAccount)) {
                sync::Action pin;
                pin.num = counter++;
                pin.kind = sync::ActionKind::SetAccount;
                pin.session = alpha;
                pin.text = "acct-1";
                CHECK(hub->apply(pin, &why, "window"));
                serve();
            }
        }
        void serve() {
            bool changed = false;
            CHECK(drivers->serve(kNow, &changed));
        }
        Host::Proc* proc(sync::SessionId id) {
            const pid_t pid = drivers->pid(id);
            return pid > 0 && host.procs.contains(pid) ? &host.procs[pid] : nullptr;
        }
        void says(sync::SessionId id, const driver::DriverMessage& m) {
            if (Host::Proc* p = proc(id)) p->fromDriver += driver::encode(m).line;
            serve();
        }
        std::uint64_t turnOf(sync::SessionId id) {
            const Supervisor* sup = drivers->supervisor(id);
            return sup == nullptr ? 0 : sup->state().openTurn;
        }
        void sendPrompt(sync::SessionId id, std::uint64_t& counter, const std::string& text) {
            std::string why;
            sync::Action a;
            a.num = counter++;
            a.kind = sync::ActionKind::Send;
            a.session = id;
            a.text = text;
            CHECK(hub->apply(a, &why, "window"));
            serve();
            const Supervisor* sup = drivers->supervisor(id);
            if (sup != nullptr && sup->phase() == Phase::Starting) {
                says(id, driver::Hello{1, "claude", {"limit", "native-bus", "steer", "settled"}});
                says(id, driver::Credential{driver::Billing::Subscription, "max"});
            }
        }
        const sync::SessionView* viewOf(sync::SessionId id) const { return hub->state().find(id); }
    };

    const auto checkTryingBlue = [](const sync::SessionView* v) {
        CHECK(v != nullptr);
        if (!v) return;
        const CursorState cursor = sync::withCredits(sync::cursorFrom(sync::LinkPhase::Connected, 0, &v->activity), v->credits);
        CHECK((v->activity == sync::Activity::Busy || v->activity == sync::Activity::Working));
        CHECK(!v->credits.out);
        CHECK(cursorLook(cursor) == CursorLook::Pulse);
        CHECK(!sync::showsOutOfCredits(cursor, v->credits));
    };
    const auto checkOutOfCreditsBubble = [&](const sync::SessionView* v) {
        CHECK(v != nullptr);
        if (!v) return;
        const CursorState cursor = sync::withCredits(sync::cursorFrom(sync::LinkPhase::Connected, 0, &v->activity), v->credits);
        CHECK(v->activity == sync::Activity::Idle);
        CHECK((v->credits == sync::Credits{true, resetSec, "user@example.test"}));
        // The grey pip under the bubble (Glenn, 2026-12-10, re-5627d95c: "I always want to see the grey pip, even if
        // out of credits."), never the working strip.
        CHECK(cursor == CursorState::Idle && cursorLook(cursor) == CursorLook::Grey);
        CHECK(sync::showsOutOfCredits(cursor, v->credits));
    };

    Host swapHost;
    std::vector<SwapSession> swapRecord;
    std::string ownId;
    {
        Box b(swapHost, shared, root, num, wall);
        // 1. Schedule a one-shot self-wake and declare nexus_own: while credits are available, idle session pulses blue.
        b.sendPrompt(b.alpha, num, "prepare work");
        const std::uint64_t t1 = b.turnOf(b.alpha);
        CHECK(t1 != 0);
        driver::BusSend timed{};
        timed.turn = t1;
        timed.nonce = "00000000000000000000000000000101";
        timed.to = "alpha";
        timed.subject = "Check back";
        timed.body = "self-wake body";
        timed.in = "30m";
        b.says(b.alpha, timed);
        driver::LedgerQuery decl{};
        decl.turn = t1;
        decl.nonce = "00000000000000000000000000000102";
        decl.action = "declare";
        decl.what = "background bench";
        decl.until = "+2h";
        decl.howToStop = "stop bench";
        b.says(b.alpha, decl);
        b.says(b.alpha, driver::Settled{t1, false});
        b.says(b.alpha, driver::Done{t1, driver::Outcome::Ok, std::nullopt, std::nullopt});
        CHECK(b.viewOf(b.alpha)->activity == sync::Activity::Working);
        ownId = "own-1";

        // 2. User sends a prompt that hits usage-limit: blue while trying, then immediately back to Out of credits.
        b.sendPrompt(b.alpha, num, "Hi!");
        const std::uint64_t t2 = b.turnOf(b.alpha);
        CHECK(t2 != 0);
        checkTryingBlue(b.viewOf(b.alpha));
        b.says(b.alpha, driver::Error{
            "Claude reported a rate limit (rate_limit: You've hit your weekly limit \xc2\xb7 resets 7pm (America/New_York))",
            "check the reported limit and reset time", t2, driver::ErrorCode::UsageLimit, resetSec});
        b.says(b.alpha, driver::Settled{t2, false});
        b.says(b.alpha, driver::Done{t2, driver::Outcome::Error, std::nullopt, std::nullopt});
        checkOutOfCreditsBubble(b.viewOf(b.alpha));

        // 3. User tries talking again ("Hello") while out of credits: pulses blue while trying, then immediately returns
        // to the Out of credits red bubble with CursorState::None once the usage-limit failure arrives.
        b.sendPrompt(b.alpha, num, "Hello");
        const std::uint64_t t3 = b.turnOf(b.alpha);
        CHECK(t3 != 0);
        checkTryingBlue(b.viewOf(b.alpha));
        b.says(b.alpha, driver::Error{
            "Claude reported a rate limit (rate_limit: You've hit your weekly limit \xc2\xb7 resets 7pm (America/New_York))",
            "check the reported limit and reset time", t3, driver::ErrorCode::UsageLimit, resetSec});
        b.says(b.alpha, driver::Settled{t3, false});
        b.says(b.alpha, driver::Done{t3, driver::Outcome::Error, std::nullopt, std::nullopt});
        checkOutOfCreditsBubble(b.viewOf(b.alpha));

        // Peer `who` sees alpha idle & out of credits, not actively working.
        b.sendPrompt(b.beta, num, "check status");
        const std::uint64_t tb = b.turnOf(b.beta);
        b.says(b.beta, driver::BusQuery{tb, "00000000000000000000000000000103", "who"});
        Host::Proc* bp = b.proc(b.beta);
        CHECK(bp != nullptr && has(bp->toDriver, "out of credits"));
        CHECK(bp != nullptr && !has(bp->toDriver, "alpha\\tworking"));
        b.says(b.beta, driver::Settled{tb, false});
        b.says(b.beta, driver::Done{tb, driver::Outcome::Ok, std::nullopt, std::nullopt});

        swapRecord = b.drivers->swapSessions();
    }
    {
        // 4a. Hot-swap adoption when an idle slot's snapshot carried no Out of credits (for example when another
        // session or an out-of-turn usage check recorded it) still restores Out of credits from the credits book.
        std::vector<SwapSession> unseededSwap = swapRecord;
        for (SwapSession& s : unseededSwap) {
            if (s.process) {
                s.process.reset();
                s.sup.phase = Phase::None;
            }
            s.sup.creditsShown = {};
            s.sup.creditsReported = 0;
            s.sup.creditsAccount.clear();
            s.sup.held = false;
            s.sup.creditsHold = false;
        }
        Host unseededHost;
        Box unseeded(unseededHost, shared, root, num, wall, &unseededSwap);
        checkOutOfCreditsBubble(unseeded.viewOf(unseeded.alpha));
    }
    {
        // 4b. Hot-swap adoption when the session had no slot in the swap record at all (for example an idle session
        // started on an older build before credits-book slot seeding) still restores Out of credits from the book.
        std::vector<SwapSession> emptySwap;
        Host unslottedHost;
        Box unslotted(unslottedHost, shared, root, num, wall, &emptySwap);
        checkOutOfCreditsBubble(unslotted.viewOf(unslotted.alpha));
    }
    {
        // 4c. Hot-swap adoption preserves Out of credits despite the persisted self-wake and nexus_own entry.
        Box swapped(swapHost, shared, root, num, wall, &swapRecord);
        checkOutOfCreditsBubble(swapped.viewOf(swapped.alpha));

        // `/clear` clears the conversation while keeping Out of credits, and a cold restart after `/clear` still
        // restores Out of credits from the credits book despite state.working == false and waiting notes/ledger.
        std::string why;
        sync::Action clear;
        clear.num = num++;
        clear.kind = sync::ActionKind::Send;
        clear.session = swapped.alpha;
        clear.text = "/clear";
        CHECK(swapped.hub->apply(clear, &why, "window"));
        swapped.serve();
        checkOutOfCreditsBubble(swapped.viewOf(swapped.alpha));
    }
    {
        // 4d. Hot-swap adoption after `/clear` (state.working == false) with no slot in the swap record also restores
        // Out of credits from the credits book.
        std::vector<SwapSession> emptyAfterClear;
        Host clearSwapHost;
        Box clearSwapped(clearSwapHost, shared, root, num, wall, &emptyAfterClear);
        checkOutOfCreditsBubble(clearSwapped.viewOf(clearSwapped.alpha));
    }
    {
        // 5. Cold restart after `/clear`: credits book restores Out of credits rather than pulsing blue from waiting.
        Host coldHost;
        Box restarted(coldHost, shared, root, num, wall);
        checkOutOfCreditsBubble(restarted.viewOf(restarted.alpha));

        // 6. Once a turn answers without error, Out of credits clears and the unreleased ledger/self-wake resumes Working.
        restarted.sendPrompt(restarted.alpha, num, "credits back?");
        const std::uint64_t t4 = restarted.turnOf(restarted.alpha);
        CHECK(t4 != 0);
        checkTryingBlue(restarted.viewOf(restarted.alpha));
        restarted.says(restarted.alpha, driver::Text{t4, "All clear."});
        restarted.says(restarted.alpha, driver::TextEnd{t4});
        restarted.says(restarted.alpha, driver::Settled{t4, false});
        restarted.says(restarted.alpha, driver::Done{t4, driver::Outcome::Ok, std::nullopt, std::nullopt});
        const sync::SessionView* v = restarted.viewOf(restarted.alpha);
        CHECK(v != nullptr && !v->credits.out && v->activity == sync::Activity::Working);

        restarted.sendPrompt(restarted.alpha, num, "release own");
        const std::uint64_t t5 = restarted.turnOf(restarted.alpha);
        driver::LedgerQuery rel{};
        rel.turn = t5;
        rel.nonce = "00000000000000000000000000000104";
        rel.action = "release";
        rel.id = ownId;
        restarted.says(restarted.alpha, rel);
        driver::BusQuery cancel{};
        cancel.turn = t5;
        cancel.nonce = "00000000000000000000000000000105";
        cancel.action = "cancel";
        cancel.id = "nw-";
        restarted.says(restarted.alpha, cancel);
        restarted.says(restarted.alpha, driver::Settled{t5, false});
        restarted.says(restarted.alpha, driver::Done{t5, driver::Outcome::Ok, std::nullopt, std::nullopt});
    }
    fs::remove_all(root);
}

// The RPC bridge in throttle_roundtrip.py forwards this supervisor's actual send to a driver with a
// scripted vendor. Feed its reply lines through the normal driver pipe. A recovery due (even a deferred
// one), an additional send or the "session broken" log would contradict the provider's rate limit.
int throttleRoundTrip() {
    store::MemFs shared;
    std::uint64_t num = 1;
    Rig g(shared, fs::current_path(), num);
    g.prompt("ada", "Example?");
    if (count(g.toDriver("ada"), "\"kind\":\"send\"") != 1) return 1;
    std::istringstream writes(g.toDriver("ada"));
    std::string line;
    while (std::getline(writes, line)) {
        if (has(line, "\"kind\":\"send\"")) std::cout << line << std::endl;
    }
    auto* proc = g.proc("ada");
    if (!proc || g.turnOf("ada") == 0) return 1;
    while (std::getline(std::cin, line)) proc->fromDriver += line + "\n";
    g.serve();
    const auto* sup = g.drivers->supervisor(g.ids["ada"]);
    CHECK(sup && !sup->owed() && !sup->recoveryDue() && sup->turnErrored());
    CHECK(g.turnOf("ada") == 0);
    bool changed = false;
    CHECK(g.drivers->serve(kNow + 600'000, &changed));
    CHECK(count(g.toDriver("ada"), "\"kind\":\"send\"") == 1);
    CHECK(g.proc("ada") == proc);
    int reported = 0;
    for (const auto& record : g.logged) {
        CHECK(!has(record, "failure (session broken)"));
        if (has(record, "rate limit") && has(record, "no automatic retry")) ++reported;
    }
    CHECK(reported == 1);
    return failures == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "throttle") == 0) return throttleRoundTrip();
    times();
    wakes();
    wakeKeys();
    timers();
    overdueParts();
    storedTimers();
    board();
    boardListing();
    stored();
    refusals();
    storeFiles();
    storeNeverMakesItsParent();
    storeRaces();
    storeOutsideUnopened();
    wakeForOneself();
    wakeSurvivesRestartAndGoesToAFriend();
    idsNeverReused();
    wakeKeptThroughATransientRefusal();
    wakeToAGoneAIDroppedAndItsAuthorTold();
    cutTurnGivenAgainAtEveryBoundary();
    cutTurnKeptThroughAnUnresolvedDriver();
    cutTurnReturnedAtEveryBoundary();
    cutTurnReturnedWithAFullStore();
    cutTurnReturnedWithTheSenderGone();
    cutTurnReturnedReadFromAnotherConversation();
    cutTurnReplaysOnlyTheOuterMessage();
    wakeBackToItsSession();
    wakeFromOthersFiltered();
    keyThroughTheServer();
    timerThroughTheServer();
    overdueWakesComeTogether();
    theBoard();
    boardAttachScope();
    boardAttachOwnTempOnly();
    boardCopiesOffTheLoop();
    adminStartsAFriend();
    adminStartZeroQuota();
    stalledTurnShownAndRestarted();
    heldTurnShownWhileItTalks();
    adminRestartKeepsThePersonsStop();
    waitingCursorSurvivesOwnDeclareReleaseRestartAndClose();
    clearedConversationIsNotHeldBlueByOldDeclarations();
    plainStopMakesABlankSlate();
    stopDropsGivenBackSteers();
    nudgeAfterStopTakesNothing();
    selfWakeFromTheStoppedTurnIsCancelled();
    stopClearsTheGoal();
    stopAllMakesABlankSlate();
    closingEveryTabMakesABlankSlate();
    closingEveryTabCarriesFriendsMail();
    stopStaysStopped();
    stopKeepsLiveWorkBlue();
    closingOneTabOfSeveralStopsNoAI();
    outOfCreditsReturnsFromBlueDespiteWaitingWakesAndLedger();
    waitingOnAReplyIsBlue();
    if (failures != 0) {
        for (const std::string& l : lastLog) std::fprintf(stderr, "log: %s\n", l.c_str());
        std::fprintf(stderr, "notes_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("notes_test: wakes arrive once, at a turn boundary, after restarts; the board's take has one winner\n");
    return 0;
}
