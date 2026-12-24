// The one check helper of every v1-parity card. Read by tests/behaviour/v1-parity/inverse_step.py.
//
//   v1p::card("v1_parity_<name>");            first, in main: the ctest name the PARITY line carries
//   v1p::expected_fail({{"case", "why"}});    optional: the cases this card fails today (kExpectedFail)
//   SETUP(cond, msg)                           the rig: an engine that opens, add_ai, a driver that starts, a fixture
//                                              that reads. Never counted. On false it prints one V1-SETUP-FAILED line
//                                              and the process ends at once with exit 2, without a PARITY line.
//   v1p::Case c("case-name");                  the checks until c leaves scope belong to that case (else to "card")
//   CHECK_V1(cond, msg)                        a v1 behaviour: counted; on false prints FAIL [case] msg; returns cond
//   return v1p::finish();                      last, in main, after every rig is torn down: the case lines, the list
//                                              checks, then the PARITY line; exit 0 all held, 1 a check failed or the
//                                              list is wrong
//
// Exit 2 is a broken rig and nothing else; exit 1 is a counted behaviour failure and nothing else; any other exit (a
// sanitizer's, a signal, a timeout) is neither, and the inverse step says so by name. A card that declares
// expected_fail must list exactly the cases that fail: a failing case not listed (V1-UNLISTED), an entry that names no
// case (V1-LIST-UNMATCHED) and a listed case that now passes (V1-LIST-PASSES) are each red.
#pragma once

#include "parity_line.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::v1_parity::check {

struct CaseCount {
    long long checks = 0;
    long long failed = 0;
};

struct CardState {
    std::string suite;
    std::string current = "card";
    std::vector<std::string> order;
    std::map<std::string, CaseCount> cases;
    std::map<std::string, std::string> expected;
    bool has_list = false;
    long long checks = 0;
    long long failed = 0;
    bool finished = false;
};

inline CardState& state() {
    static CardState s;
    return s;
}

[[noreturn]] inline void setup_failed(const std::string& what, const char* expr, const char* file, int line) {
    const CardState& s = state();
    std::fflush(stdout);
    std::fprintf(stderr, "V1-SETUP-FAILED %s %s:%d: %s (%s)\n", s.suite.empty() ? "-" : s.suite.c_str(), file, line,
                 what.c_str(), expr);
    std::fflush(nullptr);
    // _Exit: no destructor or exit handler runs, so a half-built rig cannot turn exit 2 into another code.
    std::_Exit(2);
}

inline bool bad_name(const std::string& name) {
    if (name.empty()) return true;
    for (const char c : name)
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return true;
    return false;
}

inline void card(const char* suite) {
    CardState& s = state();
    if (!s.suite.empty() || bad_name(suite ? suite : "")) setup_failed("card named twice or badly", "card", __FILE__, __LINE__);
    s.suite = suite;
}

inline void expected_fail(std::initializer_list<std::pair<const char*, const char*>> rows) {
    CardState& s = state();
    s.has_list = true;
    for (const auto& [name, why] : rows) {
        if (bad_name(name) || !why || !*why || s.expected.count(name))
            setup_failed(std::string("expected_fail entry ") + (name ? name : "") + " is empty, repeated or has no reason",
                         "expected_fail", __FILE__, __LINE__);
        s.expected[name] = why;
    }
}

inline void expected_fail(const std::map<std::string, std::string>& rows) {
    CardState& s = state();
    s.has_list = true;
    for (const auto& [name, why] : rows) {
        if (bad_name(name) || why.empty())
            setup_failed("expected_fail entry " + name + " is empty or has no reason", "expected_fail", __FILE__,
                         __LINE__);
        s.expected[name] = why;
    }
}

inline void note_case(const std::string& name) {
    CardState& s = state();
    if (s.cases.find(name) == s.cases.end()) {
        s.cases[name];
        s.order.push_back(name);
    }
}

// The checks made while it lives belong to the named case; it gives the previous case back when it ends.
class Case {
public:
    explicit Case(std::string name) : previous_(state().current) {
        if (bad_name(name)) setup_failed("case name '" + name + "' is empty or has a space", "Case", __FILE__, __LINE__);
        state().current = std::move(name);
        note_case(state().current);
    }
    ~Case() { state().current = previous_; }
    Case(const Case&) = delete;
    Case& operator=(const Case&) = delete;

private:
    std::string previous_;
};

inline bool check_v1(bool ok, const std::string& what, const char* file, int line) {
    CardState& s = state();
    if (s.finished) setup_failed("CHECK_V1 after finish(): " + what, "CHECK_V1", file, line);
    note_case(s.current);
    CaseCount& c = s.cases[s.current];
    ++s.checks;
    ++c.checks;
    if (!ok) {
        ++s.failed;
        ++c.failed;
        std::fprintf(stderr, "FAIL [%s] %s\n", s.current.c_str(), what.c_str());
    }
    return ok;
}

inline int finish() {
    CardState& s = state();
    if (s.suite.empty()) setup_failed("finish() before card()", "finish", __FILE__, __LINE__);
    if (s.finished) setup_failed("finish() twice", "finish", __FILE__, __LINE__);
    if (s.checks == 0) setup_failed("no CHECK_V1 ran", "finish", __FILE__, __LINE__);
    s.finished = true;
    std::fflush(stderr);
    int problems = 0;
    for (const auto& name : s.order) {
        const CaseCount& c = s.cases[name];
        if (c.checks == 0) continue;
        const bool listed = s.expected.count(name) == 1;
        if (c.failed == 0) {
            std::printf("CASE %s %s pass checks=%lld\n", s.suite.c_str(), name.c_str(), c.checks);
            if (listed) {
                std::printf("V1-LIST-PASSES %s %s\n", s.suite.c_str(), name.c_str());
                ++problems;
            }
        } else {
            std::printf("CASE %s %s fail failed=%lld checks=%lld%s\n", s.suite.c_str(), name.c_str(), c.failed,
                        c.checks, listed ? " listed" : "");
            if (s.has_list && !listed) {
                std::printf("V1-UNLISTED %s %s\n", s.suite.c_str(), name.c_str());
                ++problems;
            }
        }
    }
    for (const auto& [name, why] : s.expected) {
        const auto it = s.cases.find(name);
        if (it == s.cases.end() || it->second.checks == 0) {
            std::printf("V1-LIST-UNMATCHED %s %s\n", s.suite.c_str(), name.c_str());
            ++problems;
        }
    }
    std::printf("V1-CARD %s checks=%lld failed=%lld cases=%zu listed=%zu list=%s\n", s.suite.c_str(), s.checks,
                s.failed, s.order.size(), s.expected.size(), s.has_list ? "yes" : "no");
    std::fflush(stdout);
    parity_line(s.suite.c_str(), s.checks - s.failed, s.failed);
    return s.failed == 0 && problems == 0 ? 0 : 1;
}

}  // namespace nexus::v1_parity::check

namespace v1p = nexus::v1_parity::check;

#define SETUP(cond, msg)                                                                     \
    do {                                                                                     \
        if (!(cond)) ::nexus::v1_parity::check::setup_failed((msg), #cond, __FILE__, __LINE__); \
    } while (0)

#define CHECK_V1(cond, msg) ::nexus::v1_parity::check::check_v1(static_cast<bool>(cond), (msg), __FILE__, __LINE__)
