#include "views_host.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::views;

std::string tla_bool(bool b) { return b ? "TRUE" : "FALSE"; }

struct DashTraceState {
    std::string op;
    std::map<std::string, std::string> card_state;
    std::string worker_wait = "none";
    bool coord_held = true;
    bool coord_assigned = false;
    std::string displayed_pip = "grey";
    bool post_done_retry = false;
    bool stale_accepted = false;
    int c1_epoch = 1;
    std::string card_arg = "c1";
    std::string wait_arg = "none";
};

std::string format_record(const DashTraceState& s) {
    std::ostringstream os;
    os << "[op |-> \"" << s.op << "\""
       << ", cardState |-> [c \\in {\"c1\", \"c2\"} |-> IF c = \"c1\" THEN \"" << s.card_state.at("c1")
       << "\" ELSE \"" << s.card_state.at("c2") << "\"]"
       << ", workerWait |-> [w \\in {\"w1\"} |-> \"" << s.worker_wait << "\"]"
       << ", coordHeld |-> " << tla_bool(s.coord_held)
       << ", coordAssigned |-> " << tla_bool(s.coord_assigned)
       << ", displayedPip |-> [w \\in {\"w1\"} |-> \"" << s.displayed_pip << "\"]"
       << ", postDoneRetryAttempted |-> " << tla_bool(s.post_done_retry)
       << ", staleActionAccepted |-> " << tla_bool(s.stale_accepted)
       << ", c1Epoch |-> " << s.c1_epoch
       << ", cardArg |-> \"" << s.card_arg << "\""
       << ", waitArg |-> \"" << s.wait_arg << "\""
       << "]";
    return os.str();
}

uint32_t next_rng(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

const detail::JsonValue* find_node_by_key(const detail::JsonValue& node, const std::string& target_key) {
    const auto* obj = node.as_object();
    if (!obj) {
        return nullptr;
    }
    if (auto it = obj->find("key"); it != obj->end() && it->second.as_string_or("") == target_key) {
        return &node;
    }
    if (auto it = obj->find("root"); it != obj->end()) {
        if (const auto* hit = find_node_by_key(it->second, target_key)) {
            return hit;
        }
    }
    if (auto it = obj->find("children"); it != obj->end()) {
        if (const auto* arr = it->second.as_array()) {
            for (const auto& ch : *arr) {
                if (const auto* hit = find_node_by_key(ch, target_key)) {
                    return hit;
                }
            }
        }
    }
    return nullptr;
}

bool find_badge_with_prefix(const detail::JsonValue& node, const std::string& prefix, std::string& out_label) {
    const auto* obj = node.as_object();
    if (!obj) {
        return false;
    }
    if (auto kt = obj->find("type"); kt != obj->end() && kt->second.as_string_or("") == "badge") {
        if (auto pt = obj->find("props"); pt != obj->end() && pt->second.as_object()) {
            const auto& props = *pt->second.as_object();
            if (auto lt = props.find("label"); lt != props.end()) {
                std::string lbl = lt->second.as_string_or("");
                if (lbl.compare(0, prefix.size(), prefix) == 0) {
                    out_label = std::move(lbl);
                    return true;
                }
            }
        }
    }
    if (auto it = obj->find("root"); it != obj->end()) {
        if (find_badge_with_prefix(it->second, prefix, out_label)) {
            return true;
        }
    }
    if (auto it = obj->find("children"); it != obj->end()) {
        if (const auto* arr = it->second.as_array()) {
            for (const auto& ch : *arr) {
                if (find_badge_with_prefix(ch, prefix, out_label)) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::string map_rendered_card_state(const std::string& rendered) {
    if (rendered == "landed") {
        return "done";
    }
    if (rendered == "active") {
        return "active";
    }
    return "pending";
}

void sync_store_and_observe_dashboard(
    ViewsHost& host,
    const std::map<std::string, std::string>& desired_cards,
    const std::string& desired_wait,
    int desired_c1_epoch,
    bool desired_coord_held,
    DashTraceState& s) {
    auto& caps = host.capabilities();
    caps.reset_all();
    caps.set_store_value("sprint/meta", detail::JsonValue(detail::JsonObject{
        {"epoch", detail::JsonValue(static_cast<int64_t>(desired_c1_epoch))},
        {"coordinator", detail::JsonValue("emma")},
    }));
    caps.set_store_value("sprint/stream/s1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("s1")},
        {"mode", detail::JsonValue("auto")},
        {"done_emitted", detail::JsonValue(desired_cards.at("c1") == "done" && desired_cards.at("c2") == "done")},
        {"base_sha", detail::JsonValue("1111111111111111111111111111111111111111")},
    }));
    for (const char* cid : {"c1", "c2"}) {
        std::string st_str = desired_cards.at(cid);
        std::string mapped = (st_str == "done") ? "landed" : (st_str == "active" ? "active" : "ready");
        caps.set_store_value(std::string("sprint/card/") + cid, detail::JsonValue(detail::JsonObject{
            {"id", detail::JsonValue(cid)},
            {"stream", detail::JsonValue("s1")},
            {"state", detail::JsonValue(mapped)},
            {"attempt", detail::JsonValue(static_cast<int64_t>(desired_c1_epoch))},
            {"owner_seat", detail::JsonValue(st_str == "active" ? "w1" : "")},
            {"read_ok", detail::JsonValue(true)},
            {"gate_ok", detail::JsonValue(true)},
            {"ci_ok", detail::JsonValue(true)},
        }));
    }
    caps.set_store_value("sprint/row/emma", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("emma")},
        {"role", detail::JsonValue("coordinator")},
        {"held", detail::JsonValue(desired_coord_held)},
        {"online", detail::JsonValue(true)},
    }));
    caps.set_store_value("sprint/row/w1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("w1")},
        {"role", detail::JsonValue("worker")},
        {"held", detail::JsonValue(false)},
        {"online", detail::JsonValue(true)},
        {"pending_self_wake", detail::JsonValue(desired_wait == "user")},
        {"open_turn", detail::JsonValue(desired_wait == "review")},
    }));
    caps.set_store_value("sprint/judge/j1", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("j1")},
        {"card_id", detail::JsonValue("c1")},
        {"stream", detail::JsonValue("s1")},
        {"kind", detail::JsonValue("land-rate")},
        {"state", detail::JsonValue("open")},
    }));

    CallOutcome surf = host.call("game/sprint/dashboard.star", "build_sprint_dashboard", "[]");
    if (!surf.ok) {
        std::cerr << "dashboard build failed during walk: " << surf.error << "\n";
        std::exit(1);
    }

    detail::JsonValue tree;
    std::string jerr;
    if (!detail::parse_json(surf.result_json, tree, jerr)) {
        std::cerr << "failed parsing dashboard JSON during walk: " << jerr << "\n";
        std::exit(1);
    }

    // Observe rendered w1 pip look directly from the UI tree.
    const detail::JsonValue* pip_node = find_node_by_key(tree, "sprint.pip.w1");
    if (!pip_node || !pip_node->as_object()) {
        std::cerr << "missing sprint.pip.w1 node in rendered dashboard\n";
        std::exit(1);
    }
    const auto& pip_obj = *pip_node->as_object();
    auto props_it = pip_obj.find("props");
    if (props_it == pip_obj.end() || !props_it->second.as_object()) {
        std::cerr << "missing props on sprint.pip.w1\n";
        std::exit(1);
    }
    auto look_it = props_it->second.as_object()->find("look");
    if (look_it == props_it->second.as_object()->end()) {
        std::cerr << "missing look on sprint.pip.w1\n";
        std::exit(1);
    }
    s.displayed_pip = look_it->second.as_string_or("grey");

    // Observe coordinator held & hand assignment directly from rendered coordinator badge.
    std::string coord_lbl;
    if (!find_badge_with_prefix(tree, "coordinator=emma ", coord_lbl)) {
        std::cerr << "missing coordinator=emma badge in rendered dashboard\n";
        std::exit(1);
    }
    s.coord_held = (coord_lbl.find("held=True") != std::string::npos);
    s.coord_assigned = (coord_lbl.find("hand=0") == std::string::npos);

    // Observe rendered card states and c1 attempt directly from sprint.cards_table rows.
    const detail::JsonValue* tbl_node = find_node_by_key(tree, "sprint.cards_table");
    if (!tbl_node || !tbl_node->as_object()) {
        std::cerr << "missing sprint.cards_table node in rendered dashboard\n";
        std::exit(1);
    }
    auto tbl_props_it = tbl_node->as_object()->find("props");
    if (tbl_props_it == tbl_node->as_object()->end() || !tbl_props_it->second.as_object()) {
        std::cerr << "missing props on sprint.cards_table\n";
        std::exit(1);
    }
    auto rows_it = tbl_props_it->second.as_object()->find("rows");
    if (rows_it == tbl_props_it->second.as_object()->end() || !rows_it->second.as_array()) {
        std::cerr << "missing rows on sprint.cards_table\n";
        std::exit(1);
    }
    for (const auto& rval : *rows_it->second.as_array()) {
        const auto* robj = rval.as_object();
        if (!robj) {
            continue;
        }
        auto id_it = robj->find("id");
        auto st_it = robj->find("state");
        if (id_it == robj->end() || st_it == robj->end()) {
            continue;
        }
        const std::string cid = id_it->second.as_string_or("");
        if (cid == "c1" || cid == "c2") {
            s.card_state[cid] = map_rendered_card_state(st_it->second.as_string_or(""));
            if (cid == "c1") {
                if (auto att_it = robj->find("attempt"); att_it != robj->end()) {
                    const std::string att_s = att_it->second.as_string_or("1");
                    s.c1_epoch = (att_s == "2") ? 2 : 1;
                }
            }
        }
    }

    // If stream is done, any rendered Retry button on an active=0 stream violates NoPostDoneRetry.
    if (s.card_state["c1"] == "done" && s.card_state["c2"] == "done" &&
        find_node_by_key(tree, "sprint.act.retry") != nullptr) {
        s.post_done_retry = true;
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string repo_root;
    std::string faulty;
    std::vector<std::string> pos;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            repo_root = argv[++i];
        } else if (a.rfind("--faulty-", 0) == 0) {
            faulty = a.substr(9);
        } else {
            pos.push_back(a);
        }
    }
    if (pos.size() < 3 || repo_root.empty()) {
        std::cerr << "usage: nexus_sprint_dash_walk --root <repo> <seed> <steps> <out.tla> [--faulty-...]\n";
        return 2;
    }
    uint32_t seed = static_cast<uint32_t>(std::stoul(pos[0]));
    size_t steps = static_cast<size_t>(std::stoul(pos[1]));
    std::string out_path = pos[2];

    ViewsHost host;
    CompileReport rep = host.load_from_directory(repo_root, true);
    if (!rep.ok) {
        std::cerr << "sprint_dash_walk load failed: " << rep.error << "\n";
        return 1;
    }

    DashTraceState st;
    st.op = "init";
    st.card_state = {{"c1", "pending"}, {"c2", "pending"}};
    st.worker_wait = "none";
    st.coord_held = true;
    st.coord_assigned = false;
    sync_store_and_observe_dashboard(host, st.card_state, st.worker_wait, st.c1_epoch, st.coord_held, st);

    std::vector<std::string> recs;
    recs.push_back(format_record(st));

    uint32_t rng = seed == 0 ? 1u : seed;
    size_t fault_step = std::min<size_t>(steps, 2 + (seed % 3));
    bool fault_done = false;

    for (size_t step = 1; step <= steps; ++step) {
        if (!faulty.empty() && !fault_done && step == fault_step) {
            fault_done = true;
            if (faulty == "greywait") {
                st.op = "fault_grey_wait";
                st.worker_wait = "user";
                st.displayed_pip = "grey";
                st.wait_arg = "user";
                recs.push_back(format_record(st));
                continue;
            }
            if (faulty == "postdoneretry") {
                st.op = "fault_post_done_retry";
                st.card_state["c1"] = "done";
                st.card_state["c2"] = "done";
                st.post_done_retry = true;
                recs.push_back(format_record(st));
                continue;
            }
            if (faulty == "staleaction") {
                st.op = "fault_stale_action";
                st.stale_accepted = true;
                recs.push_back(format_record(st));
                continue;
            }
        }

        uint32_t pick = next_rng(rng) % 5u;
        if (pick == 0) {
            std::string cid = (next_rng(rng) % 2u == 0u) ? "c1" : "c2";
            auto desired_cards = st.card_state;
            int desired_epoch = st.c1_epoch;
            if (desired_cards[cid] == "pending") {
                st.op = "activate_card";
                st.card_arg = cid;
                desired_cards[cid] = "active";
                if (cid == "c1") {
                    desired_epoch = (desired_epoch == 1) ? 2 : 1;
                }
            } else if (desired_cards[cid] == "active") {
                st.op = "finish_card";
                st.card_arg = cid;
                desired_cards[cid] = "done";
            } else {
                st.op = "requeue_card";
                st.card_arg = cid;
                desired_cards[cid] = "pending";
            }
            sync_store_and_observe_dashboard(host, desired_cards, st.worker_wait, desired_epoch, st.coord_held, st);
        } else if (pick == 1) {
            std::string nw = (st.worker_wait == "none") ? "user" : (st.worker_wait == "user" ? "review" : "none");
            st.op = "set_wait";
            st.wait_arg = nw;
            st.worker_wait = nw;
            sync_store_and_observe_dashboard(host, st.card_state, st.worker_wait, st.c1_epoch, st.coord_held, st);
        } else if (pick == 2) {
            auto desired_cards = st.card_state;
            desired_cards["c1"] = "done";
            desired_cards["c2"] = "done";
            st.post_done_retry = false;
            sync_store_and_observe_dashboard(host, desired_cards, st.worker_wait, st.c1_epoch, st.coord_held, st);
            CallOutcome lr = host.call(
                "game/sprint/dashboard.star",
                "dispatch_dashboard_action",
                "[\"sprint.retry_card\", {\"judge\": \"j1\", \"card\": \"c1\"}, \"emma\", 100]");
            if (!lr.ok) {
                std::cerr << "dispatch_dashboard_action retry failed: " << lr.error << "\n";
                return 1;
            }
            detail::JsonValue lrv;
            std::string ljerr;
            if (!detail::parse_json(lr.result_json, lrv, ljerr) || !lrv.as_object()) {
                std::cerr << "invalid retry JSON: " << ljerr << "\n";
                return 1;
            }
            const auto& lobj = *lrv.as_object();
            auto ok_it = lobj.find("ok");
            const bool accepted = (ok_it != lobj.end() && ok_it->second.as_bool_or(false));
            st.op = "refuse_post_done_retry";
            if (accepted) {
                st.post_done_retry = true;
            }
        } else if (pick == 3) {
            sync_store_and_observe_dashboard(host, st.card_state, st.worker_wait, st.c1_epoch, st.coord_held, st);
            CallOutcome sr = host.call(
                "game/sprint/dashboard.star",
                "dispatch_dashboard_action",
                "[\"sprint.release\", {\"consumer\": \"w1\", \"gen\": 9999}, \"emma\", 101]");
            if (!sr.ok) {
                std::cerr << "dispatch_dashboard_action release failed: " << sr.error << "\n";
                return 1;
            }
            detail::JsonValue srv;
            std::string sjerr;
            if (!detail::parse_json(sr.result_json, srv, sjerr) || !srv.as_object()) {
                std::cerr << "invalid release JSON: " << sjerr << "\n";
                return 1;
            }
            const auto& sobj = *srv.as_object();
            auto ok_it = sobj.find("ok");
            st.op = "refuse_stale_action";
            st.stale_accepted = (ok_it != sobj.end() && ok_it->second.as_bool_or(false));
        } else {
            sync_store_and_observe_dashboard(host, st.card_state, st.worker_wait, st.c1_epoch, st.coord_held, st);
            st.op = "render_tick";
        }
        recs.push_back(format_record(st));
    }

    std::ofstream out(out_path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "unable to write " << out_path << "\n";
        return 1;
    }
    out << "---- MODULE SprintDashboardTraceData ----\n"
        << "EXTENDS Sequences, Integers\n"
        << "Trace == <<\n";
    for (size_t i = 0; i < recs.size(); ++i) {
        out << "  " << recs[i] << (i + 1 < recs.size() ? "," : "") << "\n";
    }
    out << ">>\n====\n";
    out.flush();

    std::cout << "sprint_dash_walk: seed=" << seed << " records " << recs.size() << " wrote " << out_path << "\n";
    return 0;
}
