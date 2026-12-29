// Build v1.0.80's store, notes, roster, homes and client files. No v2 records here.
#include "app/migration/tests/importer_homes_fixture.h"
#include "app/migration/importer_gate.h"
#include "app/sync/picker_info.h"
#include "app/sync/ai_info.h"
#include "app/engine/ui_layer_store.h"

namespace old = migration::testing;
constexpr auto morning_start = old::kT0 + 2 * old::kHourMs;
const S half = "Before the rain, check the ";
const S file_path = "incoming/morning/beans.txt";

static S acct(unsigned i, unsigned row) {
    return "acct-" + seats.at(i) + (i == 1 && row ? "-5" : "");
}
static S label(unsigned sid) {
    return (sid <= 5 ? "Garden " : sid <= 10 ? "Field " : "Winter ") + std::to_string(sid);
}
static S history_key(unsigned sid) { return "foxglove" + std::to_string(100 + sid); }

static int make_old_day(unsigned seed) {
    const S v1 = (state / "v1").string(), client = (state / "client").string();
    const S homes = (state / "projects").string();
    char hostname[256] = {};
    require(gethostname(hostname, sizeof hostname - 1) == 0, "hostname");
    S machine = engine::server_machine("", hostname);
    S accounts, roster, tabs;
    migration::V1StoreState st;
    st.next_session = 16;
    for (unsigned i = 0; i < 5; ++i) {
        auto seat = seats[i], ai = "ai-" + seat, dir = homes + "/" + ai;
        fs::create_directories(dir);
        S linked;
        for (unsigned k = 1; k <= (i == 1 ? 5u : 1u); ++k) {
            S name = acct(i, 0) + (k == 1 ? "" : "-" + std::to_string(k));
            if (!accounts.empty()) accounts += ",";
            accounts += R"({"name":")" + name + R"(","provider":")" + seat + R"(","billing":"subscription"})";
            if (!linked.empty()) linked += ",";
            linked += "\"" + name + "\"";
        }
        if (i) { roster += ","; tabs += ","; }
        roster += R"({"name":")" + ai + R"(","accounts":[)" + linked + R"(],"instances":[{"name":"main","machine":")" +
                  machine + R"(","dir":")" + dir + R"("}],"memory":false)" + (i ? "}" : ",\"admin\":true}");
        tabs += "[\"ai:" + ai + "\",\"ais\",\"\"]";
        for (unsigned row = 0; row < 3; ++row) {
            unsigned sid = i + 1 + row * 5;
            if (!row) {
                S said = history_key(sid);
                constexpr unsigned home_index[] = {0, 2, 4, 3, 5};
                old::HomeSeat home{ai.c_str(), seat.c_str(), sid, old::kHomeSeats[home_index[i]].id, said.c_str()};
                old::put_home_session(v1, home, dir, "main", st);
            }
            auto &s = st.sessions[sid];
            s.id = sid;
            s.info.ai_name = ai;
            s.info.instance = "main";
            s.info.harness = seat;
            s.info.account = acct(i, row);
            if (i == 0) {
                s.info.model = "sonnet";
                s.info.effort = "high";
            }
            if (row != 1) s.info.name = label(sid);
            s.info.harness_name = row == 1 ? label(sid) : "Automatic";
            s.info.prompt_name = "Plant something";
            if (row) {
                s.transcript.push_back(old::fixture_entry(0, "Plant something.", old::kT0 + 1000));
                s.transcript.push_back(old::fixture_entry(1, history_key(sid), old::kT0 + 2000));
                s.driver.next_turn = 2;
            }
            if (row == 2) {
                s.info.closed = s.info.archived = true;
                s.info.archived_ms = old::kT0 + 4000;
            }
        }
    }
    auto put = old::fixture_put;
    put(v1+"/nexus-config/accounts.json", R"({"version":3,"owner":"pat","accounts":[)" + accounts + "]}\n");
    put(v1+"/nexus-config/ais.json", R"({"version":2,"ais":[)" + roster + "]}\n");
    auto &cut_seat = st.sessions[seed];
    cut_seat.driver.open_turn = 2;
    cut_seat.driver.next_turn = 3;
    cut_seat.driver.driver_live = cut_seat.driver.working = true;
    cut_seat.transcript.push_back(old::fixture_entry(0, "CUT_ROSES", old::kT0 + 3000));
    // v1 supervisor.cpp:2642 persists working=true when a child outlives the open turn.
    auto &child = st.sessions[seed % 5 + 1];
    child.driver.driver_live = child.driver.working = true;
    auto &mail = st.sessions[(seed + 1) % 5 + 1];
    for (unsigned i = 0; i < 3; ++i) {
        S msg = "nx-1-0123456789abcdef0123456789abcde" + std::to_string(i);
        S from = cut_seat.info.ai_name, body = "PEER_" + std::to_string(i) + "_ROSES";
        auto e = old::fixture_entry(5, "nexus/" + from + "\nFlowers\n\n" + body, old::kT0 + 6000 + i);
        e.bus_prompt = old::fixture_bus_prompt(from, msg, "2026-09-21T14:00:00Z", "Flowers", body);
        e.peer = true;
        mail.transcript.push_back(e);
        mail.driver.waiting.push_back(e.bus_prompt);
        st.raw_applied["nexus:mail:" + std::to_string(mail.id) + ":" + msg] = 1;
    }
    auto &file = st.sessions[(seed+2) % 5 + 1];
    file.queue.push_back(file_path + "\n\nQUEUED_BEANS");
    put(homes + "/" + file.info.ai_name + "/" + file_path, old::kSeedsFile);
    auto &goal = st.sessions[6];
    goal.info.goal = old::kFixtureGoal;
    goal.info.goal_next_ms = morning_start + 2 * old::kHourMs;
    old::put_v1_store(v1, st);
    auto notes = old::fixture_notes();
    auto &due = notes.wakes[0], &later = notes.wakes[1];
    due.session = (seed+3)%5 + 1;
    due.author = due.to = st.sessions[due.session].info.ai_name;
    due.due_ms = due.start_ms = morning_start - 60000;
    due.every_ms = 0;
    due.body = "DAWN_WATER";
    later.author = due.author;
    later.to = cut_seat.info.ai_name;
    later.due_ms = morning_start + old::kHourMs / 2;
    later.body = "LATER_WATER";
    notes.board.resize(1);
    notes.board.front().author = "ai-claude";
    put(v1 + "/notes/notes", migration::encode_v1_notes(notes));
    put(v1 + "/notes/files/" + old::kSharedNoteId + "/seeds.txt", old::kSeedsFile);
    put(client + "/ui-layer.json", old::kFixtureLayer);
    put(client + "/ui-layer-history.jsonl", old::kFixtureLayerLog);
    put(client + "/config", "server localhost\n");
    put(client + "/tab-layout.json", R"({"version":1,"selected":"ai:ai-codex","tabs":[)" + tabs + "]}\n");
    put(client + "/composers.txt", "nexus composers 1\ncomposer localhost ai-muse 0 " + std::to_string(half.size()) + "\n\n" + half + "\n");
    day_config(state / "stub", true);
    return 0;
}
