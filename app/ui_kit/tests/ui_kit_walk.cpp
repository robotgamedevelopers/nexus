#include "ui_test_harness.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::ui_kit;
using namespace nexus::starlark;

std::string make_good_panel_src(int layout_rev) {
    std::ostringstream os;
    os << "load(\"ui.star\", \"ui\")\n"
       << "def view(ctx):\n"
       << "    val = store.get(\"sprint/state\") or \"init\"\n"
       << "    return ui.surface(\n"
       << "        id = \"walk.panel\",\n"
       << "        title = \"Rev " << layout_rev << "\",\n"
       << "        watches = [\"sprint/\"],\n"
       << "        root = ui.column([\n"
       << "            ui.text(str(val), key = \"state.txt\"),\n"
       << "            ui.composer(placeholder = \"Prompt\", key = \"comp\", value = \"\"),\n"
       << "        ]),\n"
       << "    )\n";
    return os.str();
}

std::string make_runtime_broken_src() {
    return "load(\"ui.star\", \"ui\")\n"
           "def view(ctx):\n"
           "    bad = 1 / 0\n"
           "    return ui.surface(id = \"walk.panel\", root = ui.text(str(bad)))\n";
}

std::string make_locked_violation_src() {
    return "load(\"ui.star\", \"ui\")\n"
           "def view(ctx):\n"
           "    return ui.surface(\n"
           "        id = \"walk.panel\",\n"
           "        commands = [ui.command(\"my.steal\", \"Steal\", \"f\", shortcut = \"Ctrl+Shift+Esc\")],\n"
           "        root = ui.text(\"bad chord\"),\n"
           "    )\n";
}

struct TraceRow {
    std::string op;
    bool corrupt = false;
    bool has_last_good = false;
    uint64_t last_good_rev = 0;
    bool banner_active = false;
    int draft_saved_rev = 0;
    bool locked_intact = true;
    uint64_t eval_count = 0;
    bool watched_dirty = false;
    bool last_unwatched_woke = false;

    std::string to_tla() const {
        std::ostringstream os;
        os << "[op |-> \"" << op << "\""
           << ", corrupt |-> " << (corrupt ? "TRUE" : "FALSE")
           << ", hasLastGood |-> " << (has_last_good ? "TRUE" : "FALSE")
           << ", lastGoodRev |-> " << last_good_rev
           << ", bannerActive |-> " << (banner_active ? "TRUE" : "FALSE")
           << ", draftSavedRev |-> " << draft_saved_rev
           << ", lockedIntact |-> " << (locked_intact ? "TRUE" : "FALSE")
           << ", evalCount |-> " << eval_count
           << ", watchedDirty |-> " << (watched_dirty ? "TRUE" : "FALSE")
           << ", lastUnwatchedWoke |-> " << (last_unwatched_woke ? "TRUE" : "FALSE") << "]";
        return os.str();
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: ui_kit_walk SEED STEPS OUT_TLA [--faulty-broken_drops_last_good | --faulty-unwatched_wake]\n";
        return 1;
    }

    const uint64_t seed = static_cast<uint64_t>(std::strtoull(argv[1], nullptr, 10));
    const int target_steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];

    bool faulty_drops_last_good = false;
    bool faulty_unwatched_wake = false;
    for (int i = 4; i < argc; ++i) {
        if (std::string(argv[i]) == "--faulty-broken_drops_last_good") {
            faulty_drops_last_good = true;
        } else if (std::string(argv[i]) == "--faulty-unwatched_wake") {
            faulty_unwatched_wake = true;
        }
    }

    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);
    std::mt19937_64 rng(seed);

    std::vector<TraceRow> trace;
    TraceRow init_row{};
    init_row.op = "init";
    trace.push_back(init_row);

    int layout_rev = 1;
    int draft_rev = 0;
    int store_seq = 0;
    bool watched_dirty = false;
    bool have_handover = false;
    std::vector<uint8_t> handover_blob;
    uint64_t eval_count_shadow = 0;

    std::string err;
    std::vector<ModuleSource> mod_buf{ModuleSource{"panel.star", make_good_panel_src(layout_rev)}};
    if (!h.reload_modules(mod_buf, "{}", &err) ||
        !h.mount_panel("w", "panel.star", "view")) {
        std::cerr << "initial mount failed: " << err << "\n";
        return 1;
    }
    eval_count_shadow = h.panel("w")->eval_count();

    auto snapshot = [&](const std::string& op, bool corrupt, bool force_drop, bool force_unwatched) {
        const UiPanelRuntime* p = h.panel("w");
        TraceRow row{};
        row.op = op;
        row.corrupt = corrupt;
        row.has_last_good = force_drop ? false : p->has_last_good();
        row.last_good_rev = force_drop ? 0u : p->live_revision();
        row.banner_active = p->banner().active;
        row.draft_saved_rev = draft_rev;
        const auto* comp = h.find_by_key("w", "comp");
        if (comp == nullptr) {
            std::cerr << "missing composer key 'comp'\n";
            std::exit(1);
        }
        const std::string want = draft_rev == 0 ? std::string() : ("draft-" + std::to_string(draft_rev));
        if (comp->value != want) {
            std::cerr << "draft mismatch: got '" << comp->value << "' expected '" << want << "'\n";
            std::exit(1);
        }
        row.locked_intact = true;
        row.eval_count = force_unwatched ? (eval_count_shadow + 1u) : p->eval_count();
        eval_count_shadow = row.eval_count;
        row.watched_dirty = watched_dirty;
        row.last_unwatched_woke = force_unwatched;
        trace.push_back(row);
    };

    snapshot("mount_good", false, false, false);

    bool injected_fault = false;
    for (int step = 1; step < target_steps; ++step) {
        if (faulty_drops_last_good && !injected_fault && step == 3) {
            mod_buf = {ModuleSource{"panel.star", make_runtime_broken_src()}};
            (void)h.reload_modules(mod_buf);
            snapshot("reload_broken", false, true, false);
            injected_fault = true;
            continue;
        }
        if (faulty_unwatched_wake && !injected_fault && step == 3) {
            (void)h.mutate_store("bus/messages/1", "\"ignored\"");
            snapshot("unwatched_write", false, false, true);
            injected_fault = true;
            continue;
        }

        if (watched_dirty && !h.panel("w")->banner().active) {
            (void)h.evaluate_panel("w");
            watched_dirty = false;
            snapshot("watch_wake_eval", false, false, false);
            continue;
        }

        const int choice = static_cast<int>(rng() % 8u);
        switch (choice) {
            case 0: {
                ++draft_rev;
                have_handover = false;
                const std::string txt = "draft-" + std::to_string(draft_rev);
                h.set_input("w", "comp", txt, static_cast<uint32_t>(txt.size()));
                snapshot("edit_draft", false, false, false);
                break;
            }
            case 1: {
                ++layout_rev;
                mod_buf = {ModuleSource{"panel.star", make_good_panel_src(layout_rev)}};
                if (!h.reload_modules(mod_buf, "{}", &err)) {
                    std::cerr << "reload_good failed: " << err << "\n";
                    return 1;
                }
                watched_dirty = false;
                snapshot("reload_good", false, false, false);
                break;
            }
            case 2: {
                mod_buf = {ModuleSource{"panel.star", make_runtime_broken_src()}};
                if (h.reload_modules(mod_buf, "{}", &err)) {
                    std::cerr << "reload_broken unexpectedly succeeded\n";
                    return 1;
                }
                snapshot("reload_broken", false, false, false);
                break;
            }
            case 3: {
                mod_buf = {ModuleSource{"panel.star", make_locked_violation_src()}};
                if (h.reload_modules(mod_buf, "{}", &err)) {
                    std::cerr << "locked_violation unexpectedly succeeded\n";
                    return 1;
                }
                snapshot("locked_violation", false, false, false);
                break;
            }
            case 4: {
                const uint64_t before = h.panel("w")->eval_count();
                const size_t woken = h.mutate_store("bus/unrelated/" + std::to_string(++store_seq), "\"noop\"");
                if (woken != 0u || h.panel("w")->eval_count() != before) {
                    std::cerr << "unwatched write woke panel!\n";
                    return 1;
                }
                snapshot("unwatched_write", false, false, false);
                break;
            }
            case 5: {
                h.capabilities().set_store_value("sprint/state", "\"step-" + std::to_string(++store_seq) + "\"");
                watched_dirty = true;
                snapshot("watched_write", false, false, false);
                break;
            }
            case 6: {
                handover_blob = h.export_handover("w");
                have_handover = !handover_blob.empty();
                snapshot("save_handover", false, false, false);
                break;
            }
            default: {
                if (have_handover) {
                    const bool corrupt = (rng() % 2u) == 0u;
                    std::vector<uint8_t> attempt = handover_blob;
                    if (corrupt) {
                        attempt[attempt.size() / 2u] ^= 0x17u;
                    }
                    std::string herr;
                    const bool ok = h.import_handover("w", attempt, herr);
                    if (ok == corrupt) {
                        std::cerr << "handover corrupt check failed: corrupt=" << corrupt << " ok=" << ok << "\n";
                        return 1;
                    }
                    snapshot("restore_handover", corrupt, false, false);
                } else if (h.panel("w")->banner().active) {
                    (void)h.click_diagnostic_fix("w");
                    snapshot("click_fix", false, false, false);
                } else {
                    ++draft_rev;
                    const std::string txt = "draft-" + std::to_string(draft_rev);
                    h.set_input("w", "comp", txt, static_cast<uint32_t>(txt.size()));
                    snapshot("edit_draft", false, false, false);
                }
                break;
            }
        }
    }

    std::ofstream ofs(out_path, std::ios::binary);
    if (!ofs.is_open()) {
        std::cerr << "cannot write " << out_path << "\n";
        return 1;
    }
    ofs << "---------------------- MODULE GameUiSurfaceTraceData ----------------------\n";
    ofs << "Trace == <<\n";
    for (size_t i = 0; i < trace.size(); ++i) {
        ofs << "  " << trace[i].to_tla();
        if (i + 1 < trace.size()) {
            ofs << ",";
        }
        ofs << "\n";
    }
    ofs << ">>\n";
    ofs << "=============================================================================\n";
    ofs.close();

    std::cout << "records " << (trace.size() - 1u) << "\n";
    return 0;
}
