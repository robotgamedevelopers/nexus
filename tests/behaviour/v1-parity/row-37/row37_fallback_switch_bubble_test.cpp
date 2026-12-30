// v1-parity acceptance, PORTS row 37 (v1.0.72, #1837): an automatic model fallback (out of Fable credits) shows in
// the light blue switch bubble, as "Switched to Opus. Out of Fable credits".
//
// Drives v2's homes for the row with the fixture in tests/fixtures/v1-parity/row-37/ (README there cites main's
// source lines for each case):
//   - window: app/window/transcript.{h,cpp} SessionTranscript (entries in through restore_handover, the one public
//     path that takes a whole TranscriptEntry; out through visible_entries and rendered_blocks), HideModeConfig;
//   - sync:   app/sync/session_cursor.{h,cpp} SyncedTranscriptEntry encode/decode (the switch marker must survive);
//   - look:   scripts/views/theme.star (switch bubble fill, outline, ink);
//   - server: v1's Hub::switchModelAfterLimit words and notification (no v2 counterpart exists to call; reported).
//
// The switch marker is named account_email_end, the name v2 already uses for it in app/migration/v1_types.h. The test
// detects it on TranscriptEntry and SyncedTranscriptEntry at compile time, so it builds against v2 today and its
// switch cases go green once the port adds the field and draws TranscriptBlockKind::SwitchBubble.
//
// Usage: row37_fallback_switch_bubble_test <fixture dir> <repo root>. Exit 0 when every case passes, 1 otherwise.
// Expected on v2 at 2542e007f: FAIL (see the fixture README, "Expected status on v2").

#include "transcript.h"
#include "session_cursor.h"
#include "../common/v1_check.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace win = nexus::app::window;
namespace sy = nexus::app::sync;

namespace {

// One counted check; its case is the fixture id, the first word of id.
void report(const std::string& id, bool ok, const std::string& why) {
    v1p::Case kase(id.substr(0, id.find(' ')));
    if (CHECK_V1(ok, id + (why.empty() ? "" : ": " + why))) std::printf("PASS %s%s%s\n", id.c_str(), why.empty() ? "" : ": ", why.c_str());
}

std::vector<std::vector<std::string>> read_tsv(const std::string& path) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::string col;
        std::istringstream ls(line);
        while (std::getline(ls, col, '\t')) cols.push_back(col);
        if (!line.empty() && line.back() == '\t') cols.emplace_back();
        rows.push_back(std::move(cols));
    }
    return rows;
}

std::vector<std::string> split_bar(const std::string& s) {
    std::vector<std::string> out;
    if (s == "-" || s.empty()) return out;
    std::string part;
    std::istringstream ss(s);
    while (std::getline(ss, part, '|')) out.push_back(part);
    return out;
}

// ---- compile-time detection of the switch marker (C++17) ----

template <typename T, typename = void>
struct has_marker : std::false_type {};
template <typename T>
struct has_marker<T, std::void_t<decltype(std::declval<T&>().account_email_end)>> : std::true_type {};

template <typename T>
bool set_marker(T& e, std::uint32_t marker) {
    if constexpr (has_marker<T>::value) {
        e.account_email_end = marker;
        return true;
    } else {
        (void)e;
        return marker == 0;  // an unmarked entry needs no field
    }
}

template <typename T>
std::uint32_t get_marker(const T& e) {
    if constexpr (has_marker<T>::value) return static_cast<std::uint32_t>(e.account_email_end);
    else return 0;
}

// ---- v1's server words (src/sync/hub.cpp:342-351, 5537-5568 at 01058c7a), to check the fixture is v1's ----

std::string cap(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
    return s;
}

struct V1Switch {
    std::string words, notification, model, effort;
    std::uint32_t marker = 0;
};

V1Switch v1_switch_model_after_limit(const std::vector<std::string>& c) {
    const std::string& harness = c[1];
    const std::string& ai = c[2];
    const std::string& model = c[3];
    const std::string& effort = c[4];
    const bool pending = c[5] == "1";
    const std::string& after = c[6];
    V1Switch r{"-", "-", model, effort, 0};
    if (!pending || harness != "claude") return r;
    if (after.empty() || after == model) return r;
    const std::string was = model.empty() ? std::string("Fable") : cap(model);
    const std::string destination = cap(after) + ". Out of " + was + " credits";
    r.words = "Switched to " + destination;
    r.marker = 12;  // kAccountSwitchPrefix.size()
    r.notification = cap(ai) + " switched to " + destination;
    r.model = after;
    return r;
}

// ---- server cases ----

void server_cases(const std::string& dir) {
    const auto rows = read_tsv(dir + "/server-cases.tsv");
    SETUP(!rows.empty(), "server-cases.tsv: fixture missing or empty");
    for (const auto& c : rows) {
        SETUP(c.size() >= 12, (c.empty() ? "S?" : c[0]) + ": malformed fixture row");
        const V1Switch v1 = v1_switch_model_after_limit(c);
        const bool fixture_is_v1 = v1.words == c[7] && std::to_string(v1.marker) == c[8] && v1.notification == c[9] &&
                                   v1.model == c[10] && v1.effort == c[11];
        SETUP(fixture_is_v1, c[0] + ": fixture disagrees with v1's Hub::switchModelAfterLimit");
        // v2 has no server step that, at a model limit with switch_model_after_limit true, moves the session to
        // model_after_limit and commits the marked notice (app/drivers/credits.cpp only refuses a start while
        // model_limit_pending). Refusal cases (no switch) hold on v2 trivially; switch cases are missing.
        if (c[7] == "-") report(c[0], true, "no switch, as v1");
        else report(c[0], false, "v2 lacks the automatic model switch after a model limit: expected \"" + c[7] +
                                  "\" (marker " + c[8] + ") and notification \"" + c[9] + "\"");
    }
}

// ---- window cases ----

void window_cases(const std::string& dir) {
    const auto rows = read_tsv(dir + "/window-cases.tsv");
    SETUP(!rows.empty(), "window-cases.tsv: fixture missing or empty");
    for (const auto& c : rows) {
        SETUP(c.size() >= 8, (c.empty() ? "W?" : c[0]) + ": malformed fixture row");
        const std::string& id = c[0];
        const std::string& kind = c[1];
        const std::string& text = c[2];
        const auto marker = static_cast<std::uint32_t>(std::stoul(c[3]));
        const bool hide = c[4] == "1";
        const std::string& expect = c[6];
        const std::string& line = c[7];

        win::TranscriptEntry e;
        e.entry_id = 1;
        e.kind = kind == "ai" ? win::TranscriptEntryKind::Ai :
                 kind == "person" ? win::TranscriptEntryKind::Person : win::TranscriptEntryKind::Notice;
        e.closed = true;
        e.text = text;
        // A case v1 draws as no switch (a bad marker, an AI entry) runs unmarked where v2 has no marker field: its
        // outcome is the same either way. A switch case cannot be expressed without the field.
        if (!set_marker(e, marker) && expect == "switch") {
            report(id, false, "v2's window TranscriptEntry carries no switch marker (account_email_end) to mark this entry");
            continue;
        }
        win::TranscriptHandoverState st;
        st.next_id = 2;
        st.entries.push_back(e);
        win::SessionTranscript tx;
        tx.restore_handover(st);

        win::HideModeConfig cfg;
        cfg.enabled = hide;
        cfg.notice_fragments = split_bar(c[5]);
        const auto visible = tx.visible_entries(cfg);
        if (expect == "hidden") {
            report(id, visible.empty(), visible.empty() ? "" : "shown, v1 hides it");
            continue;
        }
        if (visible.size() != 1) {
            report(id, false, expect == "switch" ? "switch notice hidden by the profile; v1 always shows a switch"
                                                 : "entry hidden; v1 shows it");
            continue;
        }
        const auto blocks = tx.rendered_blocks();
        if (blocks.size() != 1) {
            report(id, false, "expected one block, got " + std::to_string(blocks.size()));
            continue;
        }
        const auto& b = blocks[0];
        if (expect == "switch") {
            const bool ok = b.kind == win::TranscriptBlockKind::SwitchBubble && b.rendered_text == line;
            report(id, ok, ok ? "" : "expected SwitchBubble \"" + line + "\", got kind " +
                                     std::to_string(static_cast<int>(b.kind)) + " \"" + b.rendered_text + "\"");
        } else if (expect == "notice") {
            const bool ok = b.kind == win::TranscriptBlockKind::Notice && b.rendered_text == line;
            report(id, ok, ok ? "" : "expected an ordinary Notice \"" + line + "\"");
        } else {  // ai
            const bool ok = b.kind == win::TranscriptBlockKind::Paragraph && b.rendered_text == line;
            report(id, ok, ok ? "" : "expected an AI paragraph, never a switch bubble");
        }
    }
}

// ---- sync: the marker survives the window's transcript replication ----

void sync_cases() {
    const std::string words = "Switched to Opus. Out of Fable credits";
    sy::SyncedTranscriptEntry e;
    e.entry_seq = 1;
    e.kind = sy::SyncedTranscriptKind::CommandNotice;
    e.sealed = true;
    e.text = words;
    if (!set_marker(e, 12)) {
        report("Y1", false, "v2's SyncedTranscriptEntry (app/sync/session_cursor.h) carries no switch marker "
                            "(account_email_end): the window cannot tell the fallback from an ordinary notice");
        return;
    }
    const auto bytes = sy::encode_synced_transcript(7, 0, {e});
    std::uint64_t sid = 0, open = 0;
    std::vector<sy::SyncedTranscriptEntry> out;
    const bool ok = sy::decode_synced_transcript(nexus::app::store::ByteSpan(bytes.data(), bytes.size()), sid, open, out) &&
                    out.size() == 1 && out[0].text == words && get_marker(out[0]) == 12;
    report("Y1", ok, ok ? "" : "the switch marker does not survive encode/decode");
}

// ---- look ----

void style_cases(const std::string& dir, const std::string& root) {
    std::ifstream in(root + "/scripts/views/theme.star");
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string theme = ss.str();
    SETUP(!theme.empty(), "scripts/views/theme.star not found under " + root);
    const std::pair<const char*, const char*> keys[] = {
        {"switch_fill", "switchFill"}, {"switch_outline", "switchOutline"}, {"switch_ink", "switchInk"}};
    int n = 0;
    for (const auto& row : read_tsv(dir + "/style.tsv")) {
        if (row.size() < 2) continue;
        for (const auto& k : keys) {
            if (row[0] != k.first) continue;
            const std::string want = std::string("\"") + k.second + "\": \"" + row[1] + "\"";
            const bool ok = theme.find(want) != std::string::npos;
            report(std::string("L") + std::to_string(++n) + " " + k.first, ok,
                   ok ? "" : std::string("theme.star lacks ") + want);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row37_fallback_switch_bubble");
    // Model fallback in the switch bubble is not v1s (row 4.4).
    v1p::expected_fail({
        {"S1", "the S cases print a fixed MISSING: no automatic model switch after a model limit"},
        {"S2", "the S cases print a fixed MISSING: no automatic model switch after a model limit"},
        {"S3", "the S cases print a fixed MISSING: no automatic model switch after a model limit"},
        {"S4", "the S cases print a fixed MISSING: no automatic model switch after a model limit"},
        {"W1", "v2s window TranscriptEntry carries no switch marker"},
        {"W2", "v2s window TranscriptEntry carries no switch marker"},
        {"W3", "v2s window TranscriptEntry carries no switch marker"},
        {"W4", "v2s window TranscriptEntry carries no switch marker"},
        {"Y1", "the switch marker does not survive encode/decode"},
        {"L2", "theme.star lacks switchOutline"},
        {"L3", "theme.star lacks switchInk"},
    });
    SETUP(argc >= 3, std::string("usage: ") + argv[0] + " <fixture dir> <repo root>");
    const std::string dir = argv[1];
    const std::string root = argv[2];
    server_cases(dir);
    window_cases(dir);
    sync_cases();
    style_cases(dir, root);
    return v1p::finish();
}
