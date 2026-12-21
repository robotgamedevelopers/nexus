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

void sync_store_and_check_dashboard(ViewsHost& host, const DashTraceState& s, bool expect_r239_pulse) {
    auto& caps = host.capabilities();
    caps.reset_all();
    caps.set_store_value("sprint/meta", detail::JsonValue(detail::JsonObject{
        {"epoch", detail::JsonValue(static_cast<int64_t>(s.c1_epoch))},
        {"coordinator", detail::JsonValue("emma")},
    }));
    caps.set_store_value("sprint/stream/s1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("s1")},
        {"mode", detail::JsonValue("auto")},
        {"done_emitted", detail::JsonValue(s.card_state.at("c1") == "done" && s.card_state.at("c2") == "done")},
        {"base_sha", detail::JsonValue("1111111111111111111111111111111111111111")},
    }));
    for (const char* cid : {"c1", "c2"}) {
        std::string st_str = s.card_state.at(cid);
        std::string mapped = (st_str == "done") ? "landed" : (st_str == "active" ? "active" : "ready");
        caps.set_store_value(std::string("sprint/card/") + cid, detail::JsonValue(detail::JsonObject{
            {"id", detail::JsonValue(cid)},
            {"stream", detail::JsonValue("s1")},
            {"state", detail::JsonValue(mapped)},
            {"attempt", detail::JsonValue(static_cast<int64_t>(s.c1_epoch))},
            {"owner_seat", detail::JsonValue(st_str == "active" ? "w1" : "")},
            {"read_ok", detail::JsonValue(true)},
            {"gate_ok", detail::JsonValue(true)},
            {"ci_ok", detail::JsonValue(true)},
        }));
    }
    caps.set_store_value("sprint/row/emma", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("emma")},
        {"role", detail::JsonValue("coordinator")},
        {"held", detail::JsonValue(s.coord_held)},
        {"online", detail::JsonValue(true)},
    }));
    caps.set_store_value("sprint/row/w1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("w1")},
        {"role", detail::JsonValue("worker")},
        {"held", detail::JsonValue(false)},
        {"online", detail::JsonValue(true)},
        {"pending_self_wake", detail::JsonValue(s.worker_wait == "user")},
        {"open_turn", detail::JsonValue(s.worker_wait == "review")},
    }));
    caps.set_store_value("sprint/judge/j1", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("j1")},
        {"card_id", detail::JsonValue("c1")},
        {"stream", detail::JsonValue("s1")},
        {"kind", detail::JsonValue("land-rate")},
        {"state", detail::JsonValue("open")},
    }));

    CallOutcome surf = host.call("scripts/sprint/dashboard.star", "build_sprint_dashboard", "[]");
    if (!surf.ok) {
        std::cerr << "dashboard build failed during walk: " << surf.error << "\n";
        std::exit(1);
    }
    if (expect_r239_pulse && surf.result_json.find("\"pulse_blue\"") == std::string::npos) {
        std::cerr << "R239 wait signal did not render pulse_blue in live dashboard\n";
        std::exit(1);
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
    st.displayed_pip = "grey";
    st.coord_held = true;
    st.coord_assigned = false;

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
            if (st.card_state[cid] == "pending") {
                st.op = "activate_card";
                st.card_arg = cid;
                st.card_state[cid] = "active";
                if (cid == "c1") {
                    st.c1_epoch = (st.c1_epoch == 1) ? 2 : 1;
                }
            } else if (st.card_state[cid] == "active") {
                st.op = "finish_card";
                st.card_arg = cid;
                st.card_state[cid] = "done";
            } else {
                st.op = "requeue_card";
                st.card_arg = cid;
                st.card_state[cid] = "pending";
            }
            sync_store_and_check_dashboard(host, st, st.worker_wait != "none");
        } else if (pick == 1) {
            std::string nw = (st.worker_wait == "none") ? "user" : (st.worker_wait == "user" ? "review" : "none");
            st.op = "set_wait";
            st.wait_arg = nw;
            st.worker_wait = nw;
            st.displayed_pip = (nw == "none") ? "grey" : "pulse_blue";
            sync_store_and_check_dashboard(host, st, nw != "none");
        } else if (pick == 2) {
            // Done stream -> verify real dispatch_dashboard_action refuses land-rate retry!
            st.card_state["c1"] = "done";
            st.card_state["c2"] = "done";
            sync_store_and_check_dashboard(host, st, st.worker_wait != "none");
            CallOutcome lr = host.call(
                "scripts/sprint/dashboard.star",
                "dispatch_dashboard_action",
                "[\"sprint.retry_card\", {\"judge\": \"j1\", \"card\": \"c1\"}, \"emma\", 100]");
            if (!lr.ok || lr.result_json.find("post_done_retry_refused") == std::string::npos) {
                std::cerr << "expected post_done_retry_refused, got " << lr.result_json << "\n";
                return 1;
            }
            st.op = "refuse_post_done_retry";
            st.post_done_retry = false;
        } else if (pick == 3) {
            // Verify stale release gen is refused safely by dashboard dispatch.
            sync_store_and_check_dashboard(host, st, st.worker_wait != "none");
            CallOutcome sr = host.call(
                "scripts/sprint/dashboard.star",
                "dispatch_dashboard_action",
                "[\"sprint.release\", {\"consumer\": \"w1\", \"gen\": 9999}, \"emma\", 101]");
            if (!sr.ok || sr.result_json.find("\"ok\":false") == std::string::npos) {
                std::cerr << "expected stale consumer release refusal, got " << sr.result_json << "\n";
                return 1;
            }
            st.op = "refuse_stale_action";
            st.stale_accepted = false;
        } else {
            sync_store_and_check_dashboard(host, st, st.worker_wait != "none");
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
