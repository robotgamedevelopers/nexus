#include "views_host.h"
#if NEXUS_HAVE_GENERATED_BINDINGS_FALLBACK
#include "generated_bindings_fallback.h"
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::views;
namespace fs = std::filesystem;

std::string g_repo_root;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
}

void check_str(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
}

std::vector<ModuleSource> read_default_sources(const std::string& root) {
    std::vector<ModuleSource> out;
    for (const auto& rel : ViewsHost::default_module_paths(true)) {
        std::ifstream in(fs::path(root) / rel, std::ios::in | std::ios::binary);
        check_str(in.is_open(), "unable to open module: " + rel);
        std::ostringstream ss;
        ss << in.rdbuf();
        out.push_back(ModuleSource{rel, ss.str()});
    }
    return out;
}

void seed_fleet_records(CapabilityHost& caps) {
    caps.set_store_value("fleet/machine/vision", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("vision")},
        {"arch", detail::JsonValue("linux-x64")},
        {"online", detail::JsonValue(true)},
        {"cpu_pct", detail::JsonValue(static_cast<int64_t>(22))},
    }));
    caps.set_store_value("fleet/friend/emma", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("emma")},
        {"working", detail::JsonValue(true)},
        {"enabled", detail::JsonValue(true)},
    }));
    caps.set_store_value("fleet/rented/gpu-1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("gpu-1")},
        {"provider", detail::JsonValue("vast")},
        {"price", detail::JsonValue("$1.25/hr")},
        {"return_by", detail::JsonValue("2026-12-06T18:00:00Z")},
        {"destroyed", detail::JsonValue(false)},
    }));
}

void seed_mail_records(CapabilityHost& caps) {
    caps.set_store_value("a7/mail/m1", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("m1")},
        {"channel", detail::JsonValue("mail")},
        {"sender", detail::JsonValue("rowan@example.com")},
        {"subject", detail::JsonValue("UI Spec Ready")},
        {"body", detail::JsonValue("Please review S3 & S9 views.")},
        {"unread", detail::JsonValue(true)},
        {"priority", detail::JsonValue(static_cast<int64_t>(5))},
        {"ts", detail::JsonValue("2026-12-06T18:30:00Z")},
        {"secret_token", detail::JsonValue("TOP_SECRET_CREDENTIAL_NEVER_LEAK")},
    }));
}

void seed_sprint_records(CapabilityHost& caps) {
    caps.set_store_value("sprint/meta", detail::JsonValue(detail::JsonObject{
        {"epoch", detail::JsonValue(static_cast<int64_t>(1))},
        {"coordinator", detail::JsonValue("emma")},
    }));
    caps.set_store_value("sprint/stream/s1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("s1")},
        {"mode", detail::JsonValue("auto")},
        {"done_emitted", detail::JsonValue(false)},
        {"base_sha", detail::JsonValue("1111111111111111111111111111111111111111")},
    }));
    caps.set_store_value("sprint/metrics/s1", detail::JsonValue(detail::JsonObject{
        {"good_cards_per_hour", detail::JsonValue(detail::JsonArray{detail::JsonValue(9.0), detail::JsonValue(12.5)})},
        {"judge_pass_rate", detail::JsonValue(detail::JsonArray{detail::JsonValue(96.0)})},
    }));
    caps.set_store_value("sprint/card/c1", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("c1")},
        {"stream", detail::JsonValue("s1")},
        {"state", detail::JsonValue("failed")},
        {"attempt", detail::JsonValue(static_cast<int64_t>(1))},
        {"owner_seat", detail::JsonValue("w1")},
        {"head_sha", detail::JsonValue("aaaa111111111111111111111111111111111111")},
        {"the_one_thing_left", detail::JsonValue("fix lock")},
        {"paths_proposed", detail::JsonValue(detail::JsonArray{detail::JsonValue("game/views/theme.star")})},
        {"read_ok", detail::JsonValue(true)},
        {"gate_ok", detail::JsonValue(false)},
        {"ci_ok", detail::JsonValue(false)},
    }));
    caps.set_store_value("sprint/row/emma", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("emma")},
        {"role", detail::JsonValue("coordinator")},
        {"held", detail::JsonValue(true)},
        {"online", detail::JsonValue(true)},
    }));
    caps.set_store_value("sprint/row/w1", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("w1")},
        {"role", detail::JsonValue("worker")},
        {"held", detail::JsonValue(false)},
        {"online", detail::JsonValue(true)},
        {"pending_self_wake", detail::JsonValue(true)},
    }));
    caps.set_store_value("sprint/judge/j1", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("j1")},
        {"card_id", detail::JsonValue("c1")},
        {"stream", detail::JsonValue("s1")},
        {"kind", detail::JsonValue("land-rate")},
        {"state", detail::JsonValue("open")},
    }));
}

void test_initial_load_broken_rollback_and_ephemeral() {
    ViewsHost host;
    auto base_sources = read_default_sources(g_repo_root);
    CompileReport rep1 = host.load_from_sources(base_sources);
    check_str(rep1.ok, "initial S3+S9 load failed: " + rep1.error);
    check(rep1.generation == 1, "generation == 1 after initial load");
    check(rep1.module_count == base_sources.size(), "all S3+S9 modules compiled");
    check(rep1.test_count >= 12, "all inline test_* functions ran before publishing");

    // Seed ephemeral UI state on both surviving and doomed keys.
    EphemeralWidgetState keep_state;
    keep_state.scroll_offset = 240.0;
    keep_state.filter_text = "vision";
    keep_state.selected_id = "vision";
    keep_state.focus_key = "fleet.table";
    host.set_ephemeral("fleet.table", keep_state);

    EphemeralWidgetState drop_state;
    drop_state.scroll_offset = 55.0;
    drop_state.selected_id = "obsolete";
    host.set_ephemeral("fleet.obsolete_removed_key", drop_state);

    // 1. Broken syntax edit MUST keep last_good (gen 1) live and preserve ephemeral state.
    {
        auto bad = base_sources;
        for (auto& m : bad) {
            if (m.name == "game/views/workspace.star") {
                m.source += "\ndef syntax_broken(\n";
            }
        }
        CompileReport bad_rep = host.load_from_sources(bad);
        check(!bad_rep.ok, "syntax error edit must fail");
        check_str(bad_rep.error.find("game/views/workspace.star:") != std::string::npos,
                  "expected file:line diagnostic, got: " + bad_rep.error);
        check(host.live_generation() == 1, "last_good gen 1 preserved after syntax failure");
        check(host.rejected_reloads() == 1, "rejected_reloads == 1");
    }

    // 2. Failing inline self-test MUST fail before swap and keep gen 1 live.
    {
        auto bad_test = base_sources;
        for (auto& m : bad_test) {
            if (m.name == "game/views/mail_app.star") {
                m.source += "\ndef test_injected_failure():\n    fail(\"intentional failure\")\n";
            }
        }
        CompileReport bad_rep = host.load_from_sources(bad_test);
        check(!bad_rep.ok, "failing inline test must fail reload");
        check_str(bad_rep.error.find("intentional failure") != std::string::npos,
                  "expected failure text in diagnostic: " + bad_rep.error);
        check(host.live_generation() == 1, "last_good gen 1 preserved after failing inline test");
    }

    // 3. Duplicate widget key during surface validation MUST fail before swap.
    {
        auto bad_surf = base_sources;
        for (auto& m : bad_surf) {
            if (m.name == "game/views/fleet_app.star") {
                auto pos = m.source.rfind("return ui.surface(");
                check(pos != std::string::npos, "found return ui.surface in fleet_app");
                m.source.insert(pos,
                    "body = ui.column([ui.text(\"a\", key=\"dup\"), ui.text(\"b\", key=\"dup\")])\n    ");
            }
        }
        CompileReport bad_rep = host.load_from_sources(bad_surf);
        check(!bad_rep.ok, "duplicate widget key must fail surface validation");
        check_str(bad_rep.error.find("duplicate widget key: dup") != std::string::npos,
                  "expected duplicate key diagnostic: " + bad_rep.error);
        check(host.live_generation() == 1, "last_good gen 1 preserved after invalid surface");
    }

    // 4. Clean edit adding a custom view keeps live ephemeral state & prunes removed keys.
    {
        auto next = base_sources;
        next.push_back(ModuleSource{
            "game/views/custom_notes.star",
            "load(\"game/views/ui_dsl.star\", \"ui\")\n"
            "def build_custom_surface():\n"
            "    return ui.surface(\"custom.notes\", \"Notes\", root=ui.column([ui.text(\"ok\", key=\"notes.txt\")], key=\"notes.root\"))\n"
            "def test_custom_surface():\n"
            "    s = build_custom_surface()\n"
            "    v = ui.validate_surface(s)\n"
            "    assert_true(v[\"ok\"], \"custom notes valid\")\n",
        });
        CompileReport good_rep = host.load_from_sources(next);
        check_str(good_rep.ok, "clean reload failed: " + good_rep.error);
        check(host.live_generation() == 2, "generation incremented to 2 on clean reload");

        EphemeralWidgetState survived;
        check(host.get_ephemeral("fleet.table", survived), "surviving key fleet.table retained");
        check(survived.scroll_offset == 240.0, "scroll_offset retained across reload");
        check(survived.filter_text == "vision", "filter_text retained across reload");
        check(survived.selected_id == "vision", "selected_id retained across reload");

        EphemeralWidgetState pruned;
        check(!host.get_ephemeral("fleet.obsolete_removed_key", pruned),
              "stale widget key removed in bundle must be pruned");
    }
}

void test_ui_layer_locked_settings_and_theme() {
    ViewsHost host;
    auto base_sources = read_default_sources(g_repo_root);
    check(host.load_from_sources(base_sources).ok, "load ok for layer test");

    // Locked keys must ALL be refused cleanly with zero state mutation.
    const char* locked[] = {
        "rescue_chord",
        "client_lock",
        "ui_flags.protect_overlay_focus",
        "ui_keys.submit",
        "ui_scroll",
        "ui_style.scanner_share_percent",
        "ui_style.knight_rider_max_width_fraction",
    };
    for (const char* lk : locked) {
        LayerOpOutcome bad = host.apply_ui_layer_op("set", lk, detail::JsonValue("override"), "emma", "test");
        check_str(!bad.ok, std::string("expected locked refusal for ") + lk);
    }

    // Low-contrast custom foreground must be refused by WCAG luminance validator.
    LayerOpOutcome low_c =
        host.apply_ui_layer_op("set", "ui_colors.control_ink", detail::JsonValue("#181920"), "emma", "too dark");
    check(!low_c.ok, "low-contrast ink override must be refused");

    // Valid high_contrast theme_mode switch + undo must succeed cleanly.
    LayerOpOutcome hc =
        host.apply_ui_layer_op("set", "theme_mode", detail::JsonValue("high_contrast"), "emma", "accessibility", 10);
    check_str(hc.ok, "high_contrast layer set failed: " + hc.error);
    auto snap = host.snapshot();
    check(snap && snap->resolved_theme.as_object() != nullptr, "snapshot has resolved theme");
    const auto* mode_val = snap->resolved_theme.as_object()->count("theme_mode")
        ? &snap->resolved_theme.as_object()->at("theme_mode")
        : nullptr;
    check(mode_val && mode_val->as_string_or("") == "high_contrast", "resolved theme switched to high_contrast");

    LayerOpOutcome undone = host.apply_ui_layer_op("undo", "", detail::JsonValue(nullptr), "emma", "revert", 20);
    check_str(undone.ok, "undo layer set failed: " + undone.error);
    auto snap2 = host.snapshot();
    const auto* mode_val2 = snap2->resolved_theme.as_object()->count("theme_mode")
        ? &snap2->resolved_theme.as_object()->at("theme_mode")
        : nullptr;
    check(mode_val2 && mode_val2->as_string_or("") == "dark", "undo reverted theme_mode back to dark");
}

void test_surfaces_redaction_and_sprint_dashboard() {
    ViewsHost host;
    check(host.load_from_sources(read_default_sources(g_repo_root)).ok, "load ok");
    seed_fleet_records(host.capabilities());
    seed_mail_records(host.capabilities());
    seed_sprint_records(host.capabilities());

    CallOutcome fl = host.call("game/views/fleet_app.star", "build_fleet_surface", "[]");
    check_str(fl.ok, "build_fleet_surface failed: " + fl.error);
    check(fl.result_json.find("gpu-1") != std::string::npos, "rented gpu-1 shown");
    check(fl.result_json.find("Teardown Expired (1)") != std::string::npos, "overdue rental flagged");
    check(fl.result_json.find("pulse_blue") != std::string::npos, "R239 friend wait pip is pulse_blue");

    CallOutcome ml = host.call("game/views/mail_app.star", "build_mail_surface", "[]");
    check_str(ml.ok, "build_mail_surface failed: " + ml.error);
    check(ml.result_json.find("TOP_SECRET_CREDENTIAL_NEVER_LEAK") == std::string::npos,
          "secret_token must never leak into mail surface");

    CallOutcome sd = host.call("game/sprint/dashboard.star", "build_sprint_dashboard", "[\"all\", \"\", \"c1\", \"diff\"]");
    check_str(sd.ok, "build_sprint_dashboard failed: " + sd.error);
    check(sd.result_json.find("good_cards/hr") != std::string::npos, "dashboard sparkline present");
    check(sd.result_json.find("pulse_blue") != std::string::npos, "dashboard worker R239 pip pulse_blue");

    CallOutcome lr = host.call(
        "game/sprint/dashboard.star",
        "dispatch_dashboard_action",
        "[\"sprint.retry_card\", {\"judge\": \"j1\", \"card\": \"c1\"}, \"emma\", 1000]");
    check_str(lr.ok, "dispatch_dashboard_action failed: " + lr.error);
    check(lr.result_json.find("post_done_retry_refused") != std::string::npos,
          "post-done land-rate retry must be refused cleanly");
}

void test_concurrent_reader_reload_contention() {
    ViewsHost host;
    auto base_sources = read_default_sources(g_repo_root);
    check(host.load_from_sources(base_sources).ok, "initial concurrent load ok");
    seed_fleet_records(host.capabilities());
    seed_sprint_records(host.capabilities());

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> reader_calls{0};
    std::atomic<int> failures{0};

    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&, t]() {
            while (!stop.load(std::memory_order_acquire)) {
                auto snap = host.snapshot();
                if (!snap || !snap->bundle) {
                    failures.fetch_add(1);
                    continue;
                }
                const auto* obj = snap->resolved_theme.as_object();
                if (!obj || obj->count("tab_style") == 0) {
                    failures.fetch_add(1);
                    continue;
                }
                CallOutcome res = (t % 2 == 0)
                    ? host.call_snapshot(*snap, "game/views/fleet_app.star", "build_fleet_surface", "[]")
                    : host.call_snapshot(*snap, "game/sprint/dashboard.star", "build_sprint_dashboard", "[]");
                if (!res.ok || res.generation != snap->generation) {
                    failures.fetch_add(1);
                }
                reader_calls.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (int i = 0; i < 6; ++i) {
        auto mutated = base_sources;
        for (auto& m : mutated) {
            if (m.name == "game/views/fleet_app.star") {
                m.source += "\n# reload_gen=" + std::to_string(i) + "\n";
            }
        }
        CompileReport cr = host.load_from_sources(mutated);
        if (!cr.ok) {
            failures.fetch_add(1);
        }
        // Interleave broken reload that MUST be rejected without tearing readers.
        auto broken = mutated;
        broken[0].source += "\ndef broken_syntax(\n";
        CompileReport br = host.load_from_sources(broken);
        if (br.ok) {
            failures.fetch_add(1);
        }
    }

    stop.store(true, std::memory_order_release);
    for (auto& r : readers) {
        r.join();
    }
    check(failures.load() == 0, "zero reader or reload failures under concurrent TSan stress");
    check(reader_calls.load() > 20, "readers completed substantial work across swaps");
}


void test_sprint_dashboard_regressions_and_r245() {
    ViewsHost host;
    check(host.load_from_sources(read_default_sources(g_repo_root)).ok, "load ok for regression test");
    auto& caps = host.capabilities();

    // 1. Empty metrics on brand-new stream must NOT become [100.0].
    caps.set_store_value("sprint/meta", detail::JsonValue(detail::JsonObject{
        {"epoch", detail::JsonValue(static_cast<int64_t>(1))},
        {"coordinator", detail::JsonValue("emma")},
    }));
    caps.set_store_value("sprint/stream/s_new", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("s_new")},
        {"mode", detail::JsonValue("auto")},
        {"done_emitted", detail::JsonValue(false)},
        {"base_sha", detail::JsonValue("1111111111111111111111111111111111111111")},
    }));
    caps.set_store_value("sprint/card/c_open", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("c_open")},
        {"stream", detail::JsonValue("s_new")},
        {"state", detail::JsonValue("held")},
        {"attempt", detail::JsonValue(static_cast<int64_t>(2))},
    }));
    caps.set_store_value("sprint/card/c_closed", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("c_closed")},
        {"stream", detail::JsonValue("s_new")},
        {"state", detail::JsonValue("failed")},
        {"attempt", detail::JsonValue(static_cast<int64_t>(1))},
    }));
    caps.set_store_value("sprint/row/emma", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("emma")},
        {"role", detail::JsonValue("coordinator")},
        {"held", detail::JsonValue(true)},
        {"online", detail::JsonValue(true)},
    }));
    caps.set_store_value("sprint/row/w_wide", detail::JsonValue(detail::JsonObject{
        {"name", detail::JsonValue("w_wide")},
        {"role", detail::JsonValue("worker")},
        {"held", detail::JsonValue(false)},
        {"online", detail::JsonValue(true)},
        {"open_turn", detail::JsonValue(true)},
        {"child_agents", detail::JsonValue(static_cast<int64_t>(20))},
    }));
    caps.set_store_value("sprint/judge/j0_closed", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("j0_closed")},
        {"card_id", detail::JsonValue("c_open")},
        {"stream", detail::JsonValue("s_new")},
        {"kind", detail::JsonValue("gate-red")},
        {"state", detail::JsonValue("closed")},
        {"choices", detail::JsonValue(detail::JsonArray{detail::JsonValue("retry"), detail::JsonValue("hold")})},
        {"reason", detail::JsonValue("old")},
    }));
    caps.set_store_value("sprint/judge/j1_open", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("j1_open")},
        {"card_id", detail::JsonValue("c_open")},
        {"stream", detail::JsonValue("s_new")},
        {"kind", detail::JsonValue("gate-red")},
        {"state", detail::JsonValue("open")},
        {"choices", detail::JsonValue(detail::JsonArray{detail::JsonValue("retry"), detail::JsonValue("hold")})},
        {"reason", detail::JsonValue("current")},
    }));
    caps.set_store_value("sprint/judge/j2_only_closed", detail::JsonValue(detail::JsonObject{
        {"id", detail::JsonValue("j2_only_closed")},
        {"card_id", detail::JsonValue("c_closed")},
        {"stream", detail::JsonValue("s_new")},
        {"kind", detail::JsonValue("gate-red")},
        {"state", detail::JsonValue("closed")},
        {"choices", detail::JsonValue(detail::JsonArray{detail::JsonValue("retry")})},
        {"reason", detail::JsonValue("old")},
    }));

    CallOutcome d_open = host.call(
        "game/sprint/dashboard.star",
        "build_sprint_dashboard",
        R"(["all", "", "c_open", "diff", 200.0])");
    check_str(d_open.ok, "build_sprint_dashboard failed: " + d_open.error);
    check(d_open.result_json.find("\"values\":[]") != std::string::npos,
          "empty metrics must render empty values []");
    check(d_open.result_json.find("100.0") == std::string::npos,
          "brand-new stream must not show fabricated 100.0 judge_pass_rate");
    check(d_open.result_json.find("\"sprint/metrics/\"") != std::string::npos,
          "watches must include sprint/metrics/");
    check(d_open.result_json.find("\"sprint/meta\"") != std::string::npos,
          "watches must include sprint/meta");
    check(d_open.result_json.find("\"sprint/streams/\"") != std::string::npos &&
              d_open.result_json.find("\"sprint/cards/\"") != std::string::npos &&
              d_open.result_json.find("\"sprint/workers/\"") != std::string::npos,
          "watches must include plural compatibility prefixes");

    // 2. Metrics-only and meta-only watch match & live output invalidation.
    CallOutcome wm = host.call(
        "game/views/ui_dsl.star",
        "surface_matches_watch",
        "[" + d_open.result_json + ", \"sprint/metrics/s_new\"]");
    check_str(wm.ok && wm.result_json == "true", "metrics write must invalidate dashboard watch");
    CallOutcome wmeta = host.call(
        "game/views/ui_dsl.star",
        "surface_matches_watch",
        "[" + d_open.result_json + ", \"sprint/meta\"]");
    check_str(wmeta.ok && wmeta.result_json == "true", "meta write must invalidate dashboard watch");

    caps.set_store_value("sprint/metrics/s_new", detail::JsonValue(detail::JsonObject{
        {"good_cards_per_hour", detail::JsonValue(detail::JsonArray{detail::JsonValue(11.5)})},
        {"judge_pass_rate", detail::JsonValue(detail::JsonArray{detail::JsonValue(87.5)})},
    }));
    caps.set_store_value("sprint/meta", detail::JsonValue(detail::JsonObject{
        {"epoch", detail::JsonValue(static_cast<int64_t>(2))},
        {"coordinator", detail::JsonValue("rowan")},
    }));
    CallOutcome d_updated = host.call(
        "game/sprint/dashboard.star",
        "build_sprint_dashboard",
        R"(["all", "", "c_open", "diff", 200.0])");
    check_str(d_updated.ok, "build_sprint_dashboard after metrics/meta update failed: " + d_updated.error);
    check(d_updated.result_json.find("87.5") != std::string::npos, "metrics update must propagate to sparkline");
    check(d_updated.result_json.find("coordinator=rowan") != std::string::npos,
          "meta update must propagate to coordinator banner");

    // 3. Closed historical + open retry-eligible receipt -> Retry targets j1_open; closed-only -> omits Retry.
    check(d_open.result_json.find("\"judge\":\"j1_open\"") != std::string::npos,
          "Retry button must select open retry-eligible j1_open rather than closed j0_closed");
    check(d_open.result_json.find("\"judge\":\"j0_closed\"") == std::string::npos,
          "Retry button must never target closed j0_closed");
    CallOutcome bad_retry = host.call(
        "game/sprint/dashboard.star",
        "dispatch_dashboard_action",
        R"(["sprint.retry_card", {"judge": "j0_closed", "card": "c_open"}, "emma", 2000])");
    check_str(bad_retry.ok && bad_retry.result_json.find("judgement_not_retry_eligible") != std::string::npos,
              "direct retry on closed judgement must be refused");

    CallOutcome d_closed = host.call(
        "game/sprint/dashboard.star",
        "build_sprint_dashboard",
        R"(["all", "", "c_closed", "diff", 200.0])");
    check_str(d_closed.ok, "build_sprint_dashboard for c_closed failed: " + d_closed.error);
    check(d_closed.result_json.find("sprint.act.retry") == std::string::npos,
          "card with only closed receipts must omit Retry button completely");

    // 4. R246: Knight Rider <= 2/3 width + muted grey +N overflow pill + above=true when > 50%.
    check(d_open.result_json.find("\"max_width_fraction\":0.6666") != std::string::npos &&
              d_open.result_json.find("\"wrap\":false") != std::string::npos &&
              d_open.result_json.find("\"above\":true") != std::string::npos &&
              d_open.result_json.find("\"+17\"") != std::string::npos &&
              d_open.result_json.find("\"overflow_tone\":\"muted\"") != std::string::npos,
          "R246 knight_rider must enforce <= 2/3 width, no wrap, above=true, and grey +17 overflow pill");
}

} // namespace


static void test_r248_prompt_caret_and_selection_suppressed_under_menus_and_modals() {
    ViewsHost host;
    CompileReport rep = host.load_from_directory(g_repo_root, true);
    check_str(rep.ok, "load_from_directory for R248 failed: " + rep.error);

    // 1. Active composer shows caret + selection range when no menu/modal is open.
    CallOutcome active_res = host.call(
        "game/views/ui_dsl.star",
        "resolve_composer_prompt_state",
        R"(["draft with highlight", 20, 11, true, false])");
    check_str(active_res.ok, "resolve_composer_prompt_state active failed: " + active_res.error);
    check(active_res.result_json.find("\"show_caret\":true") != std::string::npos &&
              active_res.result_json.find("\"show_selection\":true") != std::string::npos &&
              active_res.result_json.find("\"selection_range\":[11,20]") != std::string::npos,
          "active composer must expose show_caret=true, show_selection=true, and selection_range=[11,20]");

    // 2. While any menu/popup/dialog is open, both show_caret and show_selection are false while draft offsets stay intact.
    CallOutcome suppressed_res = host.call(
        "game/views/ui_dsl.star",
        "resolve_composer_prompt_state",
        R"(["draft with highlight", 20, 11, true, true])");
    check_str(suppressed_res.ok, "resolve_composer_prompt_state suppressed failed: " + suppressed_res.error);
    check(suppressed_res.result_json.find("\"show_caret\":false") != std::string::npos &&
              suppressed_res.result_json.find("\"show_selection\":false") != std::string::npos &&
              suppressed_res.result_json.find("\"focused\":false") != std::string::npos &&
              suppressed_res.result_json.find("\"selection_range\":null") != std::string::npos &&
              suppressed_res.result_json.find("\"draft_caret\":20") != std::string::npos &&
              suppressed_res.result_json.find("\"draft_selection_anchor\":11") != std::string::npos,
          "suppressed composer must hide caret/selection/focus while preserving draft_caret=20 and draft_selection_anchor=11");

    // 3. Escape dismisses open overlay cleanly via workspace.star key dispatcher.
    CallOutcome esc_res = host.call(
        "game/views/workspace.star",
        "dispatch_key",
        R"(["Escape", "ai", true, false, {}, [], true])");
    check_str(esc_res.ok, "dispatch_key Escape overlay failed: " + esc_res.error);
    check(esc_res.result_json.find("\"dismiss_overlay\"") != std::string::npos,
          "Escape while overlay_open=true must dispatch dismiss_overlay");
}


static void test_v1042_peer_talk_show_and_aurora_4096_clamp() {
    ViewsHost host;
    CompileReport rep = host.load_from_directory(g_repo_root, true);
    check_str(rep.ok, "load_from_directory for v1.0.42 failed: " + rep.error);

    auto snap = host.snapshot();
    check(snap != nullptr, "snapshot present");
    const std::string theme_json = detail::json_dump(snap->resolved_theme);
    check(theme_json.find("\"scanner_share_percent\":66.666667") != std::string::npos,
          "resolved theme must carry R246 scanner_share_percent=66.666667");
    check(theme_json.find("\"peer_talk\":\"show\"") != std::string::npos,
          "resolved theme must default hide_mode.peer_talk to show per v1.0.42");

    // Refusal when hide_mode.kinds tries to hide AI prose or invalid peer_talk mode
    LayerOpOutcome bad_kinds =
        host.apply_ui_layer_op("set", "transcript_style.hide_mode.kinds", detail::JsonValue(detail::JsonArray{detail::JsonValue("ai")}), "emma", "test");
    check(!bad_kinds.ok, "hide_mode.kinds hiding ai must be refused");
    LayerOpOutcome bad_pt =
        host.apply_ui_layer_op("set", "transcript_style.hide_mode.peer_talk", detail::JsonValue("bogus"), "emma", "test");
    check(!bad_pt.ok, "invalid peer_talk mode must be refused");

    // v1.0.42 stock Cmd+H peer_talk="show" keeps AI prose in peer turns visible while hiding bus/tool
    CallOutcome vis = host.call(
        "game/views/ui_dsl.star",
        "filter_transcript_entries",
        R"([[{"kind":"bus","peer":true,"text":"stella: check"},{"kind":"ai","peer":true,"text":"Checking ring."},{"kind":"tool","peer":true,"text":"Bash: ctest"}], true, "show"])");
    check_str(vis.ok, "filter_transcript_entries show failed: " + vis.error);
    check(vis.result_json.find("Checking ring.") != std::string::npos &&
              vis.result_json.find("stella: check") == std::string::npos &&
              vis.result_json.find("Bash: ctest") == std::string::npos,
          "stock v1.0.42 peer_talk=show must show peer AI prose and hide bus/tool");

    CallOutcome fold_vis = host.call(
        "game/views/ui_dsl.star",
        "filter_transcript_entries",
        R"([[{"kind":"bus","peer":true,"text":"stella: check"},{"kind":"ai","peer":true,"text":"Checking ring."},{"kind":"ai","peer":true,"text":"Deploy now?"}], true, "fold", ["tool","bus"], [], false, false])");
    check_str(fold_vis.ok, "filter_transcript_entries fold failed: " + fold_vis.error);
    check(fold_vis.result_json.find("Checking ring.") == std::string::npos &&
              fold_vis.result_json.find("Deploy now?") != std::string::npos,
          "explicit peer_talk=fold must fold non-question peer AI prose and keep ending question");

    // Aurora kMaxChildAgents=4096 clamp in Knight Rider overflow math
    CallOutcome kr_cap = host.call(
        "game/views/ui_dsl.star",
        "resolve_knight_rider",
        R"([500000, 600.0])");
    check_str(kr_cap.ok, "resolve_knight_rider clamp failed: " + kr_cap.error);
    check(kr_cap.result_json.find("\"requested_lamps\":4097") != std::string::npos,
          "Aurora kMaxChildAgents=4096 ceiling must clamp requested_lamps to 4097");
}

static void test_v1043_credits_blue_cursor_and_cmd_h_zero_shuffle() {
    ViewsHost host;
    CompileReport rep = host.load_from_directory(g_repo_root, true);
    check_str(rep.ok, "load_from_directory for v1.0.43 failed: " + rep.error);

    // 1. v1.0.43 Frame-1 blue working cursor & bubble suppression while trying from Out of credits (`TryingIsBlue`)
    CallOutcome pip_try = host.call(
        "game/views/ui_dsl.star",
        "resolve_cursor_pip",
        R"([{"credits_out": true, "open_turn": true}])");
    check_str(pip_try.ok, "resolve_cursor_pip credits_out+open_turn failed: " + pip_try.error);
    check(pip_try.result_json == "\"pulse_blue\"", "expected pulse_blue while trying from out of credits");

    CallOutcome pip_f1 = host.call(
        "game/views/ui_dsl.star",
        "resolve_cursor_pip",
        R"([{"credits_out": true, "optimistic_sending": true}])");
    check_str(pip_f1.ok, "resolve_cursor_pip optimistic_sending failed: " + pip_f1.error);
    check(pip_f1.result_json == "\"pulse_blue\"", "expected Frame-1 pulse_blue on prompt send");

    CallOutcome bubble_try = host.call(
        "game/views/ui_dsl.star",
        "shows_out_of_credits",
        R"([{"credits_out": true, "open_turn": true}])");
    check_str(bubble_try.ok, "shows_out_of_credits trying failed: " + bubble_try.error);
    check(bubble_try.result_json == "false", "Out-of-credits bubble must hide while trying");

    CallOutcome pip_rest = host.call(
        "game/views/ui_dsl.star",
        "resolve_cursor_pip",
        R"([{"credits_out": true}])");
    check_str(pip_rest.ok, "resolve_cursor_pip idle out failed: " + pip_rest.error);
    check(pip_rest.result_json == "\"none\"", "expected none at rest out of credits");

    CallOutcome bubble_rest = host.call(
        "game/views/ui_dsl.star",
        "shows_out_of_credits",
        R"([{"credits_out": true}])");
    check_str(bubble_rest.ok, "shows_out_of_credits rest failed: " + bubble_rest.error);
    check(bubble_rest.result_json == "true", "Out-of-credits bubble must show at rest");

    // 2. v1.0.43 Cmd+H zero-shuffle adjacent AI reply spacing (`line_pitch = 39.76`) & cross-mode backfill
    const std::string entries_on =
        R"([[{"id":1,"kind":"person","text":"Prompt","height":54.0},)"
        R"({"id":2,"kind":"ai","text":"StepA","height":48.0},)"
        R"({"id":3,"kind":"ai","text":"StepB","height":48.0},)"
        R"({"id":4,"kind":"tool","text":"Agent: verifier","height":30.0},)"
        R"({"id":5,"kind":"ai","text":"StepC","height":48.0}], true, "show", ["tool","bus"], [], false, false, "Live follow-up"])";
    CallOutcome lay_on = host.call("game/views/ui_dsl.star", "layout_transcript_items", entries_on);
    check_str(lay_on.ok, "layout_transcript_items hide_mode=true failed: " + lay_on.error);

    const std::string entries_off_args =
        R"([[{"id":1,"kind":"person","text":"Prompt","height":0.0},)"
        R"({"id":2,"kind":"ai","text":"StepA","height":0.0},)"
        R"({"id":3,"kind":"ai","text":"StepB","height":0.0},)"
        R"({"id":4,"kind":"tool","text":"Agent: verifier","height":0.0},)"
        R"({"id":5,"kind":"ai","text":"StepC","height":0.0}], false, "show", ["tool","bus"], [], false, false, "Live follow-up", 39.76, 44.8, 600.0, )" +
        lay_on.result_json + "]";
    CallOutcome lay_off = host.call("game/views/ui_dsl.star", "layout_transcript_items", entries_off_args);
    check_str(lay_off.ok, "layout_transcript_items hide_mode=false failed: " + lay_off.error);
    check(lay_on.result_json.find("\"continues_reply\":true") != std::string::npos &&
              lay_off.result_json.find("\"continues_reply\":true") != std::string::npos,
          "adjacent AI entries and growing tail must set continues_reply=true in both modes");

    detail::JsonValue on_v, off_v;
    std::string jerr;
    check(detail::parse_json(lay_on.result_json, on_v, jerr) && on_v.as_object(), "parse lay_on json");
    check(detail::parse_json(lay_off.result_json, off_v, jerr) && off_v.as_object(), "parse lay_off json");
    const auto* h_on_ptr = std::get_if<double>(&on_v.as_object()->at("total_height").data);
    const auto* h_off_ptr = std::get_if<double>(&off_v.as_object()->at("total_height").data);
    check(h_on_ptr != nullptr && h_off_ptr != nullptr, "total_height must be double");
    check(std::abs(*h_on_ptr - *h_off_ptr) < 1e-6, "Cmd+H total_height must match to 0.00 px when nothing visible changes");

    // 3. Anchored scroll offset across Cmd+H stays at exact 0.00 px delta
    CallOutcome anc = host.call(
        "game/views/ui_dsl.star",
        "anchor_scroll_for_hide_toggle",
        "[" + lay_on.result_json + ", " + lay_off.result_json + ", 90.0, 200.0, false]");
    check_str(anc.ok, "anchor_scroll_for_hide_toggle failed: " + anc.error);
    check_str(anc.result_json == "90.0" || anc.result_json == "90", "scrolled-up Cmd+H anchor must remain 90.0 px, got " + anc.result_json);
}


static void test_v1044_passive_waits_credits_return_1024_and_agents_table() {
    ViewsHost host;
    CompileReport rep = host.load_from_directory(g_repo_root, true);
    check_str(rep.ok, "load_from_directory for v1.0.44 failed: " + rep.error);

    // 1. Passive session waits yield to Out of credits when credits_out=true; TryingIsBlue pulses only on active turn.
    for (const char* sig : {"pending_self_wake", "wake_retry_pending", "pending_nexus_own", "pending_ssh_job"}) {
        CallOutcome pip_out = host.call(
            "game/views/ui_dsl.star",
            "resolve_cursor_pip",
            std::string(R"([{"credits_out": true, ")") + sig + R"(": true}])");
        check_str(pip_out.ok, std::string("resolve_cursor_pip passive out failed for ") + sig + ": " + pip_out.error);
        check_str(pip_out.result_json == "\"none\"", std::string("passive wait ") + sig + " must yield to none when out");

        CallOutcome bub_out = host.call(
            "game/views/ui_dsl.star",
            "shows_out_of_credits",
            std::string(R"([{"credits_out": true, ")") + sig + R"(": true}])");
        check_str(bub_out.ok, std::string("shows_out_of_credits passive out failed for ") + sig + ": " + bub_out.error);
        check_str(bub_out.result_json == "true", std::string("passive wait ") + sig + " must show Out-of-credits bubble");
    }

    // 2. 1025 fleet layout (1024 default max_subagents + 1 root) clamps cleanly within 2/3 width
    CallOutcome kr_1025 = host.call(
        "game/views/ui_dsl.star",
        "resolve_knight_rider",
        R"([1025, 1200.0, 17.3, 4.0, 66.6666667, 50.0, 44.0])");
    check_str(kr_1025.ok, "resolve_knight_rider 1025 failed: " + kr_1025.error);
    check(kr_1025.result_json.find("\"overflow_pill\":{") != std::string::npos &&
              kr_1025.result_json.find("\"above\":true") != std::string::npos &&
              kr_1025.result_json.find("\"requested_lamps\":1025") != std::string::npos,
          "1025 fleet layout must clip gracefully without wrapping");

    // 3. /agents table formatting via format_agents_table (Muse Spark/Wonder + >1024 Antigravity overflow)
    CallOutcome muse_tbl = host.call(
        "game/views/ui_dsl.star",
        "format_agents_table",
        R"([3, 2, "", "", [{"model":"muse-spark-1.3","effort":"medium"},{"model":"muse-spark-1.3","effort":"medium"}], {"order":["muse-wonder-1.0","muse-spark-1.3"]}, "muse"])");
    check_str(muse_tbl.ok, "format_agents_table Muse failed: " + muse_tbl.error);
    check_str(muse_tbl.result_json.find("muse-spark-1.3 | 2 | 2 |") != std::string::npos &&
                  muse_tbl.result_json.find("muse-wonder-1.0 | 1 |  | 1 |") != std::string::npos &&
                  muse_tbl.result_json.find("==**3**==") != std::string::npos,
              "unexpected Muse /agents table output: " + muse_tbl.result_json);
}

void test_v2_one_bindings_single_key_table() {
    ViewsHost host;
    CompileReport rep = host.load_from_sources(read_default_sources(g_repo_root));
    check_str(rep.ok, "load failed: " + rep.error);

    // 1. Session menu keys (Up/Down/Enter/Escape)
    CallOutcome m_up = host.call("game/views/bindings.star", "resolve_binding", R"(["session_menu_keys", "Up"])");
    check_str(m_up.ok, "session_menu_keys Up failed: " + m_up.error);
    check(m_up.result_json.find("\"handled\":true") != std::string::npos &&
              m_up.result_json.find("\"action\":\"menu.prev\"") != std::string::npos,
          "Up must dispatch menu.prev");

    // 2. Help scroll keys (PageDown, Escape)
    CallOutcome h_pgdn = host.call("game/views/bindings.star", "resolve_binding", R"(["help_scroll_keys", "PgDn"])");
    check_str(h_pgdn.ok, "help_scroll_keys PgDn failed: " + h_pgdn.error);
    check(h_pgdn.result_json.find("\"action\":\"help.page_down\"") != std::string::npos,
          "PgDn must normalize and dispatch help.page_down");

    // 3. Confirm keys (Y/N/Enter/Escape) + repeat guard
    CallOutcome c_yes = host.call("game/views/bindings.star", "resolve_binding", R"(["confirm_keys", "y"])");
    check_str(c_yes.ok, "confirm_keys y failed: " + c_yes.error);
    check(c_yes.result_json.find("\"action\":\"confirm.accept\"") != std::string::npos,
          "y must dispatch confirm.accept");

    CallOutcome c_rep = host.call("game/views/bindings.star", "resolve_binding", R"(["confirm_keys", "Return", true, {}, true])");
    check_str(c_rep.ok, "confirm_keys repeat failed: " + c_rep.error);
    check(c_rep.result_json.find("\"action\":\"noop_repeat\"") != std::string::npos,
          "held Return on confirm modal must be suppressed as noop_repeat");

    // 4. Disconnected gate keys + non-Mac Command -> Ctrl translation
    CallOutcome d_rec = host.call("game/views/bindings.star", "resolve_binding", R"(["disconnected_keys", "r"])");
    check_str(d_rec.ok, "disconnected_keys r failed: " + d_rec.error);
    check(d_rec.result_json.find("\"action\":\"link.reconnect\"") != std::string::npos,
          "r must dispatch link.reconnect");

    CallOutcome hide_linux = host.call("game/views/bindings.star", "resolve_binding", R"(["hide_mode_keys", "Ctrl+h", false])");
    check_str(hide_linux.ok, "hide_mode_keys Ctrl+h failed: " + hide_linux.error);
    check(hide_linux.result_json.find("\"action\":\"view.toggle_hide\"") != std::string::npos,
          "Ctrl+h on non-macOS must dispatch view.toggle_hide");

    // 5. /help rows come from the same table (omitting listed=false entries like Home/End/link.dismiss)
    CallOutcome rows = host.call("game/views/bindings.star", "list_binding_help_rows", R"(["", false])");
    check_str(rows.ok, "list_binding_help_rows failed: " + rows.error);
    check(rows.result_json.find("\"action\":\"menu.prev\"") != std::string::npos &&
              rows.result_json.find("\"action\":\"confirm.accept\"") != std::string::npos &&
              rows.result_json.find("\"key\":\"Ctrl+H\"") != std::string::npos &&
              rows.result_json.find("\"action\":\"help.top\"") == std::string::npos &&
              rows.result_json.find("\"action\":\"link.dismiss\"") == std::string::npos,
          "list_binding_help_rows must reflect canonical bindings with listed filtering and platform modifier");

    // 6. workspace.star::dispatch_key routes active_group and locked hide_mode_keys/model_effort_keys through bindings.star,
    //    rejects overrides on locked groups, and normalizes modifier order (Shift+Ctrl+H == Ctrl+Shift+H).
    CallOutcome ws_menu = host.call("game/views/workspace.star", "dispatch_key",
                                    R"(["Up", "ai", true, false, {}, [], false, "session_menu_keys", {}])");
    check_str(ws_menu.ok, "workspace dispatch_key session_menu_keys failed: " + ws_menu.error);
    check(ws_menu.result_json.find("\"command\":\"menu.prev\"") != std::string::npos,
          "workspace.star::dispatch_key must dispatch session_menu_keys via bindings.star");

    CallOutcome ws_locked = host.call(
        "game/views/workspace.star", "dispatch_key",
        R"(["Command+H", "ai", true, false, {"Command+H": "hijack"}, [], false, "", {"hide_mode_keys": [{"key": "X", "action": "hijack"}]}])");
    check_str(ws_locked.ok, "workspace dispatch_key locked hide_mode_keys failed: " + ws_locked.error);
    check(ws_locked.result_json.find("\"command\":\"view.toggle_hide\"") != std::string::npos,
          "locked hide_mode_keys must remain Command+H -> view.toggle_hide even with overrides");

    CallOutcome ws_me = host.call(
        "game/views/workspace.star", "dispatch_key",
        R"(["Command+M", "ai", true, false, {}, [], false, "", {"model_effort_keys": [{"key": "X", "action": "hijack"}]}])");
    check_str(ws_me.ok, "workspace dispatch_key locked model_effort_keys failed: " + ws_me.error);
    check(ws_me.result_json.find("\"command\":\"picker.model\"") != std::string::npos,
          "locked model_effort_keys must remain Command+M -> picker.model even with overrides");

    CallOutcome ws_help = host.call("game/views/workspace.star", "workspace_binding_help_rows", R"([false, {}])");
    check_str(ws_help.ok, "workspace_binding_help_rows failed: " + ws_help.error);
    check(ws_help.result_json.find("\"action\":\"open_terminal\"") != std::string::npos &&
              ws_help.result_json.find("\"action\":\"stop\"") != std::string::npos &&
              ws_help.result_json.find("\"action\":\"view.toggle_hide\"") != std::string::npos,
          "workspace_binding_help_rows must expose _WINDOW_KEYS and hide_mode_keys from bindings.star");

    // 7. Re-review checks: Alt+M in mac_mode -> picker.model, Command+Shift++ preserved,
    //    locked groups win BEFORE active_group, and rebinding onto Command+H / Escape is refused.
    CallOutcome alt_m = host.call("game/views/workspace.star", "dispatch_key",
                                  R"(["Alt+M", "ai", true, false, {}, [], false, "session_menu_keys", {}])");
    check_str(alt_m.ok, "Alt+M in mac_mode failed: " + alt_m.error);
    check(alt_m.result_json.find("\"command\":\"picker.model\"") != std::string::npos,
          "PC Alt+M in mac_mode must hit locked picker.model even with active_group open");

    CallOutcome plus_norm = host.call("game/views/bindings.star", "normalize_key", R"(["Command+Shift++", true])");
    check_str(plus_norm.ok, "normalize_key Command+Shift++ failed: " + plus_norm.error);
    check_str(plus_norm.result_json == "\"Command+Shift++\"",
              "normalize_key must preserve trailing '+' in Command+Shift++: " + plus_norm.result_json);

    CallOutcome hijack_h = host.call(
        "game/views/bindings.star", "resolve_binding",
        R"(["window_keys", "Command+H", true, {"window_keys": {"Command+H": "quick_switcher", "Escape": "find"}}])");
    check_str(hijack_h.ok, "hijack_h call failed: " + hijack_h.error);
    check(hijack_h.result_json.find("\"handled\":false") != std::string::npos,
          "rebinding unlocked window_keys onto locked Command+H must be refused");

    // 8. Final wiring checks: Command+Escape (stop) is locked against find takeover,
    //    and off-Mac Command+1 selects tab 0 while Ctrl+Backquote does not collide with rescue.
    CallOutcome hijack_stop = host.call(
        "game/views/bindings.star", "resolve_binding",
        R"(["window_keys", "Command+Escape", true, {"window_keys": {"Command+Escape": "find"}}])");
    check_str(hijack_stop.ok, "hijack_stop call failed: " + hijack_stop.error);
    check(hijack_stop.result_json.find("\"action\":\"stop\"") != std::string::npos,
          "locked Command+Escape stop must not be taken over by find");

    CallOutcome tab1_linux = host.call("game/views/workspace.star", "dispatch_key",
                                       R"(["Command+1", "ai", false, false, {}, [], false, "", {}])");
    check_str(tab1_linux.ok, "off-Mac Command+1 failed: " + tab1_linux.error);
    check(tab1_linux.result_json.find("\"intent\":\"select_tab\"") != std::string::npos,
          "off-Mac Command+1 must still select tab 1");

    CallOutcome ctrl_bq = host.call("game/views/workspace.star", "dispatch_key",
                                    R"(["Ctrl+Backquote", "ai", false, false, {}, [], false, "", {}])");
    check_str(ctrl_bq.ok, "off-Mac Ctrl+Backquote failed: " + ctrl_bq.error);
    check(ctrl_bq.result_json.find("\"intent\":\"window.rescue\"") == std::string::npos,
          "off-Mac Ctrl+Backquote must not collide with rescue");
}

int main(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--root") {
            g_repo_root = argv[i + 1];
        }
    }
    if (g_repo_root.empty()) {
        std::cerr << "usage: nexus_game_views_test --root <repo_root>\n";
        return 2;
    }

    test_initial_load_broken_rollback_and_ephemeral();
    test_ui_layer_locked_settings_and_theme();
    test_surfaces_redaction_and_sprint_dashboard();
    test_sprint_dashboard_regressions_and_r245();
    test_r248_prompt_caret_and_selection_suppressed_under_menus_and_modals();
    test_v1042_peer_talk_show_and_aurora_4096_clamp();
    test_v1043_credits_blue_cursor_and_cmd_h_zero_shuffle();
    test_v1044_passive_waits_credits_return_1024_and_agents_table();
    test_v2_one_bindings_single_key_table();
#if NEXUS_HAVE_GENERATED_BINDINGS_FALLBACK
    {
        ViewsHost parity_host;
        CompileReport parity_rep = parity_host.load_from_sources(read_default_sources(g_repo_root));
        check_str(parity_rep.ok, "parity load failed: " + parity_rep.error);
        CallOutcome exp = parity_host.call("game/views/bindings.star", "export_config_json", "[]");
        check_str(exp.ok, "export_config_json failed: " + exp.error);

        detail::JsonValue gen_v, live_v;
        std::string err;
        check_str(detail::parse_json(std::string(nexus::app::window::kGeneratedBindingsFallbackJson), gen_v, err),
                  "parse generated fallback json failed: " + err);
        check_str(detail::parse_json(exp.result_json, live_v, err),
                  "parse export_config_json failed: " + err);
        auto extract_str_map = [&](const detail::JsonValue& v, const char* key) {
            std::map<std::string, std::string> out;
            const auto* obj = v.as_object();
            check(obj != nullptr, "expected JSON object");
            const auto it = obj->find(key);
            check(it != obj->end(), "missing expected top-level key");
            const auto* sub = it->second.as_object();
            check(sub != nullptr, "expected nested JSON object");
            for (const auto& kv : *sub) {
                const auto* sv = kv.second.as_string();
                check(sv != nullptr, "expected string value in bindings map");
                out[kv.first] = *sv;
            }
            return out;
        };
        check(gen_v.as_object() != nullptr && gen_v.as_object()->size() == 2u,
              "generated fallback must expose exactly window_keys and ui_keys");
        check(live_v.as_object() != nullptr && live_v.as_object()->size() == 2u,
              "export_config_json must expose exactly window_keys and ui_keys");
        check(extract_str_map(gen_v, "window_keys") == extract_str_map(live_v, "window_keys"),
              "generated fallback window_keys must match bindings.star::export_config_json()");
        check(extract_str_map(gen_v, "ui_keys") == extract_str_map(live_v, "ui_keys"),
              "generated fallback ui_keys must match bindings.star::export_config_json()");
    }
#endif
    test_concurrent_reader_reload_contention();

    std::cout << "game_views_unit: all S3 + S9 unit & concurrent reload checks passed\n";
    return 0;
}
