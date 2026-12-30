// Row 5.3: what `import --client` takes of v1's window, found by the v2 window's own readers: ui_layer_store::load,
// ComposerCheckpoint, RosterSelection over a real WindowShell. The made-up window is importer_v1_fixture.h make_v1_window.
//
//   as_he_left_it   the layer and its log are v1's, byte for byte, and v2's next change is numbered after them; each AI's
//                   unsent text is in its open conversation's prompt, in v1's order; birch's tab is selected; the order is
//                   the layout's, not the older file's; what is dropped is named, no text of his is
//   quiet           v2's own reader of /quiet finds alder's conversation quiet by v2's key, and nothing else of the file
//   v1s_own         over v1.0.80's own output, whose AIs have named instances (v1_recorded/hub_stopped): each AI's unsent text
//                   and the selection are in the conversation v1 shows in its tab
//   dashboards      a layer that sets them comes over without them, its log too, and v2's reader takes it
//   older_files     with no tab-layout.json: tab-order.txt and selected-tab.txt count
//   as_v1_reads_them  a layout v1 does not take is not taken, an order v1 reads is; the primary conversation is a notice
//   typed_since     text typed in v1's window after the import is a notice of the release
//   damaged         files v1 would not read are left, each with a notice, and the import goes on
//   not_given       with no --client: nothing written, one notice a kind
#include "app/drivers/session_record.h"
#include "app/migration/importer_v1_state.h"
#include "app/bus/types.h"
#include "app/drivers/sessions.h"
#include "app/engine/composer_checkpoint.h"
#include "app/engine/roster_selection.h"
#include "app/engine/tab_order.h"
#include "app/engine/text_scale.h"
#include "app/engine/ui_layer_store.h"
#include "app/migration/importer.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/store/fs.h"
#include "app/store/store.h"
#include "app/window_audio/sound_choices.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <stdlib.h>
#include <unistd.h>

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
        o.home_dir = path + "/home";
        fs::create_directories(o.home_dir);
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
    const std::string alder = "and its\nhinge\n\n\nKept one.";
    check(typed.drafts[1].text == alder && typed.drafts[1].caret == alder.size() &&
              typed.drafts[1].selection_anchor == alder.size() && typed.drafts[1].held_text == "The other gate?",
          "alder's prompt has the draft and the kept one, and the held message is held: " + typed.drafts[1].text);
    check(typed.drafts[2].text == "Hello bir" && typed.drafts[2].held_text.empty(), "birch's has its draft");
    check(selected(to) == 2, "birch's tab is selected");
    ae::TabOrder order(to + "/tab-order.txt");
    std::vector<aw::TabState> tabs{tab(11, 1, "alder"), tab(12, 2, "birch")};
    check(order.load().ok(), "v2's window reads the order");
    order.arrange(tabs);
    check(tabs[0].title == "birch" && tabs[1].title == "alder", "the order is the layout's");
    std::optional<int> steps;
    check(ae::TextScale(to + "/text-scale.txt").load(steps).ok() && steps == 2, "the text is two steps up");
    const std::string said = notices_of(rep, "window");
    check(said.find("no open conversation is not carried (cedar)") != std::string::npos &&
              said.find("1 unsent text typed in a window linked to another server") != std::string::npos &&
              said.find("hide-mode.txt") != std::string::npos && said.find("order of the tabs") == std::string::npos &&
              said.find("1 /quiet or /loud choice not carried") != std::string::npos && said.find("text size is carried") != std::string::npos && said.find("primary") == std::string::npos,
          "what is left is named: " + said);
    check(said.find("Hm.") == std::string::npos && said.find("There") == std::string::npos, "without his words");
}

void quiet() {
    TempDir t;
    // alder's account is another by now: v2 has the roster's, and v1's file the conversation's own
    const auto edit = [&](const std::string& rel, const std::string& from, const std::string& with) {
        std::string text = slurp(t.path + "/v1/nexus-config/" + rel);
        const auto at = text.find(from);
        check(at != std::string::npos, rel + " has " + from);
        if (at != std::string::npos) mig::testing::fixture_put(t.path + "/v1/nexus-config/" + rel, text.replace(at, from.size(), with));
    };
    edit("accounts.json", "\"accounts\":[", "\"accounts\":[{\"name\":\"acct-south\",\"provider\":\"claude\",\"billing\":\"subscription\"},");
    edit("ais.json", "\"accounts\":[\"acct-north\"],\"admin\":true", "\"accounts\":[\"acct-south\"],\"admin\":true");
    (void)t.import();
    const std::string to = t.path + "/v2";
    std::string server, account;
    {
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> st;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        check(store::Store::open(*os, to + "/store", opts, st).is_ok(), "the v2 store opens");
        store::Record rec;
        nexus::app::bus::BusState meta;
        check(st->get_into("bus.meta", "state", rec) &&
                  nexus::app::bus::decode_meta(std::string(rec.value.begin(), rec.value.end()), meta).ok,
              "the registry decodes");
        server = meta.server_guid;
        nexus::app::drivers::SessionSnapshot snap;
        check(st->get_into(nexus::app::drivers::DriverSessionManager::kSessionKind, "1", rec) &&
                  nexus::app::drivers::decode_session_record(store::ByteSpan(rec.value), snap).is_ok(),
              "alder's session decodes");
        account = snap.config.account;
        check(account == "acct-south", "alder is on the roster's account: " + account);
    }
    using nexus::app::window_audio::SoundChoices;
    SoundChoices choices;
    choices.load(slurp(to + "/quiet.txt"), slurp(to + "/session-quiet.txt"));
    check(!server.empty() && choices.quiet(SoundChoices::key(server, "1 alder " + account)), "alder's conversation is quiet");
    check(!choices.quiet(SoundChoices::key(server, "2 birch " + account)) && !choices.defaultQuiet(), "birch's is not");
    check(slurp(to + "/session-quiet.txt").find("elsewhere") == std::string::npos, "another server's is left");

    // quiet unless said otherwise, and /loud in one
    TempDir all;
    mig::testing::fixture_put(all.path + "/client/quiet.txt", "on\n");
    mig::testing::fixture_put(all.path + "/client/session-quiet.txt", "\"localhost 1 alder acct-north\" 0\n");
    (void)all.import();
    choices.load(slurp(all.path + "/v2/quiet.txt"), slurp(all.path + "/v2/session-quiet.txt"));
    check(choices.defaultQuiet() && slurp(all.path + "/v2/session-quiet.txt").find(" 1 alder ") != std::string::npos &&
              slurp(all.path + "/v2/session-quiet.txt").find("\" 0\n") != std::string::npos,
          "the default is quiet, and alder's is loud");
}

// The window's config names its server: what the files have of another, though they name no other, is that one's. An AI of
// the same name there is another AI.
void of_one_other_server() {
    const auto files = [](const TempDir& t) {
        mig::testing::fixture_put(t.path + "/client/composers.txt",
                                  "nexus composers 1\ncomposer elsewhere alder 0 9\n\nNot here.\n");
        mig::testing::fixture_put(t.path + "/client/kept-drafts.txt",
                                  "nexus kept drafts 2\ndraft elsewhere alder 9\nNor this.\n");
        mig::testing::fixture_put(t.path + "/client/session-quiet.txt", "\"elsewhere 1 alder acct-north\" 1\n");
    };
    for (const std::string config : {"server garden\n", "server localhost\n", "server\n"}) {   // the last does not read
        TempDir t;
        files(t);
        mig::testing::fixture_put(t.path + "/client/config", config);
        const std::string said = notices_of(t.import(), "window");
        check(!fs::exists(t.path + "/v2/l6-composers.bin"), "no text of another server is in a prompt here: " + config);
        check(!fs::exists(t.path + "/v2/session-quiet.txt"), "nor its /quiet: " + config);
        check(said.find("2 unsent texts typed in a window linked to another server") != std::string::npos &&
                  said.find("1 /quiet or /loud choice not carried") != std::string::npos,
              "both are named: " + said);
        check(said.find("Not here") == std::string::npos && said.find("Nor this") == std::string::npos, "without his words");
    }
    // A config that names none: v1 was given its server when it was started, and it is the one the files name.
    TempDir t;
    files(t);
    mig::testing::fixture_put(t.path + "/client/config", "# none\n");
    const std::string said = notices_of(t.import(), "window");
    ae::ComposerCheckpoint::Snapshot typed;
    check(ae::ComposerCheckpoint(t.path + "/v2/l6-composers.bin").load(typed).ok() && typed.drafts.size() == 1 &&
              typed.drafts[1].text == "Not here.\n\nNor this.",
          "with no server named, the only one there is is this one");
    check(said.find("names no server") != std::string::npos, "and that is said: " + said);
}

// The same words held and typed again are two messages; only a saved draft that is in the kept one already is not joined to it.
void said_twice() {
    const auto of = [](const std::string& held, const std::string& draft, const std::string& kept) {
        TempDir t;
        mig::testing::fixture_put(t.path + "/client/composers.txt", "nexus composers 1\ncomposer localhost alder " + std::to_string(held.size()) +
                                                                       " " + std::to_string(draft.size()) + "\n" + held + "\n" + draft + "\n");
        mig::testing::fixture_put(t.path + "/client/kept-drafts.txt",
                                  kept.empty() ? "nexus kept drafts 2\n"
                                               : "nexus kept drafts 2\ndraft localhost alder " + std::to_string(kept.size()) + "\n" + kept + "\n");
        (void)t.import();
        ae::ComposerCheckpoint::Snapshot typed;
        check(ae::ComposerCheckpoint(t.path + "/v2/l6-composers.bin").load(typed).ok(), "what was typed loads");
        return typed.drafts[1];
    };
    auto d = of("yes", "yes", "");
    check(d.held_text == "yes" && d.text == "yes", "held and typed: both");
    d = of("yes", "", "yes");
    check(d.held_text == "yes" && d.text == "yes", "held and kept: both");
    d = of("", "yes", "yes");
    check(d.held_text.empty() && d.text == "yes", "saved and kept: one, as v1");
    d = of("", "the gate", "Look at the gate again");
    check(d.text == "Look at the gate again", "a saved draft that is in the kept one, as v1: " + d.text);
    d = of("", "One", "Two");
    check(d.text == "One\n\nTwo", "else the saved one first: " + d.text);
}

// A goal whose conversation does not go on: its words are in that tab's prompt, not sent, when nothing was typed there. A draft is not
// touched, whatever it is: then the goal is the last line of the conversation. The notice says which.
void goal_in_the_prompt() {
    const std::string picture = "Look at this\n/made/up/client/pictures/gate.png";
    for (const std::string& typed_there : {std::string(), std::string("Wait for the logs"), std::string("/goal Paint it"), std::string("/model"), picture}) {
        TempDir t;
        auto st = mig::testing::fixture_store_whole();
        st.sessions[2].info.goal = "Mend the fence.";
        fs::remove_all(t.path + "/v1");
        mig::testing::make_v1_whole(t.path + "/v1", st);
        fs::remove(t.path + "/client/composers.txt");
        mig::testing::fixture_put(t.path + "/client/kept-drafts.txt", "nexus kept drafts 2\n" + (typed_there.empty() ? std::string()
                                      : "draft localhost birch " + std::to_string(typed_there.size()) + "\n" + typed_there + "\n"));
        const auto rep = t.import();
        ae::ComposerCheckpoint::Snapshot typed;
        check(ae::ComposerCheckpoint(t.path + "/v2/l6-composers.bin").load(typed).ok() && typed.drafts.size() == 1, "what was typed loads");
        check(typed.drafts[2].held_text.empty() && typed.drafts[2].text == (typed_there.empty() ? "/goal Mend the fence." : typed_there),
              "birch's prompt, where stood \"" + typed_there + "\": " + typed.drafts[2].text);
        auto os = store::make_os_fs();
        std::unique_ptr<store::Store> v2;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        opts.read_only = true;
        nexus::app::drivers::SessionSnapshot birch;
        const auto rec = store::Store::open(*os, t.path + "/v2/store", opts, v2).is_ok() ? nexus::app::drivers::whole_session_record(*v2, "2") : std::nullopt;
        check(rec && nexus::app::drivers::decode_session_record(store::ByteSpan(rec->value), birch).is_ok() && !birch.transcript.empty(), "birch's session reads");
        const bool line = !birch.transcript.empty() && birch.transcript.back().text == std::string(mig::kGoalNotCarried) + "Mend the fence." &&
                          birch.transcript.back().kind == nexus::app::drivers::SessionSnapshot::TranscriptItem::Kind::Notice;
        check(line != typed_there.empty() && birch.queue.empty() && birch.goal.empty(), "the goal is a line of the conversation only then, and nothing is sent");
        const std::string said = notices_of(rep, "sessions");
        check(said.find("session 2 of birch: its goal was held") != std::string::npos && said.find("fence") == std::string::npos &&
                  (said.find("Enter sets it again") != std::string::npos) == typed_there.empty() &&
                  (said.find("type /goal with them") != std::string::npos) != typed_there.empty(), "the notice says which: " + said);
    }
}

// The window is linked to another machine's server, whose AIs have the names of this one's.
void linked_elsewhere() {
    TempDir t;
    mig::testing::fixture_put(t.path + "/client/config", "server garden\n");
    mig::testing::fixture_put(t.path + "/client/composers.txt",
                              "nexus composers 1\ncomposer garden alder 0 6\n\nThere.\ncomposer localhost birch 0 5\n\nHere.\n");
    mig::testing::fixture_put(t.path + "/client/kept-drafts.txt", "nexus kept drafts 2\ndraft garden birch 9\nNor this.\n");
    std::string said = notices_of(t.import(), "window");
    ae::ComposerCheckpoint::Snapshot typed;
    check(ae::ComposerCheckpoint(t.path + "/v2/l6-composers.bin").load(typed).ok() && typed.drafts.size() == 1 && typed.drafts[2].text == "Here.",
          "only what was typed to this server's AIs is in their prompts");
    check(said.find("linked to garden, which is not this machine: 2 unsent texts") != std::string::npos && said.find("There.") == std::string::npos,
          "and the rest is named: " + said);
    // This machine by its own name.
    char host[256] = {};
    check(::gethostname(host, sizeof(host) - 1) == 0 && host[0] != 0, "this machine has a name");
    TempDir own;
    mig::testing::fixture_put(own.path + "/client/config", "server " + std::string(host) + "\n");
    mig::testing::fixture_put(own.path + "/client/composers.txt", "nexus composers 1\ncomposer " + std::string(host) + " alder 0 5\n\nMine.\n");
    fs::remove(own.path + "/client/kept-drafts.txt");
    said = notices_of(own.import(), "window");
    typed = {};
    check(ae::ComposerCheckpoint(own.path + "/v2/l6-composers.bin").load(typed).ok() && typed.drafts[1].text == "Mine." &&
              said.find("not this machine") == std::string::npos,
          "a window that names this machine is this server's: " + said);
}

void v1s_own(const std::string& recorded) {
    TempDir t;
    fs::remove_all(t.path + "/v1");
    fs::copy(recorded, t.path + "/v1", fs::copy_options::recursive);
    mig::testing::fixture_put(t.path + "/client/tab-layout.json",
                              "{\"version\":1,\"selected\":\"ai:birch\",\"tabs\":[[\"ai:birch\",\"ais\",\"\"],[\"ai:alder\",\"ais\",\"\"]]}\n");
    const auto rep = t.import();
    ae::ComposerCheckpoint::Snapshot typed;
    ae::ComposerCheckpoint drafts(t.path + "/v2/l6-composers.bin");
    check(drafts.load(typed).ok() && typed.drafts.size() == 3 && typed.drafts.count(1) == 1 && typed.drafts.count(4) == 1 &&
              typed.drafts.count(6) == 1 && typed.drafts[4].text == "Hello bir",
          "alder's, birch's and cedar's unsent texts are in their first conversations");
    const std::string chosen = slurp(t.path + "/v2/l6-roster-selection.bin");
    check(chosen.size() == 21 && chosen[13] == 4, "birch's first conversation is selected");
    check(notices_of(rep, "window").find("no open conversation") == std::string::npos, "and none is without one: " + notices_of(rep, "window"));
}

void dashboards() {
    TempDir t;
    std::string layer = mig::testing::kFixtureLayer, log = mig::testing::kFixtureLayerLog;
    layer.insert(layer.find("\"ui_colors\""), "\"dashboards\": {\"Garden\": {\"script\": \"made up\"}},\n    ");
    mig::testing::fixture_put(t.path + "/client/ui-layer.json", layer);
    mig::testing::fixture_put(t.path + "/client/ui-layer-history.jsonl",
                              log + "{\"after\":\"made up\",\"ai\":\"alder\",\"key\":\"dashboards.Garden.script\",\"n\":2,\"time\":"
                                    "\"2026-09-22T10:00:00Z\",\"verb\":\"set\",\"who\":\"casey\"}\n");
    const auto rep = t.import();
    const std::string said = notices_of(rep, "ui_layer");
    check(said.find("`dashboards` is not carried (nor 1 of its changes") != std::string::npos && said.find("made up") == std::string::npos,
          "the setting is named and not told: " + said);
    auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    check(store::Store::open(*os, t.path + "/v2/store", opts, st).is_ok(), "the v2 store opens");
    std::string kept, changes, why;
    bool has_layer = false, has_log = false;
    nexus::app::broker::JsonValue settings;
    check(ae::ui_layer_store::load(*st, kept, has_layer, changes, has_log, why) && has_layer &&
              nexus::app::broker::decode_ui_layer(kept, true, settings, why),
          "v2 reads the layer: " + why);
    check(settings.find("dashboards") == nullptr && settings.find("ui_colors") != nullptr && settings.find("ui_style") != nullptr &&
              changes == log,
          "every other setting and change is there");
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
    for (const char* rel : {"kept-drafts.txt", "ui-layer.json", "session-quiet.txt", "tab-layout.json", ""}) {
        TempDir t;
        (void)t.import();
        if (*rel != 0) std::ofstream(t.path + "/client/" + rel, std::ios::app) << "\n";
        else fs::remove_all(t.path + "/client");
        mig::GateOptions g;
        g.from = t.path + "/v1";
        g.to = t.path + "/v2";
        mig::GateReport rep;
        check(mig::release_v1_gate(g, rep).ok(), "the release succeeds");
        std::string said;
        for (const auto& line : rep.notices) said += line + "\n";
        check(said.find(*rel != 0 ? rel : "does not open") != std::string::npos, std::string("a change of ") + rel + " is named: " + said);
    }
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

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    as_he_left_it();
    quiet();
    of_one_other_server();
    said_twice();
    linked_elsewhere();
    goal_in_the_prompt();
    v1s_own(argv[1]);
    dashboards();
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
