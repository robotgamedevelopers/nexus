// v1-parity acceptance, PORTS row 46 (v1.0.23, main PR #1029): a session's output window state goes with the session.
//
// Drives v2's window (A11 WindowShell, app/window/) with the fixture tests/fixtures/v1-parity/row-46/cases.txt, which
// is v1's behaviour as data (see its README). Each case starts a fresh window with one AI tab; "show <sid>" makes the
// tab show that session; each "expect" reads what the window holds for the tab now, for the session the tab shows
// (TabState::session_id, v2's own notion of the shown session).
//
// Session changes use the live roster. Find runs through the keyboard and committed-text paths.
// Every case runs and the summary names each failing step. Exit 0 only when every case passes.
//
// Usage: v1parity_row46 [path/to/cases.txt]   (default: NEXUS_ROW46_FIXTURE, set by CMake)

#include "window.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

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
        ok_ = shell_.open_tab(std::move(t)).is_ok() &&
              shell_.set_tab_sessions(kTab, {kFirstSession, 102}).is_ok() &&
              shell_.select_tab(kTab, 0.0).is_ok();
        (void)shell_.render_active_frame();
    }

    bool opened() const { return ok_; }

    std::uint64_t shown() const {
        const TabState* t = shell_.tab_strip().find_tab(kTab);
        return t ? t->session_id : 0;
    }

    Got show(std::uint64_t sid) {
        if (!shell_.select_session(kTab, sid, 0.0).is_ok()) return lacks("a selectable live session");
        (void)shell_.render_active_frame();
        return ok();
    }

    Got scroll_to(float px) {
        transcript().set_scroll_y(px);
        return ok();
    }

    Got scroll_to_end() {
        transcript().jump_to_latest();
        return ok();
    }

    Got scroll() {
        const auto& tx = transcript();
        return ok(tx.following_latest() ? "at_end" : fmt_px(tx.scroll_y()));
    }

    Got open_find(const std::string& query) {
        KeyEvent event{};
        event.key = KeyCode::CharF;
        event.mac_mode = true;
        event.super_or_cmd = true;
        (void)shell_.key_press(event, 0.0);
        if (!shell_.active_transcript_find() || !shell_.insert_committed_text(query, 0.0))
            return lacks("a Find field accepting text");
        return ok();
    }

    Got close_find() {
        KeyEvent event{};
        event.key = KeyCode::Escape;
        (void)shell_.key_press(event, 0.0);
        return ok();
    }

    Got find() const {
        const auto* bar = shell_.active_transcript_find();
        return ok(bar ? bar->search.query() : "closed");
    }

    Got open_details(std::size_t entry) {
        transcript().set_details_open(entry, true);
        return ok();
    }

    Got details() {
        std::string entries;
        for (auto entry : transcript().open_details()) {
            if (!entries.empty()) entries += ',';
            entries += std::to_string(entry);
        }
        return ok(entries.empty() ? "none" : entries);
    }

    Got set_anchor(std::size_t entry) {
        transcript().set_hide_anchor(entry);
        return ok();
    }

    Got anchor() {
        const auto entry = transcript().hide_anchor();
        return ok(entry ? std::to_string(*entry) : "none");
    }

    Got type_draft(const std::string& text) {
        DraftState& d = shell_.draft_for_session(shown());
        d.text = text;
        d.caret = d.selection_anchor = text.size();
        return ok();
    }
    Got draft() {
        DraftState& d = shell_.draft_for_session(shown());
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
    Got selection() {
        const TranscriptSelection& s = shell_.selection_for_session(shown());
        if (!s.active) return ok("none");
        return ok(std::to_string(s.start_block) + "-" + std::to_string(s.end_block));
    }

private:
    SessionTranscript& transcript() { return shell_.transcript_for_session(shown()); }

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
        if (!w->opened()) fail(line, "case " + name, "could not open the AI tab");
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
#ifdef NEXUS_ROW46_FIXTURE
    std::string path = NEXUS_ROW46_FIXTURE;
#else
    std::string path = "tests/fixtures/v1-parity/row-46/cases.txt";
#endif
    if (argc == 2) path = argv[1];
    std::ifstream in(path);
    if (!in) {
        std::fprintf(stderr, "row-46: cannot read fixture %s\n", path.c_str());
        return 2;
    }
    Runner r;
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (const auto hash = line.find('#'); hash != std::string::npos) line.erase(hash);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\r' || line.back() == '\t')) line.pop_back();
        if (line.empty()) continue;
        if (!r.step(n, line)) {
            std::fprintf(stderr, "row-46: fixture line %d not understood: %s\n", n, line.c_str());
            return 2;
        }
    }
    if (r.cases.empty()) {
        std::fprintf(stderr, "row-46: no cases in %s\n", path.c_str());
        return 2;
    }
    for (const auto& c : r.cases) {
        bool failed = false;
        for (const auto& fc : r.failed_cases) failed = failed || fc == c;
        std::printf("%s %s\n", failed ? "FAIL" : "PASS", c.c_str());
    }
    for (const auto& f : r.failures)
        std::printf("  %s:%d  %s  -> %s\n", f.kase.c_str(), f.line, f.step.c_str(), f.why.c_str());
    std::printf("row-46: %zu of %zu cases pass\n", r.cases.size() - r.failed_cases.size(), r.cases.size());
    return r.failed_cases.empty() ? 0 : 1;
}
