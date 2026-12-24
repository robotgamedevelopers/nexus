// The made-up states the driven scenes begin from (scenes.txt), as v1.0.80 keeps one in a file, and the same facts whole
// as JSON, from which v2's own records are made: no field is typed twice. Built in v1.0.80's tree by record.sh.
//
//   window_reference_scene_states <directory>      writes <name>.state and <name>.json for each
//
// Every name, word and address here is made up.
#include "sync/sessions.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace nexus;
using namespace nexus::sync;

namespace {

std::string dir;

EntryRef entry(EntryKind kind, std::string text) {
    auto e = std::make_shared<SessionEntry>();
    e->kind = kind;
    e->text = std::move(text);
    return e;
}

SessionView session(SessionId id, const std::string& ai, const std::string& name, std::vector<EntryRef> entries) {
    SessionView s;
    s.id = id;
    s.info.aiName = ai;
    s.info.harness = "claude";
    s.info.name = name;
    s.info.account = "work";
    s.info.model = "opus";
    s.info.effort = "high";
    s.info.catalog = R"({"default":"opus","models":{"opus":["low","medium","high"],"sonnet":["low","high"],"haiku":[]},"order":["opus","sonnet","haiku"]})";
    s.entries = std::move(entries);
    return s;
}

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\n') out += "\\n";
        else if (c == '"' || c == '\\') out += std::string("\\") + c;
        else out += c;
    }
    return out + "\"";
}

const char* kind(EntryKind k) {
    switch (k) {
        case EntryKind::Person: return "person";
        case EntryKind::AI: return "ai";
        case EntryKind::Tool: return "tool";
        case EntryKind::Bus: return "bus";
        case EntryKind::Notice: break;
    }
    return "notice";
}

const char* yes(bool b) { return b ? "true" : "false"; }

std::string facts(const Sessions& state) {
    std::string out = "{\"ais\":[";
    bool first = true;
    for (const auto& ai : state.ais()) {
        out += std::string(first ? "" : ",") + "{\"name\":" + quoted(ai.name) + ",\"readiness\":" +
               std::to_string(int(ai.readiness)) + ",\"ready_reason\":" + quoted(ai.readyReason) + ",\"ready_fix\":" +
               quoted(ai.readyFix) + ",\"can_auto_account\":" + yes(ai.canAutoAccount) + ",\"accounts\":[";
        first = false;
        for (std::size_t i = 0; i < ai.accounts.size(); ++i) {
            const auto& a = ai.accounts[i];
            out += std::string(i == 0 ? "" : ",") + "{\"name\":" + quoted(a.name) + ",\"label\":" + quoted(a.label) +
                   ",\"email\":" + quoted(a.email) + ",\"needs_sign_in\":" + yes(a.needsSignIn) + "}";
        }
        out += "]}";
    }
    out += "],\"dashboards\":[";
    for (std::size_t i = 0; i < state.dashboards().size(); ++i) {
        const auto& d = state.dashboards()[i];
        out += std::string(i == 0 ? "" : ",") + "{\"name\":" + quoted(d.name) + ",\"url\":" + quoted(d.url) + "}";
    }
    out += "],\"requests\":[";
    for (std::size_t i = 0; i < state.requests().size(); ++i) {
        const auto& r = state.requests()[i];
        out += std::string(i == 0 ? "" : ",") + "{\"id\":" + std::to_string(r.id) + ",\"account\":" + quoted(r.account) +
               ",\"what\":" + quoted(r.what) + ",\"asker\":" + std::to_string(r.asker) + ",\"asker_name\":" +
               quoted(r.askerName) + ",\"why\":" + quoted(r.why) + "}";
    }
    out += "],\"sessions\":[";
    first = true;
    for (const auto& ref : state.sessions()) {
        const auto& s = *ref;
        out += std::string(first ? "" : ",") + "{\"id\":" + std::to_string(s.id) + ",\"ai\":" + quoted(s.info.aiName) +
               ",\"harness\":" + quoted(s.info.harness) + ",\"name\":" + quoted(s.info.name) + ",\"prompt_name\":" +
               quoted(s.info.promptName) + ",\"account\":" + quoted(s.info.account) + ",\"model\":" + quoted(s.info.model) +
               ",\"effort\":" + quoted(s.info.effort) + ",\"catalog\":" + s.info.catalog + ",\"goal\":" + quoted(s.info.goal) +
               ",\"clean\":" + yes(s.info.clean) + ",\"limit_request\":" + std::to_string(s.info.limitRequest) +
               ",\"limit_account\":" + quoted(s.info.limitAccount) + ",\"limit_model\":" + quoted(s.info.limitModel) +
               ",\"activity\":" + std::to_string(int(s.activity)) + ",\"agents\":" + std::to_string(s.activeAgents) +
               ",\"compacting\":" + yes(s.compacting) + ",\"credits\":{\"out\":" + yes(s.credits.out) + ",\"reset_at\":" +
               std::to_string(s.credits.resetAt) + ",\"account\":" + quoted(s.credits.account) + "},\"queue\":[";
        first = false;
        for (std::size_t i = 0; i < s.queue.size(); ++i) out += std::string(i == 0 ? "" : ",") + quoted(s.queue[i]);
        out += "],\"entries\":[";
        for (std::size_t i = 0; i < s.entries.size(); ++i) {
            const auto& e = *s.entries[i];
            out += std::string(i == 0 ? "" : ",") + "{\"kind\":\"" + kind(e.kind) + "\",\"text\":" + quoted(e.text) +
                   ",\"closed\":" + yes(e.closed) + ",\"continues\":" + yes(e.continues) + ",\"peer\":" + yes(e.peer) +
                   ",\"answer\":" + yes(e.answer) + ",\"compaction\":" + yes(e.compaction) + ",\"detail_start\":" +
                   std::to_string(e.detailStart) + ",\"account_email_end\":" + std::to_string(e.accountEmailEnd) + "}";
        }
        out += "]}";
    }
    return out + "]}\n";
}

const char* const kReply = "Yes. The build is green: every check passed, and the page is up.";

std::vector<EntryRef> talk() {
    return {entry(EntryKind::Person, "Is the build green?"), entry(EntryKind::AI, kReply)};
}

void write(const std::string& name, std::vector<SessionView> views, const std::function<void(Sessions&)>& more = {}) {
    std::vector<SessionRef> refs;
    for (auto& v : views) refs.push_back(std::make_shared<const SessionView>(std::move(v)));
    Sessions state(std::move(refs));
    std::vector<ServerAI> ais;
    for (const char* n : {"ada", "brook", "cleo"}) {
        ServerAI ai;
        ai.name = n;
        ai.readiness = Readiness::Ready;
        ai.accounts = {{"work", "Work", false, "ada@example.com"}, {"home", "Home", false, "home@example.com"},
                       {"spare", "Spare", true, "spare@example.com"}};
        ais.push_back(ai);
    }
    state.setAIs(std::move(ais));
    if (more) more(state);
    std::ofstream(dir + "/" + name + ".state", std::ios::binary) << stateFile(state);
    std::ofstream(dir + "/" + name + ".json", std::ios::binary) << facts(state);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    dir = argv[1];
    const auto one = [](const std::function<void(SessionView&)>& change = {}) {
        auto s = session(1, "ada", "", talk());
        if (change) change(s);
        return std::vector<SessionView>{s};
    };
    write("talk", one());
    write("blank", one([](SessionView& s) { s.entries.clear(); s.info.clean = true; }));
    write("busy-1", one([](SessionView& s) { s.activity = Activity::Busy; }));
    write("working-1", one([](SessionView& s) { s.activity = Activity::Working; s.activeAgents = 1; }));
    write("working-9", one([](SessionView& s) { s.activity = Activity::Working; s.activeAgents = 9; }));
    write("working-40", one([](SessionView& s) { s.activity = Activity::Working; s.activeAgents = 40; }));
    write("down", one([](SessionView& s) { s.activity = Activity::Down; }));
    write("compacting", one([](SessionView& s) { s.activity = Activity::Busy; s.compacting = true; }));
    write("queued", one([](SessionView& s) {
        s.activity = Activity::Busy;
        s.queue = {"Then look at the second machine.", "And write down what you find, please."};
    }));
    write("goal", one([](SessionView& s) { s.info.goal = "Keep the nightly green."; }));
    write("limit", one([](SessionView& s) {
        s.info.limitRequest = 7;
        s.info.limitAccount = "home";
        s.info.limitModel = "sonnet";
    }));
    write("credits", one([](SessionView& s) { s.credits = Credits{true, 0, "ada@example.com"}; }));
    write("growing", one([](SessionView& s) {
        s.activity = Activity::Busy;
        auto e = std::make_shared<SessionEntry>();
        e->kind = EntryKind::AI;
        e->text = "I am reading the log now, and so far it looks";
        e->closed = false;
        s.entries.push_back(entry(EntryKind::Person, "And the log?"));
        s.entries.push_back(e);
    }));
    write("long", one([](SessionView& s) {
        s.entries.clear();
        for (int i = 1; i <= 24; ++i) {
            s.entries.push_back(entry(EntryKind::Person, "Question " + std::to_string(i) + ": is the build green?"));
            s.entries.push_back(entry(EntryKind::AI, "Answer " + std::to_string(i) + ". " + kReply));
        }
    }));
    write("markdown", one([](SessionView& s) {
        s.entries = {entry(EntryKind::Person, "Show me **everything** you can write, and `code`."),
                     entry(EntryKind::AI, "# A heading\n\nA paragraph with *emphasis*, **strong**, `code` and a "
                                          "[link](https://example.com/a).\n\n## A smaller one\n\n- one\n- two\n  - under two\n\n"
                                          "1. first\n2. second\n\n> A quote that goes on for long enough to take a second line "
                                          "at this width, I think.\n\n---\n\nThe end.")};
    }));
    write("sessions", {session(1, "ada", "the nightly build", talk()), session(2, "ada", "a second look", talk()),
                       [] { auto s = session(3, "ada", "release notes", talk()); s.activity = Activity::Busy; return s; }(),
                       session(4, "brook", "", talk())});
    write("secret", one(), [](Sessions& s) {
        s.setRequests({SecretRequest{5, "work", "oauth-token", 1, "ada", "To sign in on the second machine"}});
    });
    write("dashboard", one(), [](Sessions& s) { s.setDashboards({Dashboard{"Sprint", "http://127.0.0.1:9/board"}}); });
    // Every kind of entry, and what a conversation can say of itself (docs/ui-spec/04-transcript.md 4.3).
    const auto notice = [](std::string text, const std::function<void(SessionEntry&)>& change = {}) {
        auto e = std::make_shared<SessionEntry>();
        e->kind = EntryKind::Notice;
        e->text = std::move(text);
        if (change) change(*e);
        return EntryRef(e);
    };
    write("work", one([&](SessionView& s) {
        s.entries = {entry(EntryKind::Person, "Look at the window."), entry(EntryKind::Tool, "Bash: ls"),
                     entry(EntryKind::Tool, "Read: /src/window/view.cpp"),
                     entry(EntryKind::Tool, "Bash: curl https://example.com/a/long/path/that/goes/on/past/the/edge/of/the/group"),
                     entry(EntryKind::AI, "Done.")};
    }));
    write("peers", one([&](SessionView& s) {
        auto reply = std::make_shared<SessionEntry>();
        reply->kind = EntryKind::AI;
        reply->text = "Thank you, emma. I will look.";
        reply->peer = true;
        s.entries = {entry(EntryKind::Person, "Ask emma."), entry(EntryKind::Bus, "emma\nThe ring test **passes** here."), reply,
                     entry(EntryKind::Bus, "stella\nI have the second machine until noon. After that it is yours, and the log is at "
                                           "https://example.com/run/7 when you want it.")};
    }));
    write("notices", one([&](SessionView& s) {
        s.entries = {notice("The model is now opus."),
                     notice("Switched to ada@example.com (work)", [](SessionEntry& e) { e.accountEmailEnd = 27; }),
                     entry(EntryKind::Person, "carry on"), notice("Compacted.", [](SessionEntry& e) { e.compaction = true; }),
                     notice("The harness stopped before it answered.\nexit status 7",
                            [](SessionEntry& e) { e.detailStart = std::uint32_t(e.text.find('\n') + 1); })};
    }));
    write("cards", one([&](SessionView& s) {
        s.entries = {notice("**Usage**\nWeekly 12% used\nFable 7% used"),
                     notice("**Session info**\n- **AI:** ada\n- **Model:** `opus`\n- **Session:** 1\n\n"
                            "**Working directories**\n- `/work/ada`\n- `/work/shared`")};
    }));
    write("table-code", one([](SessionView& s) {
        s.entries = {entry(EntryKind::Person, "Compare the caches, and show me the call."),
                     entry(EntryKind::AI, "| Cache | Hits | What it holds |\n|---|---:|---|\n| glyphs | 98,211 | one bitmap for each "
                                          "face, size and subpixel place |\n| pictures | 512 | the decoded pixels |\n\n```cpp\n"
                                          "for (const auto& cache : caches) {\n    if (cache.misses * 20 > cache.hits) report(cache);\n"
                                          "}\n```\n\nOnly `pictures` is near the line.")};
    }));
    write("person-long", one([](SessionView& s) {
        s.entries = {entry(EntryKind::Person, "Please look at the ring test on the second machine and tell me what you find there when "
                                              "you have the time today."),
                     entry(EntryKind::Person, "one\ntwo\nthree"), entry(EntryKind::Person, "> a quoted line\nand what I say to it")};
    }));
    // The strip and the whole window.
    write("signed-out", one(), [](Sessions& s) {
        auto ais = s.ais();
        ais[0].readiness = Readiness::NotReady;
        ais[0].readyReason = "ada is not signed in.";
        ais[0].readyFix = "Sign in to work.";
        ais[0].accounts[0].needsSignIn = true;
        s.setAIs(std::move(ais));
    });
    write("not-ready", one([](SessionView& s) { s.entries.clear(); }), [](Sessions& s) {
        auto ais = s.ais();
        ais[0].readiness = Readiness::NotReady;
        ais[0].readyReason = "claude is not installed on this machine.";
        ais[0].readyFix = "Install it.";
        s.setAIs(std::move(ais));
    });
    write("no-ais", {}, [](Sessions& s) { s.setAIs({}); });
    write("many-ais", one(), [](Sessions& s) {
        std::vector<ServerAI> ais;
        for (const char* n : {"ada", "brook", "cleo", "margaret-the-second", "eve", "finn", "gale", "hope", "iris", "june", "kit", "lou"}) {
            ServerAI ai;
            ai.name = n;
            ai.readiness = Readiness::Ready;
            ais.push_back(ai);
        }
        s.setAIs(std::move(ais));
    });
    write("sign-in", one(), [](Sessions& s) {
        SignInOffer offer;
        offer.id = 9;
        offer.account = "spare";
        offer.provider = "claude";
        offer.host = "server.test";
        s.setOffers({offer});
    });
    write("two-dashboards", one(), [](Sessions& s) {
        s.setDashboards({Dashboard{"Sprint", "http://127.0.0.1:9/board"}, Dashboard{"Builds", "http://127.0.0.1:9/builds"}});
    });
    write("no-sessions", {});
    return 0;
}
