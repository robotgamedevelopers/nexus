// The v1-parity seam for /merge (tests/behaviour/v1-parity/merge/merge_parity_adapter.h), implemented over app/merge.
//
// pure: merge.h's functions, as the fixture names them. run: v2's Run (merge.h), which never waits and never loads a
// source back; the v1 steps that only mean something for a waiting machine are carried out as v2 does them (a tick
// stops and archives every source still open, busy or not), and `loaded_back` is refused by name (v2 has no load-back:
// archiving is one way). world: a server of sessions in memory with the Coordinator (coordinator.h) over the A2 store
// in memory, the person's commands parsed as policy/rules/server/conversation.star parses them, and v2's MCP server with
// the production session-directory actions over this world's live sessions.

#include "tests/behaviour/v1-parity/merge/merge_parity_adapter.h"

#include "app/broker/session_directory.h"
#include "coordinator.h"
#include "merge.h"

#include "store.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

namespace m = nexus::app::merge;
namespace st = nexus::app::store;
using nexus::app::broker::JsonValue;
using nexus::v1parity::merge::Adapter;
using nexus::v1parity::merge::World;

std::string str(const JsonValue& v, const char* key) {
    std::string out;
    (void)v.get_string(key, out);
    return out;
}
std::int64_t num(const JsonValue& v, const char* key, std::int64_t dflt = 0) {
    std::int64_t out = dflt;
    (void)v.get_int(key, out);
    return out;
}
bool flag(const JsonValue& v, const char* key, bool dflt = false) {
    bool out = dflt;
    (void)v.get_bool(key, out);
    return out;
}
std::vector<std::string> strings(const JsonValue* v) {
    std::vector<std::string> out;
    if (v && v->is_array())
        for (const auto& e : v->array_val) out.push_back(e.string_val);
    return out;
}
JsonValue jstrings(const std::vector<std::string>& v) {
    JsonValue a = JsonValue::make_array();
    for (const auto& s : v) a.array_val.push_back(JsonValue::make_string(s));
    return a;
}
JsonValue jids(const std::vector<m::SessionId>& v) {
    JsonValue a = JsonValue::make_array();
    for (const auto id : v) a.array_val.push_back(JsonValue::make_int(static_cast<std::int64_t>(id)));
    return a;
}

bool kindOf(const std::string& s, m::EntryKind& out) {
    static const std::map<std::string, m::EntryKind> kinds{{"person", m::EntryKind::Person}, {"ai", m::EntryKind::AI},
        {"tool", m::EntryKind::Tool}, {"bus", m::EntryKind::Bus}, {"notice", m::EntryKind::Notice}};
    const auto it = kinds.find(s);
    if (it == kinds.end()) return false;
    out = it->second;
    return true;
}
const char* kindName(m::EntryKind k) {
    switch (k) {
        case m::EntryKind::Person: return "person";
        case m::EntryKind::AI: return "ai";
        case m::EntryKind::Tool: return "tool";
        case m::EntryKind::Bus: return "bus";
        case m::EntryKind::Notice: return "notice";
    }
    return "notice";
}

bool lineOf(const JsonValue& v, m::Line& out) {
    out.label = str(v, "label");
    out.ms = static_cast<std::uint64_t>(num(v, "ms"));
    out.text = str(v, "text");
    out.queued = flag(v, "queued");
    return kindOf(str(v, "kind").empty() ? "notice" : str(v, "kind"), out.kind);
}

m::Ranking rankingOf(const JsonValue& v) {
    m::Ranking r;
    r.models = strings(v.find("models"));
    r.efforts = strings(v.find("efforts"));
    r.variants = strings(v.find("variants"));
    r.defaultModel = str(v, "default_model");
    r.defaultEffort = str(v, "default_effort");
    return r;
}

m::Catalog catalogOf(const JsonValue* v) {
    m::Catalog c;
    if (!v || !v->is_object()) return c;
    c.defaultModel = str(*v, "default");
    c.order = strings(v->find("order"));
    const auto pairs = [&](const char* key, std::map<std::string, std::string>& out) {
        if (const auto* o = v->find(key); o && o->is_object())
            for (const auto& [k, e] : o->object_val) out[k] = e.string_val;
    };
    pairs("resolved", c.resolved);
    pairs("values", c.values);
    pairs("default_efforts", c.defaultEfforts);
    if (const auto* o = v->find("efforts"); o && o->is_object())
        for (const auto& [k, e] : o->object_val) c.efforts[k] = strings(&e);
    return c;
}

// ---- the world ----

// v2's broker runs nothing in the world: no process, no network.
class NothingRuns final : public nexus::app::broker::ProcessRunner {
public:
    nexus::app::broker::CommandOutput run(const nexus::app::broker::CommandSpec&, int, std::string_view) override {
        nexus::app::broker::CommandOutput out;
        out.exit_code = 0;
        return out;
    }
};

struct Sess {
    std::string ai;
    std::string harness = "claude";
    std::string name;
    std::string model;
    std::string effort;
    bool archived = false;
    bool primary = false;
    bool pass = false;
    bool turn = false;
    bool child = false;
    bool background = false;
    bool down = false;
    bool driverEnded = false;
    std::vector<std::string> queue;
    struct E {
        m::EntryKind kind;
        std::string text;
        bool compaction;
        std::uint64_t ms;
    };
    std::vector<E> entries;
};

class SimWorld final : public World, public m::Host {
public:
    SimWorld() {
        (void)st::Store::open(fs_, "store", st::OpenOptions{}, store_);
        std::map<std::string, m::Ranking> rankings{
            {"claude", m::Ranking{{"*haiku*", "*sonnet*", "*opus*", "*fable*"}, {"low", "medium", "high", "xhigh", "max"},
                                  {"[1m]"}}},
            {"codex", m::Ranking{{"gpt-5*-mini*", "gpt-5*"}, {"minimal", "low", "medium", "high", "xhigh"}}},
            {"grok", m::Ranking{{"grok-4*-fast*", "grok-4*"}, {"low", "medium", "high", "xhigh"}}}};
        coord_ = std::make_unique<m::Coordinator>(*store_, *this, rankings);
        nexus::app::broker::BrokerConfig bc;
        bc.process_runner = &runner_;
        bc.enforce_peer_uid = false;
        bc.session_directory = [this](const auto& caller, const JsonValue& args) {
            nexus::app::broker::SessionDirectory directory;
            for (const auto& [id, x] : s_) {
                if (x.archived) continue;
                directory.ais.push_back(x.ai);
                nexus::app::broker::DirectorySession row;
                row.id = id;
                row.ai = x.ai;
                row.name = x.name;
                row.model = x.model;
                row.effort = x.effort;
                for (const auto& e : x.entries)
                    if (e.kind == m::EntryKind::Person) row.prompts.push_back(e.text);
                directory.sessions.push_back(std::move(row));
            }
            const auto result = nexus::app::broker::session_directory_action(directory, caller, args);
            if (result.first)
                for (const auto& row : directory.sessions) s_.at(row.id).name = row.name;
            return result;
        };
        mcp_ = std::make_unique<nexus::app::broker::McpServer>(std::move(bc));
    }

    // ---- Host ----
    bool is_primary(m::SessionId id) override { return s_.count(id) && s_.at(id).primary; }
    std::vector<m::SessionId> live_sessions(const std::string& ai) override {
        std::vector<m::SessionId> out;
        for (const auto& [id, x] : s_)
            if (x.ai == ai && !x.archived && !x.pass && !x.primary) out.push_back(id);
        return out;
    }
    bool read(m::SessionId id, m::SourceView& out) override {
        const auto it = s_.find(id);
        if (it == s_.end()) return false;
        out.harness = it->second.harness;
        out.model = it->second.model;
        out.effort = it->second.effort;
        out.stream.entries.clear();
        out.stream.ms.clear();
        for (const auto& e : it->second.entries) {
            if (e.compaction) continue;
            out.stream.entries.push_back({e.kind, e.text, true});
            out.stream.ms.push_back(e.ms);
        }
        out.stream.queued = it->second.queue;
        return true;
    }
    std::string harness_of(const std::string& ai) override {
        for (const auto& [id, x] : s_)
            if (x.ai == ai && !x.pass) return x.harness;
        return "claude";
    }
    m::Catalog catalog(const std::string&, const std::string&) override { return {}; }
    m::Result stop(m::SessionId id, std::vector<std::string>& dropped, bool& worked) override {
        Sess& x = s_.at(id);
        worked = x.turn || x.child || x.background || !x.queue.empty();
        if (worked) stopped_.insert(id);
        x.turn = x.child = x.background = false;
        dropped = x.queue;
        x.queue.clear();
        return m::Result::Ok();
    }
    m::Result archive(m::SessionId id) override {
        Sess& x = s_.at(id);
        x.archived = true;
        x.driverEnded = true;
        return m::Result::Ok();
    }
    m::Result open_session(const std::string& ai, const std::string& model, const std::string& effort,
                           const std::string& bubble, m::SessionId& out) override {
        out = next_++;
        Sess x;
        x.ai = ai;
        x.harness = harness_of(ai);
        x.model = model;
        x.effort = effort;
        x.entries.push_back({m::EntryKind::Notice, bubble, true, now()});
        s_[out] = x;
        return m::Result::Ok();
    }
    m::Result name_session(m::SessionId made, const std::string& name) override {
        for (const auto& [id, x] : s_)
            if (id != made && x.ai == s_.at(made).ai && !x.archived && x.name == name)
                return m::Result::No("address taken");
        s_.at(made).name = m::lowered(name);
        return m::Result::Ok();
    }
    m::Result start_pass(const std::string& ai, const std::string& model, const std::string& effort,
                         const std::string& prompt, m::SessionId& out) override {
        out = next_++;
        Sess x;
        x.ai = ai;
        x.harness = harness_of(ai);
        x.name = m::kSummaryName;
        x.model = model;
        x.effort = effort;
        x.pass = true;
        x.turn = true;
        s_[out] = x;
        send(out, prompt);
        return m::Result::Ok();
    }
    m::Result give(m::SessionId made, const std::string& text, const std::string& key, bool opening) override {
        if (!keys_.insert(key).second) return m::Result::Ok();
        send(made, text);
        if (!opening) s_.at(made).entries.push_back({m::EntryKind::Person, text, false, now()});
        return m::Result::Ok();
    }
    void say(m::SessionId session, const std::string& text) override {
        if (s_.count(session)) s_.at(session).entries.push_back({m::EntryKind::Notice, text, false, now()});
    }
    void log(const std::string&, const std::string&) override {}

    // ---- World ----
    nexus::app::broker::McpServer* mcp(std::uint64_t session, nexus::app::broker::CallerContext& caller) override {
        if (!s_.count(session)) return nullptr;
        caller.ai_name = s_.at(session).ai;
        caller.owner = "glenn";
        caller.workspace_org = "mas-bandwidth";
        caller.session_id = std::to_string(session);
        return mcp_.get();
    }

    bool step(const JsonValue& step, JsonValue& obs, std::string& why) override {
        obs = JsonValue::make_object();
        const std::string op = str(step, "op");
        const auto sid = static_cast<m::SessionId>(num(step, "session"));
        const auto need = [&]() -> Sess* {
            const auto it = s_.find(sid);
            if (it == s_.end()) why = "no session " + std::to_string(sid);
            return it == s_.end() ? nullptr : &it->second;
        };
        ++clock_;
        if (op == "open" || op == "open_primary") {
            const m::SessionId id = next_++;
            Sess x;
            x.ai = op == "open" ? str(step, "ai") : std::string("ada");
            if (!str(step, "harness").empty()) x.harness = str(step, "harness");
            x.primary = op == "open_primary";
            s_[id] = x;
            obs.set("id", JsonValue::make_int(static_cast<std::int64_t>(id)));
            return true;
        }
        if (op == "set") {
            Sess* x = need();
            if (!x) return false;
            x->model = str(step, "model");
            x->effort = str(step, "effort");
            return true;
        }
        if (op == "prompt") {
            Sess* x = need();
            if (!x) return false;
            obs.set("accepted", JsonValue::make_bool(prompt(sid, *x, str(step, "text"))));
            return true;
        }
        if (op == "answer") {
            Sess* x = need();
            if (!x) return false;
            const std::string text = str(step, "text");
            x->turn = false;
            if (x->pass) {
                pendingPass_[sid] = text;     // the pass's end is read on the server's next pass, as v1's hub reads it
                return true;
            }
            if (!text.empty()) x->entries.push_back({m::EntryKind::AI, text, false, now()});
            return true;
        }
        if (op == "busy") {
            Sess* x = need();
            if (!x) return false;
            x->child = !str(step, "child").empty();
            x->background = flag(step, "background");
            return true;
        }
        if (op == "queue") {
            Sess* x = need();
            if (!x) return false;
            x->queue.push_back(str(step, "text"));
            return true;
        }
        if (op == "down") {
            Sess* x = need();
            if (!x) return false;
            x->down = true;
            x->turn = false;
            if (x->pass) downPass_.insert(sid);
            return true;
        }
        if (op == "serve") {
            for (const auto id : downPass_) coord_->pass_ended(id, false, "", "the summary pass could not run.");
            downPass_.clear();
            for (const auto& [id, text] : pendingPass_) coord_->pass_ended(id, true, text);
            pendingPass_.clear();
            coord_->serve();
            return true;
        }
        if (op == "bind_new" || op == "bind_summary") {
            m::SessionId best = 0;
            for (const auto& [id, x] : s_)
                if (x.ai == str(step, "ai") && x.pass == (op == "bind_summary")) best = std::max(best, id);
            if (best == 0) {
                why = "no such session of " + str(step, "ai");
                return false;
            }
            obs.set("id", JsonValue::make_int(static_cast<std::int64_t>(best)));
            return true;
        }
        if (op == "observe") {
            Sess* x = need();
            if (!x) return false;
            obs.set("open", JsonValue::make_bool(!x->archived));
            obs.set("archived", JsonValue::make_bool(x->archived));
            obs.set("name", JsonValue::make_string(x->name));
            obs.set("model", JsonValue::make_string(x->model));
            obs.set("effort", JsonValue::make_string(x->effort));
            obs.set("queue", jstrings(x->queue));
            obs.set("turn_running", JsonValue::make_bool(x->turn));
            obs.set("driver_ended", JsonValue::make_bool(x->driverEnded));
            JsonValue es = JsonValue::make_array();
            for (const auto& e : x->entries) {
                JsonValue o = JsonValue::make_object();
                o.set("kind", JsonValue::make_string(kindName(e.kind)));
                o.set("text", JsonValue::make_string(e.text));
                o.set("compaction", JsonValue::make_bool(e.compaction));
                es.array_val.push_back(std::move(o));
            }
            obs.set("entries", std::move(es));
            return true;
        }
        if (op == "stopped") {
            obs.set("ids", jids(std::vector<m::SessionId>(stopped_.begin(), stopped_.end())));
            return true;
        }
        if (op == "phase") {
            std::string phase = "none";
            if (const auto p = coord_->phase_of(str(step, "ai"))) {
                phase = *p == m::Phase::Archiving ? "waiting" : m::phaseName(*p);
            } else if (const auto it = lastPhase_.find(str(step, "ai")); it != lastPhase_.end()) {
                phase = it->second;
            }
            // An ended merge's phase is its record's: read it back from the store, as v1's mergePhase reads it.
            if (!coord_->phase_of(str(step, "ai"))) phase = endedPhase(str(step, "ai"), phase);
            obs.set("phase", JsonValue::make_string(phase));
            return true;
        }
        if (op == "last_send") {
            obs.set("session", JsonValue::make_int(static_cast<std::int64_t>(lastSend_.first)));
            obs.set("text", JsonValue::make_string(lastSend_.second));
            return true;
        }
        if (op == "ledger") {
            obs.set("owned", JsonValue::make_array());
            return true;
        }
        if (op == "sends_count") {
            obs.set("count", JsonValue::make_int(sends_));
            return true;
        }
        if (op == "session_count") {
            std::int64_t n = 0;
            for (const auto& [id, x] : s_) n += x.archived ? 0 : 1;
            obs.set("count", JsonValue::make_int(n));
            return true;
        }
        why = "the world has no op " + op;
        return false;
    }

private:
    std::uint64_t now() const { return 1796762460000ull + clock_ * 1000ull; }
    void send(m::SessionId id, const std::string& text) {
        lastSend_ = {id, text};
        ++sends_;
    }
    std::string endedPhase(const std::string& ai, std::string fallback) {
        m::SessionId newest = 0;
        std::string phase = fallback;
        for (const auto& rec : store_->list(m::kRecordKind, ai + ":")) {
            const std::string text(rec.value.begin(), rec.value.end());
            const auto colon = rec.key.find(':');
            const m::SessionId made = std::stoull(rec.key.substr(colon + 1));
            if (made < newest) continue;
            newest = made;
            const auto at = text.find("\nphase ");
            if (at != std::string::npos) phase = text.substr(at + 7, text.find('\n', at + 1) - at - 7);
        }
        return phase;
    }
    // The person's prompt, with /merge and /close all as policy/rules/server/conversation.star reads them.
    bool prompt(m::SessionId id, Sess& x, const std::string& text) {
        std::vector<std::string> words;
        for (std::size_t i = 0; i < text.size();) {
            while (i < text.size() && text[i] == ' ') ++i;
            std::size_t j = i;
            while (j < text.size() && text[j] != ' ') ++j;
            if (j > i) words.push_back(text.substr(i, j - i));
            i = j;
        }
        if (!words.empty() && words[0] == "/merge") {
            if (words.size() > 1) {
                say(id, "Use /merge on its own: it merges every session of this AI into one.");
                return true;
            }
            return coord_->start(x.ai, id, false).ok;
        }
        if (words.size() == 2 && words[0] == "/close" && words[1] == "all") return coord_->start(x.ai, id, true).ok;
        if (x.pass) return false;                            // the pass's session takes no prompt
        if (coord_->hold_prompt(id, text)) return true;      // before the merged session's opening
        x.entries.push_back({m::EntryKind::Person, text, false, now()});
        if (x.turn) {
            x.queue.push_back(text);
        } else {
            x.turn = true;
            send(id, text);
        }
        return true;
    }

    NothingRuns runner_;
    st::MemFs fs_;
    std::unique_ptr<st::Store> store_;
    std::unique_ptr<m::Coordinator> coord_;
    std::unique_ptr<nexus::app::broker::McpServer> mcp_;
    std::map<m::SessionId, Sess> s_;
    m::SessionId next_ = 1;
    std::uint64_t clock_ = 0;
    std::set<m::SessionId> stopped_;
    std::set<std::string> keys_;
    std::pair<m::SessionId, std::string> lastSend_{0, {}};
    std::int64_t sends_ = 0;
    std::map<m::SessionId, std::string> pendingPass_;
    std::set<m::SessionId> downPass_;
    std::map<std::string, std::string> lastPhase_;
};

// ---- the adapter ----

class MergeAdapter final : public Adapter {
public:
    bool pure(const std::string& kind, const JsonValue& in, JsonValue& out, std::string& why) override {
        out = JsonValue::make_object();
        if (kind == "choice") {
            std::optional<m::Ranking> ranking;
            if (const auto* r = in.find("ranking"); r && r->is_object()) ranking = rankingOf(*r);
            std::vector<m::Setting> settings;
            if (const auto* a = in.find("settings"); a && a->is_array())
                for (const auto& s : a->array_val) settings.push_back({str(s, "label"), str(s, "model"), str(s, "effort")});
            const m::Choice c = m::highest(str(in, "harness"), ranking, settings, catalogOf(in.find("catalog")));
            out.set("ok", JsonValue::make_bool(c.ok));
            out.set("model", JsonValue::make_string(c.model));
            out.set("effort", JsonValue::make_string(c.effort));
            out.set("why", JsonValue::make_string(c.why));
            out.set("note", JsonValue::make_string(c.note));
            return true;
        }
        if (kind != "format") {
            why = "no pure kind " + kind;
            return false;
        }
        const std::string fn = str(in, "fn");
        const auto text = [&](std::string t) { out.set("text", JsonValue::make_string(std::move(t))); return true; };
        if (fn == "label") return text(m::label(str(in, "ai"), static_cast<m::SessionId>(num(in, "id"))));
        if (fn == "labelled") {
            out.set("id", JsonValue::make_int(static_cast<std::int64_t>(m::labelled(str(in, "ai"), str(in, "text")))));
            return true;
        }
        if (fn == "bubble") return text(m::bubbleText(strings(in.find("labels")), flag(in, "close_all")));
        if (fn == "bubble_labels") {
            bool closeAll = false;
            const auto labels = m::bubbleLabels(str(in, "text"), &closeAll);
            out.set("labels", jstrings(labels));
            out.set("close_all", JsonValue::make_bool(closeAll));
            return true;
        }
        if (fn == "opening")
            return text(m::opening(str(in, "ai"), static_cast<m::SessionId>(num(in, "made")), strings(in.find("labels")),
                                   str(in, "summary")));
        if (fn == "lowered") return text(m::lowered(str(in, "text")));
        if (fn == "render") {
            m::Line l;
            if (!in.find("line") || !lineOf(*in.find("line"), l)) {
                why = "a line the adapter cannot read";
                return false;
            }
            return text(m::render(l));
        }
        if (fn == "interleave") {
            std::vector<m::Stream> streams;
            if (const auto* a = in.find("streams"); a && a->is_array())
                for (const auto& s : a->array_val) {
                    m::Stream one;
                    one.label = str(s, "label");
                    if (const auto* es = s.find("entries"); es && es->is_array())
                        for (const auto& e : es->array_val) {
                            m::Entry en;
                            if (!kindOf(str(e, "kind"), en.kind)) {
                                why = "an entry kind the adapter cannot read";
                                return false;
                            }
                            en.text = str(e, "text");
                            en.closed = flag(e, "closed", true);
                            one.entries.push_back(std::move(en));
                        }
                    if (const auto* ms = s.find("ms"); ms && ms->is_array())
                        for (const auto& v : ms->array_val) one.ms.push_back(static_cast<std::uint64_t>(v.int_val));
                    one.queued = strings(s.find("queued"));
                    streams.push_back(std::move(one));
                }
            JsonValue lines = JsonValue::make_array();
            for (const auto& l : m::interleave(streams)) {
                JsonValue o = JsonValue::make_object();
                o.set("label", JsonValue::make_string(l.label));
                o.set("ms", JsonValue::make_int(static_cast<std::int64_t>(l.ms)));
                o.set("text", JsonValue::make_string(l.text));
                o.set("queued", JsonValue::make_bool(l.queued));
                lines.array_val.push_back(std::move(o));
            }
            out.set("lines", std::move(lines));
            return true;
        }
        if (fn == "within") {
            std::vector<m::Line> lines;
            if (const auto* a = in.find("lines"); a && a->is_array())
                for (const auto& v : a->array_val) {
                    m::Line l;
                    if (!lineOf(v, l)) {
                        why = "a line the adapter cannot read";
                        return false;
                    }
                    lines.push_back(std::move(l));
                }
            std::size_t left = 0;
            text(m::within(lines, static_cast<std::size_t>(num(in, "budget")), &left));
            out.set("left", JsonValue::make_int(static_cast<std::int64_t>(left)));
            return true;
        }
        if (fn == "summary_prompt")
            return text(m::summaryPrompt(str(in, "ai"), strings(in.find("labels")), str(in, "transcript"),
                                         static_cast<std::size_t>(num(in, "left"))));
        why = "no format fn " + fn;
        return false;
    }

    bool run(const JsonValue& input, const JsonValue& steps, std::vector<JsonValue>& observed,
             std::string& why) override {
        std::vector<m::SessionId> sources;
        if (const auto* a = input.find("sources"); a && a->is_array())
            for (const auto& v : a->array_val) sources.push_back(static_cast<m::SessionId>(v.int_val));
        m::Run r(sources, flag(input, "fresh"));
        for (const auto& s : steps.array_val) {
            const std::string op = str(s, "op");
            m::Effects e;
            if (op == "tick") {
                // v2: every source still open is stopped and archived now, whatever is busy (never a wait).
                const bool archiving = r.phase() == m::Phase::Archiving;
                e = r.tick();
                for (const auto id : e.archive) r.archived(id);
                if (archiving && r.phase() == m::Phase::Compacting) {
                    const m::Effects pass = r.tick();
                    e.summarize = pass.summarize;
                }
                e.open = r.fresh() && r.phase() == m::Phase::Done && !e.archive.empty();
            } else if (op == "summarized") {
                e = r.summarized(flag(s, "ok"));
            } else if (op == "fail") {
                e = r.fail();
            } else if (op == "restarted") {
                r.restarted();
            } else if (op == "make_fresh") {
                r.makeFresh();
            } else if (op == "gone") {
                r.gone(static_cast<m::SessionId>(num(s, "id")));
            } else if (op == "loaded_back") {
                why = "v2 has no load-back of a merge's source while it runs: archiving is one way (AppBus "
                      "ArchivedStaysArchived)";
                return false;
            } else {
                why = "no run op " + op;
                return false;
            }
            JsonValue o = JsonValue::make_object();
            o.set("archive", jids(e.archive));
            o.set("load", JsonValue::make_array());
            o.set("summarize", JsonValue::make_bool(e.summarize));
            o.set("open", JsonValue::make_bool(e.open || (op == "summarized" && e.open)));
            o.set("failed", JsonValue::make_bool(e.failed));
            // v1's "waiting" is v2's Archiving, and Compacting with no pass in this server life (after a restart,
            // the pass not yet started again): in both, no pass runs and the next tick carries the merge on.
            const bool waiting = r.phase() == m::Phase::Archiving || (r.phase() == m::Phase::Compacting && r.passes() == 0);
            o.set("phase", JsonValue::make_string(waiting ? "waiting" : m::phaseName(r.phase())));
            o.set("passes", JsonValue::make_int(r.passes()));
            o.set("archived", jids(std::vector<m::SessionId>(r.archivedSet().begin(), r.archivedSet().end())));
            o.set("back", JsonValue::make_array());
            o.set("fresh", JsonValue::make_bool(r.fresh()));
            observed.push_back(std::move(o));
        }
        return true;
    }

    std::unique_ptr<World> world() override { return std::make_unique<SimWorld>(); }
};

} // namespace

std::unique_ptr<nexus::v1parity::merge::Adapter> make_merge_parity_adapter() { return std::make_unique<MergeAdapter>(); }
