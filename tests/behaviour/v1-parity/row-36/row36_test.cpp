// v1-parity acceptance, PORTS row 36 (v1.0.21-1.0.25; PRs #1039, #1048, #1032, #1055, #1023, #990): the prompt and the
// transcript as v1 left them, driven through v2's A11 window (app/window) with the data in
// tests/fixtures/v1-parity/row-36/ (its README cites the v1 source of every case).
//
// Each case prints PASS, FAIL (v2 answers otherwise) or MISSING (v2 has no entry point for it yet). The run fails on any
// FAIL or MISSING. Where v2 has no API, the case is bound to the entry point the port is expected to add, found by name
// at compile time (argument-dependent lookup in nexus::app::window), so this file builds on v2 today and starts driving
// the port the moment it lands. The entry points, all in nexus::app::window:
//
//   paste_into_draft(DraftState& draft, std::string_view text, bool paste_as_quote, bool paste_link_plain)
//       text pasted (or dropped) into an AI tab's prompt at draft.caret; draft.text and draft.caret after it.
//   knight_rider_shares_person_row(const KnightRiderLayout& strip, bool last_is_person, bool pending,
//                                  bool after_transcript) -> bool
//       whether the bar shares its row with the person's bubbles (v1 !ownLine && (lastIsPerson || pending)).
//   parse_transcript_markdown(entry_id, markdown, from_person, queued_or_held, bool person_headings_as_prompt)
//       the 4-argument form is v2's today; person_headings "as_prompt" is its default.
//   is_nexus_command(const ChromeConfig& config, std::string_view draft) -> bool
//
// Pure logic and the repository's own sources: no clock, no sockets, no network.
#include "chrome.h"
#include "transcript.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef V1_PARITY_FIXTURES
#error "V1_PARITY_FIXTURES must name tests/fixtures/v1-parity/row-36"
#endif
#ifndef NEXUS_SOURCE_DIR
#error "NEXUS_SOURCE_DIR must name the repository root"
#endif

using namespace nexus::app::window;

namespace {

// PASS is a held check, FAIL and MISSING (no v2 entry point yet) a failed one, each in the case of its row id;
// SKIP is not counted.
void result(const std::string& id, const char* verdict, const std::string& detail = {}) {
    std::printf("%-4s %-7s %s\n", id.c_str(), verdict, detail.c_str());
    if (std::string_view(verdict) == "SKIP") return;
    v1p::Case kase(id);
    CHECK_V1(std::string_view(verdict) == "PASS", std::string(verdict) + " " + detail);
}

std::string shown(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    if (out.size() > 80) out = out.substr(0, 77) + "...";
    return out + "\"";
}

// A fixture field: C escapes \n \r \t \\ , and <x*N> for N x's.
std::string unescape(const std::string& field) {
    static const std::regex repeat(R"(^<(.)\*([0-9]+)>$)");
    std::smatch m;
    if (std::regex_match(field, m, repeat)) return std::string(std::stoul(m[2].str()), m[1].str()[0]);
    std::string out;
    for (std::size_t i = 0; i < field.size(); ++i) {
        if (field[i] != '\\' || i + 1 == field.size()) { out += field[i]; continue; }
        const char e = field[++i];
        out += e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e;
    }
    return out;
}

// Rows of a fixture file, comments left out, each field unescaped. A row of the wrong width stops the run.
std::vector<std::vector<std::string>> rows(const char* name, std::size_t width) {
    const std::string path = std::string(V1_PARITY_FIXTURES) + "/" + name;
    std::ifstream in(path);
    SETUP(static_cast<bool>(in), "cannot read " + path);
    std::vector<std::vector<std::string>> out;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> fields;
        std::size_t at = 0;
        for (;;) {
            const auto tab = line.find('\t', at);
            fields.push_back(unescape(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at)));
            if (tab == std::string::npos) break;
            at = tab + 1;
        }
        SETUP(fields.size() == width, std::string(name) + ": row " + fields.front() + " has " +
                                          std::to_string(fields.size()) + " fields, want " + std::to_string(width));
        out.push_back(std::move(fields));
    }
    SETUP(!out.empty(), std::string(name) + ": no cases");
    return out;
}

std::string source(const char* path) {
    std::ifstream in(std::string(NEXUS_SOURCE_DIR) + "/" + path);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// ---- Entry points the port adds, found by argument-dependent lookup once declared (see the top of this file) ----

template <class D, class = void>
struct HasPaste : std::false_type {};
template <class D>
struct HasPaste<D, std::void_t<decltype(paste_into_draft(std::declval<D&>(), std::string_view(), true, true))>>
    : std::true_type {};

template <class D>
bool paste(D& draft, std::string_view text, bool asQuote, bool linkPlain) {
    if constexpr (HasPaste<D>::value) {
        (void)paste_into_draft(draft, text, asQuote, linkPlain);
        return true;
    } else {
        (void)draft; (void)text; (void)asQuote; (void)linkPlain;
        return false;
    }
}

template <class L, class = void>
struct HasShares : std::false_type {};
template <class L>
struct HasShares<L, std::void_t<decltype(bool(knight_rider_shares_person_row(std::declval<const L&>(), true, true, true)))>>
    : std::true_type {};

template <class L>
bool shares(const L& strip, bool lastIsPerson, bool pending, bool after, bool& out) {
    if constexpr (HasShares<L>::value) {
        out = bool(knight_rider_shares_person_row(strip, lastIsPerson, pending, after));
        return true;
    } else {
        (void)strip; (void)lastIsPerson; (void)pending; (void)after; (void)out;
        return false;
    }
}

template <class Id, class = void>
struct HasHeadingsSetting : std::false_type {};
template <class Id>
struct HasHeadingsSetting<Id, std::void_t<decltype(parse_transcript_markdown(std::declval<Id>(), std::string_view(),
                                                                             true, false, true))>>
    : std::true_type {};

template <class Id>
bool parseWithSetting(Id id, std::string_view md, bool fromPerson, bool asPrompt, std::vector<TranscriptBlock>& out) {
    if constexpr (HasHeadingsSetting<Id>::value) {
        out = parse_transcript_markdown(id, md, fromPerson, false, asPrompt);
        return true;
    } else {
        (void)id; (void)md; (void)fromPerson; (void)asPrompt; (void)out;
        return false;
    }
}

template <class C, class = void>
struct HasCommand : std::false_type {};
template <class C>
struct HasCommand<C, std::void_t<decltype(bool(is_nexus_command(std::declval<const C&>(), std::string_view())))>>
    : std::true_type {};

template <class C>
bool command(const C& config, std::string_view text, bool& out) {
    if constexpr (HasCommand<C>::value) {
        out = bool(is_nexus_command(config, text));
        return true;
    } else {
        (void)config; (void)text; (void)out;
        return false;
    }
}

// ---- #1039, #1048: paste as quote, a lone link plain ----

void pasteCases() {
    for (const auto& r : rows("paste.tsv", 10)) {
        const std::string& id = r[0];
        DraftState draft;
        draft.text = r[3];
        draft.caret = r[4] == "end" ? draft.text.size() : std::stoul(r[4]);
        draft.selection_anchor = draft.caret;
        if (!paste(draft, r[5], r[1] == "1", r[2] == "1")) {
            result(id, "MISSING", "no paste_into_draft in app/window (" + r[8] + ")");
            continue;
        }
        const std::string& want = r[6];
        const std::size_t wantCaret = r[7] == "end" ? want.size() : std::stoul(r[7]);
        if (draft.text == want && draft.caret == wantCaret) result(id, "PASS", r[8]);
        else result(id, "FAIL", "draft " + shown(draft.text) + " caret " + std::to_string(draft.caret) + ", want " +
                                    shown(want) + " caret " + std::to_string(wantCaret));
    }
}

// ---- #1032: a person's bubble draws headings as the prompt did ----

void headingCases() {
    for (const auto& r : rows("person_headings.tsv", 8)) {
        const std::string& id = r[0];
        const bool fromPerson = r[1] == "person";
        std::vector<TranscriptBlock> blocks;
        if (r[2] == "as_prompt") {
            blocks = parse_transcript_markdown(1, r[3], fromPerson, false);
        } else if (!parseWithSetting<std::uint64_t>(1, r[3], fromPerson, r[2] == "as_prompt", blocks)) {
            result(id, "MISSING", "no transcript_style.person_headings setting in parse_transcript_markdown");
            continue;
        }
        bool heading = false;
        for (const auto& b : blocks) heading = heading || b.kind == TranscriptBlockKind::Heading;
        std::string why;
        if (r[4] != "-" && blocks.size() != std::stoul(r[4]))
            why += "blocks " + std::to_string(blocks.size()) + " want " + r[4] + "; ";
        if (heading != (r[5] == "1")) why += std::string("heading ") + (heading ? "1" : "0") + " want " + r[5] + "; ";
        if (r[6] != "-" && (blocks.empty() || blocks.front().rendered_text != r[6]))
            why += "text " + shown(blocks.empty() ? std::string() : blocks.front().rendered_text) + " want " + shown(r[6]);
        if (why.empty()) result(id, "PASS");
        else {
            std::string got;
            for (const auto& b : blocks) got += " [" + std::to_string(int(b.kind)) + " " + shown(b.rendered_text) + "]";
            result(id, "FAIL", why + " got" + got);
        }
    }
}

// ---- #1055: nothing draws under the knight rider bar ----

void scannerRowCases() {
    for (const auto& r : rows("scanner_row.tsv", 7)) {
        const std::string& id = r[0];
        KnightRiderLayout strip;
        strip.above = r[4] == "1";
        bool got = false;
        if (!shares(strip, r[1] == "1", r[2] == "1", r[3] != "none", got)) {
            result(id, "MISSING", "no knight_rider_shares_person_row in app/window: the bar's row ignores what is drawn "
                                  "after the transcript (only KnightRiderLayout::above, by width)");
            continue;
        }
        const bool want = r[5] == "1";
        if (got == want) result(id, "PASS", r[3]);
        else result(id, "FAIL", std::string("shares ") + (got ? "1" : "0") + " want " + r[5] + " (" + r[3] + ")");
    }
}

// ---- #1023: the locked table for "/" lines, and the idle nudge ----

void slashCases() {
    const ChromeConfig config{};
    for (const auto& r : rows("slash_lines.tsv", 4)) {
        bool got = false;
        if (!command(config, r[1], got)) {
            result(r[0], "MISSING", "no is_nexus_command in app/window");
            continue;
        }
        if (got == (r[2] == "1")) result(r[0], "PASS", shown(r[1]));
        else result(r[0], "FAIL", shown(r[1]) + " command " + (got ? "1" : "0") + " want " + r[2]);
    }
}

void idleNudgeCases() {
    for (const auto& r : rows("idle_nudge.tsv", 5)) {
        KnightRiderBar bar;
        bar.set_row_width(600.0f);
        bar.apply_sync_cursor(nexus::app::sync::CursorState::Idle, 1);
        const AnimationPolicy anim{};
        for (int i = 0; i < 240; ++i) bar.tick(1.0 / 60, anim);    // settled: the grey cell
        const auto grey = bar.state().lamp_levels;
        std::string why;
        if (grey.size() != 1) why += "grey lamps " + std::to_string(grey.size()) + " want 1; ";
        const bool forwarded = bar.on_nudge(std::stoul(r[2]) > 0);
        if (forwarded != (r[3] == "1")) why += "forwarded a nudge with nothing queued; ";
        bar.tick(1.0 / 60, anim);
        const auto flash = bar.state().lamp_levels;
        if (flash.empty() || grey.empty() || !(flash[0] > grey[0])) why += "no flash on the frame after the press; ";
        float last = flash.empty() ? 0.0f : flash[0];
        for (int i = 0; i < 120; ++i) {
            bar.tick(1.0 / 60, anim);
            const auto& lamps = bar.state().lamp_levels;
            if (lamps.empty() || lamps[0] > last + 1e-6f) { why += "the flash rose again; "; break; }
            last = lamps[0];
        }
        if (bar.state().lamp_levels != grey) why += "not the grey it was after the flash; ";
        if (why.empty()) result(r[0], "PASS", r[1]);
        else result(r[0], "FAIL", r[1] + ": " + why);
    }
}

// ---- #990 and the stock settings of the row ----

// The number `pattern`'s first group captures in `text`, or -1 when it is not there.
double number(const std::string& text, const char* pattern) {
    std::smatch m;
    if (!std::regex_search(text, m, std::regex(pattern))) return -1;
    return std::stod(m[1].str());
}

void settingCases() {
    const std::string theme = source("scripts/views/theme.star");
    const std::string window = source("app/window/chrome.h") + source("app/window/chrome.cpp") +
                               source("app/window/transcript.h") + source("app/window/transcript.cpp") +
                               source("app/window/window_shell.h") + source("app/window/window_shell.cpp");
    SETUP(!theme.empty(), std::string("cannot read scripts/views/theme.star under ") + NEXUS_SOURCE_DIR);
    const std::string v2 = theme + window;
    for (const auto& r : rows("settings.tsv", 4)) {
        const std::string& id = r[0];
        if (id == "O01") {
            const double v = number(theme, R"("overlay_opacity"\s*:\s*([0-9.]+))");
            result(id, v == 1 ? "PASS" : "FAIL", "theme.star FIXED_CHROME overlay_opacity " + std::to_string(v));
        } else if (id == "O02") {
            const double v = number(theme, R"(get\("overlay_opacity",\s*([0-9.]+)\))");
            result(id, v == 1 ? "PASS" : "FAIL", "theme.star fallback overlay_opacity " + std::to_string(v));
        } else if (id == "O03") {
            const double v = number(window, R"([Oo]verlay_?[Oo]pacity\s*=\s*([0-9.]+)f?;)");
            if (v < 0) result(id, "SKIP", "app/window keeps no native overlay alpha (the theme's value is the one)");
            else result(id, v == 1 ? "PASS" : "FAIL", "app/window overlay alpha " + std::to_string(v));
        } else {
            // A stock value the port must declare where v2 keeps the window's settings (theme.star or app/window).
            static const std::vector<std::pair<const char*, const char*>> keys = {
                {"O04", R"((disconnected_outline_still"?\s*[:=]\s*(True|true)))"},
                {"O05", R"((person_headings"?\s*[:=]\s*"as_prompt"))"},
                {"O06", R"(transcript_style\.person_headings must be \\?"as_prompt\\?" or \\?"headings\\?")"},
                {"O07", R"((paste_as_quote"?\s*[:=]\s*(True|true)))"},
                {"O08", R"((paste_link_plain"?\s*[:=]\s*(True|true)))"},
            };
            const char* pattern = nullptr;
            for (const auto& [k, p] : keys)
                if (id == k) pattern = p;
            SETUP(pattern != nullptr, "settings.tsv row " + id + " has no check in this card");
            if (std::regex_search(v2, std::regex(pattern))) result(id, "PASS", r[1]);
            else result(id, "MISSING", r[1] + ": not in scripts/views/theme.star or app/window");
        }
    }
}

}  // namespace

int main() {
    v1p::card("v1_parity_row_36");
    // Paste, the nudge and the composer table are not v1s (row 4.5).
    v1p::expected_fail({
        {"P01", "paste, the nudge and the composer table are not v1s"},
        {"P02", "paste, the nudge and the composer table are not v1s"},
        {"P03", "paste, the nudge and the composer table are not v1s"},
        {"P04", "paste, the nudge and the composer table are not v1s"},
        {"P05", "paste, the nudge and the composer table are not v1s"},
        {"P06", "paste, the nudge and the composer table are not v1s"},
        {"P07", "paste, the nudge and the composer table are not v1s"},
        {"P08", "paste, the nudge and the composer table are not v1s"},
        {"P09", "paste, the nudge and the composer table are not v1s"},
        {"P10", "paste, the nudge and the composer table are not v1s"},
        {"P11", "paste, the nudge and the composer table are not v1s"},
        {"P12", "paste, the nudge and the composer table are not v1s"},
        {"P13", "paste, the nudge and the composer table are not v1s"},
        {"P14", "paste, the nudge and the composer table are not v1s"},
        {"P15", "paste, the nudge and the composer table are not v1s"},
        {"P16", "paste, the nudge and the composer table are not v1s"},
        {"P17", "paste, the nudge and the composer table are not v1s"},
        {"P18", "paste, the nudge and the composer table are not v1s"},
        {"P19", "paste, the nudge and the composer table are not v1s"},
        {"P20", "paste, the nudge and the composer table are not v1s"},
        {"P21", "paste, the nudge and the composer table are not v1s"},
        {"P22", "paste, the nudge and the composer table are not v1s"},
        {"H01", "paste, the nudge and the composer table are not v1s"},
        {"H02", "paste, the nudge and the composer table are not v1s"},
        {"H03", "paste, the nudge and the composer table are not v1s"},
        {"H04", "paste, the nudge and the composer table are not v1s"},
        {"H05", "paste, the nudge and the composer table are not v1s"},
        {"H06", "paste, the nudge and the composer table are not v1s"},
        {"H07", "paste, the nudge and the composer table are not v1s"},
        {"H08", "paste, the nudge and the composer table are not v1s"},
        {"H10", "paste, the nudge and the composer table are not v1s"},
        {"H11", "paste, the nudge and the composer table are not v1s"},
        {"H12", "paste, the nudge and the composer table are not v1s"},
        {"K01", "paste, the nudge and the composer table are not v1s"},
        {"K02", "paste, the nudge and the composer table are not v1s"},
        {"K03", "paste, the nudge and the composer table are not v1s"},
        {"K04", "paste, the nudge and the composer table are not v1s"},
        {"K05", "paste, the nudge and the composer table are not v1s"},
        {"K06", "paste, the nudge and the composer table are not v1s"},
        {"K07", "paste, the nudge and the composer table are not v1s"},
        {"K08", "paste, the nudge and the composer table are not v1s"},
        {"K09", "paste, the nudge and the composer table are not v1s"},
        {"K10", "paste, the nudge and the composer table are not v1s"},
        {"K11", "paste, the nudge and the composer table are not v1s"},
        {"K12", "paste, the nudge and the composer table are not v1s"},
        {"K13", "paste, the nudge and the composer table are not v1s"},
        {"K14", "paste, the nudge and the composer table are not v1s"},
        {"K15", "paste, the nudge and the composer table are not v1s"},
        {"S01", "paste, the nudge and the composer table are not v1s"},
        {"S02", "paste, the nudge and the composer table are not v1s"},
        {"S03", "paste, the nudge and the composer table are not v1s"},
        {"S04", "paste, the nudge and the composer table are not v1s"},
        {"S05", "paste, the nudge and the composer table are not v1s"},
        {"S06", "paste, the nudge and the composer table are not v1s"},
        {"S07", "paste, the nudge and the composer table are not v1s"},
        {"S08", "paste, the nudge and the composer table are not v1s"},
        {"S09", "paste, the nudge and the composer table are not v1s"},
        {"S10", "paste, the nudge and the composer table are not v1s"},
        {"S11", "paste, the nudge and the composer table are not v1s"},
        {"S12", "paste, the nudge and the composer table are not v1s"},
        {"O02", "paste, the nudge and the composer table are not v1s"},
        {"O04", "paste, the nudge and the composer table are not v1s"},
        {"O05", "paste, the nudge and the composer table are not v1s"},
        {"O06", "paste, the nudge and the composer table are not v1s"},
        {"O07", "paste, the nudge and the composer table are not v1s"},
        {"O08", "paste, the nudge and the composer table are not v1s"},
    });
    pasteCases();
    headingCases();
    scannerRowCases();
    slashCases();
    idleNudgeCases();
    settingCases();
    return v1p::finish();
}
