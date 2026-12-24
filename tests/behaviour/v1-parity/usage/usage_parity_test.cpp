// v1 parity, /usage: the v2 acceptance test for tests/fixtures/v1-parity/usage/cases.json (v1 main 01058c7a).
//
// The person's /usage in a v2 session goes in where v2 takes a person's slash command
// (DriverSessionManager::submit_user_command), after the account's readings reached the session the way a v2 driver
// reports them (the driver protocol's `quota` and `meter` lines, fed through the session's own line pipeline). Each
// case's answer is compared with v1's exactly: the one notice added to the transcript, or none at all when no
// percentage is known; never a paid-usage line, a meter, context, tokens or cost (AGENTS.md "The usage card", LOCKED
// by the owner 2026-12-08). Purchase commands are answered with v1's one refusal and never handed to the AI.
//
// No process, no time, no socket, no network: an in-memory store, a mock process host (nothing is spawned), invented
// names and numbers. Expected to fail on v2 at e7a726da4, whose /usage answers "**Usage**\nWeekly 58% left ...",
// "Using API Rate", "Meter: ..." and "No usage reported yet." (app/drivers/meter.cpp format_usage_report).

#include "sessions.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_USAGE_CASES
#error "NEXUS_V1_PARITY_USAGE_CASES must name tests/fixtures/v1-parity/usage/cases.json"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

const char* const kLocked =
    "LOCKED: AGENTS.md \"The usage card\" (owner, 2026-12-08: \"This usage dialog is *NOT SUBJECT TO CHANGE*\"): "
    "\"Usage x% used\" on every harness, Claude's \"Weekly x% used\" and \"Fable y% used\" only when supplied, "
    "nothing when no percentage is known, and never a paid-usage notice";

struct Reading {
    unsigned minutes = 0;
    std::string model;
    unsigned used_percent = 0;
};

struct SessionUse {
    bool present = false;
    std::uint64_t context_used = 0, context_window = 0, input = 0, output = 0, cache_read = 0;
    double cost_usd = 0.0;
};

struct UsageCase {
    std::string name, harness, account, command;
    bool fallback = false;
    std::vector<Reading> readings;
    SessionUse session;
    bool has_notice = false;
    std::string notice;
};

struct Fixture {
    std::vector<std::string> forbidden;
    std::vector<UsageCase> usage;
    std::string purchase_notice;
    std::vector<std::string> purchase_commands;
};

std::string json_quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out + "\"";
}

bool harness_of(const std::string& name, Harness& out) {
    if (name == "claude") out = Harness::Claude;
    else if (name == "codex") out = Harness::Codex;
    else if (name == "antigravity") out = Harness::Antigravity;
    else if (name == "grok") out = Harness::Grok;
    else if (name == "muse") out = Harness::Muse;
    else return false;
    return true;
}

bool load(Fixture& fx) {
    std::ifstream in(NEXUS_V1_PARITY_USAGE_CASES, std::ios::binary);
    SETUP(static_cast<bool>(in), std::string("cannot open ") + NEXUS_V1_PARITY_USAGE_CASES);
    std::ostringstream text;
    text << in.rdbuf();
    JsonValue doc;
    SETUP(parse_json(text.str(), doc, 1u << 20).is_ok() && doc.is_object(), "cases.json does not parse");
    if (const JsonValue* f = doc.get("forbidden"); f && f->is_array()) {
        for (const auto& v : *f->as_array())
            if (const std::string* s = v.as_string()) fx.forbidden.push_back(*s);
    }
    const JsonValue* cases = doc.get("usage");
    if (!cases || !cases->is_array()) return false;
    for (const auto& c : *cases->as_array()) {
        UsageCase u;
        u.name = c.get_str("name").value_or("");
        u.harness = c.get_str("harness").value_or("");
        u.account = c.get_str("account").value_or("");
        u.command = c.get_str("command").value_or("");
        u.fallback = c.get_bool("fallback").value_or(false);
        if (const JsonValue* rs = c.get("readings"); rs && rs->is_array()) {
            for (const auto& r : *rs->as_array()) {
                Reading reading;
                reading.minutes = static_cast<unsigned>(r.get_u64("minutes").value_or(0));
                reading.model = r.get_str("model").value_or("");
                reading.used_percent = static_cast<unsigned>(r.get_u64("used_percent").value_or(0));
                u.readings.push_back(reading);
            }
        }
        if (const JsonValue* s = c.get("session"); s && s->is_object()) {
            u.session.present = true;
            u.session.context_used = s->get_u64("context_used").value_or(0);
            u.session.context_window = s->get_u64("context_window").value_or(0);
            u.session.input = s->get_u64("input").value_or(0);
            u.session.output = s->get_u64("output").value_or(0);
            u.session.cache_read = s->get_u64("cache_read").value_or(0);
            u.session.cost_usd = s->get_double("cost_usd").value_or(0.0);
        }
        if (const JsonValue* n = c.get("notice"); n && n->is_string()) {
            u.has_notice = true;
            u.notice = *n->as_string();
        }
        fx.usage.push_back(std::move(u));
    }
    if (const JsonValue* p = doc.get("purchase"); p && p->is_object()) {
        fx.purchase_notice = p->get_str("notice").value_or("");
        if (const JsonValue* cmds = p->get("commands"); cmds && cmds->is_array()) {
            for (const auto& v : *cmds->as_array())
                if (const std::string* s = v.as_string()) fx.purchase_commands.push_back(*s);
        }
    }
    return !fx.usage.empty() && !fx.purchase_commands.empty() && !fx.purchase_notice.empty();
}

// The v2 driver protocol lines that bring `c`'s readings and session usage to a session (protocol.cpp: `meter`,
// `quota`).
std::string driver_lines(const UsageCase& c) {
    std::string out;
    if (c.session.present) {
        char cost[64];
        std::snprintf(cost, sizeof cost, "%.4f", c.session.cost_usd);
        out += "{\"kind\":\"meter\",\"contextUsed\":" + std::to_string(c.session.context_used) +
               ",\"contextWindow\":" + std::to_string(c.session.context_window) +
               ",\"usage\":{\"input\":" + std::to_string(c.session.input) +
               ",\"output\":" + std::to_string(c.session.output) +
               ",\"cacheRead\":" + std::to_string(c.session.cache_read) + "},\"costUsd\":" + cost + "}\n";
    }
    for (const auto& r : c.readings) {
        out += "{\"kind\":\"quota\",\"minutes\":" + std::to_string(r.minutes) +
               ",\"usedPercent\":" + std::to_string(r.used_percent);
        if (!r.model.empty()) out += ",\"model\":" + json_quote(r.model);
        if (c.fallback) out += ",\"hasFallbackCredits\":true";
        out += "}\n";
    }
    return out;
}

struct Answer {
    bool ok = false;
    std::string why;
    std::string notice_out;
    std::vector<SessionSnapshot::TranscriptItem> added;
    bool turn_opened = false;
};

// One AI, ada, one session: readings fed, then the session is the case's harness, then the person's command.
Answer ask(const std::string& harness_name, const std::string& account, bool fallback, const std::string& lines,
           const std::string& command) {
    Answer a;
    Harness harness = Harness::Claude;
    SETUP(harness_of(harness_name, harness), "unknown harness " + harness_name);
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    SETUP(st::Store::open(fs, "v1-parity-usage", st::OpenOptions{}, store).is_ok(), "store did not open");
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    if (Status s = DriverSessionManager::open(*store, host, "parity", "/nonexistent/v1-parity-home", mgr); !s.is_ok())
        SETUP(false, "session manager did not open: " + s.message());
    SessionConfig cfg;
    cfg.session_id = "s1";
    cfg.ai_name = "ada";
    cfg.account = account;
    cfg.include_project_tools = false;
    // The readings arrive as v2's driver protocol (a Mock adapter decodes it as-is), before the session is the case's
    // harness: no driver runs, nothing is spawned.
    cfg.harness = Harness::Mock;
    if (Status s = mgr->create_or_update_session(cfg); !s.is_ok()) SETUP(false, "session not created: " + s.message());
    if (!lines.empty()) {
        proto::LineReader reader;
        if (Status s = mgr->feed_raw_chunk("s1", reader, lines, 0); !s.is_ok())
            SETUP(false, "readings not taken: " + s.message());
    }
    cfg.harness = harness;
    cfg.account_has_fallback = fallback;
    if (Status s = mgr->create_or_update_session(cfg); !s.is_ok())
        SETUP(false, "session not switched to " + harness_name + ": " + s.message());
    const SessionSnapshot* before = mgr->session("s1");
    const std::size_t n = before->transcript.size();
    const std::uint64_t turn = before->open_turn;
    if (Status s = mgr->submit_user_command("s1", command, &a.notice_out); !s.is_ok()) {
        a.why = "command refused: " + s.message();
        return a;
    }
    const SessionSnapshot* after = mgr->session("s1");
    for (std::size_t i = n; i < after->transcript.size(); ++i) a.added.push_back(after->transcript[i]);
    a.turn_opened = after->open_turn != turn;
    a.ok = true;
    return a;
}

std::string shown(const std::vector<SessionSnapshot::TranscriptItem>& items) {
    if (items.empty()) return "(nothing)";
    std::string out;
    for (const auto& it : items) {
        const char* kind = it.kind == SessionSnapshot::TranscriptItem::Kind::Notice     ? "notice"
                           : it.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt ? "prompt"
                                                                                           : "ai";
        out += std::string("[") + kind + "] " + it.text + "\n";
    }
    return out;
}

// One counted check of the current case; on false the helper prints what, the want and the got.
bool check(bool ok, const std::string& what, const std::string& want, const std::string& got) {
    return CHECK_V1(ok, what + "\n  want: " + want + "\n  got:  " + got);
}

std::string case_name(std::string s) {
    for (char& c : s)
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') c = '-';
    return s;
}

void check_usage(const Fixture& fx, const UsageCase& c) {
    v1p::Case kase(case_name(c.name));
    const Answer a = ask(c.harness, c.account, c.fallback, driver_lines(c), c.command);
    if (!check(a.ok, "could not ask", "an answer", a.why)) return;
    const std::string want = c.has_notice ? "[notice] " + c.notice + "\n" : std::string("(nothing)");
    const bool one_notice = a.added.size() == 1 && a.added[0].kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                            a.added[0].text == c.notice;
    check(c.has_notice ? one_notice : a.added.empty(), std::string("transcript. ") + kLocked, want, shown(a.added));
    check(a.notice_out == (c.has_notice ? c.notice : std::string()), "answer text",
          c.has_notice ? c.notice : "(empty)", a.notice_out.empty() ? "(empty)" : a.notice_out);
    std::string forbidden_found;
    for (const auto& item : a.added)
        for (const auto& bad : fx.forbidden)
            if (item.text.find(bad) != std::string::npos) forbidden_found += "\"" + bad + "\" in: " + item.text + "\n";
    check(forbidden_found.empty(), "forbidden text in the answer (no paid-usage notice, meter or retry line)", "absent",
          forbidden_found);
    check(!a.turn_opened, "/usage went to the AI", "answered by nexus, no turn", "a turn opened");
}

void check_purchase(const Fixture& fx, const std::string& command) {
    v1p::Case kase(case_name("purchase-" + command));
    const Answer a = ask("claude", "acct-ada", false, std::string(), command);
    if (!check(a.ok, "could not ask", "an answer", a.why)) return;
    const bool one_notice = a.added.size() == 1 && a.added[0].kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                            a.added[0].text == fx.purchase_notice;
    check(one_notice, "nexus never buys usage: one fixed refusal (conversation.star _PURCHASE_COMMANDS)",
          "[notice] " + fx.purchase_notice, shown(a.added));
    check(!a.turn_opened, "a purchase command went to the AI", "never handed to the AI", "a turn opened");
}

}  // namespace

int main() {
    v1p::card("behaviour_v1_parity_usage");
    {
        Fixture fx;
        SETUP(load(fx), std::string("the fixture ") + NEXUS_V1_PARITY_USAGE_CASES + " did not load");
        // Each ask() builds and tears down its own store and session manager.
        for (const auto& c : fx.usage) check_usage(fx, c);
        for (const auto& cmd : fx.purchase_commands) check_purchase(fx, cmd);
        std::printf("v1 parity /usage: %zu cases\n", fx.usage.size() + fx.purchase_commands.size());
    }
    return v1p::finish();
}
