// Unit tests of how a usage lookup ended and its server log line (src/server/usage_lookup.h). Glenn, 2026-12-05: one
// account's /usage said "Unavailable" while another's worked, and the server log had no line about the lookup. Every
// end is named here, from fake command results: no process, no time, no socket, no network, no account directory.

#include <cstdio>
#include <string>
#include <tuple>

#include "server/usage_lookup.h"

namespace {

using namespace nexus;
using sync::LookupEnd;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

CommandResult exited(int code, std::string out = {}, std::string err = {}) {
    CommandResult r;
    r.end = CommandResult::End::Exited;
    r.code = code;
    r.out = std::move(out);
    r.err = std::move(err);
    return r;
}

CommandResult ended(CommandResult::End end, int code = 0, std::string err = {}) {
    CommandResult r;
    r.end = end;
    r.code = code;
    r.err = std::move(err);
    return r;
}

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// A reading: the windows read, and the line says them.
void a_reading_is_read() {
    const auto r = exited(0, "40 -1 12 0 0\n");
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::Read && o.reading == (sync::UsageReading{40, -1, 12, false, 0}));
    const auto line = usageLookupLogLine("claude-main", o, &r);
    CHECK(line == "account claude-main: usage lookup read: weekly 40% used, Fable -, short window 12%");
}

// The helper answered and read no window at all: said so, never a bare nothing.
void a_reading_with_no_window_is_said() {
    const auto r = exited(0, "-1 -1 -1 0 0\n");
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::ReadNothing && o.reading.has_value());
    CHECK(usageLookupLogLine("a", o, &r) == "account a: usage lookup answered with no usage window");
    const auto r2 = exited(0, "-1 -1 -1 1 0\nbucket 300 25 gemini-4-carbon\n");
    const auto o2 = usageLookupOutcome(r2);
    CHECK(o2.end.how == LookupEnd::Read && o2.reading && o2.reading->buckets.size() == 1);
    CHECK(usageLookupLogLine("agy", o2, &r2) == "account agy: usage lookup read: 1 model quota bucket(s), extra usage on");
}

// Cut at the limit: timed out, with the limit named, never "unavailable" or a failure.
void a_timeout_is_timed_out() {
    const auto r = ended(CommandResult::End::TimedOut);
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::TimedOut && !o.reading);
    CHECK(usageLookupLogLine("a", o, &r) == "account a: usage lookup timed out at 15 s");
    CHECK(sync::kUsageLookupSeconds == 15);
}

// A non-zero exit: failed, with the code.
void an_exit_is_failed_with_its_code() {
    const auto r = exited(12);
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::Failed && o.end.code == 12 && !o.reading);
    CHECK(usageLookupLogLine("a", o, &r) == "account a: usage lookup failed: exited with code 12");
    // A stderr line is kept as a clue, its first line only, with what could be private redacted.
    const auto noisy = exited(13, {}, "Error: token sk-ant-oat01-AAAAAAAAAAAAAAAAAAAA for person@example.com refused\n"
                                      "second line\n");
    const auto line = usageLookupLogLine("a", usageLookupOutcome(noisy), &noisy);
    CHECK(line == "account a: usage lookup failed: exited with code 13; stderr: Error: token [redacted] for [email] "
                  "refused");
    CHECK(!has(line, "sk-ant") && !has(line, "example.com") && !has(line, "second line"));
}

// Never ran, or was killed: could not run, with why.
void a_run_that_never_ran_is_said() {
    for (const auto& [end, code, why, said] :
         {std::tuple{CommandResult::End::NotFound, 0, "not_found", "could not run: program not found"},
          std::tuple{CommandResult::End::NotStarted, 0, "not_started", "could not run: did not start"},
          std::tuple{CommandResult::End::Signaled, 9, "signal", "could not run: killed by signal 9"}}) {
        const auto r = ended(end, code);
        const auto o = usageLookupOutcome(r);
        CHECK(o.end == (sync::UsageLookupEnd{LookupEnd::CouldNotRun, code, why}) && !o.reading);
        CHECK(usageLookupLogLine("a", o, &r) == std::string("account a: usage lookup ") + said);
    }
}

// Output that is not the helpers' one line: unreadable, with its size and never its text.
void unreadable_output_is_said_without_its_text() {
    const auto r = exited(0, "{\"access_token\": \"secret\"}\n");
    const auto o = usageLookupOutcome(r);
    CHECK(o.end.how == LookupEnd::Unreadable && !o.reading);
    const auto line = usageLookupLogLine("a", o, &r);
    CHECK(line == "account a: usage lookup output unreadable (" + std::to_string(r.out.size()) + " bytes)");
    CHECK(!has(line, "secret"));
}

// No lookup at all: the reason word, nothing of the run.
void no_lookup_says_why() {
    const UsageLookupOutcome o{std::nullopt, {LookupEnd::NoLookup, 0, "no_helper"}};
    CHECK(usageLookupLogLine("a", o, nullptr) == "account a: usage lookup not run: no_helper");
}

// The redaction alone: addresses, long tokens, control bytes, length.
void redaction() {
    CHECK(redactedFirstLine("") == "");
    CHECK(redactedFirstLine("  \n  ") == "");
    CHECK(redactedFirstLine("Traceback (most recent call last):\n  File x") == "Traceback (most recent call last):");
    CHECK(redactedFirstLine("Bearer eyJhbGciOiJIUzI1NiJ9.payload") == "Bearer [redacted]");
    CHECK(redactedFirstLine("to=<a.b@c.d>") == "[email]");
    CHECK(redactedFirstLine("dir=/Users/x/.nexus/server/accounts/main") == "[redacted]");
    CHECK(redactedFirstLine("bell\a here") == "bell here");
    CHECK(redactedFirstLine("a " + std::string(200, 'y') + " z") == "a [redacted] z");
    std::string many;
    for (int i = 0; i < 100; ++i) many += "word ";
    const auto cut = redactedFirstLine(many);
    CHECK(cut.size() == 163 && cut.ends_with("..."));
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"a_reading_is_read", a_reading_is_read},
    {"a_reading_with_no_window_is_said", a_reading_with_no_window_is_said},
    {"a_timeout_is_timed_out", a_timeout_is_timed_out},
    {"an_exit_is_failed_with_its_code", an_exit_is_failed_with_its_code},
    {"a_run_that_never_ran_is_said", a_run_that_never_ran_is_said},
    {"unreadable_output_is_said_without_its_text", unreadable_output_is_said_without_its_text},
    {"no_lookup_says_why", no_lookup_says_why},
    {"redaction", redaction},
};

} // namespace

int main() {
    for (const Case& c : kCases) {
        const int before = failures;
        c.fn();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
    }
    return failures == 0 ? 0 : 1;
}
