// v1-parity acceptance, PORTS row 46 (v1.0.23, main PR #1029): a session's output window state goes with the session.
//
// Drives v2's window (A11 WindowShell, app/window/) with the fixture tests/fixtures/v1-parity/row-46/cases.txt, which
// is v1's behaviour as data (see its README). Each case starts a fresh window with one AI tab; "show <sid>" makes the
// tab show that session; each "expect" reads what the window holds for the tab now, for the session the tab shows
// (TabState::session_id, v2's own notion of the shown session).
//
// Where v2 has no surface for a piece of the behaviour (the find bar's open state per session, open details, the
// hide-mode anchor, following at the end), the step fails with "v2 lacks: ...", which is the point of the test: it is
// expected to fail on v2 until the row is ported. It never aborts on the first failure: every case runs and the
// summary names each failing step. Exit 0 only when every case passes.
//
// Usage: v1parity_row46 [path/to/cases.txt]   (default: NEXUS_ROW46_FIXTURE, set by CMake)

#include "window.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace store_ns = nexus::app::store;
using namespace nexus::app::window;

namespace {

constexpr std::uint64_t kTab = 1;
constexpr std::uint64_t kFirstSession = 101;

// What a step or an observation gives back: a value, or why v2 cannot do it.
struct Got {
    std::optional<std::string> value;
    std::string lacks;  // set when v2 has no surface for it
};

Got lacks(std::string why) { return Got{std::nullopt, std::move(why)}; }
Got ok(std::string v = {}) { return Got{std::move(v), {}}; }

std::string fmt_px(float px) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%g", static_cast<double>(px));
    return buf;
}

// The adapter: v1's verbs, carried out on v2's WindowShell with only its public surface.
class V2Window {
public:
    V2Window() : shell_(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, /*lock_enabled=*/false) {
        TabState t;
        t.tab_id = kTab;
        t.session_id = kFirstSession;
        t.group = TabGroup::Ai;
        t.title = "Wren";
        ok_ = shell_.open_tab(std::move(t)).is_ok() && shell_.select_tab(kTab, 0.0).is_ok();
        (void)shell_.render_active_frame();
    }

    bool opened() const { return ok_; }

    std::uint64_t shown() const {
        const TabState* t = shell_.tab_strip().find_tab(kTab);
        return t ? t->session_id : 0;
    }

    // The session menu's pick: v2 has no verb for it, so the tab's session is set and a frame is drawn, which is
    // where v1 follows the switch (Builder::followSession runs in the frame's build).
    Got show(std::uint64_t sid) {
        TabState* t = shell_.tab_strip().find_tab_mut(kTab);
        if (t == nullptr) return lacks("the AI tab is gone");
        t->session_id = sid;
        (void)shell_.render_active_frame();
        return ok();
    }

    Got scroll_to(float px) {
        shell_.transcript_for_session(shown()).set_scroll_y(px);
        return ok();
    }

    Got scroll_to_end() {
        return lacks("a following (at-end) scroll state; SessionTranscript::scroll_y is only a top offset clamped >= 0");
    }

    Got scroll() const {
        const SessionTranscript* tx = shell_.find_transcript_for_session(shown());
        const float y = tx ? tx->scroll_y() : 0.0f;
        // v2 cannot say "at its end, following"; report the offset it holds, so an at_end expectation fails with it.
        return Got{fmt_px(y), "a following (at-end) scroll state"};
    }

    // The find bar: v2 holds one window-wide query (WindowShell::find_query_), reachable only through the handover
    // state, and no open/closed flag. Read most generously: open iff the query is non-empty.
    Got open_find(const std::string& query) { return set_find(query); }
    Got close_find() { return set_find(std::string()); }
    Got find() const {
        WindowHandoverState st;
        if (!handover(st)) return lacks("a readable handover state");
        return ok(st.find_query.empty() ? "closed" : st.find_query);
    }

    Got open_details(std::size_t) { return lacks("open details of transcript entries (v1 View::openDetails)"); }
    Got details() const { return lacks("open details of transcript entries (v1 View::openDetails)"); }

    Got set_anchor(std::size_t) { return lacks("a per-session hide-mode anchor (v1 View::hideAnchors / SessionOutput::anchor)"); }
    Got anchor() const { return lacks("a per-session hide-mode anchor (v1 View::hideAnchors / SessionOutput::anchor)"); }

    Got type_draft(const std::string& text) {
        DraftState& d = shell_.draft_for_session(shown());
        d.text = text;
        d.caret = d.selection_anchor = text.size();
        return ok();
    }
    Got draft() const {
        // draft_for_session is non-const; the shell's map is keyed by session as v1's draft swap is.
        DraftState& d = const_cast<WindowShell&>(shell_).draft_for_session(shown());
        return ok(d.text.empty() ? "empty" : d.text);
    }

    Got select(std::size_t a, std::size_t b) {
        TranscriptSelection& s = shell_.selection_for_session(shown());
        s.active = true;
        s.start_block = a;
        s.start_char = 0;
        s.end_block = b;
        s.end_char = 0;
        return ok();
    }
    Got selection() const {
        const TranscriptSelection& s = const_cast<WindowShell&>(shell_).selection_for_session(shown());
        if (!s.active) return ok("none");
        return ok(std::to_string(s.start_block) + "-" + std::to_string(s.end_block));
    }

private:
    bool handover(WindowHandoverState& st) const {
        const store_ns::Bytes blob = shell_.save_handover();
        return decode_window_handover(store_ns::ByteSpan(blob), st).is_ok();
    }

    Got set_find(const std::string& query) {
        WindowHandoverState st;
        if (!handover(st)) return lacks("a readable handover state");
        st.find_query = query;
        const store_ns::Bytes blob = encode_window_handover(st);
        if (!shell_.restore_handover(store_ns::ByteSpan(blob)).is_ok()) return lacks("a writable find query");
        return ok();
    }

    WindowShell shell_;
    bool ok_ = false;
};

struct Failure {
    std::string kase;
    int line = 0;
    std::string step;
    std::string why;
};

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

// The rest of the line after the first `n` fields, as typed (a draft or query may hold spaces).
std::string rest(const std::string& line, std::size_t n) {
    std::size_t at = 0;
    for (std::size_t i = 0; i < n; ++i) {
        at = line.find(' ', at);
        if (at == std::string::npos) return {};
        ++at;
    }
    return line.substr(at);
}

struct Runner {
    std::vector<Failure> failures;
    std::vector<std::string> cases;
    std::string kase;
    bool case_failed = false;
    std::vector<std::string> failed_cases;
    std::optional<V2Window> w;

    void fail(int line, const std::string& step, const std::string& why) {
        failures.push_back({kase, line, step, why});
        if (!case_failed) failed_cases.push_back(kase);
        case_failed = true;
    }

    void begin(const std::string& name, int line) {
        kase = name;
        case_failed = false;
        cases.push_back(name);
        w.emplace();
        SETUP(w->opened(), "case " + name + " (line " + std::to_string(line) + "): could not open the AI tab");
    }

    void act(int line, const std::string& step, const Got& g) {
        if (!g.value) fail(line, step, "v2 lacks: " + g.lacks);
    }

    void expect(int line, const std::string& step, const std::string& want, const Got& g) {
        if (!g.value) {
            fail(line, step, "v2 lacks: " + g.lacks);
        } else if (*g.value != want) {
            std::string why = "want '" + want + "', v2 shows '" + *g.value + "'";
            if (want == "at_end" && !g.lacks.empty()) why += " (v2 lacks: " + g.lacks + ")";
            fail(line, step, why);
        }
    }

    bool step(int n, const std::string& line) {
        const auto f = split(line);
        if (f.empty()) return true;
        const std::string& verb = f[0];
        if (verb == "case" && f.size() == 2) {
            begin(f[1], n);
            return true;
        }
        if (!w) return false;
        if (verb == "show" && f.size() == 2) {
            act(n, line, w->show(std::stoull(f[1])));
        } else if (verb == "scroll_to" && f.size() == 2) {
            act(n, line, w->scroll_to(std::stof(f[1])));
        } else if (verb == "scroll_to_end" && f.size() == 1) {
            act(n, line, w->scroll_to_end());
        } else if (verb == "open_find" && f.size() >= 2) {
            act(n, line, w->open_find(rest(line, 1)));
        } else if (verb == "close_find" && f.size() == 1) {
            act(n, line, w->close_find());
        } else if (verb == "open_details" && f.size() == 2) {
            act(n, line, w->open_details(std::stoul(f[1])));
        } else if (verb == "set_anchor" && f.size() == 2) {
            act(n, line, w->set_anchor(std::stoul(f[1])));
        } else if (verb == "type_draft" && f.size() >= 2) {
            act(n, line, w->type_draft(rest(line, 1)));
        } else if (verb == "select" && f.size() == 3) {
            act(n, line, w->select(std::stoul(f[1]), std::stoul(f[2])));
        } else if (verb == "expect" && f.size() >= 3) {
            const std::string& what = f[1];
            const std::string want = rest(line, 2);
            if (what == "scroll") expect(n, line, want, w->scroll());
            else if (what == "find") expect(n, line, want, w->find());
            else if (what == "details") expect(n, line, want, w->details());
            else if (what == "anchor") expect(n, line, want, w->anchor());
            else if (what == "draft") expect(n, line, want, w->draft());
            else if (what == "selection") expect(n, line, want, w->selection());
            else return false;
        } else {
            return false;
        }
        return true;
    }
};

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1parity_row46");
    // Output window state does not go with the session (row 4.4).
    v1p::expected_fail({
        {"never_shown_defaults", "output window state does not go with the session"},
        {"round_trip_v1_test", "output window state does not go with the session"},
        {"each_keeps_its_own", "output window state does not go with the session"},
        {"find_closed_where_none", "output window state does not go with the session"},
        {"close_find_is_per_session", "output window state does not go with the session"},
        {"following_comes_back_following", "output window state does not go with the session"},
        {"hide_anchor_per_session", "output window state does not go with the session"},
        {"selection_not_kept", "output window state does not go with the session"},
    });
#ifdef NEXUS_ROW46_FIXTURE
    std::string path = NEXUS_ROW46_FIXTURE;
#else
    std::string path = "tests/fixtures/v1-parity/row-46/cases.txt";
#endif
    if (argc == 2) path = argv[1];
    std::ifstream in(path);
    SETUP(static_cast<bool>(in), "row-46: cannot read fixture " + path);
    {
    Runner r;
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (const auto hash = line.find('#'); hash != std::string::npos) line.erase(hash);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r' || line.back() == '\t')) line.pop_back();
        if (line.empty()) continue;
        SETUP(r.step(n, line), "row-46: fixture line " + std::to_string(n) + " not understood: " + line);
    }
    SETUP(!r.cases.empty(), "row-46: no cases in " + path);
    // Each case is one counted check: it holds when none of its steps differs from v1.
    for (const auto& c : r.cases) {
        std::string why;
        for (const auto& f : r.failures)
            if (f.kase == c) why += "\n  " + f.kase + ":" + std::to_string(f.line) + "  " + f.step + "  -> " + f.why;
        v1p::Case one(c);
        CHECK_V1(why.empty(), "steps differ from v1:" + why);
    }
    }  // the window is torn down before the PARITY line
    return v1p::finish();
}
