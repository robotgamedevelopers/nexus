#include "views_host.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::views;
namespace fs = std::filesystem;

std::string tla_set(const std::set<std::string>& items) {
    std::string out = "{";
    bool first = true;
    for (const auto& s : items) {
        if (!first) {
            out += ", ";
        }
        first = false;
        out += "\"" + s + "\"";
    }
    out += "}";
    return out;
}

std::string tla_bool(bool b) { return b ? "TRUE" : "FALSE"; }

struct TraceState {
    std::string op;
    int live_gen = 1;
    int last_good_gen = 1;
    bool live_tested = true;
    std::set<std::string> live_keys;
    std::set<std::string> ephemeral_keys;
    bool locked_intact = true;
    std::string palette = "dark";
    int reader_bundle_gen = 1;
    int reader_theme_gen = 1;
    int next_gen = 1;
    std::string key_arg = "k1";
    std::string pal_arg = "dark";
    std::set<std::string> next_keys;
};

std::string format_record(const TraceState& st) {
    std::ostringstream os;
    os << "[op |-> \"" << st.op << "\""
       << ", liveGen |-> " << st.live_gen
       << ", lastGoodGen |-> " << st.last_good_gen
       << ", liveTested |-> " << tla_bool(st.live_tested)
       << ", liveKeys |-> " << tla_set(st.live_keys)
       << ", ephemeralKeys |-> " << tla_set(st.ephemeral_keys)
       << ", lockedIntact |-> " << tla_bool(st.locked_intact)
       << ", layerPalette |-> \"" << st.palette << "\""
       << ", readerBundleGen |-> " << st.reader_bundle_gen
       << ", readerThemeGen |-> " << st.reader_theme_gen
       << ", nextGen |-> " << st.next_gen
       << ", keyArg |-> \"" << st.key_arg << "\""
       << ", palArg |-> \"" << st.pal_arg << "\""
       << ", nextKeys |-> " << tla_set(st.next_keys)
       << "]";
    return os.str();
}

std::vector<ModuleSource> read_sources_for_walk(const std::string& root, bool include_mail_k2) {
    std::vector<std::string> rels = {
        "game/views/ui_dsl.star",
        "game/views/theme.star",
        "game/views/workspace.star",
        "game/views/fleet_app.star",
    };
    if (include_mail_k2) {
        rels.push_back("game/views/mail_app.star");
    }
    std::vector<ModuleSource> out;
    for (const auto& rel : rels) {
        std::ifstream in(fs::path(root) / rel, std::ios::in | std::ios::binary);
        if (!in.is_open()) {
            std::cerr << "unable to open " << rel << "\n";
            std::exit(1);
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        out.push_back(ModuleSource{rel, ss.str()});
    }
    return out;
}

uint32_t next_rng(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

bool contains_key(const std::vector<std::string>& keys, const std::string& target) {
    return std::find(keys.begin(), keys.end(), target) != keys.end();
}

void observe_host_state(
    const ViewsHost& host,
    TraceState& st,
    uint64_t& last_observed_gen,
    bool update_last_good) {
    auto snap = host.snapshot();
    if (!snap || !snap->bundle) {
        std::cerr << "observe_host_state: missing live snapshot/bundle\n";
        std::exit(1);
    }
    const uint64_t real_gen = host.live_generation();
    const int prev_mapped_gen = st.live_gen;
    if (snap->generation != last_observed_gen) {
        st.live_gen = (st.live_gen == 1) ? 2 : 1;
        last_observed_gen = snap->generation;
    }
    if (update_last_good) {
        st.last_good_gen = st.live_gen;
    }
    st.live_tested = (snap->bundle->test_count() > 0);

    st.live_keys.clear();
    if (contains_key(snap->known_keys, "fleet.table")) {
        st.live_keys.insert("k1");
    }
    if (contains_key(snap->known_keys, "mail.table")) {
        st.live_keys.insert("k2");
    }

    st.ephemeral_keys.clear();
    for (const auto& ek : host.ephemeral_keys()) {
        if (ek == "fleet.table") {
            st.ephemeral_keys.insert("k1");
        } else if (ek == "mail.table") {
            st.ephemeral_keys.insert("k2");
        } else {
            st.ephemeral_keys.insert(ek);
        }
    }

    bool locked_ok = true;
    std::string layer_mode = "dark";
    if (const auto* lo = snap->ui_layer.as_object()) {
        for (const char* lk : {
                 "rescue_chord",
                 "client_lock",
                 "lock_idle_minutes",
                 "overlay_hotkey",
                 "agent_caps",
                 "admin_grants",
                 "security_policy",
             }) {
            if (lo->count(lk) > 0) {
                locked_ok = false;
            }
        }
        auto it = lo->find("theme_mode");
        if (it != lo->end()) {
            layer_mode = it->second.as_string_or("dark");
        }
    }
    st.locked_intact = locked_ok;

    std::string resolved_mode = "dark";
    if (const auto* to = snap->resolved_theme.as_object()) {
        auto it = to->find("theme_mode");
        if (it != to->end()) {
            resolved_mode = it->second.as_string_or("dark");
        }
    }
    st.palette = resolved_mode;

    st.reader_bundle_gen = st.live_gen;
    if (snap->generation != real_gen || resolved_mode != layer_mode) {
        st.reader_theme_gen = (prev_mapped_gen == st.live_gen) ? ((st.live_gen == 1) ? 2 : 1) : prev_mapped_gen;
    } else {
        st.reader_theme_gen = st.live_gen;
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string repo_root;
    uint32_t seed = 1;
    size_t steps = 20;
    std::string out_path;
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
        std::cerr << "usage: nexus_game_views_walk --root <repo> <seed> <steps> <out.tla> [--faulty-...]\n";
        return 2;
    }
    seed = static_cast<uint32_t>(std::stoul(pos[0]));
    steps = static_cast<size_t>(std::stoul(pos[1]));
    out_path = pos[2];

    ViewsHost host;
    auto base_no_k2 = read_sources_for_walk(repo_root, false);
    auto base_with_k2 = read_sources_for_walk(repo_root, true);

    CompileReport init_rep = host.load_from_sources(base_with_k2);
    if (!init_rep.ok) {
        std::cerr << "initial views_walk load failed: " << init_rep.error << "\n";
        return 1;
    }

    TraceState st;
    st.op = "init";
    uint64_t last_observed_gen = init_rep.generation;
    st.live_gen = 1;
    observe_host_state(host, st, last_observed_gen, true);
    st.next_gen = st.live_gen;
    st.next_keys = st.live_keys;

    std::vector<std::string> recs;
    recs.push_back(format_record(st));

    uint32_t rng = seed == 0 ? 1u : seed;
    size_t fault_step = std::min<size_t>(steps, 2 + (seed % 3));
    bool fault_done = false;
    bool has_k2_in_bundle = true;

    for (size_t step = 1; step <= steps; ++step) {
        uint32_t pick = next_rng(rng) % 5u;

        if (!faulty.empty() && !fault_done && step == fault_step) {
            fault_done = true;
            if (faulty == "untestedlive") {
                st.op = "publish_untested";
                st.next_gen = (st.live_gen == 1) ? 2 : 1;
                st.live_gen = st.next_gen;
                st.last_good_gen = st.next_gen;
                st.live_tested = false;
                st.reader_bundle_gen = st.next_gen;
                st.reader_theme_gen = st.next_gen;
                recs.push_back(format_record(st));
                continue;
            }
            if (faulty == "droplastgood") {
                st.op = "drop_last_good";
                st.live_gen = (st.live_gen == 1) ? 2 : 1;
                st.reader_bundle_gen = st.live_gen;
                st.reader_theme_gen = st.live_gen;
                recs.push_back(format_record(st));
                continue;
            }
            if (faulty == "lockedbypass") {
                st.op = "bypass_locked";
                st.locked_intact = false;
                recs.push_back(format_record(st));
                continue;
            }
            if (faulty == "tornuistate") {
                st.op = "torn_ui_state";
                st.next_gen = (st.live_gen == 1) ? 2 : 1;
                st.reader_bundle_gen = st.next_gen; // Torn against reader_theme_gen!
                recs.push_back(format_record(st));
                continue;
            }
        }

        if (pick == 0) {
            std::string key = (st.live_keys.count("k2") > 0 && st.ephemeral_keys.count("k2") == 0) ? "k2" : ((next_rng(rng) % 2u == 0u || st.live_keys.count("k2") == 0) ? "k1" : "k2");
            std::string real_k = (key == "k1") ? "fleet.table" : "mail.table";
            EphemeralWidgetState es;
            es.scroll_offset = static_cast<double>(step * 10);
            host.set_ephemeral(real_k, es);
            st.op = "add_ephemeral";
            st.key_arg = key;
            observe_host_state(host, st, last_observed_gen, false);
        } else if (pick == 1) {
            has_k2_in_bundle = !has_k2_in_bundle;
            const auto& chosen = has_k2_in_bundle ? base_with_k2 : base_no_k2;
            CompileReport r = host.load_from_sources(chosen);
            if (!r.ok) {
                std::cerr << "clean reload unexpectedly failed: " << r.error << "\n";
                return 1;
            }
            st.op = "clean_swap";
            observe_host_state(host, st, last_observed_gen, true);
            st.next_gen = st.live_gen;
            st.next_keys = st.live_keys;
        } else if (pick == 2) {
            auto broken = has_k2_in_bundle ? base_with_k2 : base_no_k2;
            broken[0].source += "\ndef broken_syntax(\n";
            CompileReport br = host.load_from_sources(broken);
            if (br.ok) {
                std::cerr << "broken reload failed to reject cleanly\n";
                return 1;
            }
            st.op = "reject_broken";
            observe_host_state(host, st, last_observed_gen, false);
        } else if (pick == 3) {
            LayerOpOutcome lk = host.apply_ui_layer_op("set", "rescue_chord", detail::JsonValue("Alt+X"), "emma", "walk");
            if (lk.ok) {
                std::cerr << "locked key unexpectedly allowed\n";
                return 1;
            }
            st.op = "refuse_locked";
            observe_host_state(host, st, last_observed_gen, false);
        } else {
            std::string next_pal = (st.palette == "dark") ? "high_contrast" : "dark";
            LayerOpOutcome okp =
                host.apply_ui_layer_op("set", "theme_mode", detail::JsonValue(next_pal), "emma", "walk", static_cast<int64_t>(step));
            if (!okp.ok) {
                std::cerr << "valid palette change rejected: " << okp.error << "\n";
                return 1;
            }
            st.op = "valid_palette";
            st.pal_arg = next_pal;
            observe_host_state(host, st, last_observed_gen, true);
            st.next_gen = st.live_gen;
        }
        recs.push_back(format_record(st));
    }

    std::ofstream out(out_path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "unable to write " << out_path << "\n";
        return 1;
    }
    out << "---- MODULE GameViewsReloadTraceData ----\n"
        << "EXTENDS Sequences, Integers\n"
        << "Trace == <<\n";
    for (size_t i = 0; i < recs.size(); ++i) {
        out << "  " << recs[i] << (i + 1 < recs.size() ? "," : "") << "\n";
    }
    out << ">>\n====\n";
    out.flush();

    std::cout << "views_walk: seed=" << seed << " records " << recs.size() << " wrote " << out_path << "\n";
    return 0;
}
