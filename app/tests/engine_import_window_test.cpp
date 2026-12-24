// Row 5.3: what `import --client` takes of v1's window, found by the v2 window's own readers: ui_layer_store::load,
// ComposerCheckpoint, RosterSelection over a real WindowShell. The made-up window is importer_v1_fixture.h make_v1_window.
//
//   as_he_left_it   the layer and its log are v1's, byte for byte, and v2's next change is numbered after them; each AI's
//                   unsent text is in its open conversation's prompt, in v1's order; birch's tab is selected; the order is
//                   the layout's, not the older file's; what is dropped is named, no text of his is
//   older_files     with no tab-layout.json: tab-order.txt and selected-tab.txt count
//   as_v1_reads_them  a layout v1 does not take is not taken, an order v1 reads is; the primary conversation is a notice
//   typed_since     text typed in v1's window after the import is a notice of the release
//   damaged         files v1 would not read are left, each with a notice, and the import goes on
//   not_given       with no --client: nothing written, one notice a kind
#include "app/engine/composer_checkpoint.h"
#include "app/engine/roster_selection.h"
#include "app/engine/ui_layer_store.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/store/fs.h"
#include "app/store/store.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

#include <stdlib.h>

namespace fs = std::filesystem;
namespace ae = nexus::app::engine;
namespace aw = nexus::app::window;
namespace mig = nexus::app::migration;
namespace store = nexus::app::store;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "import-window-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = made;
        mig::testing::make_v1_whole(path + "/v1");
        mig::testing::make_v1_window(path + "/client");
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    mig::ImportReport import(bool client = true) const {
        mig::ImportOptions o;
        o.from = path + "/v1";
        o.to = path + "/v2";
        if (client) o.client_dir = path + "/client";
        mig::ImportReport rep;
        const auto st = mig::run_import(o, rep);
        check(st.ok(), "the import succeeds: " + st.message);
        return rep;
    }
};

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string notices_of(const mig::ImportReport& rep, const std::string& kind) {
    std::string all;
    for (const auto& [name, line] : rep.notices) {
        if (name == kind) all += line + "\n";
    }
    return all;
}

aw::TabState tab(std::uint64_t id, std::uint64_t session, std::string title) {
    aw::TabState t;
    t.tab_id = id;
    t.session_id = session;
    t.title = std::move(title);
    t.group = id == 100 ? aw::TabGroup::Dashboard : aw::TabGroup::Ai;
    return t;
}

// The tab v2's window selects at its start, from the file: its session, 0 when it is not an AI's.
std::uint64_t selected(const std::string& to) {
    aw::WindowShell shell({}, aw::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    check(shell.open_tab(tab(100, 0, "Dashboard")).is_ok() &&
              shell.tab_strip().reconcile_roster_tabs({tab(11, 1, "alder"), tab(12, 2, "birch")}).is_ok() &&
              shell.set_tab_sessions(11, {1}).is_ok() && shell.set_tab_sessions(12, {2}).is_ok(),
          "a window with both AIs' tabs");
    ae::RosterSelection saved(to + "/l6-roster-selection.bin");
    check(saved.load().ok(), "the selection loads");
    saved.restore(shell);
    const auto* active = shell.tab_strip().active_tab();
    return active != nullptr ? active->session_id : 0;
}

void as_he_left_it() {
    TempDir t;
    const auto rep = t.import();
    const std::string to = t.path + "/v2";
    {
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> st;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens");
        std::string layer, log, why;
        bool has_layer = false, has_log = false;
        check(ae::ui_layer_store::load(*st, layer, has_layer, log, has_log, why) && has_layer && has_log, "the layer loads: " + why);
        check(layer == mig::testing::kFixtureLayer && log == mig::testing::kFixtureLayerLog,
              "the layer and the whole lines of its log are v1's");
        nexus::app::broker::JsonValue settings;
        check(nexus::app::broker::decode_ui_layer(layer, true, settings, why) && settings.find("ui_colors") != nullptr,
              "the window's rules are given its settings: " + why);
        const std::string next = std::string(mig::testing::kFixtureLayerLog) + "{\"n\":3}\n";
        check(ae::ui_layer_store::save(*st, layer, next, why), "a change in v2 is saved: " + why);
        layer.clear();
        log.clear();
        check(ae::ui_layer_store::load(*st, layer, has_layer, log, has_log, why) && log == next, "after v1's in the log");
    }
    ae::ComposerCheckpoint::Snapshot typed;
    ae::ComposerCheckpoint drafts(to + "/l6-composers.bin");
    check(drafts.load(typed).ok() && typed.drafts.size() == 2, "the drafts of two conversations load");
    const std::string alder = "The other gate?\n\nand its\nhinge\n\n\nKept one.";
    check(typed.drafts[1].text == alder && typed.drafts[1].caret == alder.size() &&
              typed.drafts[1].selection_anchor == alder.size(),
          "alder's prompt has the held message, the draft and the kept one: " + typed.drafts[1].text);
    check(typed.drafts[2].text == "Hello bir", "birch's has its draft");
    check(selected(to) == 2, "birch's tab is selected");
    check(slurp(to + "/tab-order.txt") == "nexus tab order 1\nbirch\nalder\n", "the order is the layout's");
    check(slurp(to + "/text-scale.txt") == "nexus text scale 1\n2\n", "the text size is v1's");
    const std::string said = notices_of(rep, "window");
    check(said.find("no open conversation is not carried (cedar)") != std::string::npos &&
              said.find("1 unsent text typed in a window linked to another server") != std::string::npos &&
              said.find("hide-mode.txt") != std::string::npos && said.find("order of the tabs is carried") != std::string::npos &&
              said.find("text size is carried") != std::string::npos && said.find("primary") == std::string::npos,
          "what is left is named: " + said);
    check(said.find("Hm.") == std::string::npos && said.find("There") == std::string::npos, "without his words");
}

void older_files() {
    TempDir t;
    fs::remove(t.path + "/client/tab-layout.json");
    (void)t.import();
    check(slurp(t.path + "/v2/tab-order.txt") == "nexus tab order 1\nalder\nbirch\n", "tab-order.txt is the order");
    check(selected(t.path + "/v2") == 1, "selected-tab.txt names the tab");
}

// Files v1 reads in ways of its own: a layout it does not take, so that the older files count; an order with a blank line and
// no newline at its end; and its primary conversation.
void as_v1_reads_them() {
    const char* bad[] = {
        "{\"version\":2,\"selected\":\"ai:birch\",\"tabs\":[[\"ai:birch\",\"ais\",\"\"]]}",
        "{\"version\":1,\"selected\":\"ai:birch\",\"tabs\":[[\"ai:birch\",\"ais\",\"\"],[\"friend:birch\",\"ais\",\"\"]]}",
        "{\"version\":1,\"selected\":\"ai:birch\",\"tabs\":[[\"ai:alder\",\"ais\",\"\"]]}",
        "{\"version\":1,\"selected\":\"\",\"tabs\":[[\"made-up\",\"ais\",\"\"]]}",
        "{\"version\":1,\"tabs\":[[\"ai:birch\",\"ais\",\"\"]]}",
    };
    for (const char* layout : bad) {
        TempDir t;
        mig::testing::fixture_put(t.path + "/client/tab-layout.json", layout);
        mig::testing::fixture_put(t.path + "/client/tab-order.txt", "nexus tab order 1\nalder\n\nbirch");
        const auto rep = t.import();
        check(slurp(t.path + "/v2/tab-order.txt") == "nexus tab order 1\nalder\nbirch\n" && selected(t.path + "/v2") == 1 &&
                  notices_of(rep, "window").find("tab-layout.json does not read") != std::string::npos,
              std::string("v1 takes its older files for ") + layout);
    }
    TempDir t;
    mig::testing::fixture_put(t.path + "/client/tab-layout.json",
                              "{\"version\":1,\"selected\":\"primary\",\"tabs\":[[\"primary\",\"ais\",\"\"],"
                              "[\"friend:birch\",\"friends\",\"\"]]}");
    mig::testing::fixture_put(t.path + "/client/composers.txt", "nexus composers 1\ncomposer localhost @primary 0 4\n\nOak.\n");
    const auto rep = t.import();
    const std::string said = notices_of(rep, "window");
    check(slurp(t.path + "/v2/tab-order.txt") == "nexus tab order 1\nbirch\n" && !fs::exists(t.path + "/v2/l6-roster-selection.bin"),
          "the AIs' order is kept, and v2 chooses the tab");
    check(said.find("v1's primary conversation") != std::string::npos && said.find("no open conversation") == std::string::npos &&
              said.find("Oak.") == std::string::npos,
          "the primary conversation is named as what it is: " + said);
}

// The window stayed open after the import: the release says that what was typed since is not in v2.
void typed_since() {
    for (const bool typed : {false, true}) {
        TempDir t;
        (void)t.import();
        if (typed) mig::testing::fixture_put(t.path + "/client/composers.txt", "nexus composers 1\ncomposer localhost birch 0 5\n\nLate.\n");
        mig::GateOptions g;
        g.from = t.path + "/v1";
        g.to = t.path + "/v2";
        mig::GateReport rep;
        const auto st = mig::release_v1_gate(g, rep);
        check(st.ok(), "the release succeeds: " + st.message);
        std::string said;
        for (const auto& line : rep.notices) said += line + "\n";
        check((said.find("composers.txt in ") != std::string::npos) == typed && said.find("Late.") == std::string::npos &&
                  said.find("kept-drafts.txt") == std::string::npos,
              std::string(typed ? "text typed since is named: " : "nothing was typed since: ") + said);
    }
}

void damaged() {
    TempDir t;
    for (const char* name : {"tab-layout.json", "text-scale.txt", "composers.txt", "ui-layer.json"}) {
        mig::testing::fixture_put(t.path + "/client/" + name, "not a file of v1's\n");
    }
    const auto rep = t.import();
    const std::string said = notices_of(rep, "window");
    for (const char* name : {"tab-layout.json", "text-scale.txt", "composers.txt"}) {
        check(said.find(std::string("v1's ") + name + " does not read") != std::string::npos, std::string(name) + " is named: " + said);
    }
    check(notices_of(rep, "ui_layer").find("ui-layer.json is not carried") != std::string::npos, "and the layer");
    check(slurp(t.path + "/v2/tab-order.txt") == "nexus tab order 1\nalder\nbirch\n", "the older order is still good");
    ae::ComposerCheckpoint::Snapshot typed;
    ae::ComposerCheckpoint drafts(t.path + "/v2/l6-composers.bin");
    check(drafts.load(typed).ok() && typed.drafts.size() == 1 && typed.drafts[1].text == "Kept one.", "and the kept draft");
}

void not_given() {
    TempDir t;
    const auto rep = t.import(false);
    check(notices_of(rep, "window").find("--client") != std::string::npos &&
              notices_of(rep, "ui_layer").find("--client") != std::string::npos,
          "each kind says it was not given the window's directory");
    for (const char* name : {"l6-composers.bin", "l6-roster-selection.bin", "tab-order.txt", "text-scale.txt"}) {
        check(!fs::exists(t.path + "/v2/" + name), std::string(name) + " is not made");
    }
}

}  // namespace

int main() {
    as_he_left_it();
    older_files();
    as_v1_reads_them();
    typed_since();
    damaged();
    not_given();
    if (failures != 0) {
        std::fprintf(stderr, "app_engine_import_window_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_engine_import_window_test: all checks passed\n");
    return 0;
}
