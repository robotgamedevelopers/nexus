#include "ui_test_harness.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using namespace nexus::ui_kit;
using namespace nexus::starlark;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

void test_all_32_widgets_and_responsive_viewport() {
    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);

    const std::string mod_src = R"(
load("ui.star", "ui")

def view(ctx):
    cls = ui.viewport_class(ctx)
    return ui.surface(
        id = "demo.all32",
        title = "All 32 Primitives",
        watches = ["demo/"],
        local_defaults = {"filter.box": "init"},
        tokens = {"accent": "#58a6ff"},
        root = ui.column([
            ui.row([ui.text("mode=" + cls, key = "vp_text"), ui.badge("OK", tone = "good")]),
            ui.stack([ui.card(title = "Card", children = [ui.section(title = "Sec", children = [ui.markdown("# Hi")])])]),
            ui.split(
                ui.collapsible("Logs", children = [ui.log_stream(["line 1", "line 2"])], open = True, key = "logs.col"),
                ui.grid([
                    ui.scroll([ui.code_diff(diff_text = "+add\n-del")], key = "scroll.diff"),
                    ui.kv_list(items = [{"k": "a", "v": "b"}]),
                ], columns = 2),
                ratio = 0.4,
                key = "split.main",
            ),
            ui.tabs(tabs = ["One", "Two"], active = "One", key = "tabs.main", children = [
                ui.data_table(columns = ["id"], rows = [["1"]], key = "tbl.main"),
            ]),
            ui.toolbar([
                ui.cursor_pip(state = "pulse", label = "Emma", key = "pip.emma"),
                ui.knight_rider(active = 2, lamps = 5, key = "kr.fleet"),
                ui.meter(value = 50, max_value = 100, label = "Mem"),
                ui.sparkline(series = [1.0, 3.0, 2.0]),
                ui.terminal_slot("pty-1", key = "term.1"),
                ui.composer(placeholder = "Prompt...", queued = True, key = "comp.1"),
            ]),
            ui.row([
                ui.button("Run", key = "btn.run", action = ui.set_local("custom.flag", True)),
                ui.toggle("Auto", checked = False, key = "tog.auto"),
                ui.segmented(options = ["A", "B"], value = "A", key = "seg.mode"),
                ui.select(options = ["x", "y"], value = "x", key = "sel.item"),
                ui.text_input(value = "hi", key = "inp.text"),
                ui.search_input(value = "", key = "filter.box"),
                ui.empty_state("Nothing here", description = "Idle"),
            ]),
            ui.modal("Alert", [ui.text("Modal body")], open = False, key = "modal.1"),
        ]),
    )
)";

    std::string err;
    CHECK(h.reload_modules({ModuleSource{"all32.star", mod_src}}, "{}", &err));
    CHECK(h.mount_panel("all32", "all32.star", "view", "{\"viewport\":{\"width\":1440}}"));

    const UiPanelRuntime* rt = h.panel("all32");
    CHECK(rt != nullptr);
    CHECK(rt->has_last_good());
    CHECK(rt->last_good().surface_id() == "demo.all32");
    CHECK(rt->last_good().nodes().size() >= 32u);

    // Ensure every single one of the 32 WidgetKind values is present cleanly.
    for (uint8_t k = 0; k < kWidgetKindCount; ++k) {
        const auto matches = h.find_all_by_kind("all32", static_cast<WidgetKind>(k));
        CHECK(!matches.empty());
        CHECK(!widget_kind_name(static_cast<WidgetKind>(k)).empty());
    }

    const ReconciledNode* vp = h.find_by_key("all32", "vp_text");
    CHECK(vp != nullptr && vp->value == "mode=desktop");

    h.set_viewport(800u, 600u);
    vp = h.find_by_key("all32", "vp_text");
    CHECK(vp != nullptr && vp->value == "mode=tablet");

    h.set_viewport(390u, 844u);
    vp = h.find_by_key("all32", "vp_text");
    CHECK(vp != nullptr && vp->value == "mode=phone");

    std::printf("[PASS] test_all_32_widgets_and_responsive_viewport\n");
}

void test_watches_filtering_and_zero_unwatched_evals() {
    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);

    const std::string mod_src = R"(
load("ui.star", "ui")

def sprint_view(ctx):
    val = store.get("sprint/cards/1") or "pending"
    return ui.surface(
        id = "sprint.board",
        watches = ["sprint/cards/"],
        root = ui.column([ui.text(str(val), key = "sprint.status")]),
    )

def fleet_view(ctx):
    val = store.get("fleet/machines/vision") or "up"
    return ui.surface(
        id = "fleet.board",
        watches = ["fleet/machines/"],
        root = ui.column([ui.text(str(val), key = "fleet.status")]),
    )
)";

    CHECK(h.reload_modules({ModuleSource{"boards.star", mod_src}}));
    CHECK(h.mount_panel("sprint", "boards.star", "sprint_view"));
    CHECK(h.mount_panel("fleet", "boards.star", "fleet_view"));

    CHECK(h.panel("sprint")->eval_count() == 1u);
    CHECK(h.panel("fleet")->eval_count() == 1u);

    // Unwatched write MUST trigger 0 Starlark evaluations.
    const size_t w0 = h.mutate_store("bus/messages/123", "\"hello\"");
    CHECK(w0 == 0u);
    CHECK(h.panel("sprint")->eval_count() == 1u);
    CHECK(h.panel("fleet")->eval_count() == 1u);

    // Watched write on sprint wakes ONLY sprint panel.
    const size_t w1 = h.mutate_store("sprint/cards/1", "\"landed\"");
    CHECK(w1 == 1u);
    CHECK(h.panel("sprint")->eval_count() == 2u);
    CHECK(h.panel("fleet")->eval_count() == 1u);
    CHECK(h.find_by_key("sprint", "sprint.status")->value == "landed");

    // Watched write on fleet wakes ONLY fleet panel.
    const size_t w2 = h.mutate_store("fleet/machines/vision", "\"busy\"");
    CHECK(w2 == 1u);
    CHECK(h.panel("sprint")->eval_count() == 2u);
    CHECK(h.panel("fleet")->eval_count() == 2u);
    CHECK(h.find_by_key("fleet", "fleet.status")->value == "busy");

    std::printf("[PASS] test_watches_filtering_and_zero_unwatched_evals\n");
}

void test_r239_cursor_pip_and_theme_tokens() {
    // Verify R239 state matrix deterministically.
    CHECK(compute_cursor_pip_look({true, false, false, false, false}) == CursorPipLook::Pulse);
    CHECK(compute_cursor_pip_look({false, true, false, false, false}) == CursorPipLook::Pulse);
    CHECK(compute_cursor_pip_look({false, false, false, false, false}) == CursorPipLook::Grey);
    CHECK(compute_cursor_pip_look({false, true, true, false, false}) == CursorPipLook::Red);
    CHECK(compute_cursor_pip_look({false, true, false, true, false}) == CursorPipLook::Outline);
    CHECK(compute_cursor_pip_look({false, true, false, false, true}) == CursorPipLook::None);
    CHECK(cursor_pip_look_name(CursorPipLook::Pulse) == "pulse");
    CHECK(cursor_pip_look_name(CursorPipLook::Grey) == "grey");

    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);
    const std::string src = R"(
load("ui.star", "ui")

def view(ctx):
    return ui.surface(
        id = "cursor.matrix",
        root = ui.row([
            ui.cursor_pip(state = "pulse", key = "c.pulse"),
            ui.cursor_pip(state = "grey", key = "c.grey"),
            ui.cursor_pip(state = "red", key = "c.red"),
            ui.cursor_pip(state = "outline", key = "c.outline"),
            ui.cursor_pip(state = "none", key = "c.none"),
            ui.text(str(ui.tokens["tab.height"]) + ":" + str(ui.tokens["tab.tab_height"]), key = "tab.dims"),
        ]),
    )
)";
    CHECK(h.reload_modules({ModuleSource{"cursor.star", src}}));
    CHECK(h.mount_panel("cursor", "cursor.star", "view"));
    CHECK(h.find_by_key("cursor", "c.pulse")->value == "pulse");
    CHECK(h.find_by_key("cursor", "c.grey")->value == "grey");
    CHECK(h.find_by_key("cursor", "c.red")->value == "red");
    CHECK(h.find_by_key("cursor", "c.outline")->value == "outline");
    CHECK(h.find_by_key("cursor", "c.none")->value == "none");
    CHECK(h.find_by_key("cursor", "tab.dims")->value == "52:42");

    std::printf("[PASS] test_r239_cursor_pip_and_theme_tokens\n");
}

void test_command_registry_capabilities_confirm_and_trace() {
    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);

    const std::string src = R"(
load("ui.star", "ui")

def on_land(args):
    card_id = args.get("id", "c0")
    store.txn([{"key": "sprint/cards/" + card_id, "value": "landed"}])
    return {"landed": card_id}

def view(ctx):
    return ui.surface(
        id = "cmd.panel",
        commands = [
            ui.command(
                id = "sprint.land_card",
                title = "Land Ready Card",
                handler = "on_land",
                shortcut = "Cmd+Return",
                palette = True,
                capability = "store_txn",
                confirm = {"title": "Land?", "body": "Commit card."},
                trace_action = "card_landed",
            ),
        ],
        root = ui.row([
            ui.button("Land", key = "btn.land",
                action = ui.action("sprint.land_card", args = {"id": "c42"}, confirm = {"title": "Land?", "body": "Commit card."})),
        ]),
    )
)";

    CHECK(h.reload_modules({ModuleSource{"cmds.star", src}}));
    CHECK(h.mount_panel("cmd", "cmds.star", "view"));

    // Command palette lookup
    const auto pal = h.search_palette("cmd", "Ready");
    CHECK(pal.size() == 1u);
    CHECK(pal[0].id == "sprint.land_card");
    CHECK(pal[0].shortcut == "Cmd+Return");
    CHECK(pal[0].requires_confirm);

    // Unconfirmed click MUST pause cleanly and ask for confirmation
    const auto unconf = h.click("cmd", "btn.land", false);
    CHECK(!unconf.ok && unconf.needs_confirmation);
    CHECK(!h.capabilities().get_store_value("sprint/cards/c42").has_value());

    // Capability policy denial (S2): deny store_txn
    auto pol = h.capabilities().policy();
    pol.store_txn = false;
    h.capabilities().set_policy(pol);
    const auto denied = h.click("cmd", "btn.land", true);
    CHECK(!denied.ok && denied.capability_denied);

    // Re-allow store_txn and trigger via shortcut
    pol.store_txn = true;
    h.capabilities().set_policy(pol);
    const auto ok_sc = h.trigger_shortcut("cmd", "Cmd+Return", "{\"id\":\"c42\"}", true);
    CHECK(ok_sc.ok);
    CHECK(h.capabilities().get_store_value("sprint/cards/c42").value_or("") == "\"landed\"");

    // Structured TraceRecord emitted automatically
    const auto traces = h.capabilities().trace_records();
    CHECK(!traces.empty());
    CHECK(traces.back().action == "card_landed");

    std::printf("[PASS] test_command_registry_capabilities_confirm_and_trace\n");
}

void test_keyed_reconciliation_virtualized_and_l6_handover() {
    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);

    const std::string v1 = R"(
load("ui.star", "ui")

def view(ctx):
    return ui.surface(
        id = "reconcile.panel",
        local_defaults = {"search.box": ""},
        root = ui.split(
            ui.column([
                ui.search_input(key = "search.box", value = ""),
                ui.tabs(tabs = ["Board", "Diff"], active = "Board", key = "main.tabs", children = [
                    ui.data_table(columns = ["id", "title"], rows = [["1", "One"]], row_height = 28.0, virtualized = True, key = "sprint.tbl"),
                ]),
                ui.collapsible("Details", open = False, key = "col.det", children = [ui.text("d")]),
                ui.toggle("Follow", checked = False, key = "tog.follow"),
            ]),
            ui.composer(placeholder = "Type message...", key = "composer.main", value = ""),
            ratio = 0.5,
            key = "main.split",
        ),
    )
)";

    CHECK(h.reload_modules({ModuleSource{"rec.star", v1}}));
    CHECK(h.mount_panel("rec", "rec.star", "view"));

    // Mutate ephemeral UI state
    h.set_input("rec", "composer.main", "hello glenn draft", 11u, 6u, 11u);
    h.set_scroll("rec", "sprint.tbl", 2800.0f); // row 2800 / 28 = 100
    h.set_split("rec", "main.split", 0.72f);
    h.set_sort("rec", "sprint.tbl", "priority", true);
    h.set_filter("rec", "search.box", "urgent");
    h.select_tab("rec", "main.tabs", "Diff");
    CHECK(h.click("rec", "col.det").ok);
    CHECK(h.click("rec", "tog.follow").ok);

    // Hot-reload v2 Starlark UI tree: ALL keyed state must survive
    const std::string v2 = R"(
load("ui.star", "ui")

def view(ctx):
    return ui.surface(
        id = "reconcile.panel",
        title = "Upgraded V2 Layout",
        local_defaults = {"search.box": "default_should_not_overwrite"},
        root = ui.split(
            ui.column([
                ui.badge("V2", tone = "accent"),
                ui.search_input(key = "search.box", value = ""),
                ui.tabs(tabs = ["Board", "Diff"], active = "Board", key = "main.tabs", children = [
                    ui.data_table(columns = ["id", "title"], rows = [["1", "V2"]], row_height = 28.0, virtualized = True, key = "sprint.tbl"),
                ]),
                ui.collapsible("Details v2", open = False, key = "col.det", children = [ui.text("d2")]),
                ui.toggle("Follow", checked = False, key = "tog.follow"),
            ]),
            ui.composer(placeholder = "V2 composer...", key = "composer.main", value = "ignored_server_val"),
            ratio = 0.3,
            key = "main.split",
        ),
    )
)";
    CHECK(h.reload_modules({ModuleSource{"rec.star", v2}}));

    const auto* comp = h.find_by_key("rec", "composer.main");
    CHECK(comp != nullptr && comp->value == "hello glenn draft" && comp->caret_pos == 11u &&
          comp->sel_start == 6u && comp->sel_end == 11u);

    const auto* tbl = h.find_by_key("rec", "sprint.tbl");
    CHECK(tbl != nullptr && tbl->visible_row_start == 100u &&
          tbl->sort_column == "priority" && tbl->sort_descending);

    const auto* spl = h.find_by_key("rec", "main.split");
    CHECK(spl != nullptr && spl->split_ratio > 0.71f && spl->split_ratio < 0.73f);

    CHECK(h.find_by_key("rec", "search.box")->value == "urgent");
    CHECK(h.find_by_key("rec", "main.tabs")->active_tab_key == "Diff");
    CHECK(h.find_by_key("rec", "col.det")->open_or_checked == true);
    CHECK(h.find_by_key("rec", "tog.follow")->open_or_checked == true);

    // L6 Swap Handover serialization + CRC-32C tamper check + fresh harness restore
    std::vector<uint8_t> blob = h.export_handover("rec");
    CHECK(blob.size() > 32u);

    std::vector<uint8_t> corrupt = blob;
    corrupt[corrupt.size() / 2u] ^= 0x5Au;
    std::string h_err;
    CHECK(!h.import_handover("rec", corrupt, h_err));
    CHECK(h_err.find("CRC-32C") != std::string::npos);

    UiTestHarness swapped_engine(NEXUS_UI_KIT_PRELUDE_DIR);
    CHECK(swapped_engine.reload_modules({ModuleSource{"rec.star", v2}}));
    CHECK(swapped_engine.mount_panel("rec", "rec.star", "view"));
    CHECK(swapped_engine.import_handover("rec", blob, h_err));
    CHECK(swapped_engine.find_by_key("rec", "composer.main")->value == "hello glenn draft");
    CHECK(swapped_engine.find_by_key("rec", "sprint.tbl")->visible_row_start == 100u);
    CHECK(swapped_engine.find_by_key("rec", "main.tabs")->active_tab_key == "Diff");

    std::printf("[PASS] test_keyed_reconciliation_virtualized_and_l6_handover\n");
}

void test_per_panel_fault_isolation_and_locked_policy() {
    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);
    h.capabilities().register_secret("tok", "api", "SUPER_SECRET_RAW");

    const std::string good_a = R"(
load("ui.star", "ui")

def view_a(ctx):
    return ui.surface(
        id = "panel.a",
        root = ui.column([
            ui.text("Panel A healthy", key = "a.status"),
            ui.composer(placeholder = "Draft...", key = "a.draft"),
        ]),
    )
)";
    const std::string good_b = R"(
load("ui.star", "ui")

def view_b(ctx):
    return ui.surface(
        id = "panel.b",
        watches = ["b/"],
        root = ui.text("Panel B ok", key = "b.status"),
    )
)";

    CHECK(h.reload_modules({ModuleSource{"a.star", good_a}, ModuleSource{"b.star", good_b}}));
    CHECK(h.mount_panel("a", "a.star", "view_a"));
    CHECK(h.mount_panel("b", "b.star", "view_b"));

    h.set_input("a", "a.draft", "keep my draft across faults", 4u);

    // 1. Runtime division by zero in panel A leaves last-good alive + surfaces DiagnosticBanner, while B stays healthy.
    const std::string runtime_bad_a = R"(
load("ui.star", "ui")

def view_a(ctx):
    z = 1 / 0
    return ui.surface(id = "panel.a", root = ui.text(str(z)))
)";
    std::string err;
    CHECK(!h.reload_modules({ModuleSource{"a.star", runtime_bad_a}, ModuleSource{"b.star", good_b}}, "{}", &err));
    CHECK(h.panel("a")->has_last_good());
    CHECK(h.panel("a")->banner().active);
    CHECK(h.panel("a")->banner().last_good_preserved);
    CHECK(h.panel("a")->banner().module == "a.star");
    CHECK(h.panel("a")->banner().line == 5u);
    CHECK(h.panel("a")->banner().fix_action_target == "ai.fix_script_error");
    CHECK(h.find_by_key("a", "a.status")->value == "Panel A healthy");
    CHECK(h.find_by_key("a", "a.draft")->value == "keep my draft across faults");
    CHECK(!h.panel("b")->banner().active);
    CHECK(h.find_by_key("b", "b.status")->value == "Panel B ok");

    // Clicking DiagnosticBanner fix emits structured AI fix request
    const auto fix = h.click_diagnostic_fix("a");
    CHECK(fix.has_value());
    CHECK(fix->panel_id == "a" && fix->module == "a.star" && fix->line == 5u);

    // 2. Syntax error keeps BOTH A and B last_good intact
    CHECK(!h.reload_modules({ModuleSource{"a.star", "def broken(:\n"}, ModuleSource{"b.star", good_b}}, "{}", &err));
    CHECK(h.find_by_key("a", "a.status")->value == "Panel A healthy");
    CHECK(h.find_by_key("a", "a.draft")->value == "keep my draft across faults");

    // 3. Locked chord, forbidden watch, reserved command, locked token, invalid hex color, and SecretRef MUST all fail cleanly
    const std::vector<std::string> hostile_a = {
        "load(\"ui.star\", \"ui\")\ndef view_a(ctx):\n  return ui.surface(id=\"panel.a\", commands=[ui.command(\"my.cmd\",\"Rescue\",\"f\",shortcut=\"Ctrl+Shift+Esc\")], root=ui.text(\"x\"))\n",
        "load(\"ui.star\", \"ui\")\ndef view_a(ctx):\n  return ui.surface(id=\"panel.a\", watches=[\"__internal/secret\"], root=ui.text(\"x\"))\n",
        "load(\"ui.star\", \"ui\")\ndef view_a(ctx):\n  return ui.surface(id=\"panel.a\", commands=[ui.command(\"core.halt\",\"Halt\",\"f\")], root=ui.text(\"x\"))\n",
        "load(\"ui.star\", \"ui\")\ndef view_a(ctx):\n  return ui.surface(id=\"panel.a\", tokens={\"cursor.down_red\":\"#00ff00\"}, root=ui.text(\"x\"))\n",
        "load(\"ui.star\", \"ui\")\ndef view_a(ctx):\n  return ui.surface(id=\"panel.a\", tokens={\"accent\":\"red_not_hex\"}, root=ui.text(\"x\"))\n",
        "load(\"ui.star\", \"ui\")\ndef view_a(ctx):\n  return ui.surface(id=\"panel.a\", root=ui.text(\"x\", props={\"s\": vault.secret_ref(\"tok\")}))\n",
    };
    for (const std::string& bad : hostile_a) {
        CHECK(!h.reload_modules({ModuleSource{"a.star", bad}, ModuleSource{"b.star", good_b}}, "{}", &err));
        CHECK(h.panel("a")->banner().active);
        CHECK(h.find_by_key("a", "a.draft")->value == "keep my draft across faults");
        CHECK(!h.panel("b")->banner().active);
    }

    // 4. Recovery clears DiagnosticBanner cleanly while preserving drafts
    CHECK(h.reload_modules({ModuleSource{"a.star", good_a}, ModuleSource{"b.star", good_b}}));
    CHECK(!h.panel("a")->banner().active);
    CHECK(h.find_by_key("a", "a.draft")->value == "keep my draft across faults");

    std::printf("[PASS] test_per_panel_fault_isolation_and_locked_policy\n");
}

} // namespace

void test_seed_defaults_json_unescape_and_handover() {
    // Direct unit check on UiLocalStateMap JSON key/value unescaping & no-overwrite lookup.
    UiLocalStateMap local;
    local.seed_defaults_if_missing(
        R"({"say \"hi\"":"line1\nline2","tab\\key":"a\tb\/c\u0021","rocket":"\uD83D\uDE80"})");

    const KeyedWidgetState* quoted_k = local.find("say \"hi\"");
    CHECK(quoted_k != nullptr);
    CHECK(quoted_k->filter_text == "line1\nline2");

    const KeyedWidgetState* tab_k = local.find("tab\\key");
    CHECK(tab_k != nullptr);
    CHECK(tab_k->filter_text == "a\tb/c!");

    const KeyedWidgetState* rocket_k = local.find("rocket");
    CHECK(rocket_k != nullptr);
    CHECK(rocket_k->filter_text == "\xF0\x9F\x9A\x80");

    // Re-seeding with an escaped key matching an already-present unescaped key MUST NOT overwrite!
    local.seed_defaults_if_missing(R"({"\u0073ay \"hi\"":"overwritten","tab\\key":"overwritten2"})");
    CHECK(local.find("say \"hi\"")->filter_text == "line1\nline2");
    CHECK(local.find("tab\\key")->filter_text == "a\tb/c!");

    // Invalid escape or unpaired surrogate fails cleanly without inserting corrupt state.
    UiLocalStateMap bad;
    bad.seed_defaults_if_missing(R"({"ok":"yes","bad":"\uD800"})");
    CHECK(bad.find("ok") != nullptr && bad.find("ok")->filter_text == "yes");
    CHECK(bad.find("bad") == nullptr);

    // End-to-end Starlark UI surface + NXUIH1 handover round-trip with escaped/quoted keys and multiline defaults.
    UiTestHarness h(NEXUS_UI_KIT_PRELUDE_DIR);
    const std::string star = R"(
load("ui.star", "ui")

def view(ctx):
    return ui.surface(
        id = "unescape.panel",
        local_defaults = {
            "filter \"quoted\"": "line1\nline2",
            "reply.box": "say \"hi\"\\ok\u0021",
        },
        root = ui.column([
            ui.search_input(key = "filter \"quoted\"", value = ""),
            ui.search_input(key = "reply.box", value = ""),
        ]),
    )
)";
    CHECK(h.reload_modules({ModuleSource{"esc.star", star}}));
    CHECK(h.mount_panel("esc", "esc.star", "view"));
    CHECK(h.find_by_key("esc", "filter \"quoted\"") != nullptr);
    CHECK(h.find_by_key("esc", "filter \"quoted\"")->value == "line1\nline2");
    CHECK(h.find_by_key("esc", "reply.box") != nullptr);
    CHECK(h.find_by_key("esc", "reply.box")->value == "say \"hi\"\\ok!");

    // Mutate to a distinct non-default value before export and verify import restores that mutated value immediately.
    h.set_filter("esc", "filter \"quoted\"", "exported\ncustom \"quote\"");
    CHECK(h.find_by_key("esc", "filter \"quoted\"")->value == "exported\ncustom \"quote\"");

    const std::vector<uint8_t> blob = h.export_handover("esc");
    UiTestHarness swapped(NEXUS_UI_KIT_PRELUDE_DIR);
    CHECK(swapped.reload_modules({ModuleSource{"esc.star", star}}));
    CHECK(swapped.mount_panel("esc", "esc.star", "view"));
    CHECK(swapped.find_by_key("esc", "filter \"quoted\"")->value == "line1\nline2");
    std::string h_err;
    CHECK(swapped.import_handover("esc", blob, h_err));
    CHECK(swapped.find_by_key("esc", "filter \"quoted\"")->value == "exported\ncustom \"quote\"");
    CHECK(swapped.find_by_key("esc", "reply.box")->value == "say \"hi\"\\ok!");

    // Mutate filter after restore, then hot-reload: escaped-key lookup preserves user edit.
    swapped.set_filter("esc", "filter \"quoted\"", "user\noverride");
    CHECK(swapped.reload_modules({ModuleSource{"esc.star", star}}));
    CHECK(swapped.find_by_key("esc", "filter \"quoted\"")->value == "user\noverride");

    std::printf("[PASS] test_seed_defaults_json_unescape_and_handover\n");
}

void test_security_bounds_and_policy_escape_hardening() {
    // 1. Locked-token policy MUST reject JSON-escaped locked token keys and malformed trailing JSON.
    LockedUiPolicy policy;
    UiNodeArena arena;
    {
        std::vector<uint8_t> buf;
        auto push_u16 = [&](uint16_t v) { buf.push_back(uint8_t(v)); buf.push_back(uint8_t(v >> 8)); };
        auto push_u32 = [&](uint32_t v) {
            buf.push_back(uint8_t(v)); buf.push_back(uint8_t(v >> 8));
            buf.push_back(uint8_t(v >> 16)); buf.push_back(uint8_t(v >> 24));
        };
        auto push_f32 = [&](float f) {
            uint32_t bits = 0; std::memcpy(&bits, &f, sizeof(bits)); push_u32(bits);
        };
        auto build_single_node_arena = [&](std::string_view tokens_json) {
            buf.clear();
            const std::string s0 = "panel.sec";
            const std::string s1(tokens_json);
            const uint32_t utf8_bytes = static_cast<uint32_t>(s0.size() + s1.size());
            push_u32(kNxuiMagic);
            push_u32(kNxuiVersion);
            push_u32(0);           // surface_id_str
            push_u32(kInvalidIdx); // title_str
            push_u32(kInvalidIdx); // local_defaults_str
            push_u32(1);           // tokens_json_str
            push_u32(0);           // root_idx
            push_u32(1);           // node_count
            push_u32(0);           // prop_count
            push_u32(0);           // child_idx_count
            push_u32(0);           // watch_count
            push_u32(0);           // command_count
            push_u32(0);           // action_count
            push_u32(2);           // string_count
            push_u32(utf8_bytes);
            // 1 node (52 bytes)
            buf.push_back(static_cast<uint8_t>(WidgetKind::Scroll));
            buf.push_back(static_cast<uint8_t>(Tone::Default));
            push_u16(0);
            push_u32(1);
            push_u32(kInvalidIdx);
            push_u32(kInvalidIdx);
            push_u32(kInvalidIdx);
            push_u32(kInvalidIdx);
            push_u32(kInvalidIdx);
            push_u32(0);
            push_u32(0);
            push_u32(0);
            push_u32(0);
            push_f32(28.0f);
            push_f32(0.0f);
            // 2 spans
            push_u32(0);
            push_u32(static_cast<uint32_t>(s0.size()));
            push_u32(static_cast<uint32_t>(s0.size()));
            push_u32(static_cast<uint32_t>(s1.size()));
            buf.insert(buf.end(), s0.begin(), s0.end());
            buf.insert(buf.end(), s1.begin(), s1.end());
        };

        std::string err;
        build_single_node_arena(R"({"cursor.\u0064own_red":"#00ff00"})");
        CHECK(arena.decode_from(buf, err));
        CHECK(!arena.validate_policy(policy, err));

        build_single_node_arena(R"({"bg":"#112233" "cursor.down_red":"#00ff00"})");
        CHECK(arena.decode_from(buf, err));
        CHECK(!arena.validate_policy(policy, err));

        build_single_node_arena(R"({"bg":"#112233",})");
        CHECK(arena.decode_from(buf, err));
        CHECK(!arena.validate_policy(policy, err));

        build_single_node_arena(R"({"bg":"#112233"})");
        CHECK(arena.decode_from(buf, err));
        CHECK(arena.validate_policy(policy, err));
    }

    // 2. Non-finite / huge scroll, split_ratio, and viewport_height_px MUST NOT trigger UBSan or break handover.
    UiLocalStateMap ls;
    ls.set_scroll("sc", std::numeric_limits<float>::infinity());
    ls.set_split_ratio("sp", std::numeric_limits<float>::quiet_NaN());
    const std::vector<uint8_t> hb = ls.save_handover();
    UiLocalStateMap restored;
    std::string herr;
    CHECK(restored.restore_handover(hb, herr));

    UiReconciler rec;
    ls.set_scroll("sc", 1.0e20f);
    rec.reconcile(arena, ls, std::numeric_limits<float>::infinity());
    CHECK(rec.nodes().size() == 1);
    CHECK(rec.nodes()[0].visible_row_start <= rec.nodes()[0].visible_row_end);
    std::printf("[PASS] test_security_bounds_and_policy_escape_hardening\n");
}

int main() {
    test_all_32_widgets_and_responsive_viewport();
    test_watches_filtering_and_zero_unwatched_evals();
    test_r239_cursor_pip_and_theme_tokens();
    test_command_registry_capabilities_confirm_and_trace();
    test_keyed_reconciliation_virtualized_and_l6_handover();
    test_per_panel_fault_isolation_and_locked_policy();
    test_seed_defaults_json_unescape_and_handover();
    test_security_bounds_and_policy_escape_hardening();
    std::printf("ALL APP/UI_KIT TESTS PASSED\n");
    return 0;
}
