// Checks the pure cases of cases.json (kinds format, choice and run) against v1's own code (src/sync/merge.cpp, as at
// release v1.0.80, the same as main 01058c7a), so the fixture is v1's behaviour and not a copy that drifted. Not part of any build: README.md gives
// the one command line. It reads JSON with v2's parser (app/broker/json.cpp), which sits in the same tree.
//
// Exit 0: every pure case matches v1. Otherwise each mismatch is printed and the exit is 1.

#include "app/broker/json.h"
#include "sync/merge.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <optional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using nexus::app::broker::JsonValue;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;
namespace merge = nexus::sync::merge;
using nexus::EntryKind;

std::string str(const JsonValue& v, std::string_view key) {
    std::string out;
    v.get_string(key, out);
    return out;
}
std::int64_t num(const JsonValue& v, std::string_view key) {
    std::int64_t out = 0;
    v.get_int(key, out);
    return out;
}
bool flag(const JsonValue& v, std::string_view key) {
    bool out = false;
    v.get_bool(key, out);
    return out;
}
std::vector<std::string> strings(const JsonValue* v) {
    std::vector<std::string> out;
    if (v && v->is_array())
        for (const auto& e : v->array_val) out.push_back(e.string_val);
    return out;
}
JsonValue jstr(std::string s) { return JsonValue::make_string(std::move(s)); }
JsonValue jarr(const std::vector<std::string>& xs) {
    JsonValue a = JsonValue::make_array();
    for (const auto& x : xs) a.array_val.push_back(jstr(x));
    return a;
}
template <class C>
JsonValue jids(const C& ids) {
    JsonValue a = JsonValue::make_array();
    for (auto id : ids) a.array_val.push_back(JsonValue::make_int(static_cast<std::int64_t>(id)));
    return a;
}

EntryKind kindOf(const std::string& k) {
    if (k == "person") return EntryKind::Person;
    if (k == "ai") return EntryKind::AI;
    if (k == "tool") return EntryKind::Tool;
    if (k == "bus") return EntryKind::Bus;
    return EntryKind::Notice;
}
merge::Line lineOf(const JsonValue& l) {
    return merge::Line{str(l, "label"), static_cast<std::uint64_t>(num(l, "ms")), kindOf(str(l, "kind")), str(l, "text"),
                       flag(l, "queued")};
}

bool same(const JsonValue& a, const JsonValue& b) { return dump_json(a) == dump_json(b); }

// Every key the case expects, equal; keys it does not name are not checked.
bool subset(const JsonValue& expect, const JsonValue& got, std::string& why) {
    for (const auto& [k, v] : expect.object_val) {
        const JsonValue* g = got.find(k);
        if (!g || !same(v, *g)) {
            why += " " + k + ": expected " + dump_json(v) + " got " + (g ? dump_json(*g) : std::string("(none)"));
            return false;
        }
    }
    return true;
}

JsonValue format(const JsonValue& in) {
    const std::string fn = str(in, "fn");
    JsonValue out = JsonValue::make_object();
    if (fn == "label") out.set("text", jstr(merge::label(str(in, "ai"), static_cast<nexus::sync::SessionId>(num(in, "id")))));
    else if (fn == "labelled")
        out.set("id", JsonValue::make_int(static_cast<std::int64_t>(merge::labelled(str(in, "ai"), str(in, "text")))));
    else if (fn == "bubble") out.set("text", jstr(merge::bubbleText(strings(in.find("labels")), flag(in, "close_all"))));
    else if (fn == "bubble_labels") {
        bool closeAll = false;
        const auto labels = merge::bubbleLabels(str(in, "text"), &closeAll);
        out.set("labels", jarr(labels));
        out.set("close_all", JsonValue::make_bool(closeAll));
    } else if (fn == "opening")
        out.set("text", jstr(merge::opening(str(in, "ai"), static_cast<nexus::sync::SessionId>(num(in, "made")),
                                            strings(in.find("labels")), str(in, "summary"))));
    else if (fn == "lowered") out.set("text", jstr(merge::lowered(str(in, "text"))));
    else if (fn == "render") out.set("text", jstr(merge::render(lineOf(*in.find("line")))));
    else if (fn == "interleave") {
        std::vector<merge::Stream> streams;
        for (const auto& s : in.find("streams")->array_val) {
            merge::Stream st;
            st.label = str(s, "label");
            for (const auto& e : s.find("entries")->array_val) {
                bool closed = true;
                e.get_bool("closed", closed);
                auto entry = std::make_shared<nexus::sync::SessionEntry>();
                entry->kind = kindOf(str(e, "kind"));
                entry->text = str(e, "text");
                entry->closed = closed;
                st.entries.push_back(entry);
            }
            for (const auto& m : s.find("ms")->array_val) st.ms.push_back(static_cast<std::uint64_t>(m.int_val));
            st.queued = strings(s.find("queued"));
            streams.push_back(std::move(st));
        }
        JsonValue lines = JsonValue::make_array();
        for (const auto& l : merge::interleave(streams)) {
            JsonValue o = JsonValue::make_object();
            o.set("label", jstr(l.label));
            o.set("ms", JsonValue::make_int(static_cast<std::int64_t>(l.ms)));
            o.set("text", jstr(l.text));
            o.set("queued", JsonValue::make_bool(l.queued));
            lines.array_val.push_back(std::move(o));
        }
        out.set("lines", std::move(lines));
    } else if (fn == "within") {
        std::vector<merge::Line> lines;
        for (const auto& l : in.find("lines")->array_val) lines.push_back(lineOf(l));
        std::size_t left = 0;
        out.set("text", jstr(merge::within(lines, static_cast<std::size_t>(num(in, "budget")), &left)));
        out.set("left", JsonValue::make_int(static_cast<std::int64_t>(left)));
    } else if (fn == "summary_prompt")
        out.set("text", jstr(merge::summaryPrompt(str(in, "ai"), strings(in.find("labels")), str(in, "transcript"),
                                                  static_cast<std::size_t>(num(in, "left")))));
    return out;
}

JsonValue choice(const JsonValue& in) {
    std::optional<merge::Ranking> ranking;
    if (const JsonValue* r = in.find("ranking"); r && r->is_object())
        ranking = merge::Ranking{strings(r->find("models")), strings(r->find("efforts")), strings(r->find("variants")),
                                 str(*r, "default_model"), str(*r, "default_effort")};
    std::vector<merge::Setting> settings;
    for (const auto& s : in.find("settings")->array_val) settings.push_back({str(s, "label"), str(s, "model"), str(s, "effort")});
    merge::Catalog cat;
    if (const JsonValue* c = in.find("catalog")) {
        cat.defaultModel = str(*c, "default");
        cat.order = strings(c->find("order"));
        if (const JsonValue* m = c->find("resolved"))
            for (const auto& [k, v] : m->object_val) cat.resolved[k] = v.string_val;
        if (const JsonValue* m = c->find("efforts"))
            for (const auto& [k, v] : m->object_val) cat.efforts[k] = strings(&v);
    }
    const merge::Choice ch = merge::highest(str(in, "harness"), ranking, settings, cat);
    JsonValue out = JsonValue::make_object();
    out.set("ok", JsonValue::make_bool(ch.ok));
    out.set("model", jstr(ch.model));
    out.set("effort", jstr(ch.effort));
    out.set("why", jstr(ch.why));
    out.set("note", jstr(ch.note));
    return out;
}

bool run(const JsonValue& c, std::string& why) {
    std::vector<nexus::sync::SessionId> sources;
    for (const auto& s : c.find("input")->find("sources")->array_val) sources.push_back(static_cast<nexus::sync::SessionId>(s.int_val));
    merge::Run r(sources, flag(*c.find("input"), "fresh"));
    int n = 0;
    for (const auto& step : c.find("steps")->array_val) {
        ++n;
        const std::string op = str(step, "op");
        merge::Effects e;
        if (op == "tick") {
            std::vector<std::int64_t> busy;
            for (const auto& b : step.find("busy")->array_val) busy.push_back(b.int_val);
            e = r.tick([&](nexus::sync::SessionId id) {
                return std::find(busy.begin(), busy.end(), static_cast<std::int64_t>(id)) != busy.end();
            });
        } else if (op == "summarized") e = r.summarized(flag(step, "ok"));
        else if (op == "fail") e = r.fail();
        else if (op == "restarted") r.restarted();
        else if (op == "make_fresh") r.makeFresh();
        else if (op == "gone") r.gone(static_cast<nexus::sync::SessionId>(num(step, "id")));
        else if (op == "loaded_back") r.loadedBack(static_cast<nexus::sync::SessionId>(num(step, "id")));
        JsonValue got = JsonValue::make_object();
        got.set("archive", jids(e.archive));
        got.set("load", jids(e.load));
        got.set("summarize", JsonValue::make_bool(e.summarize));
        got.set("open", JsonValue::make_bool(e.open));
        got.set("failed", JsonValue::make_bool(e.failed));
        got.set("phase", jstr(merge::phaseName(r.phase())));
        got.set("passes", JsonValue::make_int(r.passes()));
        got.set("archived", jids(r.archived()));
        got.set("back", jids(r.back()));
        got.set("fresh", JsonValue::make_bool(r.fresh()));
        std::string w;
        if (!subset(*step.find("expect"), got, w)) {
            why = "step " + std::to_string(n) + " (" + op + "):" + w;
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: verify_v1_pure cases.json\n");
        return 2;
    }
    std::ifstream f(argv[1], std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    JsonValue doc;
    std::string why;
    if (!parse_json(ss.str(), doc, why, false, 16u << 20)) {
        std::fprintf(stderr, "cases.json: %s\n", why.c_str());
        return 2;
    }
    int checked = 0, failed = 0;
    for (const auto& c : doc.find("cases")->array_val) {
        const std::string kind = str(c, "kind"), id = str(c, "id");
        std::string w;
        bool ok = true;
        if (kind == "format") ok = subset(*c.find("expect"), format(*c.find("input")), w);
        else if (kind == "choice") ok = subset(*c.find("expect"), choice(*c.find("input")), w);
        else if (kind == "run") ok = run(c, w);
        else continue;
        ++checked;
        if (!ok) {
            ++failed;
            std::printf("MISMATCH %s:%s\n", id.c_str(), w.c_str());
        }
    }
    std::printf("v1 pure cases: %d checked, %d mismatched\n", checked, failed);
    return failed == 0 && checked > 0 ? 0 : 1;
}
