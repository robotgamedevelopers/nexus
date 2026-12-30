#include "app/drivers/rooms.h"
#include "app/engine/engine.h"
#include "app/engine/prompt_file.h"
#include "app/engine/server_guid.h"
#include "app/engine/import_hold.h"
#include "app/engine/imported_memory.h"
#include "app/engine/claude_renewer.h"
#include "core/boot/login_save_notice.h"
#include "app/engine/opening_notice.h"
#include "app/window/draft_edit.h"
#include "app/engine/outbound_tools.h"
#include "app/engine/image_fitter.h"
#include "app/engine/bus_wake_sink.h"
#include "app/broker/json.h"
#include "app/broker/project_shell.h"
#include "app/broker/bus_timer_port.h"
#include "app/broker/bus_duty_host.h"
#include "app/drivers/grok_batch.h"
#include "app/drivers/startup_text.h"
#include "app/engine/claude_token.h"
#include "app/broker/ssh_login.h"
#include "app/engine/broker_walled_run.h"
#include "app/engine/bus_set_aside_notice.h"
#include "app/engine/channel_lines.h"
#include "app/engine/composer_caret_channel.h"
#include "app/engine/client_channel.h"
#include "app/engine/composer_checkpoint.h"
#include "app/engine/muse_stuck_line.h"
#include "app/engine/driver_holds_feed.h"
#include "app/engine/dashboard_tabs.h"
#include "app/engine/remote_link.h"
#include "app/engine/pair_link.h"
#include "app/engine/roster_selection.h"
#include "app/engine/tab_layout.h"
#include "app/sync/ai_info.h"
#include "app/engine/terminals_file.h"
#include "app/engine/roster_aside.h"
#include "app/engine/tab_order.h"
#include "app/sync/session_action.h"
#include "app/engine/secret_service.h"
#include "app/engine/text_scale.h"
#include "app/engine/server_dashboards.h"
#include "app/engine/server_pace.h"
#include "app/engine/session_facts.h"
#include "app/engine/ssp_sync_bridge.h"
#include "app/engine/sign_in_runner.h"
#include "app/signin/signin_gate.h"
#include "app/signin/login_run.h"
#include "app/engine/store_health.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_host.h"
#include "app/engine/window_keys.h"
#include "app/engine/window_sounds.h"
#include "app/engine/window_facts.h"
#include "app/engine/window_record_kinds.h"
#include "app/engine/window_secrets.h"
#include "app/application/surface_bridge.h"
#include "app/bus/addressing.h"
#include "app/engine/wall_enforcer.h"
#include "app/broker/ssh_github.h"
#include "app/drivers/registry_definition.h"
#include "app/engine/server_wrap_store.h"
#include "app/engine/no_core_dumps.h"
#include "app/engine/open_files.h"
#include "app/engine/admin_guard_jobs.h"
#include "app/window/prompt_clipboard.h"

#include "app/migration/v1_json.h"
#include "app/migration/importer.h"
#include "app/starlark/json_lite.h"
#include "app/window/prompt_lines.h"
#include "app/window/quoted_image_codec.h"
#include "app/window/composer_key_event.h"
#include "app/store/codec.h"
#include "core/crypto/pq_sign.h"
#include "app/window/transcript_glyph.h"
#include "core/window/window.h"
#include "core/link/fallback.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <random>
#include <thread>
#include <utility>
#include <tuple>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>
#include <pwd.h>

#include <cerrno>
#endif

namespace nexus::app::engine {

namespace {

using core::platform::Code;
using core::platform::Handle;
using core::platform::Status;

class EngineJobsClock final : public jobs::Clock {
public:
    std::int64_t now_seconds() override {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
};

store::Bytes str_to_bytes(std::string_view sv) {
    return store::Bytes(reinterpret_cast<const std::uint8_t*>(sv.data()),
                        reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
}

std::string dump_jv(const nexus::starlark::detail::JsonValue& v) {
    namespace jl = nexus::starlark::detail;
    if (v.is_null()) return "null";
    if (const bool* b = std::get_if<bool>(&v.data)) return *b ? "true" : "false";
    if (const int64_t* i = std::get_if<int64_t>(&v.data)) return std::to_string(*i);
    if (const uint64_t* u = std::get_if<uint64_t>(&v.data)) return std::to_string(*u);
    if (const double* d = std::get_if<double>(&v.data)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", *d);
        return buf;
    }
    if (const std::string* s = v.as_string()) return jl::json_escape(*s);
    if (const jl::JsonArray* arr = v.as_array()) {
        std::string out = "[";
        for (std::size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) out += ",";
            out += dump_jv((*arr)[i]);
        }
        out += "]";
        return out;
    }
    if (const jl::JsonObject* obj = v.as_object()) {
        std::string out = "{";
        bool first = true;
        for (const auto& kv : *obj) {
            if (!first) out += ",";
            first = false;
            out += jl::json_escape(kv.first) + ":" + dump_jv(kv.second);
        }
        out += "}";
        return out;
    }
    return "null";
}

// A whole number above INT64_MAX (the uint64_t alternative) reads as INT64_MAX: never as absent, never as 0.
std::optional<int64_t> jv_int(const nexus::starlark::detail::JsonValue& v) {
    if (const int64_t* i = std::get_if<int64_t>(&v.data)) return *i;
    if (std::holds_alternative<uint64_t>(v.data)) return INT64_MAX;
    if (const double* d = std::get_if<double>(&v.data)) return static_cast<int64_t>(*d);
    return std::nullopt;
}

std::optional<bool> jv_bool(const nexus::starlark::detail::JsonValue& v) {
    if (const bool* b = std::get_if<bool>(&v.data)) return *b;
    return std::nullopt;
}

// The grant for coordinator work in the sprint scripts: setting commit identity, adding streams and cards,
// taking the coordinator seat, acting on another seat, and running run_tick / dashboard actions. admin implies it.
constexpr std::string_view kSprintCoordinateGrant = "sprint.coordinate";

// A sprint reservation claim's entry in the seat's owned ledger (nexus_own list shows it). It is found again by
// its origin alone, which only this code sets: an entry the AI declared itself, however it is worded, is never taken.
constexpr std::string_view kSprintClaimWhat = "sprint card ";
constexpr std::string_view kSprintClaimHowToStop = "sprint release";
constexpr std::string_view kSprintClaimOrigin = "sprint-claim";

// The answer to an act a script asked for: a bus send, a reservation claim or its release. A caller that asked for
// the answer as a value ("as_value": true, the try builtins) gets {"ok":...,"why":...} either way and goes on;
// otherwise a refusal of the act is an error. Only the act's own refusal (the bus refuses the send, the ledger
// refuses the entry) is ever a value: a missing caller, a seat that is not the caller, a missing grant and a
// capability the host's policy switched off are always errors.
bool act_answer(bool as_value, bool done, const std::string& why, std::string& out_json) {
    if (as_value) {
        out_json = std::string("{\"ok\":") + (done ? "true" : "false") +
                   ",\"why\":" + nexus::starlark::detail::json_escape(done ? std::string() : why) + "}";
        return true;
    }
    out_json = done ? "true" : why;
    return done;
}

bool wants_value(const nexus::starlark::detail::JsonObject& obj) {
    const auto it = obj.find("as_value");
    return it != obj.end() && jv_bool(it->second).value_or(false);
}

// Releases every sprint claim entry the seat holds in the owned ledger. Empty when all went; otherwise the
// ledger's own words for the first it refused.
std::string release_sprint_claims(jobs::OwnedLedger& ledger, const std::string& seat) {
    for (const jobs::OwnedEntry& e : ledger.list(seat)) {
        if (e.origin != kSprintClaimOrigin) continue;
        if (const auto rs = ledger.release(seat, e.id); !rs.ok()) return rs.what;
    }
    return {};
}

struct StarlarkRpcExport {
    std::string_view module;
    std::string_view fn;
    int caller_arg;
    std::string_view grant;
    bool sprint_verb = false;
};
constexpr int kNoCallerArg = -1;
constexpr StarlarkRpcExport kStarlarkRpcExports[] = {
    {"scripts/sprint/mcp_verbs.star", "dispatch", 2, "", true},
    {"scripts/sprint/mcp_verbs.star", "verb_next", 0, "", true},
    {"scripts/sprint/mcp_verbs.star", "verb_show", kNoCallerArg, "", false},
    {"scripts/sprint/mcp_verbs.star", "verb_queue", kNoCallerArg, "", false},
    {"scripts/sprint/mcp_verbs.star", "verb_check", kNoCallerArg, "", false},
    {"scripts/sprint/dashboard.star", "dispatch_dashboard_action", 2, kSprintCoordinateGrant, true},
    {"scripts/sprint/run.star", "run_tick", kNoCallerArg, kSprintCoordinateGrant, true},
    {"scripts/fleet/records.star", "api_list", kNoCallerArg, "", false},
    {"scripts/fleet/records.star", "api_show", kNoCallerArg, "", false},
    {"scripts/fleet/records.star", "api_history", kNoCallerArg, "", false},
    {"scripts/fleet/records.star", "api_write", kNoCallerArg, "", false},
    {"scripts/fleet/orchestrator.star", "api_read_verb", kNoCallerArg, "", false},
    {"scripts/fleet/orchestrator.star", "api_apply", kNoCallerArg, "", false},
    {"scripts/fleet/orchestrator.star", "api_status", kNoCallerArg, "", false},
    {"scripts/fleet/orchestrator.star", "api_cancel", kNoCallerArg, "", false},
    {"scripts/fleet/orchestrator.star", "api_teardown", kNoCallerArg, "", false},
    {"scripts/fleet/orchestrator.star", "api_set_guard_people", kNoCallerArg, "", false},
    {"scripts/policy/credentials.star", "classify_domain", kNoCallerArg, "", false},
    {"scripts/tools/bus_routing.star", "route_bus_message", kNoCallerArg, "", false},
    {"scripts/tools/bus_routing.star", "finish_turn_visibility", kNoCallerArg, "", false},
    {"scripts/views/theme.star", "resolve_theme", kNoCallerArg, "", false},
    {"scripts/views/session_labels.star", "session_unnamed", kNoCallerArg, "", false},
};

constexpr std::string_view kSprintCoordinatorVerbs[] = {
    "stream add", "add", "judge", "retry", "replace", "hold", "unhold", "land",
};

bool sprint_key_writable_without_grant(const std::string& caller, const std::string& key) {
    constexpr std::string_view kRow = "sprint/row/";
    if (key.rfind(kRow, 0) == 0) {
        return key.size() > kRow.size() && key.compare(kRow.size(), std::string::npos, caller) == 0;
    }
    for (const std::string_view p : {std::string_view("sprint/card/"), std::string_view("sprint/consumer/"),
                                     std::string_view("sprint/judge/")}) {
        if (key.size() > p.size() && key.rfind(p, 0) == 0) return true;
    }
    return false;
}

std::string sprint_write_refusal(
    const std::string& caller,
    const std::map<std::string, std::optional<nexus::starlark::detail::JsonValue>>& before,
    const nexus::starlark::detail::JsonObject& writes) {
    namespace jl = nexus::starlark::detail;
    static const jl::JsonValue kNull{};
    auto field = [](const jl::JsonValue* v, const char* k) -> const jl::JsonValue& {
        if (v != nullptr) {
            if (const auto* o = v->as_object()) {
                if (const auto it = o->find(k); it != o->end()) return it->second;
            }
        }
        return kNull;
    };
    auto str = [&](const jl::JsonValue* v, const char* k) -> std::string {
        const std::string* s = field(v, k).as_string();
        return s ? *s : std::string();
    };
    auto flag = [&](const jl::JsonValue* v, const char* k) { return jv_bool(field(v, k)).value_or(false); };
    auto num = [&](const jl::JsonValue* v, const char* k) { return jv_int(field(v, k)).value_or(0); };
    auto same = [&](const jl::JsonValue* a, const jl::JsonValue* b, const char* k) {
        return dump_jv(field(a, k)) == dump_jv(field(b, k));
    };
    auto names = [&](const jl::JsonValue* v, const char* k) {
        std::vector<std::string> out;
        if (const auto* arr = field(v, k).as_array()) {
            for (const auto& e : *arr) {
                if (const std::string* s = e.as_string()) out.push_back(*s);
            }
        }
        return out;
    };
    auto old_of = [&](const std::string& key) -> const jl::JsonValue* {
        const auto it = before.find(key);
        return (it != before.end() && it->second.has_value()) ? &*it->second : nullptr;
    };
    constexpr std::string_view kRow = "sprint/row/", kCard = "sprint/card/", kCons = "sprint/consumer/",
                               kJudge = "sprint/judge/";
    auto open_state = [](const std::string& st) { return st == "dealt" || st == "taken"; };

    std::map<std::string, std::string> closing;
    for (const auto& [key, nv] : writes) {
        if (key.rfind(kCons, 0) != 0 || nv.is_null()) continue;
        const jl::JsonValue* ov = old_of(key);
        if (ov == nullptr || str(ov, "seat") != caller || !open_state(str(ov, "state"))) continue;
        const std::string ns = str(&nv, "state");
        if (ns == "done" || ns == "returned") closing[str(ov, "card_id")] = str(ov, "kind");
    }

    for (const auto& [key, nv] : writes) {
        const jl::JsonValue* ov = old_of(key);
        const jl::JsonValue* np = nv.is_null() ? nullptr : &nv;
        if (key.rfind(kRow, 0) == 0) {
            if (np == nullptr) {
                if (ov != nullptr && (flag(ov, "held") || str(ov, "role") == "coordinator")) {
                    return "erasing a held or coordinator row " + key;
                }
                if (ov != nullptr && !names(ov, "hand").empty()) {
                    return "erasing row with open hand " + key;
                }
                continue;
            }
            if (str(np, "name") != caller || (!str(np, "seat").empty() && str(np, "seat") != caller)) {
                return "changing seat name on " + key;
            }
            if (ov != nullptr) {
                if (!same(ov, np, "kind")) return "changing kind on " + key;
                if (!same(ov, np, "tiers")) return "changing tiers on " + key;
                for (const char* k : {"held", "hold_reason", "retired"}) {
                    if (!same(ov, np, k)) return std::string("changing ") + k + " on " + key;
                }
            } else {
                if (str(np, "kind") != "ai") return "changing kind on " + key;
                if (dump_jv(field(np, "tiers")) != "[\"pro\"]") return "changing tiers on " + key;
                for (const char* k : {"held", "hold_reason", "retired"}) {
                    if (flag(ov, k) != flag(np, k) || str(ov, k) != str(np, k)) {
                        return std::string("changing ") + k + " on " + key;
                    }
                }
            }
            if (str(np, "role") == "coordinator" && str(ov, "role") != "coordinator") {
                return "taking the coordinator role on " + key;
            }
            const auto old_hand = names(ov, "hand");
            for (const auto& h : names(np, "hand")) {
                if (std::find(old_hand.begin(), old_hand.end(), h) == old_hand.end()) {
                    return "dealing " + h + " into " + key;
                }
            }
            continue;
        }
        if (key.rfind(kCons, 0) == 0) {
            if (ov == nullptr) return "making consumer " + key;
            if (np == nullptr) return "erasing consumer " + key;
            const std::string os = str(ov, "state"), ns = str(np, "state");
            if (str(ov, "seat") == caller) {
                for (const char* k : {"id", "seat", "card_id", "kind", "attempt", "review_slot", "gen",
                                      "dealt_at_ms", "lease_until_ms"}) {
                    if (!same(ov, np, k)) return std::string("changing ") + k + " on " + key;
                }
                const bool ok = (os == "dealt" && (ns == "dealt" || ns == "taken" || ns == "done" || ns == "returned")) ||
                                (os == "taken" && (ns == "taken" || ns == "done" || ns == "returned"));
                if (!ok) return "moving " + key + " from " + os + " to " + ns;
                continue;
            }
            const auto cl = closing.find(str(ov, "card_id"));
            if (str(ov, "kind") != "read" || !open_state(os) || ns != "returned" || cl == closing.end() ||
                cl->second != "read") {
                return "writing another seat's consumer " + key;
            }
            jl::JsonValue ov_as_returned = *ov;
            if (auto* o = std::get_if<jl::JsonObject>(&ov_as_returned.data)) {
                (*o)["state"] = jl::JsonValue(std::string("returned"));
            }
            if (dump_jv(ov_as_returned) != dump_jv(*np)) return "changing more than the state of " + key;
            continue;
        }
        if (key.rfind(kCard, 0) == 0) {
            if (ov == nullptr) return "making card " + key;
            if (np == nullptr) return "erasing card " + key;
            const std::string id = key.substr(kCard.size());
            const auto cl = closing.find(id);
            if (cl == closing.end()) return "writing " + key + " without closing a consumer of it";
            const bool read = cl->second == "read";
            const std::string os = str(ov, "state"), ns = str(np, "state");
            if (os == "held" && ns != "held") return "lifting the hold on " + key;
            for (const char* bad : {"working", "ready_to_land", "landing", "landed", "dropped", "failed"}) {
                if (ns == bad && os != bad) return "moving " + key + " to " + ns;
            }
            if (!same(ov, np, "owner_seat") && !str(np, "owner_seat").empty()) return "taking ownership of " + key;
            for (const char* k : {"id", "stream", "kind", "base_sha", "branch", "merge_sha", "paths",
                                  "done_when", "tier", "needs", "priority", "reviews_required", "gen",
                                  "replaced_by", "waived"}) {
                if (!same(ov, np, k)) return std::string("changing ") + k + " on " + key;
            }
            if (read && !same(ov, np, "head_sha")) return "changing head_sha on " + key;
            if (read && !same(ov, np, "paths_ok")) return "changing paths_ok on " + key;
            const auto oa = num(ov, "attempt"), na = num(np, "attempt");
            if (na < oa || na > oa + 1) return "changing attempt on " + key;
            for (const char* k : {"gate_ok", "ci_ok"}) {
                if (flag(np, k) && !flag(ov, k)) return std::string("setting ") + k + " on " + key;
            }
            if (flag(np, "read_ok") && !flag(ov, "read_ok") && !read) return "setting read_ok on " + key;
            const auto orc = num(ov, "read_ok_count"), nrc = num(np, "read_ok_count");
            if (nrc > orc && (!read || nrc > orc + 1)) return "raising read_ok_count on " + key;
            const auto oauth = names(ov, "author_seats");
            for (const auto& a : names(np, "author_seats")) {
                if (std::find(oauth.begin(), oauth.end(), a) == oauth.end() && (a != caller || read)) {
                    return "adding author " + a + " to " + key;
                }
            }
            continue;
        }
        if (key.rfind(kJudge, 0) == 0) {
            if (ov != nullptr || np == nullptr) return "changing judgement " + key;
            const auto cl = closing.find(str(np, "card_id"));
            if (cl == closing.end() || cl->second != "work") return "making judgement " + key;
            if (str(np, "state") != "open" || !str(np, "chosen").empty() || !str(np, "closed_by").empty()) {
                return "closing judgement " + key;
            }
            continue;
        }
        return "writing " + key;
    }
    return "";
}

bool is_allowed_day1_nova_tool(const std::string& tool) {
    return tool == "nova-bus" || tool == "nova-cairn" || tool == "nova-config" ||
           tool == "nova-fleet" || tool == "nova-reserve" || tool == "nova-roadmap" ||
           tool == "nova-sandbox" || tool == "nova-secrets" || tool == "nova-sprint";
}

std::string format_day1_nova_bridge_reply(const std::string& tool, const WalledRunResult& r) {
    namespace jl = nexus::starlark::detail;
    if (!r.launched && !r.timed_out && !r.cancelled && !r.stopped) {
        return "{\"ok\":false,\"error\":" + jl::json_escape(r.error.empty() ? "spawn failed" : r.error) + "}";
    }
    std::string captured = r.stdout_text;
    if (!r.stderr_text.empty()) {
        if (!captured.empty() && captured.back() != '\n') captured.push_back('\n');
        captured += r.stderr_text;
    }
    const bool truncated = r.stdout_truncated || r.stderr_truncated;
    const bool ok = r.ok && !r.timed_out && !r.cancelled && !r.stopped && !r.signaled && r.exit_code == 0;
    return "{\"ok\":" + std::string(ok ? "true" : "false") +
           ",\"timed_out\":" + std::string(r.timed_out ? "true" : "false") +
           ",\"truncated\":" + std::string(truncated ? "true" : "false") +
           ",\"exit_code\":" + std::to_string(r.exit_code) +
           ",\"bridged_tool\":" + jl::json_escape(tool) +
           ",\"output\":" + jl::json_escape(captured) + "}";
}

std::string bytes_to_str(store::ByteSpan sp) {
    return std::string(reinterpret_cast<const char*>(sp.data()), sp.size());
}

void blend_pixel(std::uint8_t* dst, std::uint32_t rgba) noexcept {
    const std::uint8_t sr = static_cast<std::uint8_t>((rgba >> 24) & 0xFFu);
    const std::uint8_t sg = static_cast<std::uint8_t>((rgba >> 16) & 0xFFu);
    const std::uint8_t sb = static_cast<std::uint8_t>((rgba >> 8) & 0xFFu);
    const std::uint8_t sa = static_cast<std::uint8_t>(rgba & 0xFFu);
    if (sa == 0) return;
    if (sa == 255) {
        dst[0] = sr;
        dst[1] = sg;
        dst[2] = sb;
        dst[3] = 255;
        return;
    }
    const std::uint32_t inv = 255u - sa;
    dst[0] = static_cast<std::uint8_t>((sr * sa + dst[0] * inv) / 255u);
    dst[1] = static_cast<std::uint8_t>((sg * sa + dst[1] * inv) / 255u);
    dst[2] = static_cast<std::uint8_t>((sb * sa + dst[2] * inv) / 255u);
    dst[3] = static_cast<std::uint8_t>(sa + dst[3] * inv / 255u);
}

void fill_rect_clamped(
    std::vector<std::uint8_t>& rgba_buf,
    std::uint32_t w,
    std::uint32_t h,
    int x0,
    int y0,
    int rw,
    int rh,
    std::uint32_t rgba) noexcept {
    if (rw <= 0 || rh <= 0 || w == 0 || h == 0) return;
    const int cx0 = std::max(0, x0);
    const int cy0 = std::max(0, y0);
    const int cx1 = std::min(static_cast<int>(w), x0 + rw);
    const int cy1 = std::min(static_cast<int>(h), y0 + rh);
    if (cx0 >= cx1 || cy0 >= cy1) return;
    for (int y = cy0; y < cy1; ++y) {
        std::uint8_t* row = rgba_buf.data() + (static_cast<std::size_t>(y) * w + cx0) * 4u;
        for (int x = cx0; x < cx1; ++x) {
            blend_pixel(row, rgba);
            row += 4u;
        }
    }
}

void fill_rect_in_points(
    std::vector<std::uint8_t>& rgba_buf,
    std::uint32_t w,
    std::uint32_t h,
    float x,
    float y,
    float width,
    float height,
    std::uint32_t rgba,
    float scale) noexcept {
    if (scale == 1.0f) {
        fill_rect_clamped(rgba_buf, w, h, static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(width), static_cast<int>(height), rgba);
        return;
    }
    const int left = static_cast<int>(std::lround(x * scale));
    const int top = static_cast<int>(std::lround(y * scale));
    const int right = static_cast<int>(std::lround((x + width) * scale));
    const int bottom = static_cast<int>(std::lround((y + height) * scale));
    fill_rect_clamped(rgba_buf, w, h, left, top, right - left, bottom - top, rgba);
}

void draw_text_8x16(
    std::vector<std::uint8_t>& rgba_buf,
    std::uint32_t w,
    std::uint32_t h,
    float x,
    float y,
    float clip_x1,
    std::string_view text,
    std::uint32_t rgba,
    float scale,
    float advance = NEXUS_RESCUE_FONT_WIDTH,
    float clip_height = NEXUS_RESCUE_FONT_HEIGHT,
    bool prompt = false,
    float clip_y0 = -std::numeric_limits<float>::infinity(),
    float clip_y1 = std::numeric_limits<float>::infinity(),
    bool transcript = false) noexcept {
    const int cell_width = std::min(NEXUS_RESCUE_FONT_WIDTH, std::max(1, static_cast<int>(advance)));
    const int cell_height = std::min(NEXUS_RESCUE_FONT_HEIGHT, static_cast<int>(clip_height));
    for (std::size_t column = 0; !text.empty(); ++column) {
        const float offset = static_cast<float>(column) * advance;
        const float pen_x = x + (scale == 1.0f ? std::round(offset) : offset);
        if (pen_x + cell_width > clip_x1 || std::lround(pen_x * scale) >= static_cast<long>(w)) break;
        const auto scalar = prompt ? window::take_prompt_bitmap_cell(text) : window::take_bitmap_scalar(text);
        const std::uint8_t* glyph = transcript ? window::transcript_glyph_8x16(scalar)
                                               : nexus_rescue_glyph_8x16(scalar);
        if (glyph != nullptr) {
            for (int gy = 0; gy < cell_height; ++gy) {
                const std::uint8_t bits = glyph[gy];
                for (int gx = 0; gx < cell_width; ++gx) {
                    if ((bits & (0x80u >> gx)) != 0u) {
                        const float top = std::max(y + gy, clip_y0);
                        const float bottom = std::min(y + gy + 1.0f, clip_y1);
                        if (top < bottom) {
                            fill_rect_in_points(rgba_buf, w, h, pen_x + gx, top, 1, bottom - top, rgba, scale);
                        }
                    }
                }
            }
        }
    }
}

window::WidgetKind map_ui_kind(ui_kit::WidgetKind k) noexcept {
    switch (k) {
        case ui_kit::WidgetKind::Column: return window::WidgetKind::Column;
        case ui_kit::WidgetKind::Row: return window::WidgetKind::Row;
        case ui_kit::WidgetKind::Stack: return window::WidgetKind::Stack;
        case ui_kit::WidgetKind::Split: return window::WidgetKind::Split;
        case ui_kit::WidgetKind::Grid: return window::WidgetKind::Grid;
        case ui_kit::WidgetKind::Scroll: return window::WidgetKind::Scroll;
        case ui_kit::WidgetKind::Card: return window::WidgetKind::Card;
        case ui_kit::WidgetKind::Section: return window::WidgetKind::Section;
        case ui_kit::WidgetKind::Collapsible: return window::WidgetKind::Collapsible;
        case ui_kit::WidgetKind::Tabs: return window::WidgetKind::Tabs;
        case ui_kit::WidgetKind::Modal: return window::WidgetKind::Modal;
        case ui_kit::WidgetKind::Toolbar: return window::WidgetKind::Toolbar;
        case ui_kit::WidgetKind::Text: return window::WidgetKind::Text;
        case ui_kit::WidgetKind::Badge: return window::WidgetKind::Badge;
        case ui_kit::WidgetKind::Markdown: return window::WidgetKind::Markdown;
        case ui_kit::WidgetKind::CodeDiff: return window::WidgetKind::CodeDiff;
        case ui_kit::WidgetKind::KvList: return window::WidgetKind::KvList;
        case ui_kit::WidgetKind::DataTable: return window::WidgetKind::DataTable;
        case ui_kit::WidgetKind::EmptyState: return window::WidgetKind::EmptyState;
        case ui_kit::WidgetKind::CursorPip: return window::WidgetKind::CursorPip;
        case ui_kit::WidgetKind::KnightRider: return window::WidgetKind::KnightRider;
        case ui_kit::WidgetKind::Meter: return window::WidgetKind::Meter;
        case ui_kit::WidgetKind::Sparkline: return window::WidgetKind::Sparkline;
        case ui_kit::WidgetKind::LogStream: return window::WidgetKind::LogStream;
        case ui_kit::WidgetKind::TerminalSlot: return window::WidgetKind::TerminalSlot;
        case ui_kit::WidgetKind::Composer: return window::WidgetKind::Composer;
        case ui_kit::WidgetKind::Button: return window::WidgetKind::Button;
        case ui_kit::WidgetKind::Toggle: return window::WidgetKind::Toggle;
        case ui_kit::WidgetKind::Segmented: return window::WidgetKind::Segmented;
        case ui_kit::WidgetKind::Select: return window::WidgetKind::Select;
        case ui_kit::WidgetKind::TextInput: return window::WidgetKind::TextInput;
        case ui_kit::WidgetKind::SearchInput: return window::WidgetKind::SearchInput;
    }
    return window::WidgetKind::Column;
}

std::uint32_t tone_accent_rgba(ui_kit::Tone t) noexcept {
    switch (t) {
        case ui_kit::Tone::Default: return 0x5CB4EFFF;
        case ui_kit::Tone::Neutral: return 0x8A93A2FF;
        case ui_kit::Tone::Accent: return 0x5CB4EFFF;
        case ui_kit::Tone::Good: return 0x45C97CFF;
        case ui_kit::Tone::Warn: return 0xF0B44CFF;
        case ui_kit::Tone::Danger: return 0xE65C5CFF;
    }
    return 0x5CB4EFFF;
}

void build_tree_recursive(
    const ui_kit::UiNodeArena& arena,
    const std::map<std::uint32_t, const ui_kit::ReconciledNode*>& rec_by_idx,
    std::uint32_t src_idx,
    std::uint32_t dst_parent,
    window::WidgetTree& out_tree) {
    if (src_idx >= arena.nodes().size()) return;
    const ui_kit::UiNode& un = arena.nodes()[src_idx];
    const auto rec_it = rec_by_idx.find(src_idx);
    const ui_kit::ReconciledNode* rn = (rec_it != rec_by_idx.end()) ? rec_it->second : nullptr;

    window::WidgetNode wn;
    wn.id = un.id;
    wn.kind = map_ui_kind(un.kind);
    if (wn.kind == window::WidgetKind::Scroll) {
        if (const auto* slot = arena.find_prop(src_idx, "session_transcript")) {
            wn.session_transcript = slot->as_bool().value_or(false);
            if (wn.session_transcript) wn.style.flex_grow = 1.0f;
        }
    }
    wn.style.accent_rgba = tone_accent_rgba(un.tone);
    wn.enabled = !un.has_flag(ui_kit::kNodeFlagDisabled);
    wn.checked = rn ? rn->open_or_checked : un.has_flag(ui_kit::kNodeFlagOpenOrChecked);
    wn.label = std::string(arena.str(un.label_str));
    wn.text = std::string(arena.str(un.value_str));
    if (wn.text.empty() && !wn.label.empty() && wn.kind == window::WidgetKind::Text) {
        wn.text = wn.label;
    }
    if (un.action_idx != ui_kit::kInvalidIdx && un.action_idx < arena.actions().size()) {
        wn.action_id = std::string(arena.str(arena.actions()[un.action_idx].target_str));
        wn.interactive = true;
        wn.focusable = true;
    }
    if (wn.kind == window::WidgetKind::Composer) {
        wn.focusable = wn.enabled;
        wn.style.fill_rgba = 0x272728FFu;
    }
    if (wn.kind == window::WidgetKind::Meter) {
        if (const auto* p = arena.find_prop(src_idx, "percent")) {
            if (auto iv = p->as_i64()) {
                wn.meter_value = std::clamp(static_cast<float>(*iv) / 100.0f, 0.0f, 1.0f);
            } else if (auto fv = p->as_f64()) {
                wn.meter_value = std::clamp(static_cast<float>(*fv) / 100.0f, 0.0f, 1.0f);
            }
        } else {
            wn.meter_value = std::clamp(un.metric_a, 0.0f, 1.0f);
        }
    }
    if (wn.kind == window::WidgetKind::KnightRider || wn.kind == window::WidgetKind::CursorPip) {
        wn.cursor_look = (wn.text == "pulse" || wn.text == "working" || wn.text == "busy")
                             ? sync::CursorLook::Pulse
                             : sync::CursorLook::Grey;
        if (const auto* p = arena.find_prop(src_idx, "active_agents")) {
            if (auto iv = p->as_i64(); iv && *iv > 0) {
                wn.cursor_agents = static_cast<std::uint32_t>(*iv);
            }
        }
    }
    if (rn != nullptr) {
        wn.scroll_y = rn->scroll_offset_y;
        wn.style.split_ratio = rn->split_ratio;
    }

    const std::uint32_t my_idx = out_tree.add_node(std::move(wn), dst_parent);
    for (std::uint32_t c = 0; c < un.child_count; ++c) {
        const std::uint32_t ci_pos = un.child_start + c;
        if (ci_pos < arena.child_indices().size()) {
            build_tree_recursive(arena, rec_by_idx, arena.child_indices()[ci_pos], my_idx, out_tree);
        }
    }
}


Status read_roster_file(const std::string& path, bool& present, std::string& text) {
    present = false;
    text.clear();
    constexpr std::size_t kCap = 2u * 1024u * 1024u;
#if !defined(_WIN32)
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return Status{};
        return Status{Code::invalid, errno, "roster: refused to read " + path};
    }
    present = true;
    std::string data;
    char buf[8192];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            const int err = errno;
            ::close(fd);
            return Status{Code::os, err, "roster: read failed " + path};
        }
        if (n == 0) break;
        if (data.size() + static_cast<std::size_t>(n) > kCap) {
            ::close(fd);
            return Status{Code::invalid, 0, "roster: " + path + " exceeds 2 MiB"};
        }
        data.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    text = std::move(data);
    return Status{};
#else
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) return Status{};
    present = true;
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (text.size() > kCap) return Status{Code::invalid, 0, "roster: " + path + " exceeds 2 MiB"};
    return Status{};
#endif
}

std::string directory_owner_name(const std::string& path) {
#if defined(_WIN32)
    (void)path;
    return {};
#else
    std::string cur = path.empty() ? std::string(".") : path;
    while (!cur.empty()) {
        struct stat st {};
        if (::stat(cur.c_str(), &st) == 0) {
            const passwd* pw = ::getpwuid(st.st_uid);
            if (pw == nullptr || pw->pw_name == nullptr || pw->pw_name[0] == '\0') return {};
            return std::string(pw->pw_name);
        }
        if (cur == "/") break;
        const auto slash = cur.find_last_of('/');
        if (slash == std::string::npos) break;
        cur = (slash == 0) ? std::string("/") : cur.substr(0, slash);
    }
    return {};
#endif
}

// Read the common launch environment and the Claude admin home names once at open for driver_base_env.
// The effective user's name fills a missing USER or LOGNAME. When provided, driver_env_override supplies every value.
std::map<std::string, std::string> engine_env_for_drivers(const std::map<std::string, std::string>* override_env) {
    std::map<std::string, std::string> out;
    const auto read = [&](std::string_view name) {
        const std::string key(name);
        if (override_env != nullptr) {
            const auto it = override_env->find(key);
            if (it != override_env->end()) out[key] = it->second;
            return;
        }
        if (const char* v = std::getenv(key.c_str()); v != nullptr && v[0] != '\0') out[key] = v;
    };
    for (std::string_view name : drivers::kDriverEngineEnvNames) read(name);
    for (std::string_view name : drivers::kClaudeAdminHomeEnvNames) read(name);
#if !defined(_WIN32)
    if (override_env == nullptr && (out.find("USER") == out.end() || out.find("LOGNAME") == out.end())) {
        const passwd* pw = ::getpwuid(::geteuid());
        if (pw != nullptr && pw->pw_name != nullptr && pw->pw_name[0] != '\0') {
            out.emplace("USER", pw->pw_name);
            out.emplace("LOGNAME", pw->pw_name);
        }
    }
#endif
    return out;
}

// The directories every walled driver's wall reads on this platform: a walled PATH or SHELL names only these (and
// the session's own project and read directories, added by the driver manager).
std::vector<std::string> walled_driver_system_reach() {
#if defined(__APPLE__)
    return wall::darwin_system_roots();
#elif defined(__linux__)
    return wall::linux_system_roots();
#else
    return {};
#endif
}

std::string mint_driver_credential() {
    unsigned char buf[32];
#if defined(_WIN32)
    (void)buf;
    return {};
#else
    const int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) return {};
    std::size_t got = 0;
    while (got < sizeof(buf)) {
        const ssize_t n = ::read(fd, buf + got, sizeof(buf) - got);
        if (n <= 0) {
            ::close(fd);
            return {};
        }
        got += static_cast<std::size_t>(n);
    }
    ::close(fd);
#endif
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(sizeof(buf) * 2, '0');
    for (std::size_t i = 0; i < sizeof(buf); ++i) {
        out[i * 2] = kHex[buf[i] >> 4];
        out[i * 2 + 1] = kHex[buf[i] & 0x0f];
    }
    return out;
}

using DriverBinaries = std::map<std::string, std::string>;

Status load_driver_binaries(const std::string& state_dir, DriverBinaries& binaries) {
    const std::string path = state_dir + "/nexus-config/driver-launch.json";
    bool present = false;
    std::string text;
    if (const auto read = read_roster_file(path, present, text); !read.ok()) return read;
    if (!present) return Status{};

    migration::JsonValue doc;
    const auto parsed = migration::parse_json(text, doc, true);
    const auto* version = doc.find("version");
    const auto* entries = doc.find("binaries");
    if (!parsed.ok() || !doc.is_object() || doc.obj.size() != 2 || !version || !version->is_int() ||
        version->i != 1 || !entries || !entries->is_object()) {
        return Status{Code::invalid, 0, "driver-launch.json requires version 1 and a binaries object"};
    }
    for (const auto& [provider, value] : entries->obj) {
        const auto harness = drivers::parse_harness(provider);
        if (!harness || *harness == drivers::Harness::Mock)
            return Status{Code::invalid, 0, "driver-launch.json contains an unsupported driver provider"};
        if (!value.is_string() || value.s.find('\0') != std::string::npos ||
            !std::filesystem::path(value.s).is_absolute() || value.s == "/") {
            return Status{Code::invalid, 0, "driver-launch.json requires an absolute executable path for " + provider};
        }
        binaries.emplace(provider, value.s);
    }
    return Status{};
}

// v1's profile keeps identities.json beside its policy; v2 keeps it beside ais.json.
std::string identities_path(const std::string& state_dir) { return state_dir + "/nexus-config/identities.json"; }

bool read_identities(const std::string& state_dir, std::string& text, std::string& why) {
    const std::string path = identities_path(state_dir);
    constexpr std::size_t kMost = 64u * 1024u;  // v1 nexus_policy.py MAX_SOURCE
    std::error_code ec;
    if (std::filesystem::symlink_status(path, ec).type() != std::filesystem::file_type::regular) {
        why = path + " must be a regular file, not a link";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    text.assign(kMost + 1, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    if (in.bad() || text.empty() || text.size() > kMost) {
        why = path + " could not be read, is empty or is larger than 64 KiB";
        return false;
    }
    return true;
}

// This machine's host name (gethostname), empty when it cannot be read.
std::string local_host_name() {
#if !defined(_WIN32)
    char host[256] = {};
    if (::gethostname(host, sizeof host - 1) == 0) return host;
#endif
    return {};
}

// What provision_primary_drivers may change in a stored session: unchanged, the session is not written again.
bool same_launch_settings(const drivers::SessionConfig& a, const drivers::SessionConfig& b) {
    return a.binary == b.binary && a.account_home == b.account_home && a.project_dir == b.project_dir &&
           a.instance == b.instance && a.account == b.account &&
           a.limited == b.limited && a.max_subagents == b.max_subagents && a.memory_dir == b.memory_dir &&
           a.memory_off == b.memory_off && a.read_dirs == b.read_dirs && a.keep_out == b.keep_out &&
           a.api_billed == b.api_billed;
}

// The account and harness of a stored session of the roster's AI `i`, as v1 settles them (Hub::settleOne, hub.cpp:3523-3545):
// an account that is its AI's no more gives way to the AI's own, of whatever provider; and a session runs the harness of its
// account's provider. Another harness takes nothing of the old one's: its program, home, model and effort go. An AI left
// with no account keeps the name of the one it had, and is refused at its start (tab_start_refusal).
void settle_account(const ConfiguredRoster& roster, std::size_t i, drivers::SessionConfig& config) {
    if (config.account.empty() || i >= roster.account_lists.size()) return;
    const auto& linked = roster.account_lists[i];
    const bool own = std::find(linked.begin(), linked.end(), config.account) != linked.end();
    const std::string account = own || roster.accounts[i].empty() ? config.account : roster.accounts[i];
    if (!own && account == config.account) return;
    const auto provider = roster.provider_of.find(account);
    const auto harness = provider == roster.provider_of.end() ? std::nullopt : drivers::parse_harness(provider->second);
    if (!harness || *harness == drivers::Harness::Mock) return;
    if (account == config.account && *harness == config.harness) return;
    std::fprintf(stderr, "nexus-server: session %s (%s): account %s (%s) -> %s (%s)\n", config.session_id.c_str(),
                 config.ai_name.c_str(), config.account.c_str(), std::string(drivers::harness_name(config.harness)).c_str(),
                 account.c_str(), std::string(drivers::harness_name(*harness)).c_str());
    config.account = account;
    if (*harness == config.harness) return;
    config.harness = *harness;
    config.binary.clear();
    config.account_home.clear();
    config.model.clear();
    config.effort.clear();
}

// What a session of the roster's AI `i` is started with, as the drivers file and ais.json said it when the server opened.
struct LaunchSettings {
    ConfiguredRoster roster;
    std::vector<RosterAiSettings> settings;     // the roster's, an imported memory filled in
    DriverBinaries binaries;
    std::filesystem::path root;
    RosterContext context;
};

// While an entry of the roster is aside, a session whose account or instance the roster no longer says keeps its complete
// launch settings, until the old one is confirmed gone.
bool keeps_its_settings(const ConfiguredRoster& roster, std::size_t i, const drivers::SessionConfig& config) {
    if (!roster.incomplete) return false;
    const std::vector<std::string>* linked = i < roster.account_lists.size() ? &roster.account_lists[i] : nullptr;
    const bool account_unlinked = !config.account.empty() && linked != nullptr &&
                                  std::find(linked->begin(), linked->end(), config.account) == linked->end();
    const migration::V1Instance* instance = i < roster.settings.size()
        ? instance_of(roster.settings[i], config.instance) : nullptr;
    return account_unlinked || (!config.instance.empty() && (instance == nullptr || instance->name != config.instance));
}

void take_launch_settings(const LaunchSettings& from, const LaunchRoster& launch, std::size_t i, bool settle,
                          drivers::SessionConfig& config, std::vector<std::string>* notes) {
    const auto& [roster, settings, binaries, root, roster_ctx] = from;
    const std::string& ai = roster.ais[i];
    // The retired shared home of the account it had, whatever it moves to below.
    const bool legacy_home = config.account_home == (root / "accounts" / config.account).string();
    if (settle) settle_account(roster, i, config);
    config.api_billed = !config.account.empty() &&
                        std::find(roster.account_names.begin(), roster.account_names.end(), config.account) !=
                            roster.account_names.end() &&
                        std::find(roster.subscriptions.begin(), roster.subscriptions.end(), config.account) ==
                            roster.subscriptions.end();
    // No program named: the settings still apply, and the start is refused. No drivers file: the one it has.
    const auto binary = binaries.find(std::string(drivers::harness_name(config.harness)));
    if (!binaries.empty()) config.binary = binary == binaries.end() ? std::string() : binary->second;
    // Its account's own home, at every open: never the one it was stored with, but for a place outside the server's.
    const bool servers_own = PlatformWallEnforcer::directory_holds((root / "harness").string(), config.account_home) ||
                             PlatformWallEnforcer::directory_holds((root / "harness-accounts").string(), config.account_home);
    if (config.account_home.empty() || legacy_home || servers_own) {
        config.account_home = home_of_account(launch.state_dir, launch, config.harness, ai, config.account);
    }
    if (config.project_dir.empty()) config.project_dir = (root / "work" / ai).string();
    // Row 1.16: the roster's settings for the AI (v1 reads them at each start).
    if (i >= roster.settings.size()) return;
    apply_roster_settings(settings[i], ai, roster_ctx, config, notes);
    config.limited = roster_limited(settings[i], roster.subscriptions, config.account);
    const migration::V1Instance* in = instance_of(roster.settings[i], config.instance);
    if (in == nullptr || in->name != config.instance) config.instance.clear();  // gone: its AI's default
    if (!config.instance.empty() && same_machine(in->machine, roster_ctx.machine, roster_ctx.host_name)) {
        std::error_code ec;  // by its real path, as ready_home names the default one
        config.project_dir = std::filesystem::weakly_canonical(in->dir, ec).string();
        if (ec) config.project_dir = in->dir;
    }
}

// Each AI's main session is made when there is none, and every open session of every AI takes what the drivers file and
// ais.json say now (v1 resolves each session from them, src/server/drivers.cpp:687-812): the program, the home, the
// directory of its instance, the limit of the account it is on, sub-agents, memory, keep-outs and old homes. A session
// keeps its own account, harness, model and effort while its AI has that account (settle_account). One that may not start is refused at its start, in words
// (tab_start_refusal): nothing of one AI keeps the server from opening for the others.
Status provision_primary_drivers(const ConfiguredRoster& roster, const DriverBinaries& binaries,
                                 const std::string& state_dir, const std::string& login_home,
                                 const std::string& machine_name, const bus::BusState& bus_state,
                                 const LaunchRoster& launch, bool cold_start, bool import_held,
                                 drivers::DriverSessionManager& manager,
                                 std::function<void(drivers::SessionConfig&)>& later) {
    if (roster.ais.empty()) return Status{};
    if (bus_state.server_guid.empty()) return Status{Code::os, 0, "driver launch could not read the bus registry"};

    std::error_code error;
    const auto root = std::filesystem::absolute(state_dir, error);
    if (error) return Status{Code::os, error.value(), "could not resolve the server state directory"};
    // Row 1.16: what each AI's roster settings resolve against (app/engine/roster_settings.h).
    RosterContext roster_ctx;
    roster_ctx.login_home = login_home;
    roster_ctx.host_name = local_host_name();
    roster_ctx.machine = server_machine(machine_name, roster_ctx.host_name);
    // An AI whose ais.json names no memory has the one an import brought, when one did (imported_memory.h). It is not
    // moved into a home another AI works in too: each AI's memory is kept out of every other's wall.
    std::vector<RosterAiSettings> settings = roster.settings;
    std::vector<std::string> homes;
    for (std::size_t i = 0; i < settings.size() && i < roster.ais.size(); ++i) {
        homes.push_back(ready_home(settings[i], roster.ais[i], roster_ctx));
    }
    for (std::size_t i = 0; i < homes.size(); ++i) {
        if (!settings[i].memory_on || !settings[i].memory_dir.empty()) continue;
        std::string home = homes[i];
        std::vector<std::string> others;  // by their real paths, as this AI's places are recorded
        for (std::size_t j = 0; j < homes.size(); ++j) {
            std::error_code ec;
            if (j != i && !homes[j].empty()) others.push_back(std::filesystem::weakly_canonical(homes[j], ec).string());
            // Its last name as written: that AI may have a link there, which makes nothing of ours its own.
            const std::filesystem::path named(settings[j].memory_dir);
            if (j != i && !named.empty()) {
                others.push_back((std::filesystem::weakly_canonical(named.parent_path(), ec) / named.filename()).string());
            }
            if (j != i && !homes[i].empty() && !homes[j].empty() &&
                (PlatformWallEnforcer::directory_holds(homes[i], homes[j]) ||
                 PlatformWallEnforcer::directory_holds(homes[j], homes[i]))) {
                home.clear();
            }
            // Nor where ais.json names another AI's.
            if (j != i && !home.empty() && !settings[j].memory_dir.empty() &&
                PlatformWallEnforcer::directory_holds(home + "/working-memory", settings[j].memory_dir)) {
                home.clear();
            }
        }
        std::vector<std::string> notes;
        settings[i].memory_dir = imported_memory_dir(root.string(), roster.ais[i], home, cold_start, &notes,
                                                     ImportedMemoryStop::None, others);
        // The admin has no wall, and so no start refused for a memory that cannot be found: none, for as long as that is so.
        if (std::filesystem::path(settings[i].memory_dir).filename() == kImportedMemoryMark) {
            settings[i].memory_on = i >= roster.is_admin.size() || !roster.is_admin[i];
        }
        for (const std::string& line : notes) std::fprintf(stderr, "%s\n", line.c_str());
    }
    // An AI whose home holds another's memory is refused by its wall at every start (that memory is kept out of it), and
    // the refusal names no remedy. The admin has no wall.
    for (std::size_t i = 0; i < homes.size(); ++i) {
        const std::string memory = roster_memory_dir(settings[i], roster.ais[i], login_home);
        for (std::size_t j = 0; j < homes.size(); ++j) {
            const bool admin = j < roster.is_admin.size() && roster.is_admin[j];
            if (j == i || admin || memory.empty() || homes[j].empty() ||
                !PlatformWallEnforcer::directory_holds(homes[j], memory)) {
                continue;
            }
            std::fprintf(stderr,
                         "nexus-server: %s cannot start: its home %s holds %s's memory %s. Give %s a \"memory\" outside "
                         "that home in ais.json, with what is in it now moved there\n",
                         roster.ais[j].c_str(), homes[j].c_str(), roster.ais[i].c_str(), memory.c_str(),
                         roster.ais[i].c_str());
        }
    }
    // Every place an AI writes (v1 drivers.cpp:866-870, 900-916): each AI's home and memory directory, every stored
    // session's directory, the wall's shared tmp, the login's temp.
    for (std::size_t i = 0; i < roster.ais.size(); ++i) {
        const std::string here = i < settings.size() ? roster_home(settings[i], roster_ctx) : "";
        roster_ctx.writers.push_back(here.empty() ? (root / "work" / roster.ais[i]).string() : here);
        if (i < settings.size()) {
            const std::string memory = roster_memory_dir(settings[i], roster.ais[i], login_home);
            if (!memory.empty()) roster_ctx.writers.push_back(memory);
            for (const auto& in : roster.settings[i].instances) {
                if (same_machine(in.machine, roster_ctx.machine, roster_ctx.host_name)) roster_ctx.writers.push_back(in.dir);
            }
        }
    }
    for (const std::string& id : manager.session_ids()) {
        const auto* stored = manager.session(id);
        if (stored != nullptr && !stored->config.project_dir.empty()) {
            roster_ctx.writers.push_back(stored->config.project_dir);
        }
    }
    roster_ctx.writers.push_back((root / "tmp").string());
    for (std::string& t : login_temp_dirs(std::getenv("TMPDIR"))) roster_ctx.writers.push_back(std::move(t));
    const auto kept = std::make_shared<const LaunchSettings>(LaunchSettings{roster, settings, binaries, root, roster_ctx});
    // A session loaded or made while the server runs takes them too, its account settled by whoever asks: it works from its
    // first turn on where it will after the next open.
    later = [kept, &launch](drivers::SessionConfig& config) {
        const auto& ais = kept->roster.ais;
        const auto at = std::find(ais.begin(), ais.end(), config.ai_name);
        if (at == ais.end() || config.harness == drivers::Harness::Mock) return;
        const auto i = static_cast<std::size_t>(at - ais.begin());
        if (!keeps_its_settings(kept->roster, i, config)) take_launch_settings(*kept, launch, i, false, config, nullptr);
    };
    std::map<std::string, std::uint64_t> primary;
    std::map<std::string, std::vector<std::string>> open_sessions;  // by AI: its stored sessions that are not archived
    for (const auto& endpoint : bus_state.sessions) {
        if (endpoint.archived || endpoint.instance != "local") continue;
        const auto continuing = bus_state.continuing_sessions.find(endpoint.ai_uid);
        if (continuing != bus_state.continuing_sessions.end() && continuing->second == endpoint.id)
            primary.emplace(endpoint.ai_name, endpoint.id);
        const auto* stored = manager.session(std::to_string(endpoint.id));
        if (stored == nullptr) continue;
        if (stored->config.ai_name != endpoint.ai_name) {
            std::fprintf(stderr, "nexus-server: session %llu is %s's on the bus and %s's in the driver's record; it is left as it is\n",
                         static_cast<unsigned long long>(endpoint.id), endpoint.ai_name.c_str(),
                         stored->config.ai_name.c_str());
            continue;
        }
        open_sessions[endpoint.ai_name].push_back(std::to_string(endpoint.id));
    }
    for (std::size_t i = 0; i < roster.ais.size(); ++i) {
        const std::string& ai = roster.ais[i];
        std::vector<drivers::SessionConfig> configs;
        for (const std::string& id : open_sessions[ai]) configs.push_back(manager.session(id)->config);
        if (const auto session = primary.find(ai);
            session != primary.end() && manager.session(std::to_string(session->second)) == nullptr) {
            const auto harness = drivers::parse_harness(roster.account_providers[i]);
            if (harness && binaries.count(roster.account_providers[i]) != 0) {
                drivers::SessionConfig made;
                made.session_id = std::to_string(session->second);
                made.ai_name = ai;
                made.harness = *harness;
                made.account = roster.accounts[i];
                configs.push_back(std::move(made));
            }
        }
        std::set<std::string> seeded;  // the accounts whose login of v1's was looked for
        std::set<std::string> said;  // one line for the AI, not one for each of its tabs
        for (drivers::SessionConfig& config : configs) {
            if (config.harness == drivers::Harness::Mock) continue;
            if (keeps_its_settings(roster, i, config)) continue;
            std::vector<std::string> notes;
            take_launch_settings(*kept, launch, i, true, config, &notes);
            for (const std::string& line : notes) {
                if (said.insert(line).second) std::fprintf(stderr, "%s\n", line.c_str());
            }
            if (!import_held && !roster.incomplete && !config.account.empty() && seeded.insert(config.account).second &&
                migration::designated_login_seed_recipient(config.account, roster.ais, roster.accounts, roster.account_lists) == ai) {
                PlatformWallEnforcer::seed_harness_login_once(state_dir, login_home, config.harness, config.account, ai,
                                                              config.account_home, roster.ais);
            }
            const auto* existing = manager.session(config.session_id);
            if (existing != nullptr && same_launch_settings(existing->config, config)) continue;
            const auto updated = manager.create_or_update_session(config);
            if (updated.is_ok()) continue;
            if (updated.code() == drivers::Status::Code::Conflict) {
                std::fprintf(stderr, "nexus-server: session %s of %s keeps its old settings: its driver has a turn open. "
                                     "They apply when the server next starts.\n",
                             config.session_id.c_str(), ai.c_str());
            } else {
                std::fprintf(stderr, "nexus-server: session %s of %s: its settings were not taken, or its driver did not "
                                     "start again on them and is down: %s\n",
                             config.session_id.c_str(), ai.c_str(), updated.message().c_str());
            }
        }
    }
    // v1 Hub::useAccounts (hub.cpp:3775-3778): an account accounts.json no longer names keeps no usage.
    if (roster.files_present && !roster.incomplete) {
        std::map<std::string, std::string> known;
        for (std::size_t i = 0; i < roster.registry_accounts.size(); ++i) {
            known[roster.registry_accounts[i]] = i < roster.registry_logins.size() ? roster.registry_logins[i] : "";
        }
        (void)manager.set_known_accounts(known);
    }
    return Status{};
}

bool roster_name_unsafe(const std::string& name) {
    return name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
           name.find("..") != std::string::npos;
}

std::string last_roster_path(const std::string& state_dir) { return state_dir + "/nexus-config/roster.last"; }

// The files are taken into use: a later mistake in them goes back to these, never to older ones.
void keep_last_roster(const std::string& state_dir, const ConfiguredRoster& roster) {
    if (roster.texts.accounts.empty() || roster.texts.ais.empty()) return;
    const std::string path = last_roster_path(state_dir);
    const std::string text = encode_last_roster(roster.texts);
    bool there = false;
    std::string was;
    if (read_roster_file(path, there, was).ok() && there && was == text) return;
    const Status kept = core::platform::durable_replace(path, text.data(), text.size());    // the old one stays until this is whole
    if (kept.ok()) return;
    // A full disk, say. The old one is still worth going back to, unless it would give back what these files take away.
    bool gives_back = false;
    if (const auto old = there ? decode_last_roster(was) : std::nullopt) {
        const OpenRosterDecision before = decide_open_roster(old->accounts, old->ais, roster.owner);
        for (const auto& ai : before.registry.ais) {
            const auto now = std::find_if(roster.registry.ais.begin(), roster.registry.ais.end(),
                                          [&](const auto& other) { return other.name == ai.name; });
            gives_back = gives_back || now == roster.registry.ais.end() || (ai.admin && !now->admin) || (!ai.limit && now->limit) ||
                         std::any_of(ai.accounts.begin(), ai.accounts.end(), [&](const std::string& account) {
                             return std::find(now->accounts.begin(), now->accounts.end(), account) == now->accounts.end();
                         });
        }
    }
    std::error_code ec;
    if (gives_back) std::filesystem::remove(path, ec);
    std::fprintf(stderr, "nexus-server: %s was not written, so a mistake in ais.json goes back to %s: %s\n", path.c_str(),
                 there && !gives_back ? "the files before these" : "no earlier ones", kept.what.c_str());
}

Status fill_roster_from_config(const std::string& state_dir, ConfiguredRoster& out) {
    out = ConfiguredRoster{};
    bool accounts_present = false;
    bool ais_present = false;
    std::string accounts_text;
    std::string ais_text;
    const std::string accounts_path = state_dir + "/nexus-config/accounts.json";
    const std::string ais_path = state_dir + "/nexus-config/ais.json";
    // A link in its place, or a file that cannot be read, is a mistake as any other: it reads as an empty one.
    if (Status rs = read_roster_file(accounts_path, accounts_present, accounts_text); !rs.ok()) {
        std::fprintf(stderr, "nexus-server: %s\n", rs.what.c_str());
        accounts_present = true;
        accounts_text.clear();
    }
    if (Status rs = read_roster_file(ais_path, ais_present, ais_text); !rs.ok()) {
        std::fprintf(stderr, "nexus-server: %s\n", rs.what.c_str());
        ais_present = true;
        ais_text.clear();
    }
    std::optional<RosterTexts> last;
    {
        bool there = false;
        std::string text;
        if (read_roster_file(last_roster_path(state_dir), there, text).ok() && there) last = decode_last_roster(text);
    }
    if (!accounts_present && !ais_present && !last) return Status{};

    OpenRosterDecision decision = choose_open_roster(accounts_text, ais_text, last, directory_owner_name(state_dir));
    for (const std::string& line : decision.notices) std::fprintf(stderr, "%s\n", line.c_str());
    if (decision.owner.empty()) {
        return Status{Code::invalid, 0,
                      "roster: owner is not in config and the state directory has no OS owner"};
    }
    out.fell_back = decision.fell_back;
    if (!decision.fell_back && decision.accounts_object && decision.ais_object) out.texts = {accounts_text, ais_text};

    out.files_present = true;
    out.owner = std::move(decision.owner);
    if (decision.workspace_org_found && !decision.workspace_org.empty()) {
        out.workspace_org = std::move(decision.workspace_org);
    }
    if (decision.mas_owner_found) out.mas_owner = std::move(decision.mas_owner);

    const migration::V1Registry& reg = decision.registry;
    out.ais.reserve(reg.ais.size());
    out.is_admin.reserve(reg.ais.size());
    out.accounts.reserve(reg.ais.size());
    out.account_providers.reserve(reg.ais.size());
    out.account_api_billed.reserve(reg.ais.size());
    for (const auto& account : reg.accounts) {
        out.registry_accounts.push_back(account.name);
        out.registry_logins.push_back(drivers::UsageBook::login_key(account.provider, account.email));
    }
    for (std::size_t i = 0; i < reg.ais.size(); ++i) {
        const bool admin = reg.ais[i].admin;
        out.ais.push_back(reg.ais[i].name);
        out.is_admin.push_back(admin);
        std::string acc = reg.ais[i].preferred;
        if (acc.empty() && !reg.ais[i].accounts.empty()) acc = reg.ais[i].accounts.front();
        const auto account = std::find_if(reg.accounts.begin(), reg.accounts.end(),
                                          [&](const auto& entry) { return entry.name == acc; });
        out.account_providers.push_back(account == reg.accounts.end() ? "" : account->provider);
        out.settings.push_back(roster_ai_settings(reg, i, acc));
        out.account_api_billed.push_back(account != reg.accounts.end() &&
                                         account->billing == migration::V1Billing::Api);
        out.accounts.push_back(std::move(acc));
        out.account_lists.push_back(reg.ais[i].accounts);
        if (admin && out.admin_name.empty()) out.admin_name = reg.ais[i].name;
    }
    for (const auto& entry : reg.accounts) {
        out.account_names.push_back(entry.name);
        if (!entry.email.empty()) out.account_emails[entry.name] = entry.email;
        out.provider_of[entry.name] = entry.provider;
        if (entry.billing != migration::V1Billing::Api) out.subscriptions.push_back(entry.name);
    }
    for (const auto& account : decision.registry.accounts) out.account_texts[account.name] = {account.email, account.label};
    out.account_records = decision.registry.accounts;
    out.registry = std::move(decision.registry);
    out.notices = std::move(decision.notices);
    out.incomplete = decision.incomplete;
    return Status{};
}

// Every program and directory there: what a test's mock process host stands for.
class EverythingThere final : public AiFileLook {
public:
    int listable(const std::string&) override { return 0; }
    int executable(const std::string&) override { return 0; }
    AiPlace place(const std::string&) override { return AiPlace::Ordinary; }
    AiGrant privacy(const std::string&, AiPlace) override { return AiGrant::Granted; }
    bool mac() const override { return false; }
};

}  // namespace

// ---------------------------------------------------------------------------
// A2StoreBusBackend

core::platform::Status load_configured_roster(const std::string& state_dir, ConfiguredRoster& out) {
    const Status loaded = fill_roster_from_config(state_dir, out);
#if defined(__linux__)
    if (loaded.ok()) {
        const auto& roots = wall::linux_system_roots();
        const auto warn = [&](const std::string& ai, const char* field, const std::string& directory) {
            const std::filesystem::path path(directory);
            if (!path.is_absolute()) return;
            const std::string clean = path.lexically_normal().generic_string();
            const auto root = std::find_if(roots.begin(), roots.end(), [&](const std::string& candidate) {
                return clean.compare(0, candidate.size(), candidate) == 0 &&
                       (clean.size() == candidate.size() || clean[candidate.size()] == '/');
            });
            if (root == roots.end()) return;
            std::fprintf(stderr, "nexus-server: roster: %s's %s directory %s is inside Linux system root %s and is "
                                 "already readable through the system wall grant.\n",
                         ai.c_str(), field, clean.c_str(), root->c_str());
        };
        for (std::size_t i = 0; i < out.settings.size(); ++i) {
            const auto& settings = out.settings[i];
            for (const auto& instance : settings.instances) warn(out.ais[i], "project", instance.dir);
            if (settings.memory_on) warn(out.ais[i], "memory", settings.memory_dir);
        }
    }
#endif
    return loaded;
}

// ---------------------------------------------------------------------------

A2StoreBusBackend::A2StoreBusBackend(store::Store& store)
    : store_(store), outside_writes_(std::make_shared<std::atomic<std::uint64_t>>(0)) {
    // Every bus commit writes bus.meta, so its version moves; a batch that writes another bus record without it
    // is not the bus's own, and the bus's kept state may no longer be the store's.
    watch_id_ = store_.watch(store::WatchFilter{}, [count = outside_writes_](const store::WatchBatch& batch) {
        bool bus_record = false;
        bool meta = false;
        for (const auto& e : batch.events) {
            if (e.kind == "bus.meta") {
                meta = true;
            } else if (e.kind.rfind("bus.", 0) == 0 || e.kind == "bus_state") {
                bus_record = true;
            }
        }
        if (bus_record && !meta) count->fetch_add(1, std::memory_order_acq_rel);
    });
}

A2StoreBusBackend::~A2StoreBusBackend() {
    store_.unwatch(watch_id_);
}

bus::Status A2StoreBusBackend::load(bus::StoredState& out) {
    store::Record rec;
    if (!store_.get_into("bus_state", "primary", rec)) {
        out.version = 0;
        out.encoded_bytes.clear();
        return bus::Status::Ok();
    }
    out.version = rec.version;
    out.encoded_bytes.assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
    return bus::Status::Ok();
}

bus::Status A2StoreBusBackend::commit(std::uint64_t expected_version, const bus::StoredState& next) {
    const store::Status st = store_.transact([&](store::Transaction& tx) {
        return tx.put_if_version(
            "bus_state",
            "primary",
            str_to_bytes(next.encoded_bytes),
            expected_version);
    });
    return bus_status_from_store(st);
}

bus::Status A2OutsideBridgeStore::load(bus::StoredState& out) {
    store::Record rec;
    if (!store_.get_into("outside_bridge", "primary", rec)) {
        out.version = 0;
        out.encoded_bytes.clear();
        return bus::Status::Ok();
    }
    out.version = rec.version;
    out.encoded_bytes.assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
    return bus::Status::Ok();
}

bus::Status A2OutsideBridgeStore::commit(std::uint64_t expected_version, const bus::StoredState& next) {
    const store::Status st = store_.transact([&](store::Transaction& tx) {
        return tx.put_if_version("outside_bridge", "primary", str_to_bytes(next.encoded_bytes), expected_version);
    });
    return bus_status_from_store(st);
}

bus::Status A2StoreBusBackend::load_keyed(bus::KeyedSnapshot& out) {
    out = bus::KeyedSnapshot{};
    store::Record meta;
    if (store_.get_into("bus.meta", "state", meta)) {
        out.has_meta = true;
        out.meta_version = meta.version;
        out.meta_bytes.assign(reinterpret_cast<const char*>(meta.value.data()), meta.value.size());
        for (const auto& rec : store_.list("bus.msg")) {
            out.messages[rec.key].assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
        }
        for (const auto& rec : store_.list("bus.wake")) {
            out.wakes[rec.key].assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
        }
        for (const auto& rec : store_.list("bus.board")) {
            out.board[rec.key].assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
        }
    }
    if (!out.has_meta) {
        store::Record legacy;
        if (store_.get_into("bus_state", "primary", legacy)) {
            out.has_legacy = true;
            out.legacy_bytes.assign(reinterpret_cast<const char*>(legacy.value.data()), legacy.value.size());
        }
    }
    for (const auto& rec : store_.list("bus.quarantine")) {
        out.quarantine[rec.key].assign(reinterpret_cast<const char*>(rec.value.data()),
                                       rec.value.size());
    }
    for (const auto& rec : store_.list("bus.aside_owed")) {
        out.aside_owed[rec.key].assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
    }
    return bus::Status::Ok();
}

// One message by its id: the meta record and that one bus.msg record, no other (swap row 3.1).
bus::Status A2StoreBusBackend::load_keyed_message(const std::string& message_id, bus::KeyedSnapshot& out) {
    out = bus::KeyedSnapshot{};
    store::Record rec;
    if (store_.get_into("bus.meta", "state", rec)) {
        out.has_meta = true;
        out.meta_version = rec.version;
        out.meta_bytes.assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
        if (store_.get_into("bus.msg", message_id, rec)) {
            out.messages[message_id].assign(reinterpret_cast<const char*>(rec.value.data()), rec.value.size());
        }
        return bus::Status::Ok();
    }
    out.has_legacy = store_.get_into("bus_state", "primary", rec);
    return bus::Status::Ok();
}

bus::Status A2StoreBusBackend::commit_keyed(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta) {
    return commit_keyed(expected_meta_version, delta, {});
}

bool A2StoreBusBackend::peek_keyed_version(std::uint64_t& out_version) const {
    store::Record meta;
    if (!store_.get_into("bus.meta", "state", meta)) return false;
    out_version = meta.version;
    return true;
}

std::uint64_t A2StoreBusBackend::outside_generation() const {
    return outside_writes_->load(std::memory_order_acquire);
}

// A record's version is the sequence of the batch that wrote it (store.cpp apply_batch_bytes), so the batch's
// committed sequence is the meta record's new version.
bus::Status A2StoreBusBackend::commit_keyed_versioned(std::uint64_t expected_meta_version,
                                                      const bus::KeyedDelta& delta, std::uint64_t& new_meta_version) {
    new_meta_version = 0;
    return commit_keyed_staged(expected_meta_version, delta, {}, &new_meta_version);
}

bus::Status A2StoreBusBackend::commit_keyed(std::uint64_t expected_meta_version, const bus::KeyedDelta& delta,
                                            const std::function<store::Status(store::Transaction&)>& stage) {
    return commit_keyed_staged(expected_meta_version, delta, stage, nullptr);
}

bus::Status A2StoreBusBackend::commit_keyed_staged(
    std::uint64_t expected_meta_version, const bus::KeyedDelta& delta,
    const std::function<store::Status(store::Transaction&)>& stage, std::uint64_t* committed_version) {
    std::uint64_t committed_seq = 0;
    const store::Status st = store_.transact([&](store::Transaction& tx) {
        if (const auto s = tx.put_if_version(
                "bus.meta", "state", str_to_bytes(delta.meta_bytes), expected_meta_version);
            !s.is_ok()) {
            return s;
        }
        for (const auto& kv : delta.msg_puts) {
            if (const auto s = tx.put("bus.msg", kv.first, str_to_bytes(kv.second)); !s.is_ok()) return s;
        }
        for (const auto& id : delta.msg_dels) {
            if (const auto s = tx.erase("bus.msg", id); !s.is_ok()) return s;
        }
        for (const auto& kv : delta.wake_puts) {
            if (const auto s = tx.put("bus.wake", kv.first, str_to_bytes(kv.second)); !s.is_ok()) return s;
        }
        for (const auto& id : delta.wake_dels) {
            if (const auto s = tx.erase("bus.wake", id); !s.is_ok()) return s;
        }
        for (const auto& kv : delta.board_puts) {
            if (const auto s = tx.put("bus.board", kv.first, str_to_bytes(kv.second)); !s.is_ok()) return s;
        }
        for (const auto& id : delta.board_dels) {
            if (const auto s = tx.erase("bus.board", id); !s.is_ok()) return s;
        }
        for (const auto& kv : delta.quarantine_puts) {
            if (const auto s = tx.put("bus.quarantine", kv.first, str_to_bytes(kv.second)); !s.is_ok()) return s;
        }
        for (const auto& id : delta.quarantine_dels) {
            if (const auto s = tx.erase("bus.quarantine", id); !s.is_ok()) return s;
        }
        for (const auto& kv : delta.aside_owed_puts) {
            if (const auto s = tx.put("bus.aside_owed", kv.first, str_to_bytes(kv.second)); !s.is_ok()) return s;
        }
        for (const auto& id : delta.aside_owed_dels) {
            if (const auto s = tx.erase("bus.aside_owed", id); !s.is_ok()) return s;
        }
        if (delta.delete_legacy) {
            if (const auto s = tx.erase("bus_state", "primary"); !s.is_ok()) return s;
        }
        return stage ? stage(tx) : store::Status::ok();
    }, &committed_seq);
    if (st.is_ok() && committed_version != nullptr) *committed_version = committed_seq;
    return bus_status_from_store(st);
}

// ---------------------------------------------------------------------------
// Arena -> WidgetTree & RGBA Rasterizer
// ---------------------------------------------------------------------------

window::WidgetTree arena_to_widget_tree(
    const ui_kit::UiNodeArena& arena,
    const ui_kit::UiReconciler& reconciler) {
    window::WidgetTree tree;
    if (!arena.valid() || arena.nodes().empty()) return tree;
    std::map<std::uint32_t, const ui_kit::ReconciledNode*> rec_by_idx;
    for (const auto& rn : reconciler.nodes()) {
        rec_by_idx[rn.node_idx] = &rn;
    }
    build_tree_recursive(arena, rec_by_idx, arena.root_idx(), window::kInvalidNode, tree);
    return tree;
}

void rasterize_rendered_frame(
    const window::RenderedFrame& frame,
    std::uint32_t width_px,
    std::uint32_t height_px,
    std::vector<std::uint8_t>& out_rgba,
    float scale,
    std::uint32_t canvas_rgba) {
    const std::size_t total = static_cast<std::size_t>(width_px) * height_px * 4u;
    out_rgba.assign(total, 0);
    if (total != 0) {
        blend_pixel(out_rgba.data(), canvas_rgba);
        for (std::size_t i = 4; i < total; i += 4u) {
            std::copy_n(out_rgba.data(), 4, out_rgba.data() + i);
        }
    }

    const auto point = [scale](float coordinate) {
        return scale == 1.0f ? std::round(coordinate) : coordinate;
    };
    const auto text_top_offset = [scale](float height) {
        const float offset = std::max(0.0f, (height - 16.0f) / 2.0f);
        return scale == 1.0f ? std::trunc(offset) : offset;
    };
    struct Clip { float right; float top; float bottom; };
    const Clip full{width_px / scale, 0.0f, height_px / scale};
    std::vector<Clip> clips;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const window::DrawCmd& cmd = frame.cmds[i];
        const float rx = point(cmd.rect.x);
        const float ry = point(cmd.rect.y);
        const float rw = point(cmd.rect.w);
        const float rh = point(cmd.rect.h);
        switch (cmd.kind) {
            case window::DrawCmdKind::FillRect:
            case window::DrawCmdKind::CursorCell:
            case window::DrawCmdKind::MeterFill:
            case window::DrawCmdKind::PromptCaret:
            case window::DrawCmdKind::PromptSelection:
            case window::DrawCmdKind::DiagnosticOverlay:
            case window::DrawCmdKind::LockScreenOverlay:
                fill_rect_in_points(out_rgba, width_px, height_px, rx, ry, rw, rh, cmd.rgba, scale);
                break;
            case window::DrawCmdKind::RoundedRect: {
                const auto left = static_cast<int>(std::lround(rx * scale));
                const auto top = static_cast<int>(std::lround(ry * scale));
                const auto width = static_cast<int>(std::lround((rx + rw) * scale)) - left;
                const auto height = static_cast<int>(std::lround((ry + rh) * scale)) - top;
                const int radius = std::min(std::max(0, static_cast<int>(std::lround(cmd.radius * scale))),
                                            std::max(0, std::min(width, height) / 2));
                fill_rect_clamped(out_rgba, width_px, height_px, left, top + radius,
                                  width, height - 2 * radius, cmd.rgba);
                for (int y = 0; y < radius; ++y) {
                    const float dy = static_cast<float>(radius - y) - 0.5f;
                    const float rr = static_cast<float>(radius);
                    const int inset = static_cast<int>(std::lround(rr - std::sqrt(rr * rr - dy * dy)));
                    const int span = width - 2 * inset;
                    fill_rect_clamped(out_rgba, width_px, height_px, left + inset, top + y, span, 1, cmd.rgba);
                    fill_rect_clamped(out_rgba, width_px, height_px, left + inset, top + height - y - 1,
                                      span, 1, cmd.rgba);
                }
                break;
            }
            case window::DrawCmdKind::KnightRiderLamp: {
                std::uint32_t rgba = cmd.rgba;
                if (cmd.secondary_rgba == static_cast<std::uint32_t>(sync::CursorLook::Pulse)) {
                    const auto alpha = static_cast<std::uint32_t>(
                        std::lround(static_cast<float>(rgba & 0xFFu) * cmd.aux_f32));
                    rgba = (rgba & 0xFFFFFF00u) | alpha;
                }
                fill_rect_in_points(out_rgba, width_px, height_px, rx, ry, rw, rh, rgba, scale);
                break;
            }
            case window::DrawCmdKind::StrokeRect:
                fill_rect_in_points(out_rgba, width_px, height_px, rx, ry, rw, 1, cmd.rgba, scale);
                fill_rect_in_points(out_rgba, width_px, height_px, rx, ry + std::max(0.0f, rh - 1.0f), rw, 1, cmd.rgba, scale);
                fill_rect_in_points(out_rgba, width_px, height_px, rx, ry, 1, rh, cmd.rgba, scale);
                fill_rect_in_points(out_rgba, width_px, height_px, rx + std::max(0.0f, rw - 1.0f), ry, 1, rh, cmd.rgba, scale);
                break;
            case window::DrawCmdKind::BadgePill:
                fill_rect_in_points(out_rgba, width_px, height_px, rx, ry, rw, rh, cmd.rgba, scale);
                if (!cmd.text.empty()) {
                    draw_text_8x16(
                        out_rgba, width_px, height_px,
                        rx + 6, ry + text_top_offset(rh), rx + rw,
                        cmd.text, cmd.secondary_rgba != 0 ? cmd.secondary_rgba : 0xFFFFFFFFu, scale);
                }
                break;
            case window::DrawCmdKind::PromptText:
                draw_text_8x16(out_rgba, width_px, height_px, rx, ry + text_top_offset(rh), rx + rw,
                               cmd.text, cmd.rgba, scale, cmd.aux_f32, rh, true);
                break;
            case window::DrawCmdKind::TextRun:
                if (!cmd.text.empty()) {
                    draw_text_8x16(
                        out_rgba, width_px, height_px,
                        rx, ry + text_top_offset(rh), rx + (cmd.clip_text_to_rect ? rw : std::max(rw, 512.0f)),
                        cmd.text, cmd.rgba != 0 ? cmd.rgba : 0xF3F3F3FFu, scale);
                }
                break;
            case window::DrawCmdKind::SparklineSegment: {
                const float dx = point(cmd.x2) - rx;
                const float dy = point(cmd.y2) - ry;
                const int steps = std::max(1, static_cast<int>(std::ceil(std::max(std::abs(dx), std::abs(dy)))));
                for (int step = 0; step <= steps; ++step) {
                    const float dx_step = dx * step / steps;
                    const float dy_step = dy * step / steps;
                    const float px = rx + (scale == 1.0f ? std::trunc(dx_step) : dx_step);
                    const float py = ry + (scale == 1.0f ? std::trunc(dy_step) : dy_step);
                    fill_rect_in_points(out_rgba, width_px, height_px, px, py, 2, 2, cmd.rgba, scale);
                }
                break;
            }
            case window::DrawCmdKind::ClipPush: {
                const auto clip = clips.empty() ? full : clips.back();
                clips.push_back({std::min(clip.right, rx + rw), std::max(clip.top, ry),
                                 std::min(clip.bottom, ry + rh)});
                break;
            }
            case window::DrawCmdKind::ClipPop:
                if (!clips.empty()) clips.pop_back();
                break;
            case window::DrawCmdKind::TranscriptLine: {
                const auto clip = clips.empty() ? full : clips.back();
                const float advance = cmd.aux_f32 > 0.0f ? cmd.aux_f32 : NEXUS_RESCUE_FONT_WIDTH;
                draw_text_8x16(out_rgba, width_px, height_px, rx, ry + text_top_offset(rh),
                               std::min(clip.right, rx + rw), cmd.text, cmd.rgba, scale, advance,
                               NEXUS_RESCUE_FONT_HEIGHT, false, clip.top, clip.bottom, true);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// UnifiedServerEngine
// ---------------------------------------------------------------------------


class VaultTurnStreamRedactor final : public drivers::TurnStreamRedactor {
public:
    explicit VaultTurnStreamRedactor(const vault::Redactor& redactor) : stream_(redactor) {}
    std::string feed(std::string_view chunk) override { return stream_.feed(chunk); }
    std::string finish() override { return stream_.finish(); }
    bool mark_cut() override { return stream_.mark_cut(); }
    std::vector<std::size_t> take_cuts() override { return stream_.take_cuts(); }
    bool holds_input() const override { return stream_.holds_input(); }

private:
    vault::StreamRedactor stream_;
};

class VaultBrokerRedactorAdapter final : public broker::SecretRedactor {
public:
    explicit VaultBrokerRedactorAdapter(vault::Redactor& redactor) : redactor_(redactor) {}

    void register_secret(std::string value) override {
        if (value.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            redactor_.add_secret_view("broker", value);
        }
        vault::wipe_memory(value.data(), value.size());
    }

    std::string redact(std::string_view input) const override {
        std::string out;
        {
            std::lock_guard<std::mutex> lock(mu_);
            out = redactor_.scrub(input);
        }
        broker::strip_control_and_bidi(out);
        return out;
    }
    std::string redact_known(std::string_view input) const override {
        std::string out;
        {
            std::lock_guard<std::mutex> lock(mu_);
            out = redactor_.scrub_known(input);
        }
        broker::strip_control_and_bidi(out);
        return out;
    }

private:
    mutable std::mutex mu_;
    vault::Redactor& redactor_;
};

namespace {

std::string scan_global_id(const store::Bytes& raw) {
    // Session records are JSON objects whose keys dump in sorted order, so the id is
    // read with the same parser the driver manager uses, never by text position.
    // A record that does not parse is skipped: the driver manager quarantines it as
    // corrupt whatever id it carried.
    drivers::JsonValue doc;
    const std::string text(raw.begin(), raw.end());
    if (!drivers::parse_json(text, doc).is_ok() || !doc.is_object()) return {};
    const auto gid = doc.get_str("global_id");
    return gid ? *gid : std::string{};
}

// Resolves the effective server id for this open, before anything stamps records with it,
// and persists it before the driver manager can stamp anything with it. Rules, in order:
// - A bus record that is present and non-empty but does not decode is refused: minting a
//   fresh id over it would make the driver manager quarantine every existing session.
// - A stored id wins and is read back; the built-in default, in any case, is refused.
// - With no stored id, driver sessions already stamped with an id are refused too: a new
//   id would quarantine them all the same way.
// - Otherwise an explicit non-default config id (lower-cased, as init_home stores it) or a
//   fresh random id is written into the bus meta record here, keeping every other field.
// A non-empty legacy id is kept verbatim; replacing it belongs to the migration that
// carries the predecessor id.
Status resolve_server_guid(store::Store& store, const EngineConfig& cfg, std::string& out) {
    store::Record meta_rec, legacy_rec;
    const bool has_meta = store.get_into("bus.meta", "state", meta_rec);
    const bool has_legacy = !has_meta && store.get_into("bus_state", "primary", legacy_rec);
    bus::BusState existing;
    bool decoded = false;
    if (has_meta) {
        decoded = meta_rec.value.empty() ||
                  bus::decode_meta(std::string(meta_rec.value.begin(), meta_rec.value.end()),
                                   existing)
                      .ok;
        if (!decoded) {
            return Status{Code::invalid, 0,
                          "server guid: the bus store record is present but unreadable; refusing "
                          "to open rather than mint a new server id over it: repair or restore "
                          "the bus store (bus.meta) first"};
        }
    } else if (has_legacy) {
        decoded = legacy_rec.value.empty() ||
                  bus::decode_state(std::string(legacy_rec.value.begin(), legacy_rec.value.end()),
                                     existing)
                      .ok;
        if (!decoded) {
            return Status{Code::invalid, 0,
                          "server guid: the legacy bus store record is present but unreadable; "
                          "refusing to open rather than mint a new server id over it: repair or "
                          "restore the bus store first"};
        }
    }
    if (!existing.server_guid.empty()) {
        if (bus::ascii_lower(existing.server_guid) == kBuiltinDefaultServerGuid) {
            return Status{Code::invalid, 0,
                          "state store holds the built-in default server GUID " +
                              std::string(kBuiltinDefaultServerGuid) +
                              "; every install that never replaced it shares this id, so the "
                              "engine refuses to open: delete the store directory " +
                              cfg.state_dir +
                              "/store to mint a fresh server id (the vault and roster in the "
                              "state directory are not touched), or migrate the store to a real "
                              "GUID first"};
        }
        if (!cfg.server_guid.empty() &&
            bus::ascii_lower(cfg.server_guid) != bus::ascii_lower(existing.server_guid) &&
            bus::ascii_lower(cfg.server_guid) != kBuiltinDefaultServerGuid) {
            std::fprintf(stderr, "nexus engine: stored server id %s wins over configured %s\n",
                         existing.server_guid.c_str(), cfg.server_guid.c_str());
        }
        out = existing.server_guid;
        return Status{};
    }
    // No stored id was read. Driver sessions stamped under an earlier id must not be
    // quarantined by a fresh mint, so their presence refuses the open instead.
    for (const auto& rec : store.list("driver_session")) {
        const std::string gid = scan_global_id(rec.value);
        if (gid.empty()) continue;
        if (gid.rfind(std::string(kBuiltinDefaultServerGuid) + ".", 0) == 0) {
            return Status{Code::invalid, 0,
                          "state store has driver sessions stamped with the built-in default "
                          "server GUID " +
                              std::string(kBuiltinDefaultServerGuid) +
                              " but no stored server id; refusing to open and mint a new one "
                              "over them: restore the bus store's server id first"};
        }
        const auto dot = gid.find('.');
        return Status{Code::invalid, 0,
                      "state store has driver sessions stamped with server id " +
                          gid.substr(0, dot) +
                          " but no stored server id; refusing to open and mint a new one over "
                          "them: restore the bus store's server id first"};
    }
    if (!cfg.server_guid.empty()) {
        const std::string lower = bus::ascii_lower(cfg.server_guid);
        if (lower != kBuiltinDefaultServerGuid) {
            if (!bus::is_guid_shape(lower)) {
                return Status{Code::invalid, 0,
                              "configured server id \"" + cfg.server_guid +
                                  "\" is not a GUID (8-4-4-4-12 hex)"};
            }
            out = lower;
        }
    }
    if (out.empty()) {
        if (const auto gs = generate_server_guid(out); !gs.ok()) return gs;
    }
    // Persist before returning: the driver manager stamps sessions with this id, and a
    // failure or kill after that must not leave the next start to mint a different one.
    bus::BusState to_write = existing;
    to_write.server_guid = out;
    // A legacy-only home keeps its single-record format (messages and all) until the
    // bus's own migration converts it; writing a bus.meta record here would hide them.
    const store::Status st =
        has_legacy && !has_meta
            ? store.transact([&](store::Transaction& tx) {
                  return tx.put_if_version("bus_state", "primary",
                                           str_to_bytes(bus::encode_state(to_write)),
                                           legacy_rec.version);
              })
            : store.transact([&](store::Transaction& tx) {
                  if (has_meta) return tx.put_if_version("bus.meta", "state",
                                                         str_to_bytes(bus::encode_meta(to_write)),
                                                         meta_rec.version);
                  return tx.put("bus.meta", "state", str_to_bytes(bus::encode_meta(to_write)));
              });
    if (!st.is_ok()) {
        return Status{Code::os, 0, "server guid: could not persist the resolved server id: " + st.message()};
    }
    return Status{};
}

}  // namespace

UnifiedServerEngine::UnifiedServerEngine(EngineConfig cfg)
    : cfg_(std::move(cfg)),
      async_jobs_(std::make_shared<AsyncJobCoordinator>(cfg_.async_jobs_manual_executor)),
      async_mcp_planner_(cfg_.async_mcp_planner) {
    if (cfg_.local_roster_window) {
        cfg_.allow_window_prompt = [this, extra = std::move(cfg_.allow_window_prompt)](
                                       const std::string& sid, const std::string& ai) {
            return std::find(roster_ais_.begin(), roster_ais_.end(), ai) != roster_ais_.end() &&
                   (!extra || extra(sid, ai));
        };
    }
}

UnifiedServerEngine::~UnifiedServerEngine() { close(); }

drivers::DriverSessionManager::ReplaysOpeningGive opening_replay_probe(store::Store& records, bus::Clock& clock) {
    // Replay replaces the recovery prompt only if it will restore the whole opening batch.
    struct OpeningReplay {
        bool complete = true;
        bool needs_unwritten = false;
    };
    using Index = std::map<std::uint64_t, OpeningReplay>;
    return [&records, &clock, opening_replays = std::optional<Index>{}](std::uint64_t attempt, bool unwritten) mutable {
        if (!opening_replays) {
            opening_replays.emplace();
            A2StoreBusBackend backend(records);
            bus::BuiltinSecretScanner scanner;
            bus::NullWakeSink sink;
            bus::BusOptions opts;
            opts.strict_quarantine = false;
            bus::BusEngine reader(backend, clock, scanner, sink, opts);
            bus::BusState state;
            if (reader.snapshot_checked(state).ok) {
                for (const auto& message : state.messages) {
                    if (message.attempt == 0) continue;
                    auto& replay = (*opening_replays)[message.attempt];
                    const auto* origin = bus::find_session(state, message.origin_session);
                    const auto* recipient = bus::find_ai(state, message.to_ai);
                    const bool recoverable = message.stage == bus::MessageStage::Delivered ||
                                             message.stage == bus::MessageStage::TakenPending;
                    const bool self_wake = message.from_timer &&
                                           bus::ascii_lower(message.from_ai) == bus::ascii_lower(message.to_ai);
                    replay.complete = replay.complete && recoverable && origin && !origin->archived &&
                                      recipient && !recipient->removed && !self_wake;
                    replay.needs_unwritten = replay.needs_unwritten || message.from_timer;
                }
            }
        }
        const auto replay = opening_replays->find(attempt);
        return replay != opening_replays->end() && replay->second.complete &&
               (!replay->second.needs_unwritten || unwritten);
    };
}

Status UnifiedServerEngine::open(
    bool is_restart_recovery, const std::map<std::string, drivers::HandoverProcessState>* live_drivers) {
    if (open_) return Status{};
    // Drop the closed manager before replacing anything it references.
    server_guid_.clear();
    drivers_.reset();
    owned_driver_proc_host_.reset();
    store_.reset();
    fs_.reset();
    open_refused_ = false;
    store_log_damage_notice_.clear();
    store_log_damage_told_ = false;
    const Status status = open_components(is_restart_recovery, live_drivers);
    if (!status.ok()) close();
    return status;
}

static std::uint64_t numeric_session_id(std::string_view sid);

Status UnifiedServerEngine::open_components(
    bool is_restart_recovery, const std::map<std::string, drivers::HandoverProcessState>* live_drivers) {
#if !defined(_WIN32)
    // nexus-engine installs SIG_IGN in main() before any threads start. A library embedder that calls
    // UnifiedServerEngine::open() after threads already exist has a race window until this runs and must
    // install SIG_IGN for SIGPIPE before spawning threads.
    {
        struct sigaction sa{};
        sa.sa_handler = SIG_IGN;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        if (::sigaction(SIGPIPE, &sa, nullptr) != 0) {
            return Status{Code::os, errno, "UnifiedServerEngine: sigaction(SIGPIPE, SIG_IGN) failed"};
        }
    }
#endif
    if (cfg_.state_dir.empty()) {
        return Status{Code::invalid, 0, "UnifiedServerEngine: empty state_dir"};
    }
    // Refused by what a person mends, or by who holds a lock: no other build would open it either (open_refused).
    const auto refuse = [this](Status why) {
        open_refused_ = true;
        return why;
    };
    // An import that did not finish (app/migration/importer.h) is never opened: it is not a whole state directory.
    if (const migration::Status gate = migration::check_state_dir_openable(cfg_.state_dir); !gate.ok()) {
        return refuse(Status{Code::invalid, 0, gate.message + (gate.fix.empty() ? "" : "; " + gate.fix)});
    }
    // Row 1.16, as v1's serverMachine (src/server/server.cpp:746-748): the config's machine, else the host name up to its
    // first dot (server_machine, in provision_primary_drivers), so an instance on "studio" runs on the host "studio.local".
    if (cfg_.machine_name.empty()) {
        if (const std::string machine = configured_machine(cfg_.state_dir); is_machine_name(machine)) cfg_.machine_name = machine;
    }
    roster_files_present_ = false;
    roster_incomplete_ = false;
    roster_aside_pending_.clear();
    roster_aside_shown_.clear();
    ConfiguredRoster loaded;
    if (Status rs = load_configured_roster(cfg_.state_dir, loaded); !rs.ok()) return refuse(rs);
    DriverBinaries binaries;
    if (Status parsed = load_driver_binaries(cfg_.state_dir, binaries); !parsed.ok()) {
        // With no program named here every session keeps the one it has.
        binaries.clear();
        loaded.notices.push_back("nexus-server: " + parsed.what + ": the file is not used, and every session keeps the program it "
                                 "has. Mend it and restart nexus.");
        std::fprintf(stderr, "%s\n", loaded.notices.back().c_str());
    }
    roster_owner_ = std::move(loaded.owner);
    roster_org_ = std::move(loaded.workspace_org);
    roster_mas_owner_ = std::move(loaded.mas_owner);
    roster_admin_ = std::move(loaded.admin_name);
    roster_ais_ = loaded.ais;
    roster_is_admin_ = std::move(loaded.is_admin);
    roster_accounts_ = loaded.accounts;
    roster_account_lists_ = loaded.account_lists;
    roster_account_names_ = loaded.account_names;  // provision_primary_drivers reads it below, as the three above it
    roster_account_records_ = loaded.account_records;
    driver_binaries_ = binaries;
    account_texts_ = std::move(loaded.account_texts);
    set_roster_cairns(loaded);
    roster_files_present_ = loaded.files_present;
    roster_incomplete_ = loaded.incomplete;
    roster_account_emails_ = std::move(loaded.account_emails);
    std::error_code ec;
    const bool new_state = !std::filesystem::exists(cfg_.state_dir + "/store", ec);
    std::filesystem::create_directories(cfg_.state_dir + "/store", ec);
    std::filesystem::create_directories(cfg_.state_dir + "/vault", ec);
    if (new_state) {
        // The state directory's own name, for the store in it (Store::open syncs the state directory itself).
        const auto parent = std::filesystem::path(cfg_.state_dir).parent_path();
        if (!parent.empty()) (void)store::make_os_fs()->sync_dir(parent.string());
    }
    std::filesystem::create_directories(cfg_.state_dir + "/work", ec);
    std::filesystem::create_directories(cfg_.state_dir + "/tmp", ec);
    std::filesystem::create_directories(helper_run_dir(), ec);
    for (const std::string& ai_name : roster_ais_) {
        std::filesystem::create_directories(cfg_.state_dir + "/work/" + ai_name, ec);
    }

    // A2: Durable Transactional Store
    store::Fs* store_fs = cfg_.store_fs_override;
    if (store_fs == nullptr) {
        fs_ = store::make_os_fs();
        store_fs = fs_.get();
    }
    store::OpenOptions store_opts;
    store_opts.create_if_missing = true;
    store::RecoveryReport report;
    const store::Status st_open =
        store::Store::open(*store_fs, cfg_.state_dir + "/store", store_opts, store_, &report);
    if (!st_open.is_ok()) {
        // The data, the disk or a lock, which no other build opens either; or what this build cannot read, which one may.
        const Status why{Code::os, 0, "A2 Store::open failed: " + st_open.message()};
        return report.build_cannot_read ? why : refuse(why);
    }
    keep_last_roster(cfg_.state_dir, loaded);   // under the store's lock: a server that is refused it changes nothing
    // Store::open already wrote this sentence to stderr when it is set. Do not print it again.
    store_log_damage_notice_ = std::move(report.notice);
    if (const auto gs = resolve_server_guid(*store_, cfg_, server_guid_); !gs.ok()) return refuse(gs);
    if (const auto held = store_->get(kWindowNameKeyKind, "key"); held && held->value.size() == 32) {
        window_name_key_ = bytes_to_str(held->value);
    } else {
        std::uint8_t bits[32];
        if (Status rs = core::platform::random_bytes(bits, sizeof bits); !rs.ok()) return refuse(rs);
        window_name_key_.assign(reinterpret_cast<const char*>(bits), sizeof bits);
        const store::Status kept = store_->transact(
            [&](store::Transaction& tx) { return tx.put(kWindowNameKeyKind, "key", str_to_bytes(window_name_key_)); });
        if (!kept.is_ok()) return refuse(Status{Code::os, 0, "window name key: " + kept.message()});
    }
    if (const auto held = store_->get(kServerIdentityKind, kServerIdentityKey);
        !held || bytes_to_str(held->value) != server_guid_) {
        const store::Status told = store_->transact([&](store::Transaction& tx) {
            return tx.put(kServerIdentityKind, kServerIdentityKey, str_to_bytes(server_guid_));
        });
        if (!told.is_ok()) return refuse(Status{Code::os, 0, "server identity record: " + told.message()});
    }
    for (const auto& [actor, grant] : cfg_.initial_grants) {
        if (Status gs = seed_initial_grant(actor, grant); !gs.ok()) return gs;
    }
    if (loaded.files_present) {
        const store::Status roster_put = store_->transact([&](store::Transaction& tx) -> store::Status {
            if (auto ps = tx.put("roster", "owner", str_to_bytes(roster_owner_)); !ps.is_ok()) return ps;
            if (auto ps = tx.put("roster", "workspace_org", str_to_bytes(roster_org_)); !ps.is_ok()) return ps;
            if (!loaded.incomplete) {
                for (const auto& existing : tx.list("roster", "ai:")) {
                    if (existing.key.rfind("ai:", 0) != 0) continue;
                    const std::string name = existing.key.substr(3);
                    if (std::find(roster_ais_.begin(), roster_ais_.end(), name) == roster_ais_.end()) {
                        if (auto es = tx.erase("roster", existing.key); !es.is_ok()) return es;
                    }
                }
            }
            for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
                const std::string flag = (i < roster_is_admin_.size() && roster_is_admin_[i]) ? "admin" : "member";
                if (auto ps = tx.put("roster", "ai:" + roster_ais_[i], str_to_bytes(flag)); !ps.is_ok()) return ps;
            }
            return store::Status::ok();
        });
        if (!roster_put.is_ok()) {
            return Status{Code::os, 0, "roster store record was not written: " + roster_put.message()};
        }
    }
    if (const auto dashboards = publish_server_dashboards(*store_, cfg_.state_dir); !dashboards.is_ok()) {
        return Status{Code::os, 0, "dashboards store record was not written: " + dashboards.message()};
    }

    // A3: Post-Quantum Vault
    vault_ = std::make_unique<vault::VaultStore>(cfg_.state_dir + "/vault", cfg_.vault_wrap_store, roster_mas_owner_);
    if (const auto vs = vault_->load(); !vs.ok()) {
        // Its key's store is locked, say, or its files do not read: the vault is the installation's, not the build's.
        return refuse(Status{Code::os, 0, "A3 VaultStore::load failed: " + vs.message});
    }
    if (vault_->find_seat("server") == nullptr) {
        if (const auto cs = vault_->create_seat_identity(
                "server", "server", vault::parse_owner(roster_owner_), server_pq_id_, false, true);
            !cs.ok()) {
            return refuse(Status{Code::os, 0, "A3 create_seat_identity failed: " + cs.message});
        }
    } else {
        if (const auto ls = vault_->load_local_identity("server", server_pq_id_); !ls.ok()) {
            return refuse(Status{Code::os, 0, "A3 load_local_identity failed: " + ls.message});
        }
    }
    for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
        const std::string& ai_name = roster_ais_[i];
        const bool is_admin = i < roster_is_admin_.size() && roster_is_admin_[i];
        if (const auto* existing = vault_->find_seat(ai_name); existing != nullptr) {
            if (existing->is_admin != is_admin) {
                if (const auto sa = vault_->set_seat_admin(ai_name, is_admin); !sa.ok()) {
                    return refuse(Status{Code::os, 0, "A3 set_seat_admin failed: " + sa.message});
                }
            }
            continue;
        }
        vault::PqIdentity ai_id;
        if (const auto cs = vault_->create_seat_identity(
                ai_name, ai_name, vault::parse_owner(roster_owner_), ai_id, is_admin, false);
            !cs.ok()) {
            return refuse(Status{Code::os, 0, "A3 create_seat_identity failed: " + cs.message});
        }
    }
    // Only a complete roster confirms that an absent seat was removed.
    if (roster_files_present_ && !loaded.incomplete) {
        // Demote any non-server vault seat removed from the roster so it can never remain unwalled.
        for (const auto& seat_rec : vault_->list_seats()) {
            if (seat_rec.is_server || !seat_rec.is_admin) continue;
            const bool in_roster = std::find(roster_ais_.begin(), roster_ais_.end(), seat_rec.seat) != roster_ais_.end();
            if (!in_roster) {
                if (const auto sa = vault_->set_seat_admin(seat_rec.seat, false); !sa.ok()) {
                    return refuse(Status{Code::os, 0, "A3 demote removed seat failed: " + sa.message});
                }
            }
        }
    }

    // Shared exit-redactor fed live from A3 VaultStore (never logs secret values; zeroed on close).
    shared_redactor_ = std::make_unique<vault::Redactor>();
    auto feed_redactor = [this](std::string_view seat, std::string_view sname, const vault::SecretBytes& sval) {
        if (!shared_redactor_ || sval.empty()) return;
        if (sval.size() < 6) {
            shared_redactor_->add_secret(sname, sval, seat);     // scrubs nothing; what it replaced is replaced
            std::fprintf(stderr,
                         "nexus: redactor: secret '%.*s' is shorter than 6 bytes and cannot be redacted\n",
                         static_cast<int>(sname.size()), sname.data());
            return;
        }
        shared_redactor_->add_secret(sname, sval, seat);
    };
    vault_->set_secret_observer(feed_redactor);
    std::vector<std::pair<std::string, std::string>> bad_seat_reasons;
    for (const auto& seat_rec : vault_->list_seats()) {
        vault::PqIdentity seat_id;
        if (const auto ls = vault_->load_local_identity(seat_rec.seat, seat_id); !ls.ok()) {
            vault_->mark_seat_unusable(seat_rec.seat, "load_local_identity failed: " + ls.message);
            bad_seat_reasons.emplace_back(seat_rec.seat, "load_local_identity failed: " + ls.message);
            std::fprintf(stderr, "nexus: redactor: seat '%s' marked unusable (load_local_identity failed: %s)\n",
                         seat_rec.seat.c_str(), ls.message.c_str());
            continue;
        }
        feed_redactor(seat_rec.seat, seat_rec.seat + ":seed", seat_id.seed);
        feed_redactor(seat_rec.seat, seat_rec.seat + ":x25519_sk", seat_id.x25519_sk);
        feed_redactor(seat_rec.seat, seat_rec.seat + ":mlkem_dk", seat_id.mlkem_dk);
        vault::VaultPayload payload;
        if (const auto ps = vault_->load_seat_payload({}, seat_rec.seat, seat_id, payload, true); !ps.ok()) {
            vault_->mark_seat_unusable(seat_rec.seat, "load_seat_payload failed: " + ps.message);
            bad_seat_reasons.emplace_back(seat_rec.seat, "load_seat_payload failed: " + ps.message);
            std::fprintf(stderr, "nexus: redactor: seat '%s' marked unusable (load_seat_payload failed: %s)\n",
                         seat_rec.seat.c_str(), ps.message.c_str());
            continue;
        }
        for (const auto& kv : payload.secrets) feed_redactor(seat_rec.seat, kv.first, kv.second);
        for (const auto& kv : payload.key_seeds) feed_redactor(seat_rec.seat, kv.first, kv.second);
    }

    // A4 + A5: Sandbox Wall Plan (macOS Seatbelt SBPL / Linux Landlock + seccomp)
    const wall::HostCapabilities host_caps = wall::probe_host_wall();
    wall::WallPolicySpec wall_spec;
    wall_spec.role = wall::SeatRole::ai;
    std::string wall_ai = roster_admin_;
    if (wall_ai.empty() && !roster_ais_.empty()) wall_ai = roster_ais_.front();
    wall_spec.seat_name = wall_ai;
    wall_spec.login_home = cfg_.state_dir;
    wall_spec.ai_home = wall_ai.empty() ? (cfg_.state_dir + "/tmp") : (cfg_.state_dir + "/work/" + wall_ai);
    wall_spec.tmp_dir = cfg_.state_dir + "/tmp";
    wall_spec.cwd = wall_spec.ai_home;
    wall_spec.preflight_command = false;
    wall_spec.argv = {"/bin/echo", "wall-ready"};
    wall_plan_ = wall::build_plan(wall_spec, host_caps);

    // L5 + A6 + A12: Held Processes, Jobs, Owned Ledger, Git & Plays Edges
    // Note: held_mgr_->open() currently starts with an empty held table (live cross-restart adoption
    // waits on core/held table persistence); on full restart, adopt_swap() terminates any surviving
    // orphan child PIDs, marks them lost without auto-restarting, and queues ended-work notices.
    held_mgr_ = std::make_unique<core::held::Manager>();
    if (Status hs = held_mgr_->open(); !hs.ok()) {
        for (const auto& bad : bad_seat_reasons) {
            std::fprintf(stderr, "nexus: audit(unflushed): seat '%s' unusable: %s\n",
                         bad.first.c_str(), bad.second.c_str());
        }
        return hs;
    }
    core::held::Epoch held_ep = 0;
    if (Status bs = held_mgr_->begin_app(held_ep); !bs.ok()) return bs;
    jobs_clock_ = std::make_unique<EngineJobsClock>();
    jobs_audit_sink_ = std::make_unique<jobs::FileAuditSink>(cfg_.state_dir + "/jobs_audit.tsv");
    jobs_audit_ = std::make_unique<jobs::AuditLog>(*jobs_clock_, jobs_audit_sink_.get());
    jobs_audit_->set_scrubber([r = shared_redactor_.get()](std::string_view sv) { return r->scrub(sv); });
    for (const auto& bad : bad_seat_reasons) {
        (void)jobs_audit_->record(jobs::AuditKind::capability_refused, bad.first,
                                  "vault.seat.unusable", "refused", bad.second);
    }
    jobs_ended_store_ = std::make_unique<A2EndedWorkStore>(*store_);
    jobs_record_store_ = std::make_unique<A2JobStore>(*store_);
    jobs_timer_store_ = std::make_unique<A2TimerStore>(*store_);
    jobs_owned_store_ = std::make_unique<A2OwnedStore>(*store_);
    jobs_reserve_store_ = std::make_unique<A2ReserveStore>(*store_);
    ended_work_ = std::make_unique<jobs::EndedWorkTracker>(*jobs_clock_, *jobs_audit_, jobs_ended_store_.get());
    if (Status es = ended_work_->load(); !es.ok()) return es;
    auto platform_wall = std::make_unique<PlatformWallEnforcer>(cfg_.state_dir, cfg_.wall_exec_bin);
    if (cfg_.vault_wrap_store) platform_wall->add_vault_wrap_dir(cfg_.vault_wrap_store->directory());
    PlatformWallEnforcer* platform_wall_ptr = platform_wall.get();
    wall_enforcer_ = std::move(platform_wall);
    // Jobs run on the production wall unless a test supplies its own (cfg_.jobs_wall). Note: jobs.network cannot
    // be granted on the shipped engine yet (cfg_.jobs_caps defaults to nullptr), so allow_network=true fails closed
    // by default until a production capability policy is wired.
    jobs::WallEnforcer* job_wall = cfg_.jobs_wall != nullptr ? cfg_.jobs_wall : wall_enforcer_.get();
    job_mgr_ = std::make_unique<jobs::JobManager>(
        *held_mgr_, *jobs_clock_, *jobs_audit_, jobs_record_store_.get(), cfg_.jobs_caps, job_wall,
        ended_work_.get(), shared_redactor_.get());
    if (Status js = job_mgr_->adopt_swap(); !js.ok()) return js;
    timer_wheel_ = std::make_unique<jobs::TimerWheel>(*jobs_clock_, *jobs_audit_, jobs_timer_store_.get());
    if (Status ts = timer_wheel_->load(); !ts.ok()) return ts;
    owned_ledger_ = std::make_unique<jobs::OwnedLedger>(*jobs_clock_, *jobs_audit_, jobs_owned_store_.get());
    if (Status os = owned_ledger_->load(); !os.ok()) return os;
    stored_owned_work_ = std::make_unique<StoredOwnedWork>(
        *owned_ledger_, *jobs_clock_, [this](const std::string& ai) { return bus_ && bus_->stopped(bus::ascii_lower(ai)); });
    reserve_pool_ = std::make_unique<jobs::ReservePool>(*jobs_clock_, *jobs_audit_, jobs_reserve_store_.get());
    if (Status rs = reserve_pool_->load(); !rs.ok()) return rs;
    edges_redactor_ = std::make_unique<edges::Redactor>();
    edges_redactor_->set_scrubber([r = shared_redactor_.get()](std::string_view sv) { return r->scrub(sv); });
    edges::GitPolicy git_pol;
    git_engine_ = std::make_unique<edges::GitEngine>(*job_mgr_, *jobs_clock_, *jobs_audit_, git_pol, edges_redactor_.get());
    edges::PlaysConfig plays_cfg;
    plays_runner_ = std::make_unique<edges::PlaysRunner>(*job_mgr_, *git_engine_, *jobs_clock_, *jobs_audit_, plays_cfg,
                                                         nullptr, edges_redactor_.get());
    (void)plays_runner_->load();

    if (cfg_.clock_override != nullptr) {
        owned_clock_.reset();
        bus_clock_ = cfg_.clock_override;
    } else {
        owned_clock_ = std::make_unique<bus::SystemClock>();
        bus_clock_ = owned_clock_.get();
    }

    // A8: Native Drivers Session Manager (persisted in A2 Store)
    if (cfg_.driver_process_host_override != nullptr) {
        owned_driver_proc_host_.reset();
        driver_proc_host_ = cfg_.driver_process_host_override;
    } else {
        owned_driver_proc_host_ = drivers::make_os_process_host();
        driver_proc_host_ = owned_driver_proc_host_.get();
    }
    // Adoption and new launches require both the effective roster and the durable vault seat.
    // An incomplete roster preserves an omitted seat's vault record without giving its drivers admin authority.
    const auto admin_authority = [this](const std::string& ai_name) {
        if (ai_name == "server" || !seat_is_admin(ai_name)) return false;
        const vault::SeatRecord* rec = vault_->find_seat(ai_name);
        return rec != nullptr && rec->ai_name == ai_name && rec->is_admin;
    };
    // Row 1.16: the drivers' server home is the person's login home (v1's HOME: where each AI's memory lives and
    // what a memory directory is checked against, memory.ts memoryDirRefusal); the state directory when none is known.
    const std::string driver_home = cfg_.login_home.empty() ? cfg_.state_dir : cfg_.login_home;
    // The admin AI's shell guards (admin_guard_jobs.h, swap row t-sp-admin-guards): each hook call the admin's
    // Claude asks is judged off the loop; its words and its answer are made back on it.
    const drivers::GuardJudge guard_judge = make_admin_guard_judge(server_admin_guard_env(
        cfg_.state_dir, [this]() { return shared_async_jobs(); },
        [this]() { return bus_clock_ ? bus_clock_->now_ms() : 0ULL; },
        [this](const std::string& fn, const std::string& args) -> std::optional<std::string> {
            if (!starlark_) return std::nullopt;
            const auto res = starlark_->call(kAdminGuardWordsModule, fn, args);
            if (!res.ok) return std::nullopt;
            return res.result_json;
        },
        [this](const drivers::GuardCall& c, const std::optional<std::string>& deny) {
            if (drivers_) (void)drivers_->answer_hook_call(c.session_id, c.launch, c.call.request_id, deny);
        }));
    const auto replays_opening_give = opening_replay_probe(*store_, *bus_clock_);
    const auto drv_st = live_drivers != nullptr
        ? drivers::DriverSessionManager::open_for_swap(
            *store_, *driver_proc_host_, server_guid_, driver_home,
            *live_drivers, drivers_, {}, bus_clock_->now_ms(), admin_authority, guard_judge, replays_opening_give)
        : drivers::DriverSessionManager::open(
            *store_, *driver_proc_host_, server_guid_, driver_home, drivers_, {}, bus_clock_->now_ms(), replays_opening_give);
    if (!drv_st.is_ok()) {
        return Status{Code::os, 0, "A8 DriverSessionManager::open failed: " + drv_st.message()};
    }
    if (live_drivers == nullptr) {
        drivers_->set_admin_authority(admin_authority);
        drivers_->set_guard_judge(guard_judge);
    }
    {
        std::set<std::string> live_seats = drivers_->seats_with_live_processes();
        for (const auto& jrec : job_mgr_->list()) {
            if (jrec.state == jobs::JobState::running || jrec.state == jobs::JobState::starting) {
                if (!jrec.wall.profile_id.empty()) live_seats.insert(jrec.wall.profile_id);
                if (!jrec.principal.empty()) live_seats.insert(jrec.principal);
            }
        }
        platform_wall_ptr->schedule_tmp_cleanup(live_seats);
    }
    platform_wall_ptr->set_written_dirs_provider([this](std::string_view seat_name) {
        return drivers_ ? drivers_->written_dirs(seat_name) : std::vector<std::string>{};
    });
    const bool synthetic_seat_endpoints =
        (cfg_.driver_process_host_override != nullptr) && !cfg_.seat_endpoints_live_transport;
    seat_endpoints_ = std::make_unique<SeatEndpointManager>(
        *this, cfg_.state_dir, platform_wall_ptr, synthetic_seat_endpoints, cfg_.seat_endpoints_synthetic_dial_fd);
    platform_wall_ptr->set_sibling_homes_provider(
        [this](std::string_view seat_name) -> std::vector<std::string> {
            std::vector<std::string> out;
            if (seat_name.empty()) return out;
            std::set<std::string> other_seats;
            for (const std::string& ai : roster_ais_) {
                if (!ai.empty() && ai != seat_name && ai != "server") other_seats.insert(ai);
            }
            if (vault_) {
                for (const auto& srec : vault_->list_seats()) {
                    if (!srec.seat.empty() && srec.seat != seat_name && srec.seat != "server") {
                        other_seats.insert(srec.seat);
                    }
                    if (!srec.ai_name.empty() && srec.ai_name != seat_name && srec.ai_name != "server") {
                        other_seats.insert(srec.ai_name);
                    }
                }
            }
            const std::filesystem::path sroot(cfg_.state_dir);
            auto push_if_abs = [&](const std::string& p) {
                if (!p.empty() && p[0] == '/' && p != "/") out.push_back(p);
            };
            if (!cfg_.state_dir.empty()) {
                for (const std::string& other : other_seats) {
                    if (roster_name_unsafe(other)) continue;
                    push_if_abs((sroot / "work" / other).string());
                    push_if_abs((sroot / "tmp" / other).string());
                    push_if_abs((sroot / "ais" / other).string());
                    push_if_abs((sroot / "server" / "ais" / other).string());
                    for (const char* drv : {"claude", "codex", "antigravity", "grok", "muse"}) {
                        push_if_abs((sroot / "harness" / drv / other).string());
                        push_if_abs((sroot / "server" / "harness" / drv / other).string());
                        // One by one: beside them lie the sign-ins to them, which are nobody's (login_home.h beside).
                        const auto its = launch_roster_.ais.find(other);
                        if (its == launch_roster_.ais.end()) continue;
                        for (const std::string& account : its->second.accounts) {
                            if (!roster_name_unsafe(account)) push_if_abs((sroot / "harness-accounts" / drv / other / account).string());
                        }
                    }
                }
            }
            if (drivers_) {
                std::vector<std::string> own;
                std::vector<std::string> own_work;
                for (const std::string& sid : drivers_->session_ids()) {
                    const auto* snap = drivers_->session(sid);
                    if (snap == nullptr || snap->config.ai_name != seat_name) continue;
                    for (const std::string& d :
                         {snap->config.project_dir, snap->config.memory_dir, snap->config.account_home}) {
                        if (!d.empty()) own.push_back(d);
                    }
                    if (!snap->config.project_dir.empty()) own_work.push_back(snap->config.project_dir);
                }
                for (const std::string& sid : drivers_->session_ids()) {
                    const auto* snap = drivers_->session(sid);
                    if (snap == nullptr || snap->config.ai_name.empty() || snap->config.ai_name == seat_name) {
                        continue;
                    }
                    // Another AI's work directory that is this seat's work directory too, or holds it, is where the
                    // person's config put them (two AIs on one project): this seat keeps its own there, as in v1. The
                    // admin, unwalled, may work above anything of this seat's. The walled seat whose directory holds
                    // another's is the one refused.
                    const std::string& theirs = snap->config.project_dir;
                    const auto& mine = seat_is_admin(snap->config.ai_name) ? own : own_work;
                    const bool holds_own = std::any_of(mine.begin(), mine.end(), [&theirs](const std::string& d) {
                        return PlatformWallEnforcer::directory_holds(theirs, d);
                    });
                    if (!holds_own) push_if_abs(theirs);
                    push_if_abs(snap->config.memory_dir);
                    push_if_abs(snap->config.account_home);
                }
            }
            return out;
        });
    platform_wall_ptr->set_login_seed_policy(
        [this](std::string_view acct, std::string_view ai_name, std::vector<std::string>& out_all_ais) -> bool {
            out_all_ais = roster_ais_;
            if (import_held_) return false;  // no login is copied, or used, before the person's word (import_hold.h)
            if (roster_incomplete_ || acct.empty() || ai_name.empty()) return false;
            const std::string winner =
                migration::designated_login_seed_recipient(acct, roster_ais_, roster_accounts_, roster_account_lists_);
            return !winner.empty() && winner == ai_name;
        });
    platform_wall_ptr->set_on_login_seed_failed([this]() {
        pending_failed_login_seeds_ = true;
        seed_notice_tried_with_.reset();
    });
    drivers_->set_wall_env_wrapper(
        [platform_wall_ptr](const drivers::SessionConfig& scfg, const drivers::HarnessLaunchOptions& lopts,
                            std::vector<std::string>& argv, std::vector<int>& preserve_fds,
                            std::map<std::string, std::string>& env) {
            return platform_wall_ptr->wrap_driver(scfg, lopts, argv, preserve_fds, &env);
        });
    // Claude's sign-in on a descriptor, from the vault (claude_token.h), and its renewal. The manager's shutdown clears
    // both before close drops the vault.
    open_claude_renewals();
    open_login_reach();
    drivers_->set_start_refused_words([this](const std::string& reason) -> std::string {
        if (!starlark_) return {};
        const auto words = starlark_->call("scripts/views/driver_notices.star", "prompt_kept_notice",
                                           "[" + starlark::detail::json_escape(reason) + "]");
        starlark::detail::JsonValue value;
        std::string why;
        if (!words.ok || !starlark::detail::parse_json(words.result_json, value, why)) return {};
        const auto* text = value.as_string();
        return text ? *text : std::string{};
    });
    drivers_->set_seat_mcp_provider({
        [se = seat_endpoints_.get()](const drivers::SessionConfig& scfg, bool admin, bool is_child,
                                     drivers::DriverSessionManager::SeatMcpBinding& out) {
            return se->acquire(scfg, admin, is_child, out);
        },
        [se = seat_endpoints_.get()](const std::string& sid, bool is_child) {
            se->release(sid, is_child);
        }});
    // What a harness that asks before a tool call may be allowed: the tools its own endpoint serves, by the same list.
    drivers_->set_served_tools([this](const drivers::SessionConfig& scfg) -> std::set<std::string> {
        if (!broker_) return {};
        broker::CallerContext caller;
        caller.ai_name = scfg.ai_name;
        caller.session_id = scfg.session_id;
        caller.is_admin = seat_is_admin(scfg.ai_name);
        return broker_->served_names(caller);
    });
    drivers_->set_engine_env(
        [env = engine_env_for_drivers(cfg_.driver_env_override)](std::string_view name) -> std::optional<std::string> {
            const auto it = env.find(std::string(name));
            if (it == env.end()) return std::nullopt;
            return it->second;
        },
        walled_driver_system_reach(), host_caps.darwin_opt_roots);
    drivers_->set_failure_words([this](const drivers::DriverSessionManager::FailureFacts& f) -> std::string {
        if (!starlark_) return {};
        namespace jl = starlark::detail;
        const auto words = starlark_->call("scripts/views/driver_messages.star", "failure_notice",
                                           "[{\"id\":" + jl::json_escape(f.id) + ",\"ai\":" + jl::json_escape(f.ai) +
                                               ",\"harness\":" + jl::json_escape(f.harness) + ",\"cause\":" +
                                               jl::json_escape(f.cause) + "}]");
        jl::JsonValue value;
        std::string why;
        if (!words.ok || !jl::parse_json(words.result_json, value, why) || !value.as_string()) {
            std::fprintf(stderr, "nexus engine: no words for a driver's failure (%s): %s\n", f.id.c_str(),
                         words.ok ? "not a text" : words.error.c_str());
            return {};
        }
        return *value.as_string();
    });
    drivers_->set_turn_redactor_factory(
        [r = shared_redactor_.get()]() -> std::unique_ptr<drivers::TurnStreamRedactor> {
            return std::make_unique<VaultTurnStreamRedactor>(*r);
        });
    if (!drivers_->corrupt_sessions().empty()) {
        auto scrub_str = [&](std::string_view sv) -> std::string {
            return shared_redactor_ ? shared_redactor_->scrub(sv) : std::string(sv);
        };
        for (const auto& bad : drivers_->corrupt_sessions()) {
            const std::string safe_key = scrub_str(bad.key);
            const std::string safe_err = scrub_str(bad.error);
            std::fprintf(stderr, "nexus engine: quarantined corrupt driver session '%s' (%s)\n",
                         safe_key.c_str(), safe_err.c_str());
            if (jobs_audit_) {
                (void)jobs_audit_->record(jobs::AuditKind::housekeep_step, "engine",
                                          "driver_session:" + safe_key, "quarantined", safe_err);
            }
        }
    }

    // A9: Durable Bus backed by A2 Store
    bus_backend_ = std::make_unique<A2StoreBusBackend>(*store_);
    bus_scanner_ = std::make_unique<bus::BuiltinSecretScanner>();
    bus_wake_sink_ = std::make_unique<EngineBusWakeSink>(*drivers_, *bus_clock_);
    bus::BusOptions bus_opts;
    bus_opts.auto_dispatch = true;
    // One damaged record must not stop nexus opening: it is set aside (and the person told), not refused.
    bus_opts.strict_quarantine = false;
    bus_ = std::make_unique<bus::BusEngine>(*bus_backend_, *bus_clock_, *bus_scanner_, *bus_wake_sink_, bus_opts);
    drivers_->set_limit_chooser(true);
    look_at_import_hold(true);
    drivers_->set_ai_stopped([this](const std::string& ai) { return bus_ && bus_->stopped(bus::ascii_lower(ai)); });
    drivers_->set_return_summary(
        [this](const std::string& sid) {
            const auto id = numeric_session_id(sid);
            return bus_ && id != 0 ? bus_->return_summary(id) : std::string();
        },
        [this](const std::string& sid, const std::string& given) {
            if (const auto id = numeric_session_id(sid); bus_ && id != 0) (void)bus_->return_summary_given(id, given);
        });
    drivers_->set_live_session([this](const std::string& sid) {
        if (!bus_) return true;
        if (sid.empty() || sid.front() == '0') return true;
        std::uint64_t id = 0;
        const char* end = sid.data() + sid.size();
        const auto parsed = std::from_chars(sid.data(), end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || id == 0) return true;
        const bus::BusState st = bus_->snapshot();
        for (const auto& se : st.sessions) {
            if (se.id == id) return !se.archived;
        }
        return true;
    });
    bus_->set_redactor([r = shared_redactor_.get()](std::string_view text) { return r->scrub(text); });
    {
        auto scrub_str = [&](std::string_view sv) -> std::string {
            return shared_redactor_ ? shared_redactor_->scrub(sv) : std::string(sv);
        };
        for (const auto& q : bus_->snapshot().quarantined) {
            const std::string safe_key = scrub_str(q.key);
            const std::string safe_err = scrub_str(q.error);
            std::fprintf(stderr, "nexus engine: set aside unreadable bus %s record '%s' (%s)\n",
                         q.kind.c_str(), safe_key.c_str(), safe_err.c_str());
            if (jobs_audit_) {
                (void)jobs_audit_->record(jobs::AuditKind::housekeep_step, "engine",
                                          "bus_quarantine:" + q.kind + "/" + safe_key, "set aside",
                                          safe_err);
            }
        }
    }
    // The commit that moves them: the person is told once Starlark is up (announce_bus_set_aside).
    if (const auto ss = bus_->settle_set_aside(); !ss.ok) {
        std::fprintf(stderr, "nexus engine: set-aside bus records not moved yet: %s\n", ss.message.c_str());
    }
    if (const auto ms = bus_->migrate_legacy(); !ms.ok) {
        return Status{Code::os, 0, "A9 BusEngine::migrate_legacy failed: " + ms.message};
    }
    bus::KeyedSnapshot existing_bus;
    (void)bus_backend_->load_keyed(existing_bus);
    // resolve_server_guid has already persisted the id, so a meta record always exists
    // by here and this fresh-home branch is unreachable; kept so a future resolver
    // change cannot leave a fresh home without a stored id.
    const bool had_bus = existing_bus.has_meta || existing_bus.has_legacy;
    if (!had_bus) {
        if (const auto bs = bus_->init_home(server_guid_); !bs.ok) {
            return Status{Code::os, 0, "A9 BusEngine::init_home failed: " + bs.message};
        }
    }
    // Driver recovery knows which attempts a cut turn held. Use that evidence before
    // a generic reconciliation can mark a pending delivery unknown. The driver and
    // bus session can differ, so finish every exact replay first.
    std::vector<std::string> cut_sessions;
    for (const auto& sid : drivers_->session_ids()) {
        const auto maybe_read = drivers_->cut_gives(sid);
        const auto unwritten = drivers_->unwritten_cut_gives(sid);
        if (maybe_read.empty() && unwritten.empty()) continue;
        if (const auto replayed = bus_->give_cut_turn_again(unwritten, maybe_read); !replayed.ok) {
            return Status{Code::os, 0, "A9 BusEngine::give_cut_turn_again failed: " + replayed.message};
        }
        cut_sessions.push_back(sid);
    }
    for (const auto& sid : cut_sessions) {
        // Settle unrelated pending attempts on a cold open, too. A live driver
        // adopted during a swap keeps its delivery state.
        const auto bus_sid = numeric_session_id(sid);
        const auto* session = drivers_->session(sid);
        if (bus_sid != 0 && session != nullptr && !session->driver_alive) {
            if (const auto settled = bus_->on_driver_exit(bus_sid); !settled.ok) {
                return Status{Code::os, 0, "A9 BusEngine::on_driver_exit failed: " + settled.message};
            }
        }
        // A refused driver write leaves the list owed. Repeating the committed
        // bus operation on the next open is safe.
        if (const auto acknowledged = drivers_->cut_gives_requeued(sid); !acknowledged.is_ok()) {
            return Status{Code::os, 0, "DriverSessionManager::cut_gives_requeued failed: " + acknowledged.message()};
        }
    }
    if (had_bus && is_restart_recovery) {
        if (const auto recovery = bus_->simulate_restart_recovery(); !recovery.ok) {
            return Status{Code::os, 0, "A9 BusEngine::simulate_restart_recovery failed: " + recovery.message};
        }
    }
    {
        const bus::BusState before_roster = bus_->snapshot();
        auto has_live = [&](const std::string& name) {
            for (const auto& session : before_roster.sessions) {
                if (!session.archived && session.ai_name == name) return true;
            }
            return false;
        };
        // An AI this home's bus does not know yet: its friends are told of it (v1 adds an AI to a running server).
        std::set<std::string> added;
        for (const std::string& ai_name : roster_ais_) {
            const bus::AiEndpoint* known = bus::find_ai(before_roster, ai_name);
            if (!before_roster.ais.empty() && (known == nullptr || known->removed)) added.insert(ai_name);
        }
        bus_->new_at_start(std::move(added));
        open_muted();
        for (const std::string& ai_name : roster_ais_) {
            { auto _s = bus_->add_ai(ai_name); (void)_s; }
            if (!has_live(ai_name)) {
                std::uint64_t sid = 0;
                { auto _s = bus_->open_session(ai_name, sid, "main", "local", true); (void)_s; }
            }
        }
    }
    // A stored AI whose name the AI name rule now refuses keeps its bus endpoint but loses the broker (add_ai and
    // valid_ai_token refuse it): say so, one line per AI, rather than fail quietly. The refusal itself stands.
    for (const std::string& line : bus::refused_stored_ai_names(bus_->snapshot())) {
        std::fprintf(stderr, "%s\n", line.c_str());
    }

    outside_bridge_backend_ = std::make_unique<A2OutsideBridgeStore>(*store_);
    outside_bridge_ = std::make_unique<bus::OutsideBridge>(
        *outside_bridge_backend_,
        [this](const bus::BridgeReceiveRequest& r) { return bus_->receive_bridge(r); },
        [this](const std::string& ai, const std::string& subj, const std::string& body) {
            return bus_->notice(ai, subj, body);
        });
    {
        const std::uint64_t bridge_now = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        (void)outside_bridge_->recover(bridge_now, bus::RecoverCause::Restart);
        (void)outside_bridge_->tell(bridge_now);
    }
    bus_->set_outside_relay_fn([this](const std::string& endpoint, const bus::SendRequest& req) {
        const std::uint64_t t = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        return outside_bridge_->enqueue(
            bus::OutboundMail{req.upstream_id, endpoint, req.from_ai, req.subject, req.body, req.reply_to}, t);
    });
    bus_->set_bridge_refusal_log_fn([](const bus::BridgeRefusalLog& entry) {
        std::fprintf(stderr, "nexus-server: message bus: refused inbound on %s (id %s, from %s, %s): %s\n",
                     entry.stream_name.c_str(), entry.upstream_id.c_str(), entry.sender_name.c_str(),
                     entry.code.c_str(), entry.reason.c_str());
    });

    // Row 1.16: an AI's definition is read at each start of its driver, never here (read_wanted_definitions). Said before the sessions take
    // their settings: a driver handed over by a swap may be started again there, and needs its definition too. With an
    // identities.json every AI needs one, as v1's launcher does; without, none is read.
    drivers_->set_definition_required([this](const std::string& ai) {
        if (cfg_.committed_definition_source) return cfg_.committed_definition_source(ai).has_value();
        std::error_code ec;
        const auto there = std::filesystem::symlink_status(identities_path(cfg_.state_dir), ec);
        return there.type() != std::filesystem::file_type::not_found;
    });
    if (loaded.files_present) {
        if (Status rs = fill_launch_roster(loaded, binaries, live_drivers == nullptr); !rs.ok()) return refuse(rs);
        drivers_->set_start_refusal([this](const drivers::SessionConfig& tab) { return tab_start_refusal(launch_roster_, tab); });
        Status provisioned;
        const auto stored = drivers_->in_one_commit([&] {
            settle_accounts();
            provisioned = provision_primary_drivers(loaded, binaries, cfg_.state_dir, cfg_.login_home, cfg_.machine_name,
                                                    bus_->snapshot(), launch_roster_,
                                                    live_drivers == nullptr && !import_held_ && !loaded.incomplete, import_held_, *drivers_, launch_settings_);
            return drivers::Status::ok();
        });
        if (!provisioned.ok()) return provisioned;
        if (!stored.is_ok()) {
            // One session's record that is refused keeps the server from nothing; a store that failed is the end of it.
            std::fprintf(stderr, "nexus-server: not every session's launch settings were stored: %s\n", stored.message().c_str());
            if (Status fs = fail_stop(); !fs.ok()) return fs;
        }
    }
    legacy_account_homes_left_ = !move_legacy_account_homes();

    // Deliver any pending ended-work notices (e.g., jobs marked lost during restart recovery)
    // to the submitting AI via BusEngine so no lost job goes unreported.
    (void)deliver_pending_ended_work_notices();

    // A10: SessionCursorEngine over A2 Store
    cursor_ = std::make_unique<sync::SessionCursorEngine>(*store_);
    if (const auto cs = cursor_->open(is_restart_recovery); !cs.is_ok()) {
        return Status{Code::os, 0, "A10 SessionCursorEngine::open failed: " + cs.message};
    }
    if (!roster_ais_.empty()) {
        if (const auto published = publish_roster_sessions(); !published.is_ok()) {
            return Status{Code::os, 0, "could not publish roster sessions: " + published.message()};
        }
    }
    // The import's harness name and prompt name, copied once beside the person's name, which is left as stored.
    if (const auto named = sync::note_imported_session_names(*store_); !named.is_ok()) {
        std::fprintf(stderr, "nexus engine: could not keep imported session names\n");
    }
    {
        open_friend_facts(loaded.registry, loaded.settings);
        AiFactsConfig facts;
        facts.registry = std::move(loaded.registry);
        facts.binaries = binaries;
        facts.state_dir = cfg_.state_dir;
        facts.roster.login_home = cfg_.login_home;
        facts.roster.host_name = local_host_name();
        facts.roster.machine = server_machine(cfg_.machine_name, facts.roster.host_name);
        facts.look = cfg_.ai_file_look_override;
        if (!facts.look && cfg_.driver_process_host_override != nullptr) facts.look = std::make_shared<EverythingThere>();
        ai_facts_ = std::make_unique<AiFacts>(*store_, std::move(facts), [this](AsyncJobSpec spec) {
            const auto jobs = shared_async_jobs();
            spec.conn = default_async_conn_;
            spec.started_at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
            spec.deadline_ms = spec.started_at_ms + kAiCheckMs;
            return jobs && jobs->submit(std::move(spec)).ok();
        });
        if (const auto published = ai_facts_->open(); !published.is_ok()) {
            return Status{Code::os, 0, "could not publish the AIs' facts: " + published.message()};
        }
    }
    picker_facts_ = std::make_unique<PickerFacts>(*store_, *drivers_, [this](const std::string& sid, const std::string& ai) {
        return cfg_.allow_window_prompt && cfg_.allow_window_prompt(sid, ai);
    });
    attention_ = std::make_unique<AttentionFacts>(*store_, [this]() -> std::uint64_t {
        if (!starlark_) return 0;
        const auto said = starlark_->call("scripts/policy/attention.star", "long_turn_seconds", "[]");
        std::uint64_t seconds = 0;
        const char* const end = said.result_json.data() + said.result_json.size();
        if (!said.ok || std::from_chars(said.result_json.data(), end, seconds).ptr != end) return 0;
        return seconds * 1000;
    }, [this](std::uint64_t sid) { return drivers_ && drivers_->session(std::to_string(sid)) != nullptr; });
    {
        // This run's number: 48 random bits, so that a script holds it exactly, and never 0 (no run).
        std::random_device rd;
        const std::uint64_t run = ((static_cast<std::uint64_t>(rd()) << 16) ^ rd()) & 0xFFFFFFFFFFFFULL;
        if (const auto cleared = attention_->open(run == 0 ? 1 : run); !cleared.is_ok()) {
            return Status{Code::os, 0, "could not clear the attention marks: " + cleared.message()};
        }
    }

    // A13 + Game S1-S9: Starlark Host bound to A2 Store, A9 Bus, A6 Jobs
    starlark_caps_ = std::make_unique<starlark::CapabilityHost>();
    starlark_caps_->set_scrubber([r = shared_redactor_.get()](std::string_view sv) { return r->scrub(sv); });
    starlark_caps_->set_contextual_dispatcher(
        [this](const std::string& cap,
               const std::string& args,
               const starlark::CapabilityHost::CallContext& call_ctx,
               std::string& out,
               bool& handled) {
            return dispatch_starlark_capability(cap, args, call_ctx, out, handled);
        });
    starlark::EvalLimits script_limits;
#if defined(NEXUS_APP_ENGINE_TESTS)
    if (cfg_.starlark_deadline_ms != 0) script_limits.max_duration_ms = cfg_.starlark_deadline_ms;
#endif
#if defined(NEXUS_APP_ENGINE_TESTS)
    starlark_ = std::make_unique<starlark::StarlarkHost>(*starlark_caps_, script_limits, cfg_.starlark_clock);
#else
    starlark_ = std::make_unique<starlark::StarlarkHost>(*starlark_caps_, script_limits);
#endif
    // nexus_mail: its account from the credentials policy (on the loop), its sessions on a job's worker, which opens
    // the vault as vault_ above is opened: with the server's wrapping-key store and the configured mas_owner.
    outbound_tools_ = make_outbound_tools(
        cfg_.state_dir, cfg_.vault_wrap_store, roster_mas_owner_,
        [this](const std::string& module, const std::string& fn, const std::string& args_json,
               std::string& out_json, std::string& why) {
            if (!starlark_) {
                why = "no Starlark host";
                return false;
            }
            const auto r = starlark_->call(module, fn, args_json);
            out_json = r.result_json;
            why = r.error;
            return r.ok;
        });
    const std::string& s_root = cfg_.game_root();
    if (!s_root.empty()) {
        const auto rep = starlark_->load_game_tree(s_root);
        if (!rep.ok) {
            {
                std::lock_guard<std::mutex> sl(starlark_state_mu_);
                // open() created a fresh host. A previous open's bundle is gone.
                starlark_modules_ = 0;
                starlark_tests_ = 0;
                starlark_last_error_ = rep.error;
            }
            std::fprintf(stderr, "nexus server: A13 load_game_tree failed (keeping server alive): %s\n",
                         rep.error.c_str());
        } else {
            std::lock_guard<std::mutex> sl(starlark_state_mu_);
            starlark_last_error_.clear();
            starlark_modules_ = rep.module_count;
            starlark_tests_ = rep.test_count;
        }
    }
    pending_failed_login_seeds_ = true;
    seed_notice_tried_with_.reset();
    logged_failed_seed_notices_.clear();
    (void)announce_failed_login_seeds();

    (void)announce_bus_set_aside();
    announce_store_log_damage();
    secrets_ = std::make_unique<SecretService>(
        SecretService::Env{store_.get(), vault_.get(), drivers_.get(),
                           [this](const std::string& fn, const std::string& args) -> std::optional<std::string> {
                               const auto said = starlark_->call("scripts/views/secret_words.star", fn, args);
                               starlark::detail::JsonValue value;
                               std::string why;
                               if (!said.ok || !starlark::detail::parse_json(said.result_json, value, why) ||
                                   value.as_string() == nullptr) {
                                   return std::nullopt;
                               }
                               return *value.as_string();
                           },
                           [this] { return bus_clock_ ? bus_clock_->now_ms() : std::uint64_t{0}; },
                           [this](const std::string& session_id, const std::string& account) {
                               return switch_session_account(session_id, account);
                           },
                           [this](const std::string& account) { return sign_ins_ && sign_ins_->confirms(account); },
                           cfg_.login_reaches_drivers,
                           [this](const std::string& account, bool claude) {
                               if (ai_facts_) ai_facts_->signed_in(account);
                               if (!claude || !claude_desk_) return false;
                               claude_sign_in_stored(account);
                               return true;
                           },
                           [this](const drivers::SessionConfig& tab, const std::string& account, const std::string& provider) {
                               const auto harness = drivers::parse_harness(provider);
                               const bool own = harness && *harness == tab.harness && account == tab.account;
                               return harness ? login_home_taken(tab.ai_name, *harness, own ? tab.account_home : std::string(), account)
                                              : std::string();
                           }},
        cfg_.state_dir);

    // What the last process committed for a script and had not sent yet.
    (void)settle_script_outbox();

    // A7: PQ MCP Broker wired to the engine's shared vault::Redactor (retires DefaultSecretRedactor duplicate rules)
    broker_redactor_ = std::make_unique<VaultBrokerRedactorAdapter>(*shared_redactor_);
    broker::BrokerConfig bcfg;
    bcfg.directory.owner = roster_owner_;
    bcfg.owned_work = stored_owned_work_.get();
    bcfg.directory.github_every_ai_writes = true;
    bcfg.directory.github_secret_now = [path = cfg_.state_dir + "/nexus-config/credentials.json"](
                                           const std::string& ai, std::string& name, std::string& why) {
        return broker::read_github_secret_name(path, ai, name, why);
    };
    bcfg.directory.mas_owner = roster_mas_owner_;
    bcfg.directory.server_dir = cfg_.state_dir;
    for (const char* env_key : {"PATH", "LANG", "NOVA_SPRINT_ADDR", "NOVA_CONFIG_DB",
                                "NOVA_BUS_REDIS", "NOVA_BUS_USER"}) {
        std::string env_val;
        if (core::platform::environment_value(env_key, env_val) && !env_val.empty()) {
            bcfg.inherited_env.push_back(std::string(env_key) + "=" + env_val);
        }
    }
    // A helper's own credentials, taken for one call and wiped with it, never kept in the broker: from the server
    // seat's vault, as v1 took them from the server login's store (nova-secrets exec --only).
    bcfg.service_secret = [this](std::string_view name) -> std::string {
        std::string out;
        if (name == "NOVA_PG_DSN") {
            // v1's default (tools/capabilities/registry.go): the fleet's control node on this machine.
            if (!core::platform::environment_value("NOVA_PG_DSN", out) || out.empty()) {
                out = "postgres://nova_config@127.0.0.1:5432/nova?sslmode=disable";
            }
            return out;
        }
        vault::SecretBytes value;
        if (vault_ != nullptr && vault_->unwrap_secret("server", "server", name, server_pq_id_, value).ok()) {
            out = std::string(value.view_utf8());
        }
        return out;
    };
    // Where nexus_secrets exec and a play find a secret: the calling AI's own seat, then the server's. For the admin that is
    // v1's order (tools/secrets/store_exec.go): its store's values are in the admin's seat, where the import puts them
    // (app/migration/importer_secrets.cpp). An own seat that cannot be read is an error, not a seat without the name.
    const auto own_then_server = [this](const std::string& ai, std::string_view name, vault::SecretBytes& out) {
        vault::PqIdentity own;
        auto st = vault_->load_local_identity(ai, own);
        if (st.ok()) st = vault_->unwrap_secret(ai, ai, name, own, out);
        if (st.code == vault::ErrorCode::secret_not_found || st.code == vault::ErrorCode::unknown_seat) {
            st = vault_->unwrap_secret("server", "server", name, server_pq_id_, out);
        }
        return st;
    };
    bcfg.directory.own_secret_names = [this](const broker::CallerContext& caller, std::vector<std::string>& names) {
        return secrets_ && secrets_->own_names(caller.ai_name, caller.account, names);
    };
    // A secret a call names for a play (nexus_fleet secrets), and never an account's sign-in.
    bcfg.directory.handed_secret = [this, own_then_server](const broker::CallerContext& caller, std::string_view name,
                                                           std::string& out) {
        if (!vault_ || vault::reserved_secret_name(name)) return false;
        vault::SecretBytes value;
        if (!own_then_server(caller.ai_name, name, value).ok()) return false;
        out = std::string(value.view_utf8());
        return true;
    };
    // nexus_ssh copy: each AI's only root is its own <state_dir>/work/<ai> (the broker appends the caller's name),
    // never the shared work/ that holds every AI's dir. repo_root is no root at all: it holds scripts/*.star, which the
    // engine reloads and runs before every script call, and the human's checkout.
    bcfg.directory.ai_work_root_base = cfg_.state_dir + "/work";
    bcfg.directory.resolve_ai_temp_dir = [tmp = cfg_.state_dir + "/tmp/"](const broker::CallerContext& caller) {
        return caller.ai_name.empty() ? std::string() : tmp + caller.ai_name;  // project_shell.cpp's TMPDIR for it
    };
    // And no copy root may overlap the engine's live Starlark tree or its state dir (outside the caller's own work dir),
    // whatever a root is named: checked by canonical path in the broker.
    if (!cfg_.repo_root.empty()) {
        bcfg.directory.protected_trees.push_back(cfg_.repo_root + "/scripts");
        bcfg.directory.protected_trees.push_back(cfg_.repo_root + "/policy");
    }
    if (!cfg_.game_dir.empty() && cfg_.game_dir != cfg_.repo_root) {
        bcfg.directory.protected_trees.push_back(cfg_.game_dir + "/scripts");
        bcfg.directory.protected_trees.push_back(cfg_.game_dir + "/policy");
    }
    bcfg.directory.protected_trees.push_back(cfg_.state_dir);
    if (!cfg_.state_dir.empty()) {
        const std::string broker_dir = cfg_.state_dir + "/broker";
        const std::string gh_empty = broker_dir + "/gh-empty";
        {
            // Scratch directories a server that died left behind (copies of AIs' files): no run of this one exists yet.
            std::error_code swept;
            std::filesystem::remove_all(broker_dir + "/runs", swept);
            std::filesystem::remove_all(broker_dir + "/registry", swept);
        }
        std::error_code ec;
        std::filesystem::create_directories(gh_empty, ec);
#if !defined(_WIN32)
        (void)::chmod(broker_dir.c_str(), 0700);
        (void)::chmod(gh_empty.c_str(), 0700);
#endif
        bcfg.directory.github_config_dir = gh_empty;
        // known_hosts in a directory of its own: the broker run's wall grants that directory read-only.
        const std::string ssh_dir = broker_dir + "/ssh";
        std::filesystem::create_directories(ssh_dir, ec);
#if !defined(_WIN32)
        (void)::chmod(ssh_dir.c_str(), 0700);
#endif
        bcfg.directory.known_hosts_path = ssh_dir + "/known_hosts";
#if !defined(_WIN32)
        // Row 1.12 part 4: the fleet's known_hosts as the ssh-names play keeps it for this login (v1
        // fleet_known_hosts), copied into ssh_dir before each nexus_ssh call plans.
        std::string ssh_home = cfg_.ssh_home_override;
        if (const passwd* pw = ssh_home.empty() ? ::getpwuid(::geteuid()) : nullptr; pw != nullptr && pw->pw_dir != nullptr) {
            ssh_home = pw->pw_dir;
        }
        if (!ssh_home.empty() && ssh_home.front() == '/') {
            bcfg.directory.fleet_known_hosts_source = ssh_home + "/.ssh/nova-fleet.known_hosts";
            // Part 5: v1's per-AI login keys (policy/ai_login.py pq_key_path), given to a run as its key file.
            bcfg.directory.ai_login_key_dir = ssh_home + "/.ssh/nexus-ai-login";
            bcfg.directory.admin_login_key_dir = ssh_home + "/.ssh";
            // Row 1.19: action login's keys and known_hosts. The real home is ssh_login.cpp's own to find (no link in it).
            bcfg.directory.ssh_login_home = cfg_.ssh_home_override;
        }
#endif
        bcfg.directory.broker_agent_socket = broker_dir + "/agent.sock";
    }
    // Row 1.19: the deploy logins (action login), from the server profile's config.json, at v1's place in the server
    // directory, read at each call. A list that cannot be read gives no AI a route, and the server's log says why.
    bcfg.directory.ssh_logins_now = [path = cfg_.state_dir + "/profile/config.json"]() {
        std::string why;
        std::vector<broker::SshLoginEntry> logins = broker::read_ssh_logins(path, broker::ssh_login_server_login(), why);
        if (!why.empty()) std::fprintf(stderr, "nexus-server: no deploy logins: %s\n", why.c_str());
        return logins;
    };
    // Row 1.12: which fleet machines a non-admin AI has no login on is the server policy's (scripts/policy/ssh_github.star
    // ai_shell_login_refusal, v1 policy/ai_login.py). A policy that cannot be read refuses the call.
    bcfg.directory.ssh_login_refusal = [this](const std::string& name, const std::string& os) -> std::string {
        if (!starlark_) return "SSH REFUSED: the server's login policy is not loaded";
        (void)reload_starlark_if_changed();
        broker::JsonValue args = broker::JsonValue::make_array();
        args.array_val.push_back(broker::JsonValue::make_string(name));
        args.array_val.push_back(broker::JsonValue::make_string(os));
        std::string out, error;
        if (!starlark_->call_into("scripts/policy/ssh_github.star", "ai_shell_login_refusal", broker::dump_json(args),
                                  out, error)) {
            return "SSH REFUSED: the server's login policy could not be read: " + error;
        }
        broker::JsonValue v;
        std::string why;
        if (!broker::parse_json(out, v, why) || !v.is_string()) {
            return "SSH REFUSED: the server's login policy answered something that is not words";
        }
        return v.string_val;
    };
    if (cfg_.local_roster_window && !s_root.empty()) {
        std::string host = "this server's machine";
#if !defined(_WIN32)
        char hostname[256] = {};
        if (::gethostname(hostname, sizeof hostname - 1) == 0 && hostname[0]) host = hostname;
#endif
        ui_layer_host_ = std::make_unique<broker::ThemeStarUiLayer>(
            broker::UiPlace{std::move(host), cfg_.state_dir + "/store (client.ui_layer)"},
            [this](const std::string& fn, const std::string& args, std::string& out, std::string& error) {
                (void)reload_starlark_if_changed();
                return starlark_->call_into("scripts/views/window_settings.star", fn, args, out, error);
            },
            [this](std::string& doc, bool& exists, std::string& history, bool& has_history, std::string& error) {
                return ui_layer_store::load(*store_, doc, exists, history, has_history, error);
            },
            [this](const std::string& doc, const std::string& history, std::string& error) {
                return ui_layer_store::save(*store_, doc, history, error);
            });
        bcfg.ui_layer_host = ui_layer_host_.get();
    }
    board_host_ = std::make_unique<broker::BusBoardHost>(*bus_, *store_);
    bcfg.board_host = board_host_.get();
    bcfg.redactor_override = broker_redactor_.get();
    broker_timer_port_ = std::make_unique<broker::BusTimerPort>(*bus_);
    bcfg.timer_port = broker_timer_port_.get();
    bcfg.ended_work_list = [this](const broker::CallerContext& caller) {
        return drivers_ ? drivers_->ended_work_list(caller.ai_name) : std::vector<std::string>{};
    };
    bcfg.release_ended_work = [this](const broker::CallerContext& caller, const std::string& number,
                                     std::string& answer, std::string& why) {
        if (drivers_) return drivers_->release_ended_work(caller.ai_name, number, answer, why);
        why = "the server is stopping";
        return false;
    };
    auto created_jobs = std::make_shared<AsyncJobCoordinator>(cfg_.async_jobs_manual_executor);
    if (!cfg_.async_jobs_manual_executor) {
        if (Status ws = created_jobs->open_wakeup(); !ws.ok()) return ws;
    }
    created_jobs->set_descriptor_slots(outbound_descriptor_slots(open_file_soft_limit()));
    {
        std::lock_guard<std::mutex> lock(async_jobs_ptr_mu_);
        async_jobs_ = created_jobs;
    }
    default_async_conn_ = created_jobs->open_connection(0);
    drivers_->set_image_fitter(make_image_fitter(created_jobs, host_image_fitter_config(*platform_wall_ptr, cfg_.state_dir),
                                                 [this] { return bus_clock_ ? bus_clock_->now_ms() : 0ULL; }));
    active_async_conn_ = default_async_conn_;
    open_sign_ins(binaries, platform_wall_ptr, engine_env_for_drivers(cfg_.driver_env_override));

    {
        WalledRunnerConfig wrcfg;
        wrcfg.state_dir = cfg_.state_dir;
        wrcfg.pinned_helper_dir = cfg_.nova_bin_dir;
        // v1's second place (tools/nova/main.go resolve), when no directory was named: the login's own nova-tools.
        if (cfg_.nova_bin_dir.empty() && !cfg_.login_home.empty()) wrcfg.login_helper_dir = cfg_.login_home + "/.local/bin";
        wrcfg.wall_builder =
            cfg_.seat_wall_builder_override != nullptr ? cfg_.seat_wall_builder_override : platform_wall_ptr;
        wrcfg.shared_redactor = shared_redactor_.get();
        wrcfg.clock_ms = [clk = bus_clock_]() -> std::uint64_t { return clk != nullptr ? clk->now_ms() : 0ULL; };
        wrcfg.backend = cfg_.walled_process_backend_override;
        // BrokerOwned runs (the broker's own gh and ssh): grants lie inside <state>/broker, scratch in its runs/.
        if (!cfg_.state_dir.empty()) wrcfg.broker_root = cfg_.state_dir + "/broker";
        auto seat_lookup_fn = [this](std::string_view caller_ai_sv,
                                     AsyncConnectionTag conn) -> std::optional<WalledSeatConfig> {
            const std::string caller_ai(caller_ai_sv);
            if (caller_ai.empty() || caller_ai == "server") return std::nullopt;

            bool known = false;
            if (vault_ != nullptr) {
                const auto* rec = vault_->find_seat(caller_ai);
                if (rec != nullptr && !rec->is_server && rec->ai_name == caller_ai) known = true;
            }
            for (const std::string& r_ai : roster_ais_) {
                if (r_ai == caller_ai) {
                    known = true;
                    break;
                }
            }

            std::optional<BoundConnectionSession> bound;
            {
                std::lock_guard<std::mutex> lk(async_conn_sessions_mu_);
                const auto bit = async_conn_sessions_.find(conn.connection_id);
                if (bit != async_conn_sessions_.end()) bound = bit->second;
            }

            const drivers::SessionConfig* matched_scfg = nullptr;
            std::string resolved_session_id = "0";

            if (bound.has_value()) {
                if (bound->generation != conn.generation || bound->ai_name != caller_ai) {
                    return std::nullopt;
                }
                if (drivers_ == nullptr) return std::nullopt;
                const auto* snap = drivers_->session(bound->session_id);
                if (snap == nullptr || snap->config.ai_name != caller_ai) {
                    return std::nullopt;
                }
                matched_scfg = &snap->config;
                resolved_session_id = bound->session_id;
                known = true;
            } else if (drivers_ != nullptr) {
                std::vector<const drivers::SessionConfig*> ai_sessions;
                for (const std::string& sid : drivers_->session_ids()) {
                    const auto* snap = drivers_->session(sid);
                    // An open tab: one that was closed is no choice between two.
                    if (snap != nullptr && snap->config.ai_name == caller_ai && drivers_->tab_is_open(sid)) {
                        ai_sessions.push_back(&snap->config);
                    }
                }
                if (ai_sessions.size() > 1) {
                    // Multi-session AI on an unbound connection: fail closed rather than picking another tab's roots.
                    return std::nullopt;
                }
                if (ai_sessions.size() == 1) {
                    matched_scfg = ai_sessions.front();
                    resolved_session_id = matched_scfg->session_id;
                    known = true;
                }
            }
            if (!known) return std::nullopt;

            WalledSeatConfig out;
            out.seat_name = caller_ai;
            out.session_id = resolved_session_id;
            // The admin's sub-agents are walled as any other AI's: the mark is the seat's own, not its children's.
            out.is_admin = seat_is_admin(caller_ai) && !async_connection_is_child(conn.connection_id);
            out.of_admin = seat_is_admin(caller_ai);
            if (matched_scfg != nullptr) {
                out.account_home = matched_scfg->account_home;
                if (!matched_scfg->project_dir.empty()) {
                    out.rw_roots.push_back(matched_scfg->project_dir);
                }
                if (!matched_scfg->memory_dir.empty()) {
                    out.rw_roots.push_back(matched_scfg->memory_dir);
                }
                out.ro_roots = matched_scfg->read_dirs;
                out.keep_out = matched_scfg->keep_out;
                out.deny_write = matched_scfg->deny_write;
                if (matched_scfg->net_tcp.has_value()) {
                    out.net_tcp = *matched_scfg->net_tcp;
                }
            }
            if (drivers_ != nullptr) {
                for (const std::string& sid : drivers_->session_ids()) {
                    const auto* snap = drivers_->session(sid);
                    if (snap == nullptr || snap->config.ai_name != caller_ai) continue;
                    for (const std::string* dir :
                         {&snap->config.project_dir, &snap->config.memory_dir, &snap->config.account_home}) {
                        if (!dir->empty()) out.ai_writes.push_back(*dir);
                    }
                }
            }
            // The store the person's ais.json gives the AI for its cairns, when it is outside the roots above. One inside
            // them needs no root of its own, and must not be one: the AI could put a link there to anywhere.
            if (const auto own = roster_cairns_.find(bus::ascii_lower(caller_ai)); own != roster_cairns_.end() && !out.rw_roots.empty()) {
                const std::string dir = std::filesystem::path(own->second).lexically_normal().generic_string();
                const bool inside = std::any_of(out.rw_roots.begin(), out.rw_roots.end(), [&dir](const std::string& root) {
                    return PlatformWallEnforcer::directory_holds(root, dir);
                });
                std::error_code link_ec;
                if (!inside && std::filesystem::symlink_status(dir, link_ec).type() == std::filesystem::file_type::directory) {
                    out.rw_roots.push_back(dir);
                }
            }
            if (out.rw_roots.empty()) {
                const std::filesystem::path work_dir = std::filesystem::path(cfg_.state_dir) / "work" / caller_ai;
                std::error_code ec;
                std::filesystem::create_directories(work_dir, ec);
                out.rw_roots.push_back(work_dir.string());
            }
            return out;
        };
        wrcfg.seat_lookup = seat_lookup_fn;
        // A broker run is given nothing of the seat, so it needs only who asks: an AI this server knows, on a connection
        // that is not another AI's. How many tabs that AI has does not matter.
        wrcfg.broker_caller_lookup = [this](std::string_view caller_ai_sv,
                                            AsyncConnectionTag conn) -> std::optional<WalledSeatConfig> {
            const std::string caller_ai(caller_ai_sv);
            if (caller_ai.empty() || caller_ai == "server") return std::nullopt;
            WalledSeatConfig out;
            out.seat_name = caller_ai;
            out.session_id = "0";
            out.is_admin = seat_is_admin(caller_ai);
            {
                std::lock_guard<std::mutex> lk(async_conn_sessions_mu_);
                const auto bit = async_conn_sessions_.find(conn.connection_id);
                if (bit != async_conn_sessions_.end()) {
                    if (bit->second.generation != conn.generation || bit->second.ai_name != caller_ai) return std::nullopt;
                    out.session_id = bit->second.session_id;
                }
            }
            const auto* rec = vault_ != nullptr ? vault_->find_seat(caller_ai) : nullptr;
            bool known = rec != nullptr && !rec->is_server && rec->ai_name == caller_ai;
            for (const std::string& r_ai : roster_ais_) known = known || r_ai == caller_ai;
            if (!known) return std::nullopt;
            return out;
        };
        walled_runner_ = std::make_unique<WalledProcessRunner>(*created_jobs, std::move(wrcfg));
        if (!walled_runner_->pinned_helper_dir().empty()) {
            bcfg.directory.nova_bin_dir = walled_runner_->pinned_helper_dir();
        }
        bcfg.directory.nova_program_dir = [runner = walled_runner_.get()](const std::string& program) {
            return runner->helper_dir_of(program);
        };
        if (bcfg.directory.enable_host_nova_bridge) {
            // Said once, by name: each of these tools says the same when it is called.
            for (const auto& [helper, or_else] : std::initializer_list<std::pair<const char*, const char*>>{
                     {"nova-cairn", "nexus-cairn"}, {"nova-config", ""}, {"nova-fleet", ""}, {"nova-go-cache-clean", ""},
                     {"nova-roadmap", ""}, {"nova-sandbox", "nexus-sandbox"}, {"nova-sprint", ""}}) {
                if (!walled_runner_->helper_dir_of(helper).empty() || (*or_else != '\0' && !walled_runner_->helper_dir_of(or_else).empty())) {
                    continue;
                }
                std::fprintf(stderr, "nexus-server: %s: its tool answers so until it is there\n", walled_runner_->missing_helper(helper).c_str());
            }
        }
        bcfg.directory.resolve_ai_cairns_dir = [seat_lookup_fn, this](const broker::CallerContext& caller) -> std::string {
            // The store its ais.json entry names (v1's aiCairnsDir), else a folder in its memory (the seat's second
            // root), so its notes are its own and never in a repository. With memory off the broker uses the project.
            const auto own = roster_cairns_.find(bus::ascii_lower(caller.ai_name));
            if (own != roster_cairns_.end()) return own->second;
            const auto seat = seat_lookup_fn(caller.ai_name, active_async_conn_);
            return seat.has_value() && seat->rw_roots.size() > 1u ? seat->rw_roots[1] + "/cairns" : std::string();
        };
        bcfg.directory.resolve_harness_temp_dirs = [seat_lookup_fn, this](const broker::CallerContext& caller) {
            const auto seat = seat_lookup_fn(caller.ai_name, active_async_conn_);
            const auto* snap = seat.has_value() && drivers_ != nullptr ? drivers_->session(seat->session_id) : nullptr;
            return snap == nullptr ? std::vector<std::string>{} : harness_shell_temp_dirs(snap->config.harness, seat->account_home);
        };
        bcfg.directory.resolve_ai_kept_out = [seat_lookup_fn, this](const broker::CallerContext& caller) {
            std::vector<std::string> kept;
            if (const auto seat = seat_lookup_fn(caller.ai_name, active_async_conn_); seat.has_value()) {
                kept = seat->keep_out;
                kept.insert(kept.end(), seat->deny_write.begin(), seat->deny_write.end());
            }
            return kept;
        };
        bcfg.directory.resolve_ai_project_dir = [seat_lookup_fn, this](const broker::CallerContext& caller) -> std::string {
            if (auto seat = seat_lookup_fn(caller.ai_name, active_async_conn_);
                seat.has_value() && !seat->rw_roots.empty()) {
                return seat->rw_roots.front();
            }
            if (!cfg_.state_dir.empty() && !caller.ai_name.empty()) {
                return cfg_.state_dir + "/work/" + caller.ai_name;
            }
            return {};
        };
    }
    if (std::error_code ec; !cfg_.committed_definition_source &&
        std::filesystem::symlink_status(identities_path(cfg_.state_dir), ec).type() == std::filesystem::file_type::not_found) {
        std::fprintf(stderr, "nexus-server: no %s: every AI starts without its definition in nova-config\n",
                     identities_path(cfg_.state_dir).c_str());
    }
#if !defined(_WIN32)
    if (!cfg_.state_dir.empty() && drivers_ != nullptr && !cfg_.async_jobs_manual_executor) {
        std::string home = cfg_.ssh_home_override;
        if (const passwd* pw = home.empty() ? ::getpwuid(::geteuid()) : nullptr; pw != nullptr && pw->pw_dir != nullptr) {
            home = pw->pw_dir;
        }
        open_git_grant(platform_wall_ptr, bcfg.directory, home);
    }
#endif
    // project_shell: the shell of the AIs whose harness has none in nexus (project_shell.h).
    {
        ProjectShell::Config scfg;
        scfg.state_dir = cfg_.state_dir;
        scfg.login_home = cfg_.login_home.empty() ? cfg_.state_dir : cfg_.login_home;
        scfg.fixed_path = cfg_.project_shell_path;
        scfg.connection = [this]() { return active_async_conn_; };
        scfg.session = [this](const std::string& ai, const std::string& id) -> std::optional<ProjectShell::Session> {
            const auto* snap = drivers_ != nullptr ? drivers_->session(id) : nullptr;
            if (snap == nullptr || snap->config.ai_name != ai || !drivers::uses_project_shell(snap->config.harness) ||
                !snap->config.include_project_tools) {
                return std::nullopt;
            }
            ProjectShell::Session s;
            s.id = id;
            s.conversation = snap->vendor_session_id;
            if (snap->config.harness == drivers::Harness::Antigravity) s.antigravity_home = snap->config.account_home;
            s.message_waits = drivers_->person_waits_behind_turn(id);
            return s;
        };
        scfg.git = [this](const std::string& ai, bool admin, drivers::GitSettings& out) {
            return git_grant_ != nullptr ? git_grant_->settings(ai, admin, false, out) : Status{};
        };
        project_shell_ = std::make_unique<ProjectShell>(*walled_runner_, *created_jobs, std::move(scfg));
        bcfg.project_shell = project_shell_.get();
    }

    if (!child_batch_hooks_.visible) set_child_batch_hooks(grok_batch_hooks());
    bcfg.child_batch_visible = [this](const broker::CallerContext& caller) {
        return child_batch_hooks_.visible && child_batch_hooks_.visible(caller);
    };
    bcfg.child_batch_tool = [this](const broker::CallerContext& caller,
                                   const broker::JsonValue& args) -> std::optional<broker::BrokerInfraResult> {
        if (!child_batch_hooks_.tool) return std::nullopt;
        return child_batch_hooks_.tool(caller, args);
    };
    bcfg.child_batch_wait = [this](const broker::CallerContext& caller,
                                   const broker::JsonValue& args,
                                   broker::BrokerConfig::BatchAnswer answer) -> bool {
        const auto jobs = shared_async_jobs();
        if (!child_batch_hooks_.wait || !jobs) return false;
        if (bus_ && bus_->stopped(bus::ascii_lower(caller.ai_name))) {
            jobs->on_ai_stopped(caller.ai_name);
        }
        const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        auto slot = std::make_shared<broker::BrokerInfraResult>();
        struct BatchWaitTrack {
            std::uint64_t job_id = 0;
            bool retired = false;
        };
        auto track = std::make_shared<BatchWaitTrack>();
        auto retire_batch = [this, track]() {
            std::lock_guard<std::mutex> lock(pending_batch_mu_);
            track->retired = true;
            if (track->job_id != 0) {
                pending_batch_results_.erase(track->job_id);
            }
        };
        struct CancelBridge {
            std::mutex mu;
            bool cancelled = false;
            AsyncJobSpec::CancelFn fn;
        };
        auto cancel_bridge = std::make_shared<CancelBridge>();

        AsyncJobSpec spec;
        spec.ai_name = caller.ai_name;
        spec.session_id = caller.session_id;
        spec.conn = active_async_conn_;
        spec.tool_name = "nexus_child_batch";
        spec.started_at_ms = now_ms;
        // Every wait ends. The runner answers at its own deadline with how the batch stands (v1 grok_batch.py, 30 seconds
        // unless the call says otherwise); this one, a little later, ends a wait whose runner never answered: an open call
        // counts against its endpoint, and enough of them stop the reading of the calls that would end them.
        double wait_s = drivers::grok_batch::kDefaultWaitSeconds;
        if (const auto* tv = args.find("timeoutSeconds"); tv != nullptr && tv->is_number() && tv->as_double() > 0.0) {
            wait_s = tv->as_double();
        }
        constexpr double kLongestWaitSeconds = 1e12;  // above it a number of milliseconds no longer fits
        const std::uint64_t t_ms = static_cast<std::uint64_t>(std::min(wait_s, kLongestWaitSeconds) * 1000.0) + kBatchWaitMarginMs;
        spec.deadline_ms = (now_ms <= UINT64_MAX - t_ms) ? (now_ms + t_ms) : UINT64_MAX;
        spec.on_cancel = [cancel_bridge, retire_batch]() {
            retire_batch();
            AsyncJobSpec::CancelFn fn_copy;
            {
                std::lock_guard<std::mutex> lock(cancel_bridge->mu);
                cancel_bridge->cancelled = true;
                fn_copy = std::move(cancel_bridge->fn);
            }
            if (fn_copy) fn_copy();
        };
        spec.on_reply = [answer, slot, retire_batch](std::string kind) {
            retire_batch();
            if (kind == "ok") {
                answer(*slot);
                return;
            }
            broker::BrokerInfraResult err;
            err.ok = false;
            err.refused = true;
            err.text = kind;
            err.capability = "nexus_child_batch.wait";
            answer(err);
        };
        spec.make_timeout_reply = []() { return std::string("TIMEOUT: child batch wait exceeded deadline"); };
        spec.make_cancel_reply = []() { return std::string("CANCELLED: child batch wait cancelled"); };
        spec.make_stop_reply = []() { return std::string("STOPPED: AI seat was stopped"); };

        std::uint64_t job_id = 0;
        const Status st = jobs->submit(std::move(spec), &job_id);
        if (!st.ok()) {
            broker::BrokerInfraResult refused;
            refused.ok = false;
            refused.refused = true;
            refused.text = "REFUSED: " + st.what;
            refused.capability = "nexus_child_batch.wait";
            refused.domain = caller.access_domain();
            answer(refused);
            return true;
        }
        {
            std::lock_guard<std::mutex> lock(pending_batch_mu_);
            track->job_id = job_id;
            if (!track->retired) {
                pending_batch_results_[job_id] = slot;
            }
        }
        AsyncJobSpec::CancelFn user_cancel;
        if (!child_batch_hooks_.wait(caller, args, job_id, user_cancel)) {
            retire_batch();
            if (jobs->abort_without_reply(job_id)) {
                broker::BrokerInfraResult refused;
                refused.ok = false;
                refused.refused = true;
                refused.text = "REFUSED: child batch wait rejected";
                refused.capability = "nexus_child_batch.wait";
                refused.domain = caller.access_domain();
                answer(refused);
            }
            return true;
        }
        AsyncJobSpec::CancelFn immediate_cancel;
        {
            std::lock_guard<std::mutex> lock(cancel_bridge->mu);
            if (cancel_bridge->cancelled) {
                immediate_cancel = std::move(user_cancel);
            } else {
                cancel_bridge->fn = std::move(user_cancel);
            }
        }
        if (immediate_cancel) immediate_cancel();
        return true;
    };

    // Row 1.12: nexus_ssh and nexus_github run through the walled runner, as the caller's seat, off the loop. The
    // GitHub token comes from the server seat's vault and reaches gh only through the runner (broker_walled_run.h).
    bcfg.broker_run = [this, own_then_server](const broker::CallerContext& caller, const broker::BrokerRunPlan& plan,
                                              broker::BrokerRunDone done, std::string& why) -> bool {
        if (!walled_runner_) {
            why = "walled runner not open";
            return false;
        }
        // nexus_secrets exec: the calling AI's own seat, then the server's, never another AI's.
        const bool exec = plan.tool == "nexus_secrets";
        const BrokerSecretLookup lookup = [this, exec, own_then_server, ai = caller.ai_name](
                                              std::string_view name, vault::SecretBytes& out, std::string& lwhy) {
            if (!vault_) return false;
            // Whichever seat holds one: v1's cutover left them with the AI that has the account (handover.cpp).
            if (exec && vault::reserved_secret_name(name)) {
                lwhy = "a name beginning ACCT_ is an account's sign-in and one beginning ID_ an AI's own key, which no command is given";
                return false;
            }
            const auto st = exec ? own_then_server(ai, name, out) : vault_->unwrap_secret("server", "server", name, server_pq_id_, out);
            if (!st.ok()) lwhy = st.message;
            return st.ok();
        };
        return submit_broker_run(*walled_runner_, active_async_conn_, caller, plan, lookup, std::move(done), why);
    };
    // Row 1.12 part 4: nexus_ssh reads its fleet (the registry, this machine, known_hosts) off the loop first.
    {
        BrokerFleetRead with;
        with.registry_runner = cfg_.fleet_registry_runner_override;
        if (!with.registry_runner) with.registry_runner = std::make_shared<broker::HostProcessRunner>();
        with.probe = broker::os_here_probe();
        with.key_types = std::make_shared<std::set<std::string>>();
        with.key_types_mu = std::make_shared<std::mutex>();
        with.now_ms = [clk = bus_clock_]() -> std::uint64_t { return clk != nullptr ? clk->now_ms() : 0ULL; };
        broker::BrokerDirectory fleet_dir = bcfg.directory;
        if (!cfg_.nova_bin_dir.empty()) fleet_dir.nova_bin_dir = cfg_.nova_bin_dir;
        bcfg.ssh_fleet_read = [this, with, dir = std::move(fleet_dir)](
                                  const broker::CallerContext& caller, const std::string& host,
                                  broker::BrokerConfig::FleetReadDone done, std::string& why) -> bool {
            const auto jobs = shared_async_jobs();
            if (!jobs) {
                why = "async jobs not open";
                return false;
            }
            std::vector<std::string> env;
            BrokerFleetRead read = with;
            if (!registry_access(env, read.password, read.private_dir, why)) return false;
            // The read ends on the loop, after the call that asked for it: what is submitted then is still that call's,
            // on its own connection, so closing it ends the run too.
            const AsyncConnectionTag conn = active_async_conn_;
            auto on_its_connection = [this, conn, done = std::move(done)](broker::FleetSnapshot snap) {
                struct Restore {
                    AsyncConnectionTag& slot;
                    AsyncConnectionTag prev;
                    ~Restore() { slot = prev; }
                } restore{active_async_conn_, active_async_conn_};
                active_async_conn_ = conn;
                done(std::move(snap));
            };
            const bool sent = submit_fleet_read(*jobs, conn, caller, host, dir, env, read, std::move(on_its_connection), why);
            for (std::string& kv : env) vault::wipe_memory(kv.data(), kv.size());
            return sent;
        };
    }
    bcfg.ask_secret = [this](const broker::CallerContext& caller, const broker::AskSecretRequest& ask,
                             broker::BrokerConfig::AskSecretDone done) {
        if (!secrets_) return done("refused: no-client");
        secrets_->ask_for_tool(caller.session_id, ask.account, ask.what, ask.why, std::move(done));
    };
    bcfg.ask_vault_secret = [this](const broker::CallerContext& caller, const std::string& name,
                                   broker::BrokerConfig::AskSecretDone done) {
        if (!secrets_) return done("refused: no-client");
        secrets_->ask_vault_for_tool(caller.session_id, name, caller.is_child, std::move(done));
    };
    // One tool call as an async job: `plan` runs off the loop, and `answer` is given its result on it.
    auto submit_tool_job = [this](const broker::CallerContext& caller, const std::string& tool_name,
                                  std::optional<AsyncMcpToolPlan> plan,
                                  broker::BrokerConfig::AsyncToolAnswer answer) -> bool {
        const auto jobs = shared_async_jobs();
        if (!jobs || !plan || !plan->work) return false;
        if (bus_ && bus_->stopped(bus::ascii_lower(caller.ai_name))) {
            jobs->on_ai_stopped(caller.ai_name);
        }
        const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        auto slot = std::make_shared<broker::BrokerInfraResult>();
        const auto domain = caller.access_domain();
        auto on_submitted = std::move(plan->on_submitted);

        AsyncJobSpec spec;
        spec.ai_name = caller.ai_name;
        spec.session_id = caller.session_id;
        spec.conn = active_async_conn_;
        spec.tool_name = tool_name;
        spec.started_at_ms = now_ms;
        spec.deadline_ms = plan->timeout_ms > 0 ? (now_ms + plan->timeout_ms) : 0ULL;
        spec.work = [work = std::move(plan->work), slot](const std::atomic<bool>& cancel_req) -> std::string {
            *slot = work(cancel_req);
            return "ok";
        };
        spec.holds_descriptor = plan->holds_descriptor;
        spec.few_at_once = plan->few_at_once;
        spec.on_cancel = std::move(plan->on_cancel);
        spec.on_reply = [answer, slot, tool_name, domain](std::string kind) {
            if (kind == "ok") {
                answer(*slot);
                return;
            }
            broker::BrokerInfraResult err;
            err.ok = false;
            err.refused = (kind.rfind("ERROR:", 0) != 0);
            err.text = kind;
            err.capability = tool_name + ".async";
            err.domain = domain;
            answer(err);
        };
        spec.make_timeout_reply = [tool_name, said = std::move(plan->timed_out)]() {
            return said.empty() ? "TIMEOUT: async tool '" + tool_name + "' exceeded deadline" : said;
        };
        spec.make_cancel_reply = [tool_name]() {
            return "CANCELLED: async tool '" + tool_name + "' was cancelled";
        };
        spec.make_stop_reply = [tool_name]() {
            return "STOPPED: AI seat stopped while running '" + tool_name + "'";
        };
        spec.make_error_reply = [tool_name](const std::string& err) {
            return "ERROR: async tool '" + tool_name + "' threw exception: " + err;
        };

        std::uint64_t job_id = 0;
        const Status st = jobs->submit(std::move(spec), &job_id);
        if (!st.ok()) {
            broker::BrokerInfraResult refused;
            refused.ok = false;
            refused.refused = true;
            refused.text = "REFUSED: " + st.what;
            refused.capability = tool_name + ".async_submit";
            refused.domain = domain;
            answer(refused);
            return true;
        }
        if (on_submitted) {
            on_submitted(job_id);
        }
        return true;
    };

    bcfg.async_tool_call = [this, submit_tool_job](const broker::CallerContext& caller, const std::string& tool_name,
                                                   const broker::JsonValue& args,
                                                   broker::BrokerConfig::AsyncToolAnswer answer) -> bool {
        std::optional<AsyncMcpToolPlan> plan;
        if (async_mcp_planner_) plan = async_mcp_planner_(caller, tool_name, args);
        if (!plan && outside_bus_) {
            std::optional<broker::BrokerInfraResult> immediate;
            plan = outside_bus_->plan_outside_send(caller, tool_name, args, &immediate);
            if (immediate.has_value()) {
                answer(*immediate);
                return true;
            }
        }
        if (!plan && outbound_tools_) plan = plan_outbound_tool(outbound_tools_, caller, tool_name, args);
        return submit_tool_job(caller, tool_name, std::move(plan), std::move(answer));
    };
    bcfg.run_off_loop = [submit_tool_job](const broker::CallerContext& caller, const std::string& tool_name,
                                          broker::BrokerConfig::ToolWork work,
                                          broker::BrokerConfig::AsyncToolAnswer answer) -> bool {
        AsyncMcpToolPlan plan;
        plan.work = std::move(work.run);
        plan.timeout_ms = work.limit_ms;
        plan.timed_out = std::move(work.timed_out);
        plan.few_at_once = true;
        return submit_tool_job(caller, tool_name, std::move(plan), std::move(answer));
    };
    configure_house(bcfg);

    const auto tab_settings = [this](std::uint64_t id) -> std::optional<std::pair<std::string, std::string>> {
        const auto* snap = drivers_ ? drivers_->session(std::to_string(id)) : nullptr;
        if (snap == nullptr) return std::nullopt;
        return std::make_pair(snap->config.model, snap->config.effort);
    };
    auto duty = std::make_unique<broker::BusDutyHost>(*bus_, *bus_clock_, tab_settings,
        [this](const std::string& caller, const std::string& asked) { return who(caller, asked); },
        [this](std::uint64_t id) { return held_by_driver(id); });
    duty->set_ledger_fill([this](const std::string& ai, std::uint64_t session, broker::LedgerView& view) {
        fill_ledger(ai, session, view);
    });
    bcfg.duty_host = duty.get();
    bcfg.peer_bus_host = duty.get();
    duty_host_ = std::move(duty);
    session_tools_ = std::make_unique<broker::BusSessionTools>(
        *bus_, tab_settings,
        broker::BusSessionTools::Names{
            [this](std::uint64_t session, const std::string& name) {
                const auto kept = store_->transact([&](store::Transaction& tx) {
                    return tx.put(sync::kKindSessionName, std::to_string(session), str_to_bytes(name));
                });
                return kept.is_ok() ? std::string() : kept.message();
            },
            [this](std::uint64_t session) { return sync::read_session_name(*store_, std::to_string(session)); }},
        [this](const broker::CallerContext& caller, const std::string& name) { return ask_admin_start(caller.ai_name, name); },
        [this](const broker::CallerContext& caller, const std::string& name) { return ask_admin_restart(caller.ai_name, name); });
    bcfg.session_tools = session_tools_.get();
    bcfg.async_nova_bridge = [this](const broker::CallerContext& caller,
                                    const std::string& tool_name,
                                    broker::NovaBridgePreparedCall prep,
                                    broker::BrokerConfig::AsyncToolAnswer answer) -> bool {
        if (!walled_runner_) return false;
        if (bus_ && bus_->stopped(bus::ascii_lower(caller.ai_name))) {
            if (const auto jobs = shared_async_jobs()) jobs->on_ai_stopped(caller.ai_name);
        }

        // No credential of the server's enters a seat's wall: a helper there runs with the seat's own HOME and files, and
        // those can choose what it starts. So a helper that needs one is the server's own run, as every one was in v1: outside
        // the seat's wall, with the login's HOME, in a directory no seat writes. Who may ask for what was decided before
        // (ssh_github.cpp, registry_tool.cpp: v1's rules, reading for all and writing by the grant). A sub-agent asks as its
        // AI, but starts no play: a play runs files of the directory it is told, and those are any sub-agent's to write.
        const bool credentialed = !prep.secret_env.empty();
        if (credentialed && caller.is_child && tool_name == "nexus_fleet" && prep.action != "rented") {
            for (auto& [k, v] : prep.secret_env) vault::wipe_memory(v.data(), v.size());
            broker::BrokerInfraResult no;
            no.refused = true;
            no.text = "nexus_fleet: a play is the AI's own to run, not a sub-agent's: ask the AI that started you";
            no.capability = prep.capability;
            no.target = prep.target;
            no.action = prep.action;
            no.domain = prep.domain;
            answer(no);
            return true;
        }

        WalledRunRequest wreq;
        wreq.caller_ai = caller.ai_name;
        wreq.conn = active_async_conn_;
        wreq.tool_name = tool_name;
        wreq.mode = WalledRunMode::PinnedHelper;
        wreq.helper_name = prep.helper_name;
        wreq.argv = prep.argv_after_bin;
        if (!prep.working_directory.empty()) {
            wreq.working_directory = prep.working_directory;
        }
        if (credentialed) {
            // Where no seat writes: git takes programs to run from the .git/config it finds. v1's was the sprint service's own.
            wreq.working_directory = helper_run_dir();
            wreq.server_helper = true;
        }
        wreq.pinned_helper_net_tcp = prep.net_tcp_ports;
        wreq.stdin_data = std::move(prep.stdin_data);
        wreq.check_before_start = std::move(prep.check_before_start);
        if (tool_name == "nexus_fleet" && credentialed && !caller.is_child && broker::fleet_reads_record(prep.action)) {
            // A play reaches its hosts with the login's agent (v1's commandEnv). The verbs that reach none do not get it:
            // they run in the project, where a sub-agent writes.
            wreq.admin_login_env = {"SSH_AUTH_SOCK"};
        }
        for (const std::string& kv : prep.clean_env) {
            // Each run has its own: the wall's for a seat, the login's for the admin (the broker knows neither).
            if (kv.rfind("HOME=", 0) == 0 || kv.rfind("TMPDIR=", 0) == 0) {
                continue;
            }
            wreq.server_env.push_back(kv);
        }
        if (!prep.secret_env.empty()) {
            // Handed to the run at its start (walled_runner.h): kept in wiped memory while it waits for a worker.
            auto held = std::make_shared<std::vector<std::pair<std::string, vault::SecretBytes>>>();
            for (auto& [k, v] : prep.secret_env) {
                wreq.secret_names.push_back(k);
                held->emplace_back(k, vault::SecretBytes(v));
                if (!v.empty()) vault::wipe_memory(v.data(), v.size());
                v.clear();
            }
            wreq.fetch_secrets = [held](std::vector<std::pair<std::string, vault::SecretBytes>>& out) -> Status {
                out = std::move(*held);
                held->clear();
                return Status{};
            };
        }
        prep.secret_env.clear();
        // The runner redacts the output by the secrets it was handed, so the plan's own copies go now.
        for (std::string& kv : prep.registry_plan.env) {
            if (kv.rfind("NOVA_PG_PASSWORD=", 0) == 0 || kv.rfind("NOVA_PG_DSN=", 0) == 0) {
                vault::wipe_memory(kv.data(), kv.size());
                kv.clear();
            }
        }
        wreq.timeout_ms = prep.timeout_seconds == 0ULL
                              ? 0ULL
                              : (prep.timeout_seconds <= UINT64_MAX / 1000ULL
                                     ? (prep.timeout_seconds * 1000ULL)
                                     : UINT64_MAX);

        auto shared_prep = std::make_shared<broker::NovaBridgePreparedCall>(std::move(prep));
        const auto run = [this, shared_prep, answer](WalledRunRequest call) {
            const Status st = walled_runner_->submit(
                std::move(call),
                [shared_prep, answer](WalledRunResult wres) mutable {
                    if (wres.stopped || wres.cancelled) {
                        broker::BrokerInfraResult cancelled_res;
                        cancelled_res.ok = false;
                        cancelled_res.refused = false;
                        cancelled_res.text = wres.error.empty()
                                                 ? (wres.stopped ? "STOPPED: AI seat was stopped" : "CANCELLED")
                                                 : wres.error;
                        cancelled_res.capability = shared_prep->capability;
                        cancelled_res.target = shared_prep->target;
                        cancelled_res.action = shared_prep->action;
                        cancelled_res.domain = shared_prep->domain;
                        cancelled_res.key_names = shared_prep->key_names;
                        answer(cancelled_res);
                        return;
                    }
                    broker::CommandOutput out;
                    if (!wres.launched && !wres.timed_out) {
                        out.spawn_error = wres.error.empty() ? "failed to launch helper" : wres.error;
                    }
                    out.timed_out = wres.timed_out;
                    out.exit_code = wres.timed_out ? -1 : (wres.signaled ? (128 + wres.exit_code) : wres.exit_code);
                    out.stdout_text = std::move(wres.stdout_text);
                    out.stderr_text = std::move(wres.stderr_text);
                    answer(broker::finish_nova_bridge_call(*shared_prep, out));
                });
            if (!st.ok()) {
                broker::CommandOutput fail_out;
                fail_out.spawn_error = st.what;
                answer(broker::finish_nova_bridge_call(*shared_prep, fail_out));
            }
        };
        if (shared_prep->first_argv.empty()) {
            run(std::move(wreq));
            return true;
        }
        WalledRunRequest first;
        first.caller_ai = wreq.caller_ai;
        first.conn = wreq.conn;
        first.tool_name = wreq.tool_name;
        first.mode = wreq.mode;
        first.helper_name = wreq.helper_name;
        first.argv = shared_prep->first_argv;
        first.working_directory = wreq.working_directory;
        first.server_env = wreq.server_env;
        first.timeout_ms = 60'000;
        const auto then = std::make_shared<WalledRunRequest>(std::move(wreq));
        const Status opened = walled_runner_->submit(std::move(first), [this, run, then, shared_prep, answer](WalledRunResult r) {
            // An AI stopped, or a call given up, starts nothing more. Any other failure is the second run's to say.
            if (r.stopped || r.cancelled || !walled_runner_) {
                broker::BrokerInfraResult ended;
                ended.text = r.stopped ? "STOPPED: AI seat was stopped" : "CANCELLED";
                ended.capability = shared_prep->capability;
                ended.target = shared_prep->target;
                ended.action = shared_prep->action;
                ended.domain = shared_prep->domain;
                answer(ended);
                return;
            }
            run(std::move(*then));
        });
        if (!opened.ok()) run(std::move(*then));
        return true;
    };

    const auto outside_service_secret = bcfg.service_secret;
    const auto outside_dir = bcfg.directory;
    broker_ = std::make_unique<broker::McpServer>(std::move(bcfg));
    open_job_sweeps();
    open_outside_bus(outside_dir, outside_service_secret);

    if (const auto first = store_->first_snapshot(); !first.is_ok())
        std::fprintf(stderr, "nexus-server: the store's first snapshot was not taken: %s\n", first.message().c_str());
    note_roster_aside(loaded.notices);
    announce_roster_aside();
    handed_over_ = false;
    open_ = true;
    if (outside_bus_) outside_bus_->start();
    return Status{};
}

// v1 (tools/capabilities/registry.go): the registry's address from the server's nova-registry.json, else the control node
// on this machine, and its password from the server's own secrets by the name given there.
bool UnifiedServerEngine::registry_access(std::vector<std::string>& env, std::shared_ptr<vault::SecretBytes>& password,
                                          std::string& private_dir, std::string& why) {
    broker::FleetRegistryAddress reg;
    if (!broker::read_fleet_registry_address(cfg_.state_dir + "/nexus-config/nova-registry.json", reg, why)) return false;
    env = {"NOVA_PG_DSN=" + reg.dsn};
    auto secret = std::make_shared<vault::SecretBytes>();
    if (vault_ && vault_->unwrap_secret("server", "server", reg.password_secret, server_pq_id_, *secret).ok()) {
        password = std::move(secret);
        private_dir = cfg_.state_dir + "/broker/registry";
    }
    return true;
}

bool UnifiedServerEngine::outside_bus_live_allowed() const {
    const std::uint64_t drain_now = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    if (!open_ || import_held_ || handed_over_ || upgrade_drain_.draining(drain_now) || !cfg_.day1_bridge_nova_clis) {
        return false;
    }
    if (cfg_.outside_bus_test_helpers.has_value()) {
        return !cfg_.outside_bus_test_helpers->nova_bus_bin.empty();
    }
#if defined(__APPLE__)
    std::string self;
    if (!core::platform::self_path(self).ok() || self.empty()) return false;
    std::string pw_home;
    struct passwd pw_buf{};
    struct passwd* pw = nullptr;
    char buf[4096];
    if (::getpwuid_r(::getuid(), &pw_buf, buf, sizeof(buf), &pw) == 0 && pw != nullptr &&
        pw->pw_dir != nullptr && pw->pw_dir[0] == '/') {
        pw_home = pw->pw_dir;
    } else {
        pw_home = cfg_.login_home;
    }
    if (pw_home.empty() || pw_home[0] != '/') return false;

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path exe_path = fs::canonical(fs::path(self), ec);
    if (ec) return false;
    const fs::path bundle_path = exe_path.parent_path().parent_path().parent_path();
    bool installed_bundle = false;
    for (const fs::path& apps : {fs::path(pw_home) / "Applications", fs::path("/Applications")}) {
        std::error_code eq_ec;
        if (fs::equivalent(apps / "Nexus.app", bundle_path, eq_ec) && !eq_ec) {
            installed_bundle = true;
            break;
        }
    }
    if (!installed_bundle) return false;

    std::error_code st_ec, own_ec, same_ec;
    const fs::path state_real = fs::canonical(fs::path(cfg_.state_dir), st_ec);
    const fs::path own_real = fs::canonical(fs::path(pw_home) / ".nexus-v2", own_ec);
    if (st_ec || own_ec) return false;
    return fs::equivalent(state_real, own_real, same_ec) && !same_ec;
#else
    return false;
#endif
}

void UnifiedServerEngine::open_outside_bus(const broker::BrokerDirectory& dir,
                                           const std::function<std::string(std::string_view)>& service_secret) {
    if (!bus_ || !outside_bridge_) return;
    OutsideBusRuntime::Config c;
    c.state_dir = cfg_.state_dir;
    c.login_home = cfg_.login_home;
    c.nova_bin_dir = cfg_.nova_bin_dir;
    c.test_helpers = cfg_.outside_bus_test_helpers;
    c.connection = [this] { return default_async_conn_; };
    c.live_allowed = [this] { return outside_bus_live_allowed(); };
    c.now_ms = [clk = bus_clock_]() -> std::uint64_t { return clk != nullptr ? clk->now_ms() : 0ULL; };
    c.steady_ms = [this]() -> std::uint64_t {
        if (cfg_.clock_override != nullptr && bus_clock_ != nullptr) return bus_clock_->now_ms();
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    };
    c.local_ais = [this] { return roster_ais_; };
    c.local_harnesses_lower = [this] {
        std::map<std::string, std::string> out;
        if (!drivers_) return out;
        for (const auto& sid : drivers_->session_ids()) {
            const auto* snap = drivers_->session(sid);
            if (snap == nullptr || snap->config.ai_name.empty()) continue;
            const std::string low = bus::ascii_lower(snap->config.ai_name);
            if (out.count(low) == 0) {
                out[low] = bus::ascii_lower(drivers::harness_name(snap->config.harness));
            }
        }
        return out;
    };
    c.service_secret = service_secret;

    if (!cfg_.outside_bus_test_helpers.has_value() || cfg_.fleet_registry_runner_override != nullptr) {
        std::shared_ptr<broker::ProcessRunner> registry_runner = cfg_.fleet_registry_runner_override;
        if (!registry_runner) registry_runner = std::make_shared<broker::HostProcessRunner>();
        broker::BrokerDirectory where = dir;
        if (!cfg_.nova_bin_dir.empty()) where.nova_bin_dir = cfg_.nova_bin_dir;
        c.prepare_registry_read = [this, registry_runner, where](std::string& why)
            -> std::function<bool(std::string&, std::string&)> {
            std::vector<std::string> env;
            std::shared_ptr<vault::SecretBytes> password;
            std::string private_dir;
            if (!registry_access(env, password, private_dir, why)) return {};
            const auto spec = std::make_shared<broker::CommandSpec>();
            broker::CallerContext server;
            server.ai_name = "server";
            int seconds = 0;
            const bool planned = broker::fleet_registry_read_spec(server, where, env, *spec, seconds, why, "friend");
            std::error_code ec;
            if (planned && !cfg_.fleet_registry_runner_override && !std::filesystem::exists(spec->program, ec)) {
                why = "there is no " + spec->program;
                return {};
            }
            if (!planned) return {};
            seconds = std::min(seconds, 5);
            return [spec, seconds, registry_runner, password, private_dir](std::string& answer, std::string& rwhy) {
                broker::CommandOutput out =
                    run_registry_read(*registry_runner, *spec, seconds, password.get(), private_dir);
                if (!out.spawn_error.empty() || out.timed_out || out.truncated || out.exit_code != 0) {
                    rwhy = !out.spawn_error.empty() ? out.spawn_error
                           : out.timed_out          ? "nova-config did not answer in time"
                           : out.truncated          ? "nova-config's answer was too long"
                                                    : "nova-config ended with " + std::to_string(out.exit_code);
                    return false;
                }
                answer = std::move(out.stdout_text);
                return true;
            };
        };
    }
    c.ensure_ai_session = [this](const std::string& ai) -> bool {
        if (!bus_) return false;
        std::uint64_t sid = 0;
        if (!bus_->open_session(ai, sid, "main", "local", true).ok || sid == 0) return false;
        if (drivers_) (void)provision_window_sessions();
        return true;
    };
    c.wake_refusal = [this](const std::string&, std::uint64_t session_id) -> std::string {
        if (!drivers_ || session_id == 0) return {};
        const std::string sid = std::to_string(session_id);
        const auto* snap = drivers_->session(sid);
        if ((snap != nullptr && snap->sign_in_held) || drivers_->start_is_refused(sid)) {
            return "Sign in to the recipient's account to receive this message.";
        }
        return {};
    };
    c.log = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); };
    outside_bus_ = std::make_unique<OutsideBusRuntime>(*bus_, *outside_bridge_, shared_async_jobs(), std::move(c));
}

// git for every AI (git_grant.h): what each start's git is given, and the way a walled one reaches the git hosts.
void UnifiedServerEngine::open_git_grant(const PlatformWallEnforcer* wall, const broker::BrokerDirectory& dir,
                                         const std::string& login_home) {
    GitGrant::Config c;
    c.state_dir = cfg_.state_dir;
    c.login_home = login_home;
#if defined(__linux__)
    if (wall != nullptr) c.connect_program = wall->resolve_wall_exec_bin(nullptr);
#else
    (void)wall;
#endif
    c.descriptor_limit = open_file_soft_limit();
    c.connection = [this] { return default_async_conn_; };
    c.now_ms = [clk = bus_clock_]() -> std::uint64_t { return clk != nullptr ? clk->now_ms() : 0ULL; };
    c.log = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); };
    if (!cfg_.outside_bus_test_helpers.has_value() || cfg_.fleet_registry_runner_override != nullptr) {
        std::shared_ptr<broker::ProcessRunner> registry_runner = cfg_.fleet_registry_runner_override;
        if (!registry_runner) registry_runner = std::make_shared<broker::HostProcessRunner>();
        broker::BrokerDirectory where = dir;
        if (!cfg_.nova_bin_dir.empty()) where.nova_bin_dir = cfg_.nova_bin_dir;
        c.registry = [this, registry_runner, where](std::string& why) -> GitRows::Read {
            std::vector<std::string> env;
            std::shared_ptr<vault::SecretBytes> password;
            std::string private_dir;
            if (!registry_access(env, password, private_dir, why)) return {};
            const auto spec = std::make_shared<broker::CommandSpec>();
            broker::CallerContext server;
            server.ai_name = "server";
            int seconds = 0;
            const bool planned = broker::fleet_registry_read_spec(server, where, env, *spec, seconds, why, "friend");
            std::error_code ec;
            if (planned && !cfg_.fleet_registry_runner_override && !std::filesystem::exists(spec->program, ec)) {
                why = "there is no " + spec->program;
                return {};
            }
            if (!planned) return {};
            seconds = std::min(seconds, 5);  // a stop waits for it, and core gives one 10 s; the last rows serve
            return [spec, seconds, registry_runner, password, private_dir](std::string& answer, std::string& rwhy) {
                broker::CommandOutput out =
                    run_registry_read(*registry_runner, *spec, seconds, password.get(), private_dir);
                if (!out.spawn_error.empty() || out.timed_out || out.truncated || out.exit_code != 0) {
                    rwhy = !out.spawn_error.empty() ? out.spawn_error
                           : out.timed_out          ? "nova-config did not answer in time"
                           : out.truncated          ? "nova-config's answer was too long"
                                                    : "nova-config ended with " + std::to_string(out.exit_code);
                    return false;
                }
                answer = std::move(out.stdout_text);
                return true;
            };
        };
    }
    git_grant_ = std::make_unique<GitGrant>(*walled_runner_, *async_jobs_, std::move(c));
    if (const Status st = git_grant_->open(); !st.ok()) {
        std::fprintf(stderr, "nexus engine: no walled AI's git reaches a git host: %s\n", st.what.c_str());
    }
    drivers_->set_git_settings_source([this](const drivers::SessionConfig& scfg, bool admin, bool look, drivers::GitSettings& out) {
        const Status st = git_grant_ != nullptr ? git_grant_->settings(scfg.ai_name, admin, scfg.harness == drivers::Harness::Claude, out, look)
                                                    : Status{};
        return st.ok() ? drivers::Status::ok() : drivers::Status::refused(st.what);
    });
}

std::size_t UnifiedServerEngine::deliver_pending_ended_work_notices() {
    if (!ended_work_ || !bus_) return 0;
    std::size_t delivered = 0;
    const auto all_sessions = ended_work_->all();
    const auto all_jobs = job_mgr_ ? job_mgr_->list() : std::vector<jobs::JobRecord>{};
    for (const auto& st : all_sessions) {
        if (st.pending_lines.empty() && st.updates.empty() && st.later_updates.empty()) continue;
        std::uint64_t notice_id = 0;
        std::string block;
        bool has_notice = false;
        if (!ended_work_->write_notice(st.session_id, notice_id, block, has_notice).ok() || !has_notice) {
            continue;
        }
        // Resolve recipient AI: prefer st.session_id directly, falling back to the submitting job's principal.
        std::string target_ai = st.session_id;
        bus::SendRequest req;
        req.from_ai = "system";
        req.to = target_ai;
        req.subject = "ended-work:" + st.session_id;
        req.body = block;
        auto rc = bus_->send(req);
        if (!rc.status.ok) {
            for (const auto& jr : all_jobs) {
                if (jr.session_id == st.session_id && !jr.principal.empty() && jr.principal != target_ai) {
                    req.to = jr.principal;
                    rc = bus_->send(req);
                    if (rc.status.ok) break;
                }
            }
        }
        if (rc.status.ok) {
            const Status ma = ended_work_->mark_pipe_arrived(st.session_id);
            if (!ma.ok()) {
                std::fprintf(stderr, "nexus engine: mark_pipe_arrived failed for %s: %s\n",
                             st.session_id.c_str(), ma.what.c_str());
            }
            const Status cn = ended_work_->confirm_notice(st.session_id, notice_id);
            if (!cn.ok()) {
                std::fprintf(stderr, "nexus engine: confirm_notice failed for %s (%llu): %s\n",
                             st.session_id.c_str(), static_cast<unsigned long long>(notice_id), cn.what.c_str());
            }
            ++delivered;
        }
    }
    return delivered;
}

// A notice that found nobody to tell waits for a new session (or a new failure): the markers are not read again on
// every tick meanwhile.
void UnifiedServerEngine::retry_failed_login_seed_notice() {
    if (!pending_failed_login_seeds_ || !drivers_) return;
    std::vector<std::string> now = drivers_->session_ids();
    if (seed_notice_tried_with_ == now) return;
    (void)announce_failed_login_seeds();
    seed_notice_tried_with_ = std::move(now);
}

// Each AI that works outside <state>/work, by its sessions' own directory as provisioned: its home (the roster's), by its
// real path. An AI whose sessions disagree has the one of its continuing session.
namespace {

// The account whose login an earlier start of the server, or the import, copied to `ai`'s home for `harness`
// (<state>/migration/login-seeded/<account>: the AI's name on the first line), or empty.
std::string seeded_account(const std::string& state_dir, const std::string& ai, const std::vector<std::string>& accounts) {
    for (const std::string& account : accounts) {
        if (roster_name_unsafe(account)) continue;
        std::ifstream in(state_dir + "/migration/login-seeded/" + account, std::ios::binary);
        std::string line;
        if (in && std::getline(in, line) && line == ai) return account;
    }
    return {};
}

}  // namespace

// What tab_start_refusal judges by, and for each AI's home of a harness that reads its login there, the account that home
// is for: kept from the first open that had the AI (the account whose login was copied there, else its main session's,
// its default, or an open tab's), so a default changed in ais.json later never puts another account's name on the login
// that is there. An account that is the AI's no more gives up the home: as in v1, where the next account has its own, the
// AI signs in again. Its home is set aside whole, by name, and never while a driver handed over may run in it.
Status UnifiedServerEngine::fill_launch_roster(const ConfiguredRoster& loaded, const DriverBinaries& programs,
                                               bool cold_start) {
    LaunchRoster next;
    next.provider_of = loaded.provider_of;
    next.subscriptions = loaded.subscriptions;
    next.programs = programs;
    next.host_name = local_host_name();
    std::error_code whole;
    next.state_dir = std::filesystem::absolute(cfg_.state_dir, whole).lexically_normal().string();
    while (next.state_dir.size() > 1 && next.state_dir.back() == '/') next.state_dir.pop_back();
    next.incomplete = loaded.incomplete;
    next.machine = server_machine(cfg_.machine_name, next.host_name);
    const bus::BusState state = bus_->snapshot();
    const std::set<std::string> running = drivers_->seats_with_live_processes();
    std::map<std::string, std::string> changed;
    for (std::size_t i = 0; i < loaded.ais.size(); ++i) {
        const std::string& ai = loaded.ais[i];
        next.ais[ai] = {loaded.settings[i], loaded.account_lists[i], loaded.accounts[i]};
        // Its open tabs' configurations, the main one first.
        std::vector<const drivers::SessionConfig*> tabs;
        for (const auto& endpoint : state.sessions) {
            const auto* tab = drivers_->session(std::to_string(endpoint.id));
            if (endpoint.archived || endpoint.ai_name != ai || tab == nullptr || tab->config.ai_name != ai) continue;
            const auto main = state.continuing_sessions.find(endpoint.ai_uid);
            const bool is_main = main != state.continuing_sessions.end() && main->second == endpoint.id;
            tabs.insert(is_main ? tabs.begin() : tabs.end(), &tab->config);
        }
        for (const drivers::Harness harness :
             {drivers::Harness::Codex, drivers::Harness::Grok, drivers::Harness::Antigravity, drivers::Harness::Muse}) {
            const std::string name(drivers::harness_name(harness));
            std::vector<std::string> own;  // the AI's accounts of this harness
            for (const std::string& account : loaded.account_lists[i]) {
                const auto provider = loaded.provider_of.find(account);
                if (provider != loaded.provider_of.end() && provider->second == name) own.push_back(account);
            }
            const auto is_own = [&own](const std::string& account) {
                return std::find(own.begin(), own.end(), account) != own.end();
            };
            const std::string key = home_key(harness, ai);
            const auto kept = store_->get("roster", "home:" + key);
            const std::string was = kept ? std::string(kept->value.begin(), kept->value.end()) : std::string();
            if (loaded.incomplete && was.empty()) {
                const auto path = std::filesystem::path(cfg_.state_dir) / "harness" / name / ai;
                std::error_code error;
                if (std::filesystem::symlink_status(path, error).type() != std::filesystem::file_type::not_found) {
                    next.unconfirmed_homes.insert(key);
                    continue;
                }
            }
            if (!was.empty() && (is_own(was) || own.empty() || loaded.incomplete)) {
                next.home_account[key] = was;
                continue;
            }
            if (own.empty()) continue;
            if (!was.empty()) {
                const std::filesystem::path root = std::filesystem::path(cfg_.state_dir) / "harness" / name;
                std::error_code ec;
                if (std::filesystem::symlink_status(root / ai, ec).type() != std::filesystem::file_type::not_found) {
                    std::filesystem::path aside;
                    for (int n = 1; n < 1000; ++n) {
                        aside = root / (".aside-" + ai + "-" + was + (n == 1 ? "" : "-" + std::to_string(n)));
                        if (std::filesystem::symlink_status(aside, ec).type() == std::filesystem::file_type::not_found) break;
                    }
                    ec.clear();
                    // In an order any crash may cut: the conversations held there are let go, the home is renamed, and
                    // the new one, made in its place, makes the rename last. Only then does the record change.
                    std::string why = cold_start && running.count(ai) == 0 ? "" : "a driver of it may still run";
                    if (why.empty()) {
                        if (const auto gone = drivers_->forget_conversations(ai, harness, drivers::harness_home(next.state_dir, harness, ai)); !gone.is_ok()) why = gone.message();
                    }
                    if (why.empty()) {
                        std::filesystem::rename(root / ai, aside, ec);
                        if (ec) why = ec.message();
                    }
                    if (why.empty()) {
                        if (const auto made = core::platform::durable_make_directory((root / ai).string()); !made.ok()) why = made.what;
                    }
                    if (!why.empty()) {
                        std::fprintf(stderr, "nexus-server: %s's %s home still holds the login of %s, which is no longer "
                                             "its account; its tabs start once the server is started afresh and can set it aside: %s\n",
                                     ai.c_str(), name.c_str(), was.c_str(), why.c_str());
                        next.home_account[key] = was;
                        continue;
                    }
                    std::fprintf(stderr, "nexus-server: %s is no longer %s's account: its %s home is set aside as %s, and "
                                         "%s signs in again\n",
                                 was.c_str(), ai.c_str(), name.c_str(), aside.string().c_str(), ai.c_str());
                }
            }
            // Never one that has a home beside it already: its login is there, and one account has one home.
            own.erase(std::remove_if(own.begin(), own.end(), [&](const std::string& account) {
                std::error_code error;
                return std::filesystem::symlink_status(drivers::harness_home(cfg_.state_dir, harness, ai, account), error).type() !=
                       std::filesystem::file_type::not_found;
            }), own.end());
            std::string now = was.empty() ? seeded_account(cfg_.state_dir, ai, own) : std::string();
            for (const auto* tab : tabs) {
                if (now.empty() && tab->harness == harness && is_own(tab->account)) now = tab->account;
                if (tab == tabs.front() && now.empty() && is_own(loaded.accounts[i])) now = loaded.accounts[i];
            }
            if (now.empty() && is_own(loaded.accounts[i])) now = loaded.accounts[i];
            if (now.empty()) {  // nothing of it runs or ran on this harness yet, or all of it in homes of their own
                if (!was.empty()) changed[key].clear();
                continue;
            }
            next.home_account[key] = now;
            changed[key] = now;
        }
    }
    if (!changed.empty()) {
        const auto stored = store_->transact([&](store::Transaction& tx) {
            for (const auto& [key, account] : changed) {
                const auto st = account.empty() ? tx.erase("roster", "home:" + key) : tx.put("roster", "home:" + key, str_to_bytes(account));
                if (!st.is_ok()) return st;
            }
            return store::Status::ok();
        });
        if (!stored.is_ok()) return Status{Code::os, 0, "could not keep whose login each home holds: " + stored.message()};
    }
    launch_roster_ = std::move(next);
    return Status{};
}

// Every stored session still on the retired shared default, <state>/accounts/<account>, goes to its AI's own harness
// home: the wall refuses the shared one, so a second tab (which copied its first tab's settings) would never start
// again. A session with a turn open keeps its settings until the turn ends; false while one is left.
bool UnifiedServerEngine::move_legacy_account_homes() {
    std::error_code ec;
    const auto root = std::filesystem::absolute(cfg_.state_dir, ec);
    if (ec || !drivers_) return true;
    bool all = true;
    for (const std::string& id : drivers_->session_ids()) {
        const auto* stored = drivers_->session(id);
        if (stored == nullptr) continue;
        drivers::SessionConfig config = stored->config;
        if (config.ai_name.empty() || config.account.empty() || config.harness == drivers::Harness::Mock ||
            roster_name_unsafe(config.ai_name) ||
            config.account_home != (root / "accounts" / config.account).string()) {
            continue;
        }
        config.account_home = home_of_account(launch_roster_.state_dir, launch_roster_, config.harness, config.ai_name, config.account);
        const auto moved = drivers_->create_or_update_session(config);
        if (moved.is_ok()) continue;
        if (moved.code() == drivers::Status::Code::Conflict) {
            all = false;
            continue;
        }
        std::fprintf(stderr, "nexus-server: session %s of %s stays on its old account home: %s\n", id.c_str(),
                     config.ai_name.c_str(), moved.message().c_str());
    }
    return all;
}

std::size_t UnifiedServerEngine::announce_failed_login_seeds() {
    if (!store_ || !starlark_ || !drivers_ || cfg_.state_dir.empty() || cfg_.game_root().empty()) return 0;
    const std::filesystem::path ls_dir = std::filesystem::path(cfg_.state_dir) / "migration" / "login-seeded";
    std::error_code ec;
    if (!std::filesystem::exists(ls_dir, ec) || std::filesystem::is_symlink(ls_dir, ec) ||
        !std::filesystem::is_directory(ls_dir, ec)) {
        pending_failed_login_seeds_ = false;
        return 0;
    }
    struct FailedSeed {
        std::string account;
        std::string ai;
        std::string provider;
    };
    std::vector<FailedSeed> pending;
    for (const auto& ent : std::filesystem::directory_iterator(ls_dir, ec)) {
        if (ec) break;
        const auto st = ent.symlink_status(ec);
        if (ec || std::filesystem::is_symlink(st) || !std::filesystem::is_regular_file(st)) continue;
        const std::string acct = ent.path().filename().string();
        if (acct.empty() || store_->get("migration.seed_notice_told", acct).has_value()) continue;
        std::ifstream in(ent.path(), std::ios::in | std::ios::binary);
        if (!in) continue;
        std::string line;
        std::getline(in, line);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        constexpr std::string_view kPrefix = "failed\t";
        if (line.rfind(kPrefix, 0) != 0) continue;
        const std::string rest = line.substr(kPrefix.size());
        const std::size_t tab = rest.find('\t');
        const std::string ai = (tab == std::string::npos) ? rest : rest.substr(0, tab);
        const std::string prov = (tab == std::string::npos) ? std::string("vendor") : rest.substr(tab + 1);
        if (!ai.empty()) pending.push_back({acct, ai, prov});
    }
    if (pending.empty()) {
        pending_failed_login_seeds_ = false;
        return 0;
    }
    std::sort(pending.begin(), pending.end(), [](const FailedSeed& a, const FailedSeed& b) {
        if (a.account != b.account) return a.account < b.account;
        return a.ai < b.ai;
    });

    auto json_escape = [](std::string_view sv) {
        std::string out = "\"";
        for (unsigned char c : sv) {
            if (c == '\"' || c == '\\') {
                out.push_back('\\');
                out.push_back(static_cast<char>(c));
            } else if (c >= 0x20 && c != 0x7f) {
                out.push_back(static_cast<char>(c));
            }
        }
        out.push_back('\"');
        return out;
    };
    auto render_notice_text = [&](const std::vector<FailedSeed>& items) -> std::string {
        if (items.empty()) return {};
        std::string args = "[[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) args += ",";
            args += "{\"account\":" + json_escape(items[i].account) +
                    ",\"provider\":" + json_escape(items[i].provider) +
                    ",\"ai\":" + json_escape(items[i].ai) + "}";
        }
        args += "]]";
        const auto words = starlark_->call("scripts/views/session_labels.star", "login_seed_failed_notice", args);
        starlark::detail::JsonValue val;
        std::string why;
        if (words.ok && starlark::detail::parse_json(words.result_json, val, why)) {
            if (const auto* s = val.as_string()) return *s;
        }
        return {};
    };

    // 1) Record each failed seed into <state_dir>/migration/login-seed-notices.txt AT MOST ONCE, deduped by
    //    (account, ai) both in memory and durably in store_, even if no eligible session is live yet.
    const std::filesystem::path receipt_path =
        std::filesystem::path(cfg_.state_dir) / "migration" / "login-seed-notices.txt";
    std::vector<std::string> newly_logged_keys;
    for (const auto& f : pending) {
        const std::pair<std::string, std::string> mem_key{f.account, f.ai};
        const std::string store_key = f.account + "\t" + f.ai;
        if (logged_failed_seed_notices_.count(mem_key) > 0 ||
            store_->get("migration.seed_notice_logged", store_key).has_value()) {
            logged_failed_seed_notices_.insert(mem_key);
            continue;
        }
        const std::string one_text = render_notice_text({f});
        if (one_text.empty()) continue;
        if (!std::filesystem::is_symlink(receipt_path, ec)) {
            std::ofstream rout(receipt_path, std::ios::out | std::ios::app | std::ios::binary);
            if (rout) {
                rout << one_text << "\n";
                rout.close();
#if !defined(_WIN32)
                (void)::chmod(receipt_path.c_str(), 0600);
#endif
                logged_failed_seed_notices_.insert(mem_key);
                newly_logged_keys.push_back(store_key);
            }
        }
    }
    if (!newly_logged_keys.empty()) {
        (void)store_->transact([&](store::Transaction& tx) -> store::Status {
            for (const std::string& k : newly_logged_keys) {
                if (auto ps = tx.put("migration.seed_notice_logged", k, str_to_bytes("1")); !ps.is_ok()) return ps;
            }
            return store::Status::ok();
        });
    }

    // 2) Deliver ONLY to the failed AI's own session or an admin session — NEVER to other non-admin AIs.
    //    If neither the failed AI nor an admin is live, hold pending_failed_login_seeds_ = true until one opens.
    std::vector<std::pair<std::string, std::vector<std::size_t>>> session_deliveries;
    for (const std::string& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr) continue;
        const bool is_adm = seat_is_admin(snap->config.ai_name);
        std::vector<std::size_t> matched_idxs;
        for (std::size_t i = 0; i < pending.size(); ++i) {
            if (is_adm || snap->config.ai_name == pending[i].ai) {
                matched_idxs.push_back(i);
            }
        }
        if (!matched_idxs.empty()) {
            session_deliveries.emplace_back(sid, std::move(matched_idxs));
        }
    }
    if (session_deliveries.empty()) {
        pending_failed_login_seeds_ = true;
        return 0;
    }

    std::size_t told = 0;
    std::set<std::size_t> delivered_idxs;
    for (const auto& [sid, idxs] : session_deliveries) {
        std::vector<FailedSeed> items;
        items.reserve(idxs.size());
        for (std::size_t idx : idxs) items.push_back(pending[idx]);
        const std::string text = render_notice_text(items);
        if (text.empty()) continue;
        if (drivers_->append_mid_turn_notice(sid, text).is_ok()) {
            ++told;
            for (std::size_t idx : idxs) delivered_idxs.insert(idx);
        }
    }

    if (!delivered_idxs.empty()) {
        (void)store_->transact([&](store::Transaction& tx) -> store::Status {
            for (std::size_t idx : delivered_idxs) {
                if (auto ps = tx.put("migration.seed_notice_told", pending[idx].account, str_to_bytes("1"));
                    !ps.is_ok()) {
                    return ps;
                }
            }
            return store::Status::ok();
        });
    }
    pending_failed_login_seeds_ = (delivered_idxs.size() < pending.size());
    return told;
}


void UnifiedServerEngine::note_roster_aside(const std::vector<std::string>& notices) {
    // A line already shown this open is not shown again. A reload that finds the same damage
    // adds nothing, and a tab that opens later is not a new occasion.
    std::vector<std::string> fresh;
    fresh.reserve(notices.size());
    for (const std::string& line : notices) {
        if (std::find(roster_aside_shown_.begin(), roster_aside_shown_.end(), line) != roster_aside_shown_.end()) {
            continue;
        }
        if (std::find(fresh.begin(), fresh.end(), line) != fresh.end()) continue;
        fresh.push_back(line);
    }
    roster_aside_pending_ = std::move(fresh);
}

std::string UnifiedServerEngine::roster_aside_target() const {
    if (!drivers_) return {};
    const auto kept = [&](const std::string& ai) {
        return std::find(roster_ais_.begin(), roster_ais_.end(), ai) != roster_ais_.end();
    };
    // A closed tab is nobody's to read.
    const auto session_of = [&](const std::string& sid, const std::string& ai) {
        const auto* snap = drivers_->session(sid);
        return snap != nullptr && snap->config.ai_name == ai && drivers_->tab_is_open(sid);
    };
    const auto primary_sid = [&](const std::string& ai) -> std::string {
        if (!store_) return {};
        const auto rec = store_->get("roster", "primary:" + ai);
        if (!rec) return {};
        const std::string sid = bytes_to_str(rec->value);
        return session_of(sid, ai) ? sid : std::string{};
    };

    // The window restores l6-roster-selection.bin onto the tab it shows. Dashboard
    // (no AI) is not a conversation. A session that is gone still leaves that AI's
    // tab on its primary session.
    std::string sel_path = cfg_.roster_selection_path;
    if (sel_path.empty() && !cfg_.state_dir.empty()) sel_path = cfg_.state_dir + "/l6-roster-selection.bin";
    if (!sel_path.empty()) {
        RosterSelection sel(sel_path);
        if (sel.load().ok() && !sel.shown_ai().empty() && kept(sel.shown_ai())) {
            const std::string sid = std::to_string(sel.shown_session());
            if (session_of(sid, sel.shown_ai())) return sid;
            if (const std::string primary = primary_sid(sel.shown_ai()); !primary.empty()) return primary;
        }
    }

    // No saved conversation: the primary session of the first AI tab. The strip is the
    // primary: records, in the order tab-order.txt keeps, otherwise the store's order.
    if (store_) {
        std::vector<std::string> names;
        for (const auto& rec : store_->list("roster", "primary:")) {
            constexpr std::string_view prefix = "primary:";
            if (rec.key.size() <= prefix.size() || rec.key.compare(0, prefix.size(), prefix) != 0) continue;
            const std::string ai = rec.key.substr(prefix.size());
            if (kept(ai)) names.push_back(ai);
        }
        if (!names.empty()) {
            std::string order_path;
            if (!cfg_.roster_selection_path.empty()) {
                order_path = (std::filesystem::path(cfg_.roster_selection_path).parent_path() / "tab-order.txt").string();
            } else if (!cfg_.state_dir.empty()) {
                order_path = cfg_.state_dir + "/tab-order.txt";
            }
            if (!order_path.empty()) {
                TabOrder order(order_path);
                (void)order.load();
                std::vector<window::TabState> tabs;
                tabs.reserve(names.size());
                for (const auto& name : names) {
                    window::TabState tab;
                    tab.title = name;
                    tabs.push_back(std::move(tab));
                }
                order.arrange(tabs);
                names.clear();
                for (const auto& tab : tabs) names.push_back(tab.title);
            }
            for (const auto& ai : names) {
                if (const std::string sid = primary_sid(ai); !sid.empty()) return sid;
            }
        }
    }

    // Nothing published for the window yet: an admin's tab, or else the first AI's, or else any that is open.
    const std::string first = roster_ais_.empty() ? std::string() : roster_ais_.front();
    std::string of_first, of_any;
    for (const std::string& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr || !kept(snap->config.ai_name) || !drivers_->tab_is_open(sid)) continue;
        if (seat_is_admin(snap->config.ai_name)) return sid;
        if (of_first.empty() && snap->config.ai_name == first) of_first = sid;
        if (of_any.empty()) of_any = sid;
    }
    return of_first.empty() ? of_any : of_first;
}

void UnifiedServerEngine::announce_roster_aside() {
    if (!drivers_ || roster_aside_pending_.empty()) return;
    const std::string sid = roster_aside_target();
    if (sid.empty()) return;
    while (!roster_aside_pending_.empty()) {
        const std::string line = roster_aside_pending_.front();
        if (std::find(roster_aside_shown_.begin(), roster_aside_shown_.end(), line) != roster_aside_shown_.end()) {
            roster_aside_pending_.erase(roster_aside_pending_.begin());
            continue;
        }
        if (!drivers_->append_mid_turn_notice(sid, line).is_ok()) return;
        roster_aside_shown_.push_back(line);
        roster_aside_pending_.erase(roster_aside_pending_.begin());
    }
}

std::size_t UnifiedServerEngine::announce_bus_set_aside() {
    // No conversation yet: nothing to tell into, and no store read on this tick.
    if (!bus_ || !starlark_ || !drivers_ || drivers_->session_ids().empty()) return 0;
    // Owed notices are durable (bus.aside_owed, written by the moving commit): a restart, or a wait for a first
    // session, keeps them. They are erased only after the notice is saved: at worst one repeated notice.
    const std::vector<bus::SetAsideMove> owed = bus_->owed_set_aside_notices();
    if (owed.empty()) return 0;
    const auto targets = set_aside_notice_sessions(
        *drivers_, bus_->snapshot(), [this](const std::string& ai) { return seat_is_admin(ai); });
    if (targets.empty()) return 0;  // no conversation yet: told when one opens
    const auto words = starlark_->call("scripts/views/bus_notices.star", "set_aside_notice",
                                       set_aside_notice_args(owed));
    std::string text;
    starlark::detail::JsonValue value;
    std::string why;
    if (words.ok && starlark::detail::parse_json(words.result_json, value, why)) {
        if (const auto* t = value.as_string()) text = *t;
    }
    if (text.empty()) {
        if (!set_aside_words_missing_) std::fprintf(stderr, "nexus engine: missing set-aside notice words\n");
        set_aside_words_missing_ = true;
        return 0;
    }
    set_aside_words_missing_ = false;
    std::size_t told = 0;
    for (const auto& sid : targets) {
        if (drivers_->append_mid_turn_notice(sid, text).is_ok()) ++told;
    }
    if (told > 0) {
        if (const auto ts = bus_->told_set_aside(owed); !ts.ok) {
            std::fprintf(stderr, "nexus engine: set-aside notice told, not yet marked told: %s\n", ts.message.c_str());
        }
    }
    return told;
}

void UnifiedServerEngine::announce_store_log_damage() {
    if (store_log_damage_told_ || store_log_damage_notice_.empty() || !drivers_) return;
    const std::string sid = roster_aside_target();     // an open tab, the one the window shows first
    if (sid.empty()) return;
    if (!drivers_->append_mid_turn_notice(sid, store_log_damage_notice_).is_ok()) return;
    store_log_damage_told_ = true;
    // The line is stored now. Until here every open says it again, whatever ended the one before.
    if (const auto told = store_->notice_told(); !told.is_ok())
        std::fprintf(stderr, "nexus-server: the next start says this again: %s\n", told.message().c_str());
}

// Every commit is on the disk when it is made, so a job that does not hear its cancel, and is still joined by close() when
// core's time is up, loses nothing of the store's.
void UnifiedServerEngine::stop(const std::function<void(std::uint64_t)>& saving_login) {
    if (open_) {
        // After this fence a worker either abandons the connection or is counted through its last write.
        // Let the parent know before ending the drivers, while the save proceeds independently.
        stop_claude_renewals();
        static_assert(kRenewalWorstMs <= core::boot::kLoginSaveMaxMs);
        const auto left = claude_renewals_left_ms();
        if (saving_login) saving_login(left > kRenewalStopMs ? left : 0);    // 0: nothing is lost if it is killed now
        if (outside_bus_) outside_bus_->release_all();
        if (const auto jobs = shared_async_jobs()) jobs->shutdown(/*join=*/false);
        if (drivers_) drivers_->end_drivers();
    } else if (saving_login) {
        saving_login(0);    // it has handed over, or never opened
    }
    close();
}

void UnifiedServerEngine::close() {
    roster_files_present_ = false;
    roster_incomplete_ = false;
    roster_aside_pending_.clear();
    roster_aside_shown_.clear();
    server_guid_.clear();
    handed_over_ = false;
    open_ = false;
    stop_claude_renewals();
    if (seat_endpoints_) seat_endpoints_->shutdown();
    if (const auto jobs = shared_async_jobs()) jobs->shutdown();
    committed_loader_.reset();
    committed_conns_.clear();
    outside_bus_.reset();
    if (bus_) {
        bus_->set_outside_relay_fn({});
        bus_->set_bridge_refusal_log_fn({});
    }
    outside_bridge_.reset();
    outside_bridge_backend_.reset();
    project_shell_.reset();
    git_grant_.reset();
    walled_runner_.reset();
    {
        std::lock_guard<std::mutex> lock(pending_batch_mu_);
        pending_batch_results_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(async_conn_sessions_mu_);
        async_conn_sessions_.clear();
    }
    while (!windows_.empty()) detach_window(windows_.begin()->first);
    stop_sync_channel();
    secrets_.reset();
    terminals_.reset();     // ends every shell
    sign_ins_.reset();
    job_sweeps_.reset();
    broker_.reset();
    ui_layer_host_.reset();
    session_tools_.reset();
    duty_host_.reset();
    broker_timer_port_.reset();
    broker_redactor_.reset();
    board_host_.reset();
    starlark_.reset();
    starlark_caps_.reset();
    if (drivers_) drivers_->set_turn_rider({});
    friend_turns_.reset();
    friend_facts_.reset();
    friends_seeded_ = false;
    ai_facts_.reset();
    attention_.reset();
    picker_facts_.reset();
    cursor_.reset();
    bus_.reset();
    bus_wake_sink_.reset();
    bus_scanner_.reset();
    bus_backend_.reset();
    driver_polling_ = {};
    startup_replay_offered_ = false;
    // Reap owned children, leaving the manager available to refuse late starts.
    // Detached drivers belong to the handover.
    if (drivers_) drivers_->shutdown();
    claude_desk_.reset();
    seat_endpoints_.reset();
    {
        std::lock_guard<std::mutex> lock(driver_cred_mu_);
        driver_credentials_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(async_conn_child_mu_);
        async_conn_child_.clear();
    }
    driver_proc_host_ = nullptr;
    bus_clock_ = nullptr;
    owned_clock_.reset();

    plays_runner_.reset();
    git_engine_.reset();
    edges_redactor_.reset();
    job_mgr_.reset();
    wall_enforcer_.reset();
    reserve_pool_.reset();
    stored_owned_work_.reset();
    owned_ledger_.reset();
    timer_wheel_.reset();
    ended_work_.reset();
    jobs_reserve_store_.reset();
    jobs_owned_store_.reset();
    jobs_timer_store_.reset();
    jobs_record_store_.reset();
    jobs_ended_store_.reset();
    jobs_audit_.reset();
    jobs_audit_sink_.reset();
    jobs_clock_.reset();
    if (held_mgr_) {
        if (const Status status = held_mgr_->shutdown(); !status.ok()) {
            std::fprintf(stderr, "nexus engine: held shutdown failed: %s\n", status.what.c_str());
        }
        held_mgr_.reset();
    }

    if (vault_) vault_->set_secret_observer(nullptr);
    vault_.reset();
    if (shared_redactor_) shared_redactor_->clear();
    shared_redactor_.reset();
    {
        std::lock_guard<std::mutex> lock(driver_cred_mu_);
        driver_credentials_.clear();
    }
    active_reserves_.clear();
    recover_prompts_ = true;
    published_activity_.clear();
    published_stamp_.clear();
    transcript_log_.clear();
    if (store_) (void)store_->close();
}

namespace {

struct SlashRoute {
    std::string op;
    std::vector<std::string> args;
};

std::optional<SlashRoute> route_slash_command(starlark::StarlarkHost* host, std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n\f\v");
    if (first == std::string_view::npos || text[first] != '/') return SlashRoute{"prompt", {}};
    if (!host) return std::nullopt;
    namespace jl = starlark::detail;
    const auto result = host->call("scripts/views/workspace.star", "route_slash_command",
                                   "[" + jl::json_escape(text) + "]");
    jl::JsonValue value;
    std::string error;
    if (!result.ok || !jl::parse_json(result.result_json, value, error)) return std::nullopt;
    const auto* obj = value.as_object();
    if (!obj || !obj->count("op") || !obj->count("args")) return std::nullopt;
    const auto* op = obj->at("op").as_string();
    const auto* args = obj->at("args").as_array();
    if (!op || !args || args->size() > 2) return std::nullopt;
    SlashRoute route{*op, {}};
    for (const auto& arg : *args) {
        if (!arg.as_string()) return std::nullopt;
        route.args.push_back(*arg.as_string());
    }
    return route;
}

drivers::Status apply_slash_command(drivers::DriverSessionManager& drivers, bus::BusEngine& message_bus,
                                   const std::string& sid, const std::optional<SlashRoute>& route,
                                   std::uint64_t now_ms, std::uint64_t next_declaration) {
    if (route) {
        const auto& [op, args] = *route;
        if (op == "usage" && args.empty()) return drivers.submit_user_command(sid, "/usage");
        if ((op == "stop" || op == "restart") && args.empty()) {
            if (drivers.session(sid) == nullptr) return drivers::Status::not_found("unknown session: " + sid);
            const auto ai = bus::ascii_lower(drivers.session(sid)->config.ai_name);
            // A bus that cannot record the stop is said, and the drivers are stopped all the same.
            const auto stopped = message_bus.stop_by_person(ai);
            auto result = stopped.ok ? drivers::Status::ok() : drivers::Status::failed(stopped.message);
            if (op == "restart") {
                std::string answer;
                const auto restarted = drivers.restart_driver(sid, now_ms, &answer);
                if (!restarted.is_ok()) return restarted;
                const auto told = drivers.append_answer(sid, answer);
                return result.is_ok() ? told : result;
            }
            for (const auto& id : drivers.session_ids()) {
                if (bus::ascii_lower(drivers.session(id)->config.ai_name) != ai) continue;
                const auto status = drivers.blank_slate(id);
                if (!status.is_ok() && result.is_ok()) result = status;
            }
            return result;
        }
        if (op == "clear" && args.empty()) return drivers.clear_session_context(sid, next_declaration);
        if (op == "model") {
            return drivers.apply_model_effort_command(sid, true,
                args.empty() ? "" : args[0], args.size() == 2 ? args[1] : "");
        }
        if (op == "effort" && args.size() <= 1) {
            return drivers.apply_model_effort_command(sid, false, "", args.empty() ? "" : args[0]);
        }
        if (op == "notice" && args.size() == 1) return drivers.append_answer(sid, args[0]);
    }
    return drivers.append_answer(sid, "Slash command routing is unavailable");
}

}  // namespace

bool asks_for_sign_in(starlark::StarlarkHost* host, const std::string& text) {
    const auto route = route_slash_command(host, text);
    return route && route->op == "sign_in";
}

bool UnifiedWindowEngine::active_draft_is_slash_command() {
    const auto* tab = shell_.tab_strip().active_tab();
    if (!tab || tab->group != window::TabGroup::Ai || tab->session_id == 0) return false;
    const auto& draft = shell_.draft_for_session(tab->session_id);
    const auto route = route_slash_command(starlark_.get(), draft.text);
    return route && route->op != "prompt";
}

sync::Status UnifiedWindowEngine::submit_session_prompt(const std::string& sid, const std::string& prompt,
                                                        std::uint64_t* out_cmd_seq) {
    if (!open_ || !win_sync_ || awaiting_window_handover_) {
        return sync::Status::make(sync::Code::Closed, "window disconnected");
    }
    if (sid.empty() || sid.size() > sync::kMaxPromptSessionIdBytes ||
        prompt.empty() || prompt.size() > sync::kMaxPromptBytes) {
        return sync::Status::make(sync::Code::Refused, "invalid session or prompt length");
    }
    const auto payload = sync::encode_submit_prompt_payload({sid, prompt});
    return win_sync_->send_command(sync::kCmdSessionSubmitPrompt, payload, out_cmd_seq);
}

void UnifiedWindowEngine::window_restart_failed(const std::string& why) {
    std::fprintf(stderr, "nexus window: the restart failed: %s; this window goes on\n", why.c_str());
    const auto* tab = shell_.tab_strip().active_tab();
    if (!starlark_ || !tab || tab->session_id == 0) return;
    const auto line = starlark_->call("scripts/views/window_words.star", "restart_failed",
                                      "[" + starlark::detail::json_escape(why) + "]");
    starlark::detail::JsonValue value;
    std::string error;
    if (!line.ok || !starlark::detail::parse_json(line.result_json, value, error) || !value.as_string()) return;
    shell_.problem_lines().say(tab->session_id, *value.as_string());
}

// /quit and /restart window are the window's own: taken from the draft, and no message goes to the server or any AI.
bool UnifiedWindowEngine::take_window_command(std::uint64_t sid) {
    auto& typed = shell_.draft_for_session(sid);
    const auto route = route_slash_command(starlark_.get(), typed.text);
    if (!route || (route->op != "quit_window" && route->op != "restart_window")) return false;
    shell_.remember_slash_submission(sid, shell_.prompt_history_position(sid), typed.text);
    typed.text.clear();
    typed.caret = typed.selection_anchor = 0;
    checkpoint_composers();
    ask_client(route->op == "quit_window" ? client_channel::Request::quit : client_channel::Request::restart);
    return true;
}

static constexpr char kCmdSessionCreate[] = "session.create";
static constexpr char kKindSessionCreate[] = "session_create_outbox";
static constexpr std::size_t kMaxSessionAiBytes = 255;

sync::Status UnifiedWindowEngine::create_session_for_ai(const std::string& ai, std::uint64_t* out_cmd_seq) {
    if (!open_ || !win_sync_ || awaiting_window_handover_) {
        return sync::Status::make(sync::Code::Closed, "window disconnected");
    }
    if (ai.empty() || ai.size() > kMaxSessionAiBytes)
        return sync::Status::make(sync::Code::Refused, "invalid AI name length");
    return win_sync_->send_command(kCmdSessionCreate, str_to_bytes(ai), out_cmd_seq);
}

static std::uint64_t numeric_session_id(std::string_view sid) {
    if (sid.empty() || sid.front() == '0') return 0;
    std::uint64_t id = 0;
    const auto end = sid.data() + sid.size();
    const auto parsed = std::from_chars(sid.data(), end, id);
    return parsed.ec == std::errc{} && parsed.ptr == end ? id : 0;
}

bus::BusState UnifiedServerEngine::window_prompt_routes(const store::Transaction* tx) const {
    // Bus metadata contains endpoints without messages, wakes or board entries. Read it
    // through the command's transaction when enqueueing a prompt.
    bus::BusState routes;
    if (cfg_.local_roster_window) {
        const auto meta = tx ? tx->get("bus.meta", "state") : store_->get("bus.meta", "state");
        if (meta && !bus::decode_meta(bytes_to_str(meta->value), routes).ok) routes = {};
    }
    return routes;
}

bool UnifiedServerEngine::window_session_allowed(const std::string& sid, const bus::BusState& local_routes) const {
    const auto id = numeric_session_id(sid);
    if (!cfg_.allow_window_prompt || !drivers_ || id == 0) return false;
    const auto* snap = drivers_->session(sid);
    if (!snap || snap->config.session_id != sid || snap->config.ai_name.empty() ||
        !cfg_.allow_window_prompt(sid, snap->config.ai_name)) return false;
    if (!cfg_.local_roster_window) return true;
    return std::any_of(local_routes.sessions.begin(), local_routes.sessions.end(), [&](const auto& endpoint) {
        return endpoint.id == id && endpoint.ai_name == snap->config.ai_name &&
               endpoint.instance == "local" && !endpoint.archived;
    });
}

namespace {

struct SessionCreate {
    std::string ai;
    std::uint64_t template_id = 0;
    std::uint64_t allocated_id = 0;
    std::string name;       // the session's own, from /new <name>
    std::string opening;    // what the AI is sent first, shown nowhere
};

// A row with neither is as it always was.
store::Bytes encode_session_create(const SessionCreate& row) {
    store::Writer writer;
    writer.str(row.ai);
    writer.u64(row.template_id);
    writer.u64(row.allocated_id);
    if (!row.name.empty() || !row.opening.empty()) {
        writer.str(row.name);
        writer.str(row.opening);
    }
    return writer.take();
}

bool decode_session_create(store::ByteSpan bytes, SessionCreate& row) {
    store::Reader reader(bytes);
    row.ai = reader.str();
    row.template_id = reader.u64();
    row.allocated_id = reader.u64();
    if (reader.ok() && !reader.done()) {
        row.name = reader.str();
        row.opening = reader.str();
    }
    return reader.ok() && reader.done() && !row.ai.empty() && row.template_id != 0;
}

} // namespace

const drivers::SessionConfig* UnifiedServerEngine::roster_session_template(
    const std::string& ai, const std::string& sid) const {
    if (!numeric_session_id(sid) || std::find(roster_ais_.begin(), roster_ais_.end(), ai) == roster_ais_.end())
        return nullptr;
    const auto* snap = drivers_->session(sid);
    if (!snap || snap->config.ai_name != ai || snap->config.binary.empty() ||
        !tab_start_refusal(launch_roster_, snap->config).empty()) return nullptr;
    return &snap->config;
}

store::Status UnifiedServerEngine::queue_session_create(
    const sync::SyncCommand& cmd, store::Transaction& tx, sync::CommandResult& res) {
    auto refuse = [&](const std::string& why) {
        res.accepted = false;
        res.code = static_cast<std::uint32_t>(sync::Code::Refused);
        res.payload = str_to_bytes(why);
        return store::Status::ok();
    };
    const bool like_another = cmd.name == sync::kCmdSessionNew;
    if (!like_another && cmd.name != kCmdSessionCreate) return refuse("unknown sync command: " + cmd.name);
    if (!cfg_.local_roster_window) return refuse(cmd.name + " requires a trusted local window");
    sync::NewSessionRequest asked;
    if (like_another) {
        if (!sync::decode_new_session_payload(cmd.payload, asked)) return refuse("invalid session.new payload");
    } else {
        asked.ai.assign(cmd.payload.begin(), cmd.payload.end());
    }
    if (asked.ai.empty() || asked.ai.size() > kMaxSessionAiBytes) return refuse("invalid " + cmd.name + " payload");
    const std::string& ai = asked.ai;
    if (std::find(roster_ais_.begin(), roster_ais_.end(), ai) == roster_ais_.end())
        return refuse("AI is not configured in the server roster");
    const auto primary = tx.get("roster", "primary:" + ai);
    // On the account, model and effort of the session it is asked from (v1 prepareSessionInfo's source), when that is an
    // open one of this AI's that this window has; else as the AI's primary.
    const bool from = !asked.like.empty() && window_session_allowed(asked.like, window_prompt_routes(&tx)) &&
                      roster_session_template(ai, asked.like) != nullptr;
    const std::string sid = from ? asked.like : primary ? std::string(primary->value.begin(), primary->value.end()) : "";
    if (!roster_session_template(ai, sid))
        return refuse("configure the AI's primary driver before creating another session");

    const std::string key = sync::command_request_id(cmd);
    if (key.size() + sizeof("created:") > store::kMaxKeyBytes) return refuse("session request ID is too long");
    auto status = tx.put(kKindSessionCreate, key, encode_session_create({ai, numeric_session_id(sid), 0, asked.name, asked.opening}));
    if (status.is_ok()) res.payload = str_to_bytes(key);
    return status;
}

store::Status UnifiedServerEngine::finish_session_create(const store::Record& request, std::uint64_t sid,
                                                         const std::string& ai, const std::string& failure,
                                                         bool opening_owed) {
    return store_->transact([&](store::Transaction& tx) {
        // Keep a bounded completion history across reconnects, including failures.
        std::vector<store::Record> receipts = tx.list("roster", "created:");
        auto failures = tx.list("roster", "failed:");
        receipts.insert(receipts.end(), std::make_move_iterator(failures.begin()),
                        std::make_move_iterator(failures.end()));
        if (receipts.size() >= 256) {
            const auto oldest = std::min_element(receipts.begin(), receipts.end(),
                [](const auto& lhs, const auto& rhs) { return lhs.version < rhs.version; });
            const auto removed = tx.erase("roster", oldest->key);
            if (!removed.is_ok()) return removed;
        }
        if (failure.empty()) {
            const auto shown = tx.put("roster", "session:" + std::to_string(sid), str_to_bytes(ai));
            if (!shown.is_ok()) return shown;
        }
        const auto result = tx.put("roster", (failure.empty() ? "created:" : "failed:") + request.key,
                                   str_to_bytes(failure.empty() ? std::to_string(sid) : failure));
        if (!result.is_ok() || opening_owed) return result;
        return tx.erase(kKindSessionCreate, request.key);
    });
}

// Made and shown, its opening alone still owed (import_hold.h). A receipt can be of an earlier request of the same name, a
// session closed as its AI's last a second time: it names another session.
static bool only_opening_owed(const store::Store& store, const store::Record& request, const SessionCreate& row) {
    if (row.allocated_id == 0) return false;
    const auto receipt = store.get("roster", "created:" + request.key);
    return receipt && bytes_to_str(receipt->value) == std::to_string(row.allocated_id);
}

store::Status UnifiedServerEngine::provision_window_sessions() {
    const auto pending = store_->list(kKindSessionCreate);
    if (pending.empty()) return store::Status::ok();
    // Once, though a crash brings the request here again: a session that was given something is past its opening.
    const auto send_opening = [&](const std::string& sid, const std::string& opening) {
        const auto* made = drivers_->session(sid);
        if (opening.empty() || made == nullptr || made->next_turn != 1 || !made->queue.empty()) return;
        const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        const auto opened = drivers_->submit_opening(sid, opening, now_ms);
        if (!opened.is_ok() || !person_starts_ai(sid, now_ms)) {
            std::fprintf(stderr, "nexus engine: session %s was not sent its opening prompt: %s\n", sid.c_str(), opened.message().c_str());
        }
    };
    for (const auto& record : pending) {
        SessionCreate row;
        if (!decode_session_create(record.value, row)) return store::Status::failed("invalid session creation record");
        if (only_opening_owed(*store_, record, row)) {
            // Made while an import held the AIs (import_hold.h): its opening goes with the person's word, and it is all
            // that is left to do. The session is theirs since, its name and all.
            if (import_held_) continue;
            send_opening(std::to_string(row.allocated_id), row.opening);
            if (store_->failed()) return store::Status::failed("the store failed");
            const auto done = store_->transact([&](store::Transaction& tx) { return tx.erase(kKindSessionCreate, record.key); });
            if (!done.is_ok()) return done;
            continue;
        }
        const auto* source = roster_session_template(row.ai, std::to_string(row.template_id));
        if (!source) {
            if (roster_incomplete_) continue;  // Keep the accepted request until its template can be checked again.
            if (row.allocated_id) {
                const auto archived = bus_->archive_session(row.allocated_id);
                if (!archived.ok) return store::Status::failed(archived.message);
            }
            const auto finished = finish_session_create(record, 0, row.ai, "The configured driver is unavailable.");
            if (!finished.is_ok()) return finished;
            continue;
        }
        drivers::SessionConfig config = *source;
        if (const auto* like = drivers_->session(std::to_string(row.template_id)); like && like->next_account) {
            // Its account is chosen and not taken yet: the new session starts on it.
            const auto& next = *like->next_account;
            if (config.harness != next.harness) {
                config.model = next.model;
                config.effort = next.effort;
            }
            config.account = next.account;
            config.harness = next.harness;
            config.binary = next.binary;
            config.account_home = next.account_home;
        }
        config.instance.clear();
        // It is on the account of the session it is made like (v1 policy/rules/server/sessions.star new_session).
        if (const auto launch = account_launch(row.ai, config.account)) {
            config.limited = launch->limited;
            config.api_billed = launch->api_billed;
        }
        if (!row.allocated_id) {
            std::uint64_t sid = 0;
            bool occupied = false;
            const auto allocated = bus_->open_session(row.ai, sid, {}, "local", true,
                [&](std::uint64_t version, const bus::KeyedDelta& delta, std::uint64_t id) {
                    return bus_backend_->commit_keyed(version, delta, [&](store::Transaction& tx) {
                        occupied = tx.get(drivers::DriverSessionManager::kSessionKind, std::to_string(id)).has_value();
                        if (occupied) return store::Status::refused("the allocated ID already has a driver record");
                        return tx.put_if_version(kKindSessionCreate, record.key,
                                                encode_session_create({row.ai, row.template_id, id, row.name, row.opening}),
                                                record.version);
                    });
                });
            if (!allocated.ok) {
                if (!occupied) return store::Status::failed(allocated.message);
                const auto finished = finish_session_create(
                    record, 0, row.ai, "A driver record already occupies the next session ID. Repair the stored session registry.");
                if (!finished.is_ok()) return finished;
                continue;
            }
            row.allocated_id = sid;
        }
        config.session_id = std::to_string(row.allocated_id);
        if (launch_settings_) launch_settings_(config);
        if (const auto* existing = drivers_->session(config.session_id)) {
            if (existing->config.ai_name != row.ai)
                return store::Status::failed("session ID already belongs to a different AI");
        } else {
            if (const auto created = drivers_->create_or_update_session(config); !created.is_ok()) return created;
        }
        const auto registered = cursor_->register_session(row.ai, row.allocated_id, false);
        if (!registered.is_ok()) return store::Status::failed(registered.message);

        if (!row.name.empty()) {
            const auto named = store_->transact([&](store::Transaction& tx) {
                return tx.put(sync::kKindSessionName, config.session_id, str_to_bytes(row.name));
            });
            if (!named.is_ok()) return named;
        }
        const auto* made = drivers_->session(config.session_id);
        if (made != nullptr && made->next_turn == 1 && made->queue.empty()) {
            if (!sync::note_session_opening(*store_, config.session_id, row.opening).is_ok()) {
                std::fprintf(stderr, "nexus engine: could not keep the session opening\n");
            }
        }
        if (!import_held_) send_opening(config.session_id, row.opening);
        if (store_->failed()) return store::Status::failed("the store failed");

        const auto finished = finish_session_create(record, row.allocated_id, row.ai, {}, import_held_ && !row.opening.empty());
        if (!finished.is_ok()) return finished;
    }
    if (import_held_) return store::Status::ok();
    retry_failed_login_seed_notice();
    announce_roster_aside();
    return store::Status::ok();
}

store::Status UnifiedServerEngine::make_session_like(const std::string& ai, const std::string& sid) {
    // The same durable request a person's new session is: a crash in between makes it at the next start.
    const auto asked = store_->transact([&](store::Transaction& tx) {
        return tx.put(kKindSessionCreate, "closed:" + sid, encode_session_create({ai, numeric_session_id(sid), 0, {}, {}}));
    });
    return asked.is_ok() ? provision_window_sessions() : asked;
}

store::Status UnifiedServerEngine::publish_roster_sessions() {
    const auto state = bus_->snapshot();
    if (state.server_guid.empty()) return store::Status::failed("could not read bus session registry");
    const auto pending = store_->list(kKindSessionCreate);
    std::set<std::uint64_t> incomplete;
    for (const auto& record : pending) {
        SessionCreate row;
        if (!decode_session_create(record.value, row)) return store::Status::failed("invalid session creation record");
        if (row.allocated_id && !only_opening_owed(*store_, record, row)) incomplete.insert(row.allocated_id);
    }
    std::map<std::string, store::Bytes> rows;
    std::set<std::string> archived;
    for (const auto& session : state.sessions) {
        if (session.archived) {
            if (roster_incomplete_) archived.insert(std::to_string(session.id));
            continue;
        }
        if (session.instance != "local" || incomplete.count(session.id) ||
            std::find(roster_ais_.begin(), roster_ais_.end(), session.ai_name) == roster_ais_.end()) continue;
        const auto primary = state.continuing_sessions.find(session.ai_uid);
        const bool is_primary = primary != state.continuing_sessions.end() && primary->second == session.id;
        const std::string sid = std::to_string(session.id);
        rows.emplace("session:" + sid, str_to_bytes(session.ai_name));
        if (is_primary) rows.emplace("primary:" + session.ai_name, str_to_bytes(sid));
        if (!cursor_->is_open(session.id)) {
            const auto registered = cursor_->register_session(session.ai_name, session.id, is_primary);
            if (!registered.is_ok()) return store::Status::failed(registered.message);
        }
    }
    return store_->transact([&](store::Transaction& tx) {
        for (const auto& [key, value] : rows) {
            const auto old = tx.get("roster", key);
            if (!old || old->value != value) {
                const auto status = tx.put("roster", key, value);
                if (!status.is_ok()) return status;
            }
        }
        for (const std::string_view prefix : {"session:", "primary:"}) {
            for (const auto& record : tx.list("roster", std::string(prefix))) {
                if (rows.count(record.key)) continue;
                if (roster_incomplete_) {
                    const auto sid = prefix == "primary:" ? bytes_to_str(record.value) : record.key.substr(prefix.size());
                    if (!archived.count(sid)) continue;
                }
                const auto removed = tx.erase("roster", record.key);
                if (!removed.is_ok()) return removed;
            }
        }
        return store::Status::ok();
    });
}

static sync::SessionProjectionInput driver_projection(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                                      bool with_transcript = true);
static void apply_dispatch_status(sync::SessionProjectionInput& input, const sync::SessionStatusRecord& dispatch);

store::Status UnifiedServerEngine::record_prompt_result(const sync::PromptOutboxRecord& row,
                                                        const sync::PromptDispatchOutcome* result) {
    sync::SessionStatusRecord status;
    status.session_id = row.session_id;
    if (const auto old = store_->get(sync::kKindSessionStatus, row.session_id)) {
        if (!sync::decode_session_status_record(old->value, status)) {
            return store::Status::failed("invalid previous session status");
        }
    }
    bool clean_success = false;
    if (!result || result->error_code == "dispatch_uncertain") {
        status.uncertain_dispatch = true;
        status.uncertain_request_id = row.request_id;
        status.error_code = "dispatch_uncertain";
        status.error_message = "Prompt delivery could not be confirmed. Check the transcript before retrying.";
    } else if (!result->ok) {
        status.error_code = "dispatch_failed";
        status.error_message = "The driver could not accept this prompt.";
        if (status.uncertain_dispatch) status.error_message += " A prior delivery is still unconfirmed.";
    } else if (status.error_code == "dispatch_failed") {
        // Success clears a confirmed failure. An older unconfirmed delivery stays.
        if (status.uncertain_dispatch) {
            status.error_code = "dispatch_uncertain";
            status.error_message = "A prior prompt delivery could not be confirmed. Check the transcript before retrying.";
        } else {
            status.error_code.clear();
            status.error_message.clear();
        }
    } else {
        clean_success = true;
    }
    // Publish the post-submit snapshot in this tick. DriverPolling stops on a
    // wall-clock budget, so the session just dispatched may not be visited
    // before pump_sync returns. A later poll writes another version only when
    // the snapshot changed. The projection is the live driver, not the dispatch
    // result: a queued prompt's returned turn id is zero.
    if (window_session_allowed(row.session_id, window_prompt_routes()) &&
        !drivers_->output_checkpoint_pending(row.session_id)) {
        const auto* snap = drivers_->session(row.session_id);
        if (snap == nullptr) return store::Status::failed("session missing after prompt dispatch");
        auto input = driver_projection(*snap, numeric_session_id(row.session_id));
        apply_dispatch_status(input, status);
        if (const auto published = sync::publish_session_projection(*store_, input, nullptr, &transcript_log_);
            !published.is_ok()) return published;
        // And its cursor, before the outbox says the prompt is applied (sync::read_prompts_applied): the window stops
        // showing its press then, and an idle one here would be a grey that is not a stop.
        // Published or not, the driver has the prompt: a cursor that failed is the poll's to write, as below.
        if (!project_driver(*snap, numeric_session_id(row.session_id)).is_ok()) {
            std::fprintf(stderr, "nexus engine: session projection failed\n");
        }
        return store::Status::ok();
    }
    if (clean_success) return store::Status::ok();
    // Recovery can encounter an outbox row whose session is no longer available.
    status.has_terminal_error = status.uncertain_dispatch || status.error_code == "dispatch_failed";
    return sync::write_session_status_record(*store_, status);
}

// /name alone: the name the session menu shows, as an answer in the conversation (v1.0.80 policy/rules/server/
// conversation.star:205).
std::string UnifiedServerEngine::session_name_answer(const std::string& sid) const {
    const auto name = sync::read_session_name(*store_, sid);
    if (starlark_) {
        const auto said = starlark_->call("scripts/views/session_labels.star", "session_name_answer",
                                          "[" + starlark::detail::json_escape(name) + "]");
        starlark::detail::JsonValue value;
        std::string why;
        if (said.ok && starlark::detail::parse_json(said.result_json, value, why) && value.as_string()) return *value.as_string();
        std::fprintf(stderr, "nexus engine: no words for /name: %s\n", said.error.c_str());
    }
    return "**Name**\n" + name;
}

// Whether the AI has answered in the conversation as it is now.
static bool has_answer(const drivers::SessionSnapshot& snap) {
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    return std::any_of(snap.transcript.rbegin(), snap.transcript.rend(), [](const auto& item) { return item.kind == Kind::AiText; });
}

store::Status UnifiedServerEngine::dispatch_window_prompts(std::uint64_t now_ms) {
    if (recover_prompts_) {
        // While an import holds the AIs only a load is done, and the rest of this is done with the person's word.
        if (!import_held_) {
            if (const auto settled = settle_closed_sessions(); !settled.is_ok()) return store::Status::failed(settled.message());
        }
        auto recovered = sync::recover_prompt_outbox(*store_, [this](const auto& row) {
            return record_prompt_result(row, nullptr);
        }, nullptr, [this, now_ms](const auto& row) { return prompt_fate(row, now_ms); });
        if (!recovered.is_ok()) return recovered;
        recover_prompts_ = import_held_;
        if (!import_held_) prompts_from_before_ = false;
    }
    std::set<std::string> wait_for_jobs;
    // The claim commits before any driver I/O. A failed completion must be
    // reconciled as uncertain before any later command can run.
    auto drained = sync::drain_prompt_outbox(*store_, [this, now_ms](const auto& row) {
        sync::PromptDispatchOutcome result;
        if (row.action == sync::kCmdSessionLoad) {
            // Of an archived session, which no window may act on otherwise.
            const auto loaded = load_session(row.session_id);
            result.ok = loaded.is_ok();
            if (!result.ok) {
                std::fprintf(stderr, "nexus engine: could not load session %s: %s\n", row.session_id.c_str(),
                             loaded.message().c_str());
            }
            return result;
        }
        // A close done again finds the session archived already, and finishes.
        if (row.action == sync::kCmdSessionClose || window_session_allowed(row.session_id, window_prompt_routes())) {
            const bool is_action = !row.action.empty();
            const bool takes_queue = row.action == sync::kCmdSessionTakeQueue;
            const bool is_stop = row.action == sync::kCmdSessionStop;
            const auto route = is_action ? std::make_optional(SlashRoute{is_stop ? "stop" : "action", {}})
                                         : route_slash_command(starlark_.get(), row.prompt);
            const bool is_prompt = route && route->op == "prompt";
            const bool is_goal = route && !is_action && route->op == "goal" && route->args.size() == 1;
            bool goal_set = false;
            const bool sets_goal = is_goal && !route->args[0].empty() && route->args[0] != "clear";
            if ((is_prompt || sets_goal) && ai_facts_) {
                if (const auto* asked = drivers_->session(row.session_id)) ai_facts_->prompted(asked->config.ai_name);
            }
            // A typed /effort, or /model with one, is judged as the named command is.
            std::optional<std::string> refusal;
            if (route && ((route->op == "effort" && route->args.size() == 1) ||
                          (route->op == "model" && route->args.size() == 2)))
                refusal = setting_refusal(row.session_id, false, route->args.back());
            std::optional<drivers::Status> typed;
            if (route && !is_action && (route->op == "model" || route->op == "effort"))
                typed = typed_setting(row.session_id, route->op, route->args);
            const auto* pre_sess = drivers_->session(row.session_id);
            const std::string seat_name = pre_sess ? pre_sess->config.ai_name : std::string{};
            const std::string seat_ai = bus::ascii_lower(seat_name);
            const bool stop_or_restart = route && route->args.empty() && (route->op == "stop" || route->op == "restart");
            // The cursor's half of the stop first. A failure is said, and the stop goes on: it is never refused.
            const bool cursor_cleared = !stop_or_restart || !cursor_ || seat_name.empty() ||
                                        cursor_->blank_slate(seat_name).is_ok();
            if (!cursor_cleared)
                std::fprintf(stderr, "nexus engine: could not clear the cursor of %s\n", seat_name.c_str());
            if (!is_action) drivers_->person_gives(row.session_id, row.request_id);
            const auto submitted = is_prompt
                ? drivers_->submit_prompt(row.session_id, row.prompt, &result.turn_id, false, now_ms)
                : route && route->op == "sign_in" && secrets_
                ? (secrets_->sign_in_asked(row.session_id), drivers::Status::ok())
                : is_action && !is_stop
                ? carry_out_session_action(row, now_ms)
                : typed
                ? *typed
                : is_goal
                ? goal_command(row.session_id, route->args[0], now_ms, goal_set)
                : refusal
                ? drivers_->append_answer(row.session_id, *refusal)
                : route && route->op == "usage" && route->args.empty()
                ? usage_asked(row.session_id)
                : route && route->op == "name"
                ? drivers_->append_answer(row.session_id, session_name_answer(row.session_id))
                : route && answers_command(route->op)
                ? answer_command(row.session_id, route->op, now_ms)
                : apply_slash_command(*drivers_, *bus_, row.session_id, route, now_ms, owned_ledger_->next_id());
            drivers_->person_gives({}, {});
            if ((is_prompt || goal_set) && secrets_) secrets_->prompted(row.session_id);
            // Drop what the AI declared; while the bus has it stopped, no late declare or ssh job puts one back.
            if (stop_or_restart && !seat_name.empty()) drop_declarations(seat_name);
            if (!is_prompt) {
                if (submitted.is_ok()) {
                    if (const auto* post_sess = drivers_->session(row.session_id)) {
                        result.turn_id = post_sess->open_turn;
                    }
                }
                // Stopped by /stop, or by a /restart until the person's next prompt.
                if (!seat_ai.empty() && (stop_or_restart || (bus_ && bus_->stopped(seat_ai)))) {
                    stop_ai_async_jobs(seat_ai);
                }
                if (secrets_ && stop_or_restart) {
                    for (const auto& id : drivers_->session_ids()) {
                        const auto* its = drivers_->session(id);
                        if (its && bus::ascii_lower(its->config.ai_name) == seat_ai) secrets_->stopped(id);
                    }
                }
            }
            if (stop_or_restart && !submitted.is_ok()) {
                std::fprintf(stderr, "nexus engine: could not %s session %s: %s\n",
                             route->op.c_str(), row.session_id.c_str(), submitted.message().c_str());
            }
            result.ok = submitted.is_ok() && cursor_cleared;
            // A failed write or persistence error may follow an actual send.
            if (submitted.code() == drivers::Status::Code::Failed ||
                submitted.code() == drivers::Status::Code::Uncertain || !cursor_cleared) {
                result.error_code = "dispatch_uncertain";
            }
            if ((is_prompt || takes_queue || goal_set) && submitted.is_ok() && !person_starts_ai(row.session_id, now_ms)) {
                result.ok = false;
                result.error_code = "dispatch_uncertain";
            }
        }
        return result;
    }, [this](const auto& row, const auto& result) {
        return row.action.empty() ? record_prompt_result(row, &result) : record_action_result(row, result);
    }, nullptr, [this, &wait_for_jobs](const auto& row) {
        // A load starts nothing, and what is typed there next must find its session. All else waits for the person's word.
        if (import_held_ && row.action != sync::kCmdSessionLoad) return true;
        // Its AI is set aside, which is unknown and not removed: what the person sent it waits for the entry to be mended.
        if (!roster_incomplete_) return prompt_waits_for_jobs(row, wait_for_jobs);
        const auto* session = drivers_->session(row.session_id);
        // An act on a session that is not here (one to be loaded) says itself whether it can be done.
        if (session == nullptr) return row.action.empty();
        return std::find(roster_ais_.begin(), roster_ais_.end(), session->config.ai_name) == roster_ais_.end() ||
               prompt_waits_for_jobs(row, wait_for_jobs);
    });
    if (!drained.is_ok()) recover_prompts_ = true;
    return drained;
}

// A prompt the outbox was handing over: in the session's record, it is taken, and what follows a prompt is done now. Not
// there, when the server before this one died with it, it goes now. One this server tried itself and could not record stays
// uncertain: it could fail so for ever.
sync::PromptFate UnifiedServerEngine::prompt_fate(const sync::PromptOutboxRecord& row, std::uint64_t now_ms) {
    const auto route = route_slash_command(starlark_.get(), row.prompt);
    if (!drivers_->person_gave(row.session_id, row.request_id)) {
        if (!prompts_from_before_) return sync::PromptFate::Uncertain;
        // One typed that stops is done as its key is (PromptOutboxRecord::action), however often it was caught.
        const bool stops = route && (route->op == "stop" || route->op == "restart");
        return stops ? sync::PromptFate::Always : sync::PromptFate::Again;
    }
    const bool starts = route && (route->op == "prompt" || (route->op == "goal" && route->args.size() == 1 &&
                                                            !route->args[0].empty() && route->args[0] != "clear"));
    if (starts && drivers_->session(row.session_id) != nullptr) (void)person_starts_ai(row.session_id, now_ms);
    return sync::PromptFate::Taken;
}

// What the person gave a session of the AI ends its stop, and its wait for them after a restart. False when any of it failed
// for good.
bool UnifiedServerEngine::person_starts_ai(const std::string& sid, std::uint64_t now_ms) {
    const std::string name = drivers_->session(sid)->config.ai_name;
    const auto ai = bus::ascii_lower(name);
    // Submit first, so a prompt queued behind the interrupted turn still precedes held mail.
    resume_ai_async_jobs(ai);
    // The person prompted this tab: the stop, or the wait for the person after a /restart, ends in every tab of the AI.
    // What another tab held and could not be written stays in its queue, tried again at its next poll; it keeps no hold
    // on the AI.
    for (const auto& id : drivers_->session_ids()) {
        if (id == sid || bus::ascii_lower(drivers_->session(id)->config.ai_name) != ai) continue;
        const auto released = drivers_->end_stop_by_person(id, now_ms);
        if (!released.is_ok()) {
            std::fprintf(stderr, "nexus engine: could not release stopped session %s: %s\n", id.c_str(),
                         released.message().c_str());
        }
    }
    bool ok = true;
    if (bus_->stopped(ai) || bus_->awaiting_person(ai)) {
        const auto released = bus_->prompted_by_person(ai);
        if (!released.ok) {
            std::fprintf(stderr, "nexus engine: could not release held mail for %s: %s\n", ai.c_str(), released.message.c_str());
            ok = false;
        }
    }
    if (cursor_ && !cursor_->prompted_by_person(name).is_ok()) {
        std::fprintf(stderr, "nexus engine: could not end the cursor stop for %s\n", name.c_str());
        ok = false;
    }
    return ok;
}

static sync::SessionProjectionInput driver_projection(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                                      bool with_transcript) {
    sync::SessionProjectionInput input;
    input.session_id = sid;
    input.session_id_str = snap.config.session_id;
    input.open_turn_id = snap.open_turn;
    input.growing_text = snap.growing_text;
    input.growing_peer = snap.open_turn_is_peer;
    input.growing_continuing = snap.growing_continuing;
    input.driver_alive = snap.driver_alive;
    input.driver_down = snap.driver_down;
    input.sign_in_held = snap.sign_in_held;
    input.credits_out = snap.credits.out();
    input.last_exit_status = snap.last_exit_status;
    input.last_turn_errored = snap.last_turn_errored || snap.turn_errored;
    input.last_error_code = snap.last_error_code;
    input.last_error_message = snap.last_error_message;
    for (const auto& prompt : snap.queue) {
        // The request a limit cut waits like any other when nothing was left to go on on.
        const bool left = prompt.unfinished && snap.limit.waits == drivers::SessionSnapshot::Limit::Waits::Left;
        if (!prompt.is_peer && !prompt.is_wake && (!prompt.shown || left) && !prompt.text.empty()) {
            input.queued_person_prompts.push_back(prompt.text);
        }
    }
    if (!with_transcript) return input;
    input.transcript_entries.reserve(snap.transcript.size());
    using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
    // A sealed driver chunk has no continuation bit. Reconstruct it from
    // the prior command notice, just as the streaming cursor does.
    std::uint64_t notice_turn = 0;
    for (const auto& item : snap.transcript) {
        sync::SyncedTranscriptEntry entry;
        entry.entry_seq = input.transcript_entries.size() + 1;
        entry.turn_id = item.turn;
        entry.text = item.text;
        entry.peer = item.peer;
        entry.answer = item.answer;
        entry.compaction = item.compaction;
        entry.detail_start = item.detail_start;
        entry.account_email_end = item.account_email_end;
        switch (item.kind) {
        case Kind::UserPrompt: entry.kind = sync::SyncedTranscriptKind::Person; break;
        case Kind::AiText:
            entry.kind = sync::SyncedTranscriptKind::Ai;
            entry.continues = item.continues || (notice_turn != 0 && item.turn == notice_turn);
            notice_turn = 0;
            break;
        case Kind::Notice:
            entry.kind = sync::SyncedTranscriptKind::CommandNotice;
            // The driver ended the AI's block for a compaction, as for a tool: what follows is a block of its own.
            notice_turn = item.compaction ? 0 : item.turn;
            break;
        case Kind::Tool:
            entry.kind = sync::SyncedTranscriptKind::Tool;
            notice_turn = 0;
            break;
        case Kind::Bus:
            entry.kind = sync::SyncedTranscriptKind::Bus;
            notice_turn = 0;    // the item says itself whether it cut a block
            break;
        }
        input.transcript_entries.push_back(std::move(entry));
    }
    if (notice_turn != 0 && notice_turn == snap.open_turn) input.growing_continuing = true;
    return input;
}

static void apply_dispatch_status(sync::SessionProjectionInput& input, const sync::SessionStatusRecord& dispatch) {
    if (!dispatch.uncertain_dispatch && dispatch.error_code != "dispatch_failed") return;
    input.uncertain_dispatch = dispatch.uncertain_dispatch;
    input.uncertain_request_id = dispatch.uncertain_request_id;
    input.last_turn_errored = true;
    input.last_error_code = dispatch.error_code;
    input.last_error_message = dispatch.error_message;
}

// Everything driver_projection reads of a session but its texts, which are named by their lengths and by the manager's
// count of the steps that could have changed them: the same again, and the projection would be the one last published.
static std::string projection_stamp(const drivers::SessionSnapshot& snap) {
    std::size_t text = 0;
    for (const auto& item : snap.transcript) text += item.text.size();
    std::string out;
    const auto num = [&out](std::uint64_t n) {
        out += std::to_string(n);
        out += ' ';
    };
    for (const std::uint64_t n : {snap.revision, static_cast<std::uint64_t>(snap.transcript.size()),
                                  static_cast<std::uint64_t>(text), static_cast<std::uint64_t>(snap.growing_text.size()),
                                  static_cast<std::uint64_t>(snap.queue.size()), snap.open_turn, snap.next_turn}) {
        num(n);
    }
    for (const bool b : {snap.open_turn_is_peer, snap.growing_continuing, snap.driver_alive, snap.driver_down,
                         snap.sign_in_held, snap.credits.out(), snap.last_turn_errored, snap.turn_errored}) {
        num(b ? 1u : 0u);
    }
    num(snap.last_exit_status ? static_cast<std::uint64_t>(static_cast<std::uint32_t>(*snap.last_exit_status)) + 1u : 0u);
    return out + snap.last_error_code + ' ' + snap.last_error_message;
}

store::Status UnifiedServerEngine::project_driver(const drivers::SessionSnapshot& snap, std::uint64_t sid,
                                                  const std::vector<sync::PromptOutboxRecord>* waiting) {
    // A failed driver checkpoint must not publish a sealed reply the next server cannot recover.
    if (drivers_->output_checkpoint_pending(snap.config.session_id)) return store::Status::ok();
    // This runs for every session many times a second: a transcript that did not change is not copied and compared.
    std::string stamp = projection_stamp(snap);
    std::vector<const sync::PromptOutboxRecord*> held;  // what the person sent it, not given yet
    for (std::size_t i = 0; waiting != nullptr && i < waiting->size(); ++i) {
        if ((*waiting)[i].session_id == snap.config.session_id) held.push_back(&(*waiting)[i]);
    }
    for (const auto* row : held) stamp += " waits " + std::to_string(row->enqueue_seq);
    const auto last = published_stamp_.find(sid);
    const bool changed = last == published_stamp_.end() || last->second != stamp;
    auto input = driver_projection(snap, sid, changed);
    for (const auto* row : held) {
        input.queued_person_prompts.push_back(row->prompt);
        input.prompts_applied = row->enqueue_seq;
    }
    // Dispatch failures survive idle ticks. An unconfirmed delivery also survives later submissions.
    if (const auto old = store_->get(sync::kKindSessionStatus, input.session_id_str)) {
        sync::SessionStatusRecord prior;
        if (!sync::decode_session_status_record(old->value, prior)) return store::Status::failed("invalid session status");
        apply_dispatch_status(input, prior);
    }
    if (changed) {
        published_stamp_.erase(sid);
        auto published = sync::publish_session_projection(*store_, input, nullptr, &transcript_log_);
        if (!published.is_ok()) return published;
        published_stamp_[sid] = std::move(stamp);
    }
    if (!cursor_->is_open(sid)) {
        if (!cursor_->register_session(snap.config.ai_name, sid, false).is_ok())
            return store::Status::failed("cursor registration failed");
        published_activity_.erase(sid);
    }
    if (const auto facts = publish_session_facts(*store_, *cursor_, snap, sid, account_texts_); !facts.is_ok()) return facts;
    sync::SessionActivityInputs activity;
    activity.session_id = sid;
    activity.ai = snap.config.ai_name;
    activity.open_turn = snap.open_turn != 0;
    activity.stopped = snap.stopped_by_person;
    activity.child_agents = snap.child_count;
    const bool ready = drivers_->session_activity(input.session_id_str, bus_clock_->now_ms()) ==
                       drivers::SessionActivity::Busy && !activity.open_turn;
    activity.queued_prompts = ready && !snap.queue.empty();
    activity.queued_wakeable_bus = ready && snap.wake_pending;
    activity.held = snap.sign_in_held;
    activity.crashed = snap.driver_down || (!snap.driver_alive && snap.last_exit_status.value_or(0) != 0);
    // An idle session of an AI the health check found cannot run shows down, not grey (v1 Hub::refresh).
    if (!activity.open_turn && !activity.queued_prompts && !activity.queued_wakeable_bus && activity.child_agents == 0 &&
        ai_facts_ && ai_facts_->not_ready(snap.config.ai_name)) {
        activity.crashed = true;
    }
    activity.waiting = waits_on_own_work(snap, sid);
    activity.turn_errored = input.last_turn_errored;
    activity.credits_out = input.credits_out;
    activity.account = snap.config.account;
    // Child and queue activity can change without a transcript or status update.
    const auto fields = [](const sync::SessionActivityInputs& a) {
        return std::tie(a.ai, a.open_turn, a.child_agents, a.queued_prompts, a.queued_wakeable_bus, a.held,
                        a.crashed, a.turn_errored, a.credits_out, a.account, a.stopped, a.waiting);
    };
    const auto prev = published_activity_.find(sid);
    if (prev != published_activity_.end() && fields(prev->second) == fields(activity)) return store::Status::ok();
    if (!cursor_->set_session_state(activity).is_ok()) return store::Status::failed("cursor update failed");
    published_activity_[sid] = std::move(activity);
    return store::Status::ok();
}

std::unique_ptr<sync::ServerSync> UnifiedServerEngine::make_window_sync(
    std::uint64_t window, sync::ChannelTransport& transport, sync::ServerOptions options) {
    options.expose_kind = [local = cfg_.local_roster_window, expose = std::move(options.expose_kind)](
                              std::string_view kind) {
        if (kind == ui_layer_store::kHistoryKind || (kind == ui_layer_store::kLayerKind && !local)) return false;
        return !expose || expose(kind);
    };
    options.claim = [this, window](const std::string& client_id) { return claims_.claim(window, client_id); };
    // Keyed: an id that could be guessed (one an older build made) cannot be tried against its name without the key.
    options.public_name = [key = window_name_key_](const std::string& client_id, std::uint64_t epoch) {
        const std::string all = key + client_id + "#" + std::to_string(epoch);
        return "w" + core::crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(all.data()), all.size()).substr(0, 32);
    };
    auto made = std::make_unique<sync::ServerSync>(*store_, transport, std::move(options));
    made->set_blob_resolver([this, window](const std::string& blob_id) { return resolve_window_blob(window, blob_id); });
    made->set_upload_receiver(
        [this, window](sync::ServerSync::Upload upload) { return receive_window_upload(window, std::move(upload)); });
    const sync::PromptSessionValidator may_act =
        [this](const sync::SyncCommand& cmd, const sync::SubmitPromptRequest& req, store::Transaction& tx) {
            if (cmd.name == sync::kCmdSessionLoad) return may_load_session(req.session_id, tx);
            if (!tx.get(drivers::DriverSessionManager::kSessionKind, req.session_id))
                return sync::Status::make(sync::Code::NotFound, "unknown session");
            if (!window_session_allowed(req.session_id, window_prompt_routes(&tx)))
                return sync::Status::make(sync::Code::Refused, "window cannot submit to this session");
            // Its close waits for the person's word: what came behind it would be given to a session that is gone.
            if (import_held_ && cmd.name == sync::kCmdSessionSubmitPrompt && sync::action_waits_in_tx(tx, req.session_id, sync::kCmdSessionClose))
                return sync::Status::make(sync::Code::Refused, "window cannot submit to this session");
            return sync::Status::ok();
        };
    made->set_command_handler(sync::make_submit_prompt_command_handler(
        may_act, {}, sync::make_session_action_command_handler(may_act, [this, window](const auto& cmd, auto& tx, auto& res) {
            if (cmd.name == sync::kCmdWindowView) return take_window_view(window, cmd, res);
            return queue_session_create(cmd, tx, res);
        })));
    return made;
}

Status UnifiedServerEngine::start_sync_channel(sync::ChannelTransport& transport, sync::ServerOptions options) {
    if (!open_) return Status{Code::closed, 0, "start_sync_channel: engine not open"};
    stop_sync_channel();
    active_sync_conn_id_ = (transport.connection_id() != 0) ? transport.connection_id() : next_sync_conn_id_++;
    // A listener for one conversation's text alone (text_session) is given no secret's card and no sign-in.
    const bool whole_window = options.text_session.empty();
    server_sync_ = make_window_sync(0, transport, std::move(options));
    server_sync_->set_active_connection(active_sync_conn_id_);
    const auto st = server_sync_->start();
    if (!st.is_ok()) {
        stop_sync_channel();
        return Status{Code::os, 0, "ServerSync::start failed: " + st.message};
    }
    if (secrets_ && whole_window) secrets_->attach(0, transport);
    terminal_link_ = open_terminals(transport);
    return Status{};
}

// Kept in memory, and written at the next tick (AttentionFacts::flush): done again, it changes nothing.
store::Status UnifiedServerEngine::take_window_view(std::uint64_t window, const sync::SyncCommand& cmd, sync::CommandResult& result) {
    // By its public name: every window reads the record's key, and a window's own id is its secret.
    const std::string& name = cmd.public_name;
    std::uint64_t sid = 0;
    auto viewed = store::Status::refused("a view that cannot be read");
    if (attention_ && !name.empty() && sync::decode_attention_number(cmd.payload, sid)) {
        // A link is one window's: under a new name it is still the one it was.
        if (auto& before = window_views_[window]; before != name) {
            if (!before.empty()) attention_->gone(before);
            before = name;
        }
        viewed = attention_->view(name, sid);
    }
    result.accepted = viewed.is_ok();
    const std::string& said = viewed.is_ok() ? name : viewed.message();
    result.payload.assign(said.begin(), said.end());
    return store::Status::ok();
}

void UnifiedServerEngine::clear_window_views(std::uint64_t window) {
    const auto view = window_views_.extract(window);
    if (!attention_ || view.empty()) return;
    attention_->gone(view.mapped());
    if (const auto gone = attention_->flush(); !gone.is_ok()) {
        std::fprintf(stderr, "nexus engine: a window's view was not cleared: %s\n", gone.message().c_str());
    }
}

void UnifiedServerEngine::sync_link_ended(sync::ChannelTransport& transport) {
    if (!server_sync_ || active_sync_conn_id_ == 0) return;
    server_sync_->unbind_connection(active_sync_conn_id_);
    active_sync_conn_id_ = next_sync_conn_id_++;
    server_sync_->set_active_connection(active_sync_conn_id_);
    // The private channel and the terminals' begin anew too, so that an AI's ask finds no window while there is none.
    claims_.forget(sync::WindowClaims::kOwnWindow);
    if (secrets_) secrets_->attach(0, transport);
    terminal_link_ = open_terminals(transport);
    clear_window_views(sync::WindowClaims::kOwnWindow);
}

void UnifiedServerEngine::stop_sync_channel() {
    claims_.forget(sync::WindowClaims::kOwnWindow);
    if (secrets_) secrets_->detach(0);
    terminal_link_.reset();
    if (server_sync_) {
        if (active_sync_conn_id_ != 0) {
            server_sync_->unbind_connection(active_sync_conn_id_);
            active_sync_conn_id_ = 0;
        }
        server_sync_->stop();
        server_sync_.reset();  // The caller may now destroy the borrowed transport.
        clear_window_views(sync::WindowClaims::kOwnWindow);
    }
}

Status UnifiedServerEngine::attach_window(sync::ChannelTransport& transport, std::uint64_t& window) {
    if (!open_) return Status{Code::closed, 0, "attach_window: engine not open"};
    sync::ServerOptions options;
    options.expose_kind = local_window_record_kind;
    AttachedWindow made;
    const std::uint64_t name = next_window_++;
    made.connection = transport.connection_id();
    made.sync = make_window_sync(name, transport, std::move(options));
    made.sync->set_active_connection(made.connection);
    if (const auto st = made.sync->start(); !st.is_ok()) {
        return Status{Code::os, 0, "ServerSync::start failed: " + st.message};
    }
    made.terminals = open_terminals(transport);
    windows_.emplace(name, std::move(made));
    if (secrets_) secrets_->attach(name, transport);
    window = name;
    return Status{};
}

void UnifiedServerEngine::detach_window(std::uint64_t window) {
    claims_.forget(window);
    const auto it = windows_.find(window);
    if (it == windows_.end()) return;
    if (secrets_) secrets_->detach(window);
    it->second.sync->unbind_connection(it->second.connection);
    it->second.sync->stop();
    windows_.erase(it);
    clear_window_views(window);
}

sync::ServerSync* UnifiedServerEngine::window_sync(std::uint64_t window) noexcept {
    if (window == 0) return server_sync_.get();
    const auto it = windows_.find(window);
    return it == windows_.end() ? nullptr : it->second.sync.get();
}

bool UnifiedServerEngine::drivers_at_work() const {
    if (!drivers_) return false;
    for (const auto& id : drivers_->session_ids()) {
        const auto* snap = drivers_->session(id);
        if (snap && snap->open_turn != 0 && snap->driver_alive) return true;
    }
    return false;
}

void UnifiedServerEngine::look_at_import_hold(bool opening) {
    if (opening) import_held_ = store_->get(kImportHoldKind, kImportHoldKey).has_value();
    if (!import_held_) return;
    const std::filesystem::path go = std::filesystem::path(cfg_.state_dir) / kImportGoFile;
    std::error_code ec;
    if (std::filesystem::is_regular_file(std::filesystem::symlink_status(go, ec))) {
        // What v1 still owed is held back until the release, and would stay so unseen: no word ends the hold before it.
        for (const char* kind : {migration::kV1GatedWakeKind, migration::kV1PendingKind, migration::kV1GatedMailKind,
                                 migration::kV1GatedEndedWorkKind}) {
            if (store_->keys(kind).empty()) continue;
            if (!said_unreleased_) std::fprintf(stderr, "nexus engine: the AIs may not start yet: this import is not released (import --release-v1)\n");
            said_unreleased_ = true;
            if (drivers_) drivers_->hold_all_starts(true);
            return;
        }
        // Nor before the conversations' directories, taken whole while v1 was stopped, are compared (homes_check.h).
        // What cannot be looked at is there.
        if (std::filesystem::symlink_status(std::filesystem::path(cfg_.state_dir) / migration::kHomesToCheck, ec).type() !=
            std::filesystem::file_type::not_found) {
            if (!said_unreleased_) std::fprintf(stderr, "nexus engine: the AIs may not start yet: their conversations are not compared (import --check-homes)\n");
            said_unreleased_ = true;
            if (drivers_) drivers_->hold_all_starts(true);
            return;
        }
        const auto ended = store_->transact([](store::Transaction& tx) { return tx.erase(kImportHoldKind, kImportHoldKey); });
        if (ended.is_ok()) {
            import_held_ = false;
            std::filesystem::remove(go, ec);
            std::fprintf(stderr, "nexus engine: the person's word is there: the AIs may start\n");
            // The accounts that turned out to be signed out meanwhile are offered their sign-in now.
            if (sign_ins_ && secrets_) secrets_->set_runner(sign_ins_->hooks(), signin::localHostName());
        }
    }
    if (drivers_) drivers_->hold_all_starts(import_held_);
}

std::size_t UnifiedServerEngine::tick_bus() {
    if (import_held_) look_at_import_hold(false);
    // No sign-in, renewal or lookup before the person's word (import_hold.h).
    if (sign_ins_ && !import_held_) sign_ins_->tick();
    if (secrets_ && !import_held_) secrets_->tick();
    if (!bus_) return 0;
    if (import_held_) {
        // Shown, and no more: nothing is started, given, fired or sent. The session the person asks for, an archived one
        // or a new one, opens all the same, so that what they type next waits in it.
        const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        if (drivers_) {
            if (const auto made = provision_window_sessions(); !made.is_ok())
                std::fprintf(stderr, "nexus engine: session creation needs recovery: %s\n", made.message().c_str());
            if (cfg_.allow_window_prompt && !dispatch_window_prompts(now_ms).is_ok())
                std::fprintf(stderr, "nexus engine: a load needs recovery\n");
        }
        const auto shown = window_prompt_routes();
        // What the person sends meanwhile waits in the outbox, and is shown as a prompt that waits, to a window opened anew too.
        std::vector<sync::PromptOutboxRecord> waiting;
        if (const auto read = sync::waiting_prompts(*store_, waiting); !read.is_ok()) {
            std::fprintf(stderr, "nexus engine: the prompts that wait were not read: %s\n", read.message().c_str());
        }
        for (const std::string& sid : drivers_ ? drivers_->session_ids() : std::vector<std::string>{}) {
            const drivers::SessionSnapshot* snap = drivers_->session(sid);
            const auto bus_sid = numeric_session_id(sid);
            if (snap == nullptr || bus_sid == 0 || !window_session_allowed(sid, shown)) continue;
            if (attention_) attention_->session_polled(*snap, bus_sid, drivers_->session_activity(sid, now_ms), now_ms);
            (void)project_driver(*snap, bus_sid, &waiting);
        }
        if (attention_) (void)attention_->flush();
        // /load lists the archived sessions, as v1 did before any AI was started.
        if (picker_facts_) {
            if (const auto pickers = picker_facts_->tick(); !pickers.is_ok()) {
                std::fprintf(stderr, "nexus engine: what the pickers choose from was not written: %s\n", pickers.message().c_str());
            }
        }
        announce_store_log_damage();
        return pump_seat_endpoints();
    }
    // A recovered driver can drain its durable queue on this tick. Offer the already-restored mail first,
    // including mail from a previous restart that ended after acknowledging the recovery marker. It joins the driver's queue
    // and starts nothing: a stop the person had sent the server that went still comes before it is written.
    std::size_t progressed = 0;
    if (!std::exchange(startup_replay_offered_, true)) progressed = bus_->dispatch_cut_replays();
    if (drivers_) {
        if (const auto provisioned = provision_window_sessions(); !provisioned.is_ok()) {
            std::fprintf(stderr, "nexus engine: session creation needs recovery: %s\n",
                         provisioned.message().c_str());
        }
        const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        if (cfg_.allow_window_prompt && !dispatch_window_prompts(now_ms).is_ok()) {
            std::fprintf(stderr, "nexus engine: prompt delivery needs recovery\n");
        }
        serve_admin_asks(now_ms);
        const auto local_routes = window_prompt_routes();
        // How long a turn ran and when an AI is checked again are told by a clock that is never set back (v1
        // server.cpp:124); a test's clock is both.
        const std::uint64_t steady_ms = cfg_.clock_override != nullptr
            ? now_ms
            : static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now().time_since_epoch()).count());
        remind_goals(now_ms);
        if (outside_bridge_) {
            (void)outside_bridge_->recover(now_ms, bus::RecoverCause::AnswerNotSaved);
            (void)outside_bridge_->tell(now_ms);
        }
        if (outside_bus_) outside_bus_->tick();
        auto submit_claude_title = [this](const std::string& sid_str, std::uint64_t title_now_ms) {
            const auto jobs = shared_async_jobs();
            if (!jobs) return;
            auto job = drivers_->begin_claude_title(sid_str);
            if (!job) return;
            const std::string vendor = job->vendor_id;
            const std::uint64_t epoch = job->epoch;
            AsyncJobSpec spec;
            spec.ai_name = server_job_owner(job->ai_name);
            spec.session_id = sid_str;
            spec.conn = default_async_conn_;
            spec.tool_name = "claude_session_title";
            spec.passes_drain = true;
            spec.started_at_ms = title_now_ms;
            spec.deadline_ms = title_now_ms == 0 ? 0 : title_now_ms + 30000;
            spec.work = [req = std::move(job->request)](const std::atomic<bool>& cancel) -> std::string {
                if (cancel.load(std::memory_order_relaxed)) {
                    drivers::ClaudeTitleResult stopped;
                    stopped.code = drivers::ClaudeTitleResult::Code::Failed;
                    return drivers::encode_claude_title_result(stopped);
                }
                return drivers::encode_claude_title_result(drivers::read_claude_session_title(req));
            };
            spec.on_reply = [this, sid = sid_str, vendor, epoch](std::string reply) {
                if (drivers_ == nullptr) return;
                drivers_->finish_claude_title(sid, vendor, epoch, drivers::decode_claude_title_result(reply));
            };
            const auto failed = [] { return drivers::encode_claude_title_result(drivers::ClaudeTitleResult{}); };
            spec.make_timeout_reply = failed;
            spec.make_cancel_reply = failed;
            spec.make_stop_reply = failed;
            spec.make_error_reply = [](const std::string&) { return drivers::encode_claude_title_result(drivers::ClaudeTitleResult{}); };
            if (!jobs->submit(std::move(spec)).ok()) {
                std::fprintf(stderr, "nexus engine: could not read a claude session title for %s\n", sid_str.c_str());
                drivers_->drop_claude_title_read(sid_str, vendor, epoch);
            }
        };
        driver_polling_.tick(
            [this](const std::string& after) { return drivers_->next_session_id(after); },
            [this, now_ms, steady_ms, &local_routes, &submit_claude_title](const std::string& sid_str) {
                // Drain replies before publishing turn state. This tick also runs while
                // the window is disconnected. Never wait on one driver for another.
                const auto* before = drivers_->session(sid_str);
                if (before == nullptr) return;
                const auto prior_open_turn = before->open_turn;
                const auto prior_next_turn = before->next_turn;
                // Keep credit checks within the existing per-tick polling budget.
                if (before->credits.out()) {
                    bool reset = false;
                    if (!drivers_->check_session_credit_reset(sid_str, now_ms, reset).is_ok()) {
                        std::fprintf(stderr, "nexus engine: credit reset failed for %s\n", sid_str.c_str());
                    }
                }
                const auto poll = drivers_->poll_session(sid_str, 0, now_ms);
                if (!poll.is_ok()) {
                    std::fprintf(stderr, "nexus engine: driver poll failed for %s\n", sid_str.c_str());
                }
                submit_claude_title(sid_str, now_ms);
                (void)say_muse_stuck_line(*drivers_, starlark_.get(), sid_str, now_ms);
                const drivers::SessionSnapshot* snap = drivers_->session(sid_str);
                if (snap == nullptr) return;
                const auto bus_sid = numeric_session_id(sid_str);
                if (bus_sid == 0) return;
                const bool shown = window_session_allowed(sid_str, local_routes);
                if (ai_facts_) ai_facts_->session_seen(*snap, bus_sid, shown);
                if (shown && attention_) {
                    attention_->session_polled(*snap, bus_sid, drivers_->session_activity(sid_str, now_ms), steady_ms);
                }
                if (shown && !project_driver(*snap, bus_sid).is_ok()) {
                    std::fprintf(stderr, "nexus engine: session projection failed\n");
                }
                see_friend(*snap, bus_sid, now_ms);  // after its cursor, which friends read too
                bus::DriverSessionState dstate;
                dstate.driver_running = snap->driver_alive && !snap->driver_down;
                dstate.turn_open = snap->open_turn != 0;
                dstate.not_ready = drivers_->driver_not_ready(sid_str);
                dstate.active_children = snap->child_count;
                dstate.person_queued = static_cast<std::size_t>(std::count_if(
                    snap->queue.begin(), snap->queue.end(), [](const auto& q) { return !q.is_peer && !q.is_wake; }));
                dstate.replied = has_answer(*snap);
                if (prior_open_turn != snap->open_turn || prior_next_turn != snap->next_turn) {
                    dstate.last_turn_at_ms = now_ms;
                }
                if (prior_open_turn != 0 && snap->open_turn == 0) tell_house_turn_ended(*snap);
                if (job_sweeps_) job_sweeps_->turn_seen(snap->config.ai_name, sid_str, snap->open_turn, snap->next_turn);
                dstate.is_human_turn = snap->open_turn != 0 && !snap->open_turn_is_peer && !snap->open_turn_is_wake;
                // A restart that has become ready: the bus's stop becomes its hold for the person (AppRestart.tla TickHold).
                if (snap->await_person && !snap->stopped_by_person && !snap->closed &&
                    bus_->stopped(bus::ascii_lower(snap->config.ai_name))) {
                    const auto held = bus_->hold_for_person(bus::ascii_lower(snap->config.ai_name));
                    if (held.ok && cursor_) (void)cursor_->prompted_by_person(snap->config.ai_name);
                }
                bus_->on_driver_poll(bus_sid, dstate);
                if (!dstate.driver_running) {
                    (void)bus_->on_driver_exit(bus_sid);
                }
            },
            [] { return std::chrono::steady_clock::now(); });
        if (ai_facts_) {
            if (const auto facts = ai_facts_->tick(steady_ms); !facts.is_ok()) {
                std::fprintf(stderr, "nexus engine: the AIs' facts were not written: %s\n", facts.message().c_str());
            }
        }
        if (picker_facts_) {
            if (const auto pickers = picker_facts_->tick(); !pickers.is_ok()) {
                std::fprintf(stderr, "nexus engine: what the pickers choose from was not written: %s\n", pickers.message().c_str());
            }
        }
        if (attention_) {
            if (const auto marks = attention_->flush(); !marks.is_ok()) {
                std::fprintf(stderr, "nexus engine: the attention marks were not written: %s\n", marks.message().c_str());
            }
        }
        settle_limits(now_ms);
        feed_driver_holds(*bus_, *drivers_, now_ms);
    }
    if (drivers_) tick_claude_renewals(bus_clock_ ? bus_clock_->now_ms() : 0ULL);
    if (job_sweeps_) job_sweeps_->tick();
    retry_failed_login_seed_notice();
    if (legacy_account_homes_left_) legacy_account_homes_left_ = !move_legacy_account_homes();
    (void)announce_bus_set_aside();
    announce_store_log_damage();
    progressed += pump_seat_endpoints();
    progressed += pass_house(bus_clock_ ? bus_clock_->now_ms() : 0ULL);
    const bool friends_read = read_friends(engine_now_ms());
    progressed += bus_->tick();
    progressed += bus_->dispatch_all();
    // After the mail: what waits for an AI anyway opens its turn, and its friends' news rides on that one.
    if (friends_read) progressed += friend_turns_->wake(roster_ais_.size() + drivers_->session_ids().size());
    return progressed;
}

void UnifiedServerEngine::pump_sync() {
    if (server_sync_) {
        if (const auto st = server_sync_->tick(); !st.is_ok()) sync_error_ = st.message;
    }
    tick_terminals();
    if (bus_) {
        (void)tick_bus();
    }
}

Status UnifiedServerEngine::grant_capability(const std::string& actor, const std::string& grant) {
    if (!store_) return Status{Code::closed, 0, "grant_capability: store not open"};
    if (actor.empty() || grant.empty() || actor.find(':') != std::string::npos) {
        return Status{Code::invalid, 0, "grant_capability: invalid actor or grant"};
    }
    const store::Status st = store_->transact([&](store::Transaction& tx) {
        return tx.put("engine_grant", actor + ":" + grant, str_to_bytes("1"));
    });
    if (!st.is_ok()) return Status{Code::os, 0, "grant_capability: " + st.message()};
    return Status{};
}

Status UnifiedServerEngine::revoke_capability(const std::string& actor, const std::string& grant) {
    if (!store_) return Status{Code::closed, 0, "revoke_capability: store not open"};
    if (actor.empty() || grant.empty() || actor.find(':') != std::string::npos) {
        return Status{Code::invalid, 0, "revoke_capability: invalid actor or grant"};
    }
    const store::Status st = store_->transact([&](store::Transaction& tx) {
        return tx.put("engine_grant", actor + ":" + grant, str_to_bytes("0"));
    });
    if (!st.is_ok()) return Status{Code::os, 0, "revoke_capability: " + st.message()};
    return Status{};
}

std::uint64_t UnifiedServerEngine::engine_now_ms() const noexcept {
    return bus_clock_ ? bus_clock_->now_ms() : 0ULL;
}

void UnifiedServerEngine::set_roster_cairns(const ConfiguredRoster& roster) {
    roster_cairns_.clear();
    for (std::size_t i = 0; i < roster.ais.size() && i < roster.settings.size(); ++i) {
        const std::string& dir = roster.settings[i].cairns_dir;
        if (!dir.empty()) roster_cairns_[bus::ascii_lower(roster.ais[i])] = dir;
    }
}

Status UnifiedServerEngine::reload_configured_roster() {
    if (!open_ || !store_) return Status{Code::closed, 0, "reload_configured_roster: engine not open"};
    ConfiguredRoster loaded;
    if (Status rs = load_configured_roster(cfg_.state_dir, loaded); !rs.ok()) return rs;
    if (!loaded.files_present) {
        return Status{Code::invalid, 0, "reload_configured_roster: accounts.json and ais.json not present"};
    }
    if (loaded.fell_back) {
        // As v1's reload: refused with what is wrong, and nothing is applied.
        std::string why = "reload_configured_roster: refused";
        for (const std::string& line : loaded.notices) why += "\n" + line;
        return Status{Code::invalid, 0, why};
    }
    keep_last_roster(cfg_.state_dir, loaded);
    roster_files_present_ = true;
    roster_incomplete_ = loaded.incomplete;
    launch_roster_.incomplete = loaded.incomplete;
    roster_owner_ = std::move(loaded.owner);
    roster_org_ = std::move(loaded.workspace_org);
    roster_admin_ = std::move(loaded.admin_name);
    set_roster_cairns(loaded);
    roster_ais_ = std::move(loaded.ais);
    roster_is_admin_ = std::move(loaded.is_admin);
    roster_accounts_ = std::move(loaded.accounts);
    roster_account_lists_ = std::move(loaded.account_lists);
    roster_account_names_ = std::move(loaded.account_names);
    roster_account_emails_ = std::move(loaded.account_emails);

    std::error_code ec;
    for (const std::string& ai_name : roster_ais_) {
        std::filesystem::create_directories(cfg_.state_dir + "/work/" + ai_name, ec);
    }

    const store::Status roster_put = store_->transact([&](store::Transaction& tx) -> store::Status {
        if (auto ps = tx.put("roster", "owner", str_to_bytes(roster_owner_)); !ps.is_ok()) return ps;
        if (auto ps = tx.put("roster", "workspace_org", str_to_bytes(roster_org_)); !ps.is_ok()) return ps;
        if (!loaded.incomplete) {
            for (const auto& existing : tx.list("roster", "ai:")) {
                if (existing.key.rfind("ai:", 0) != 0) continue;
                const std::string name = existing.key.substr(3);
                if (std::find(roster_ais_.begin(), roster_ais_.end(), name) == roster_ais_.end()) {
                    if (auto es = tx.erase("roster", existing.key); !es.is_ok()) return es;
                }
            }
        }
        for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
            const std::string flag = (i < roster_is_admin_.size() && roster_is_admin_[i]) ? "admin" : "member";
            if (auto ps = tx.put("roster", "ai:" + roster_ais_[i], str_to_bytes(flag)); !ps.is_ok()) return ps;
        }
        return store::Status::ok();
    });
    if (!roster_put.is_ok()) {
        return Status{Code::os, 0, "reload_configured_roster: store update failed: " + roster_put.message()};
    }

    if (vault_) {
        for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
            const std::string& ai_name = roster_ais_[i];
            const bool is_admin = i < roster_is_admin_.size() && roster_is_admin_[i];
            if (const auto* existing = vault_->find_seat(ai_name); existing != nullptr) {
                if (existing->is_admin != is_admin) {
                    if (const auto sa = vault_->set_seat_admin(ai_name, is_admin); !sa.ok()) {
                        return Status{Code::os, 0, "reload_configured_roster: set_seat_admin failed: " + sa.message};
                    }
                }
                continue;
            }
            vault::PqIdentity ai_id;
            if (const auto cs = vault_->create_seat_identity(
                    ai_name, ai_name, vault::parse_owner(roster_owner_), ai_id, is_admin, false);
                !cs.ok()) {
                return Status{Code::os, 0, "reload_configured_roster: create_seat_identity failed: " + cs.message};
            }
        }
        if (!loaded.incomplete) {
            for (const auto& seat_rec : vault_->list_seats()) {
                if (seat_rec.is_server || !seat_rec.is_admin) continue;
                const bool in_roster =
                    std::find(roster_ais_.begin(), roster_ais_.end(), seat_rec.seat) != roster_ais_.end();
                if (!in_roster) {
                    if (const auto sa = vault_->set_seat_admin(seat_rec.seat, false); !sa.ok()) {
                        return Status{Code::os, 0, "reload_configured_roster: demote removed seat failed: " + sa.message};
                    }
                }
            }
        }
    }

    if (!loaded.incomplete) {
        std::lock_guard<std::mutex> lock(driver_cred_mu_);
        for (auto it = driver_credentials_.begin(); it != driver_credentials_.end();) {
            if (std::find(roster_ais_.begin(), roster_ais_.end(), it->second.ai_name) == roster_ais_.end()) {
                it = driver_credentials_.erase(it);
            } else {
                ++it;
            }
        }
    }
    note_roster_aside(loaded.notices);
    announce_roster_aside();
    return Status{};
}

bool UnifiedServerEngine::seat_is_admin(const std::string& ai_name) const {
    if (ai_name.empty()) return false;
    if (!roster_ais_.empty()) {
        for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
            if (roster_ais_[i] == ai_name) return i < roster_is_admin_.size() && roster_is_admin_[i];
        }
        return false;
    }
    // Files present and nobody kept: do not trust a vault admin bit left from an earlier roster.
    if (roster_files_present_) return false;
    if (vault_) {
        const auto* rec = vault_->find_seat(ai_name);
        if (rec != nullptr && !rec->is_server) return rec->is_admin;
    }
    return false;
}

std::string UnifiedServerEngine::seat_account(const std::string& ai_name) const {
    for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
        if (roster_ais_[i] == ai_name) {
            if (i < roster_accounts_.size() && !roster_accounts_[i].empty()) return roster_accounts_[i];
            break;
        }
    }
    return roster_owner_;
}

bool UnifiedServerEngine::has_grant(const std::string& actor, const std::string& grant) const {
    if (!store_ || actor.empty() || grant.empty() || actor.find(':') != std::string::npos) {
        return false;
    }
    store::Bytes row;
    if (store_->try_get_bytes("engine_grant", actor + ":" + grant, row) && grant_row_held(row)) return true;
    if (grant != "admin" && store_->try_get_bytes("engine_grant", actor + ":admin", row) && grant_row_held(row)) {
        return true;
    }
    return false;
}

std::vector<std::pair<std::string, std::string>> UnifiedServerEngine::rpc_exported_functions() {
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(sizeof(kStarlarkRpcExports) / sizeof(kStarlarkRpcExports[0]));
    for (const auto& e : kStarlarkRpcExports) {
        out.emplace_back(std::string(e.module), std::string(e.fn));
    }
    return out;
}

bool UnifiedServerEngine::is_sprint_verb_export(const std::string& mod, const std::string& fn) const {
    for (const auto& e : kStarlarkRpcExports) {
        if (e.module == mod && e.fn == fn) return e.sprint_verb;
    }
#if defined(NEXUS_APP_ENGINE_TESTS)
    for (const auto& e : cfg_.starlark_sprint_verbs_extra) {
        if (e.first == mod && e.second == fn) return true;
    }
#endif
    return false;
}

bool UnifiedServerEngine::authorize_starlark_rpc(const std::string& caller_ai, const std::string& mod,
                                                 const std::string& fn, std::string& args_json,
                                                 bool& out_is_extra, std::string& why) const {
    namespace jl = nexus::starlark::detail;
    out_is_extra = false;
    auto refuse = [&](std::string reason) {
        if (jobs_audit_ != nullptr) {
            (void)jobs_audit_->record(jobs::AuditKind::capability_refused, caller_ai.empty() ? "-" : caller_ai,
                                      "starlark.call", "refused",
                                      // The caller chose the names, up to a whole request long; the record is kept.
                                      mod.substr(0, 256) + ":" + fn.substr(0, 256) + ": " + reason.substr(0, 512));
        }
        why = "REFUSED: forbidden: " + std::move(reason);
        return false;
    };
    if (mod.empty() || mod.find("..") != std::string::npos || mod[0] == '/' || mod.rfind("./", 0) == 0) {
        return refuse("'" + mod + ":" + fn + "' is not exported for RPC");
    }
    if (fn.empty() || fn.rfind("test_", 0) == 0 || fn[0] == '_' || fn.rfind("walk_", 0) == 0) {
        return refuse("'" + fn + "' is not exported for RPC");
    }
    const StarlarkRpcExport* entry_def = nullptr;
    for (const auto& e : kStarlarkRpcExports) {
        if (e.module == mod && e.fn == fn) {
            entry_def = &e;
            break;
        }
    }
    if (entry_def == nullptr) {
#if defined(NEXUS_APP_ENGINE_TESTS)
        for (const auto& e : cfg_.starlark_rpc_exports_extra) {
            if (e.first == mod && e.second == fn) {
                out_is_extra = true;
                return true;
            }
        }
#endif
        return refuse("'" + mod + ":" + fn + "' is not exported for RPC");
    }
    if (!entry_def->grant.empty() && !has_grant(caller_ai, std::string(entry_def->grant))) {
        return refuse("'" + fn + "' needs " + std::string(entry_def->grant));
    }
    if (entry_def->caller_arg == kNoCallerArg) return true;

    if (caller_ai.empty()) return refuse("'" + fn + "' needs a bound caller");
    jl::JsonValue parsed;
    std::string perr;
    if (!jl::parse_json(args_json, parsed, perr) || !parsed.is_array()) {
        return refuse("'" + fn + "' takes a JSON array of arguments");
    }
    jl::JsonArray args = *parsed.as_array();
    const bool is_four_arg_dispatch =
        (mod == "scripts/sprint/mcp_verbs.star" && fn == "dispatch") ||
        (mod == "scripts/sprint/dashboard.star" && fn == "dispatch_dashboard_action");
    if (is_four_arg_dispatch && args.size() == 1) {
        // Optional params={} omitted (e.g. {"args":["next"]}): pad empty dict before binding caller.
        args.emplace_back(jl::JsonObject{});
    }
    const auto idx = static_cast<std::size_t>(entry_def->caller_arg);
    if (args.size() < idx) return refuse("'" + fn + "' is missing arguments before the caller");
    if (args.size() > idx) {
        const std::string* named = args[idx].as_string();
        if (named == nullptr || (!named->empty() && *named != caller_ai)) {
            return refuse("the caller is bound by the transport; a request may not name another seat");
        }
        args[idx] = jl::JsonValue(caller_ai);
    } else {
        args.emplace_back(caller_ai);
    }

    if (mod == "scripts/sprint/mcp_verbs.star" && fn == "verb_next" && args.size() > 1) {
        return refuse("'verb_next' takes at most 1 argument");
    }
    if (is_four_arg_dispatch) {
        if (args.size() > 4) {
            return refuse("'" + fn + "' takes at most 4 arguments");
        }
        const std::int64_t server_now_ms =
            static_cast<std::int64_t>(bus_clock_ ? bus_clock_->now_ms() : 0ULL);
        if (args.size() == 3) {
            args.emplace_back(server_now_ms);
        } else {
            // Never trust a request-supplied timestamp (e.g. forged heartbeat_ms / lease clock).
            args[3] = jl::JsonValue(server_now_ms);
        }
    }

    if (mod == "scripts/sprint/mcp_verbs.star" && fn == "dispatch") {
        const std::string* action = args.empty() ? nullptr : args[0].as_string();
        if (action == nullptr) return refuse("sprint dispatch needs an action");
        if (args.size() > 1 && !args[1].is_object()) {
            return refuse("sprint dispatch params must be an object");
        }
        const jl::JsonObject* params = args.size() > 1 ? args[1].as_object() : nullptr;
        auto param_str = [&](const char* k) -> std::string {
            if (params == nullptr) return "";
            const auto it = params->find(k);
            const std::string* v = (it != params->end()) ? it->second.as_string() : nullptr;
            return v ? *v : "";
        };
        auto has_param = [&](const char* k) { return params != nullptr && params->count(k) > 0; };
        for (const char* who_key : {"caller", "actor"}) {
            if (has_param(who_key)) {
                const auto it = params->find(who_key);
                const std::string* v = it->second.as_string();
                if (v == nullptr || (!v->empty() && *v != caller_ai)) {
                    return refuse("the caller is bound by the transport; payload may not name another " +
                                  std::string(who_key));
                }
            }
        }
        if (has_param("seat")) {
            const auto it = params->find("seat");
            const std::string* v = it->second.as_string();
            if (v == nullptr) return refuse("sprint seat parameter must be a string");
            if (!v->empty() && *v != caller_ai && *action != "unhook") {
                return refuse("the acting seat is bound by the transport; payload may not name another seat");
            }
        }
        bool coordinator_work = false;
        for (const auto v : kSprintCoordinatorVerbs) {
            if (*action == v) coordinator_work = true;
        }
        if (*action == "identity" && (has_param("name") || has_param("email"))) coordinator_work = true;
        if (*action == "hook" && param_str("role") == "coordinator") coordinator_work = true;
        if (*action == "hook" && has_param("kind") && param_str("kind") != "ai") coordinator_work = true;
        if (*action == "unhook" && has_param("seat") && !param_str("seat").empty() && param_str("seat") != caller_ai) {
            coordinator_work = true;
        }
        if (coordinator_work && !has_grant(caller_ai, std::string(kSprintCoordinateGrant))) {
            return refuse("sprint '" + *action + "' needs " + std::string(kSprintCoordinateGrant));
        }
    }
    args_json = dump_jv(jl::JsonValue(std::move(args)));
    return true;
}

Status UnifiedServerEngine::issue_driver_credential(const std::string& seat, std::string& out_credential) {
    return issue_seat_credential(seat, "0", /*is_child=*/false, out_credential);
}

Status UnifiedServerEngine::issue_seat_credential(const std::string& seat,
                                                  std::string_view session_id,
                                                  bool is_child,
                                                  std::string& out_credential) {
    out_credential.clear();
    const bool ready = open_ || seat_endpoints_ != nullptr;
    if (!ready || roster_name_unsafe(seat)) {
        return Status{Code::invalid, 0, "issue_driver_credential: invalid seat"};
    }
    if (session_id.empty()) {
        return Status{Code::invalid, 0, "issue_seat_credential: missing session_id"};
    }
    if (!roster_owner_.empty() && bus::ascii_lower(seat) == bus::ascii_lower(roster_owner_)) {
        return Status{Code::invalid, 0, "issue_driver_credential: owner principal cannot hold a driver credential"};
    }
    if (roster_ais_.empty()) {
        return Status{Code::invalid, 0, "issue_driver_credential: no AI roster configured"};
    }
    bool member = false;
    for (const std::string& name : roster_ais_) {
        if (name == seat) {
            member = true;
            break;
        }
    }
    if (!member) {
        return Status{Code::invalid, 0, "issue_driver_credential: seat is not on the roster"};
    }
    const std::string token = mint_driver_credential();
    if (token.empty()) {
        return Status{Code::os, 0, "issue_driver_credential: could not mint a credential"};
    }
    const std::string sid_str(session_id);
    std::lock_guard<std::mutex> lock(driver_cred_mu_);
    // Replace only this seat, session, and child flag. A parent endpoint and a child
    // endpoint for the same seat keep their own credentials.
    for (auto it = driver_credentials_.begin(); it != driver_credentials_.end();) {
        if (it->second.ai_name == seat && it->second.session_id == sid_str && it->second.is_child == is_child) {
            it = driver_credentials_.erase(it);
        } else {
            ++it;
        }
    }
    driver_credentials_.emplace(token, DriverSeatIdentity{seat, sid_str, is_child});
    out_credential = token;
    return Status{};
}

void UnifiedServerEngine::revoke_seat_credential(std::string_view credential) {
    if (credential.empty()) return;
    std::lock_guard<std::mutex> lock(driver_cred_mu_);
    driver_credentials_.erase(std::string(credential));
}

std::optional<DriverSeatIdentity> UnifiedServerEngine::identity_for_driver_credential(std::string_view credential) const {
    if (credential.empty()) return std::nullopt;
    std::lock_guard<std::mutex> lock(driver_cred_mu_);
    const auto it = driver_credentials_.find(std::string(credential));
    if (it == driver_credentials_.end()) return std::nullopt;
    return it->second;
}

std::string UnifiedServerEngine::principal_for_driver_credential(std::string_view credential) const {
    const auto id = identity_for_driver_credential(credential);
    return id.has_value() ? id->ai_name : std::string{};
}

namespace {

std::string attach_starlark_error(std::string reply, const std::string& err) {
    if (err.empty()) return reply;
    namespace jl = nexus::starlark::detail;
    std::size_t end = reply.size();
    while (end > 0 && (reply[end - 1] == ' ' || reply[end - 1] == '\n' ||
                       reply[end - 1] == '\r' || reply[end - 1] == '\t')) {
        --end;
    }
    if (end == 0 || reply[end - 1] != '}') return reply;
    std::size_t prev = end - 1;
    while (prev > 0 && (reply[prev - 1] == ' ' || reply[prev - 1] == '\n' ||
                        reply[prev - 1] == '\r' || reply[prev - 1] == '\t')) {
        --prev;
    }
    const bool empty_obj = (prev > 0 && reply[prev - 1] == '{');
    std::string field = (empty_obj ? "\"starlark_error\":" : ",\"starlark_error\":") + jl::json_escape(err);
    reply.insert(end - 1, field);
    return reply;
}

}  // namespace

namespace {

// Whether an AI asks for its own shell: what comes back is its files and diffs, which it edits by what it reads, so only what
// the vault names is taken out of it (broker/mcp_server.cpp make_tool_response).
bool asks_for_its_shell(std::string_view request_json) {
    if (request_json.find(broker::kProjectShell) == std::string_view::npos) return false;
    broker::JsonValue request;
    std::string why, method, name;
    if (!broker::parse_json(request_json, request, why, false, 1u << 26) || !request.get_string("method", method)) return false;
    const broker::JsonValue* params = request.find("params");
    return method == "tools/call" && params != nullptr && params->get_string("name", name) && name == broker::kProjectShell;
}

}  // namespace

std::string UnifiedServerEngine::handle_driver_rpc(std::string_view credential, std::string_view request_json) {
    if (!open_) return R"({"ok":false,"error":"engine not open"})";
    if (const Status stop = fail_stop(); !stop.ok()) return fail_stop_reply(stop.what.c_str());
    const auto id = identity_for_driver_credential(credential);
    if (!id.has_value() || id->ai_name.empty()) {
        return std::string(R"({"ok":false,"error":"REFUSED: unknown driver credential"})");
    }
    std::string reply = handle_rpc_inner(id->ai_name, request_json, default_async_conn_, {},
                                         id->session_id, id->is_child);
    if (const Status stop = fail_stop(); !stop.ok()) return fail_stop_reply(stop.what.c_str());
    reply = attach_starlark_error(std::move(reply), starlark_last_error());
    if (shared_redactor_ && !reply.empty()) {
        return shared_redactor_->scrub(reply);
    }
    return reply;
}

std::string UnifiedServerEngine::handle_driver_rpc_async(
    std::string_view credential, std::string_view request_json,
    AsyncConnectionTag conn, broker::McpServer::Reply on_reply,
    bool mcp_only) {
    if (!open_) return R"({"ok":false,"error":"engine not open"})";
    // Fail stop (row 3.8, ENG-4): once the store has failed no answer is given. A seat's harness is sent nothing; its
    // connection ends when the server exits.
    const auto stopped_reply = [mcp_only](const Status& stop) {
        return mcp_only ? std::string() : fail_stop_reply(stop.what.c_str());
    };
    if (const Status stop = fail_stop(); !stop.ok()) return stopped_reply(stop);
    const auto id = identity_for_driver_credential(credential);
    if (!id.has_value() || id->ai_name.empty()) {
        return std::string(R"({"ok":false,"error":"REFUSED: unknown driver credential"})");
    }
    const AsyncConnectionTag resolved =
        (conn.connection_id == 0 && conn.generation == 0) ? default_async_conn_ : conn;
    const auto scrubbed = [this, own = asks_for_its_shell(request_json)](const std::string& text) {
        return own ? shared_redactor_->scrub_known(text) : shared_redactor_->scrub(text);
    };
    broker::McpServer::Reply wrapped;
    if (on_reply) {
        wrapped = [this, scrubbed, user_reply = std::move(on_reply)](std::string late) mutable {
            if (!open_ || !fail_stop().ok()) return;
            if (shared_redactor_ && !late.empty()) {
                late = scrubbed(late);
            }
            user_reply(std::move(late));
        };
    }
    std::string reply = handle_rpc_inner(id->ai_name, request_json, resolved, std::move(wrapped),
                                         id->session_id, id->is_child, mcp_only);
    if (const Status stop = fail_stop(); !stop.ok()) return stopped_reply(stop);
    if (!reply.empty()) {
        reply = attach_starlark_error(std::move(reply), starlark_last_error());
        if (shared_redactor_) {
            reply = scrubbed(reply);
        }
    }
    return reply;
}

std::size_t UnifiedServerEngine::pump_seat_endpoints() {
    // Fail stop (row 3.8, ENG-4): nothing is read from a seat or sent to one once the store has failed.
    if (!seat_endpoints_ || !fail_stop().ok()) return 0;
    return seat_endpoints_->pump_nonblocking();
}

bool UnifiedServerEngine::has_open_seat_endpoints() const noexcept {
    return seat_endpoints_ != nullptr && seat_endpoints_->has_open_endpoints();
}

bool UnifiedServerEngine::wait_for_seat_or_async_wakeup(int timeout_ms, core::platform::native_handle loop_connection,
                                                        const std::vector<std::intptr_t>& windows) {
    if (timeout_ms <= 0) return false;
    if (has_pending_async_completions()) return true;
    const bool has_async = has_active_async_work();
    if (has_open_seat_endpoints()) {
        // One wait over every source the loop serves, never one source after another: the seat endpoints' sockets,
        // the loop's own L6 connection, the windows on other machines, the shells, and the async coordinator's wakeup handle while
        // jobs run.
        std::vector<int> loop_fds;
        for (const auto window : windows) loop_fds.push_back(static_cast<int>(window));
        if (loop_connection != core::platform::invalid_handle) loop_fds.push_back(static_cast<int>(loop_connection));
        if (outside_bus_) {
            for (const int ofd : outside_bus_->poll_fds()) loop_fds.push_back(ofd);
        }
        if (has_async) {
            if (const auto jobs = shared_async_jobs()) {
                const core::platform::native_handle wake = jobs->wakeup_read_handle();
                if (wake != core::platform::invalid_handle) loop_fds.push_back(static_cast<int>(wake));
            }
        }
        // Every source wakes it, so with no job running it may wait as long as the drivers may (server_pace.h).
        const int slice = has_async ? std::min(timeout_ms, 2) : timeout_ms;
        const bool ready = seat_endpoints_->wait_for_io(slice, loop_fds);
        return ready || has_pending_async_completions();
    }
    if (has_async) {
        const int slice = timeout_ms > 2 ? 2 : timeout_ms;
        wait_for_async_wakeup(slice);
        return has_pending_async_completions();
    }
    return false;
}

void UnifiedServerEngine::set_async_mcp_tool_planner(AsyncMcpToolPlanner planner) {
    async_mcp_planner_ = std::move(planner);
}

UnifiedServerEngine::ChildBatchHooks UnifiedServerEngine::grok_batch_hooks() {
    // The batch of the session a call came from, and only its own AI's.
    const auto batch_of = [this](const broker::CallerContext& caller) -> drivers::grok_batch::GrokBatchRunner* {
        const auto* snap = drivers_ ? drivers_->session(caller.session_id) : nullptr;
        if (snap == nullptr || snap->config.ai_name != caller.ai_name || caller.is_child) return nullptr;
        return drivers_->grok_batch_runner(caller.session_id);
    };
    const auto args_of = [](const broker::JsonValue& args) {
        drivers::JsonValue out;
        (void)drivers::parse_json(broker::dump_json(args), out);
        return out;
    };
    const auto result_of = [](const broker::CallerContext& caller, const broker::JsonValue& args,
                              const drivers::grok_batch::ToolResult& said) {
        broker::BrokerInfraResult r;
        r.ok = !said.is_error;
        r.text = said.text;
        r.capability = "child.batch";
        args.get_string("action", r.action);
        if (!args.get_string("task_id", r.target)) args.get_string("batch_id", r.target);
        r.domain = caller.access_domain();
        return r;
    };
    ChildBatchHooks hooks;
    hooks.visible = [batch_of](const broker::CallerContext& caller) { return batch_of(caller) != nullptr; };
    hooks.tool = [=](const broker::CallerContext& caller, const broker::JsonValue& args) -> std::optional<broker::BrokerInfraResult> {
        auto* batch = batch_of(caller);
        if (batch == nullptr) return std::nullopt;
        const auto said = batch->handle_tool(args_of(args));
        return said ? std::optional(result_of(caller, args, *said)) : std::nullopt;
    };
    hooks.wait = [=](const broker::CallerContext& caller, const broker::JsonValue& args, std::uint64_t job,
                           AsyncJobSpec::CancelFn&) {
        auto* batch = batch_of(caller);
        if (batch == nullptr) return false;
        // A wait its caller has left still ends at its deadline here, to nobody.
        auto done = [this, result_of, caller, args, job](const drivers::grok_batch::ToolResult& said) {
            (void)complete_child_batch_wait(job, result_of(caller, args, said));
        };
        if (const auto said = batch->handle_tool_with_reply(args_of(args), done)) done(*said);
        return true;
    };
    return hooks;
}

void UnifiedServerEngine::set_child_batch_hooks(ChildBatchHooks hooks) {
    child_batch_hooks_ = std::move(hooks);
}

std::shared_ptr<AsyncJobCoordinator> UnifiedServerEngine::shared_async_jobs() const {
    std::lock_guard<std::mutex> lock(async_jobs_ptr_mu_);
    return async_jobs_;
}

bool UnifiedServerEngine::complete_child_batch_wait(std::uint64_t job_id, const broker::BrokerInfraResult& result) {
    const auto jobs = shared_async_jobs();
    if (!jobs) return false;
    std::shared_ptr<broker::BrokerInfraResult> slot;
    {
        std::lock_guard<std::mutex> lock(pending_batch_mu_);
        const auto it = pending_batch_results_.find(job_id);
        if (it == pending_batch_results_.end()) return false;
        slot = it->second;
        pending_batch_results_.erase(it);
    }
    if (slot) *slot = result;
    return jobs->complete(job_id, "ok");
}

std::size_t UnifiedServerEngine::pending_batch_wait_count() const {
    std::lock_guard<std::mutex> lock(pending_batch_mu_);
    return pending_batch_results_.size();
}

AsyncConnectionTag UnifiedServerEngine::open_async_connection(std::uint64_t connection_id, bool child) {
    {
        std::lock_guard<std::mutex> lk(async_conn_sessions_mu_);
        async_conn_sessions_.erase(connection_id);
    }
    const auto jobs = shared_async_jobs();
    const AsyncConnectionTag tag =
        jobs ? jobs->open_connection(connection_id) : AsyncConnectionTag{connection_id, 0};
    std::lock_guard<std::mutex> lock(async_conn_child_mu_);
    async_conn_child_[connection_id] = child;
    return tag;
}

AsyncConnectionTag UnifiedServerEngine::ensure_async_connection(std::uint64_t connection_id) {
    const auto jobs = shared_async_jobs();
    const bool already = jobs && jobs->active_generation(connection_id) != 0;
    const AsyncConnectionTag tag =
        jobs ? jobs->ensure_connection(connection_id) : AsyncConnectionTag{connection_id, 0};
    // A fresh id here is the owner window (L6 or SSP). Those calls run as the owner, and the
    // owner is not an admin seat, so the secrets gates refuse there anyway. An id already
    // accepted as a child keeps that flag.
    if (!already) {
        std::lock_guard<std::mutex> lock(async_conn_child_mu_);
        async_conn_child_[connection_id] = false;
    }
    return tag;
}

bool UnifiedServerEngine::async_connection_is_child(std::uint64_t connection_id) const {
    std::lock_guard<std::mutex> lock(async_conn_child_mu_);
    const auto it = async_conn_child_.find(connection_id);
    if (it != async_conn_child_.end()) return it->second;
    // Fail closed: a seat-range id with no accept record is a child.
    return connection_id >= SeatEndpointManager::kSeatConnIdBase;
}

bool UnifiedServerEngine::bind_async_connection_session(AsyncConnectionTag conn,
                                                        std::string ai_name,
                                                        std::string session_id) {
    if (ai_name.empty() || session_id.empty()) return false;
    const auto jobs = shared_async_jobs();
    if (!jobs || !jobs->is_connection_active(conn)) return false;
    std::lock_guard<std::mutex> lk(async_conn_sessions_mu_);
    async_conn_sessions_[conn.connection_id] =
        BoundConnectionSession{conn.generation, std::move(ai_name), std::move(session_id)};
    return true;
}

// Row 1.16: the definitions the drivers' starts wait on, read off the loop: nova-config's row through ask_registry,
// then git inside each AI's wall (committed_definition.h). Each lands in the drivers, which start on it or refuse.
AsyncConnectionTag UnifiedServerEngine::committed_conn(const std::string& session_id, const std::string& ai) {
    // Connections the engine opens for itself, one per session, above any transport's ids.
    constexpr std::uint64_t kCommittedConnBase = std::uint64_t{1} << 62;
    auto it = committed_conns_.find(session_id);
    if (it == committed_conns_.end()) {
        const AsyncConnectionTag tag = open_async_connection(kCommittedConnBase + committed_conns_.size());
        it = committed_conns_.emplace(session_id, tag).first;
    }
    (void)bind_async_connection_session(it->second, ai, session_id);
    return it->second;
}

core::platform::Status UnifiedServerEngine::ask_registry(const std::string& session_id, const std::string& ai,
                                                         RegistryLanded landed) {
    const auto jobs = shared_async_jobs();
    if (!jobs) return Status{Code::invalid, 0, "the server is closing"};
    std::string text;
    std::string why;
    std::vector<std::string> command;
    if (!read_identities(cfg_.state_dir, text, why)) return Status{Code::invalid, 0, why};
    if (const auto parsed = drivers::parse_identities_config(text, command); !parsed.is_ok()) {
        return Status{Code::invalid, 0, parsed.message()};
    }
    if (command.front().find('/') == std::string::npos && !cfg_.nova_bin_dir.empty()) {
        const std::string packaged = cfg_.nova_bin_dir + "/" + command.front();
        std::error_code ec;
        if (std::filesystem::exists(packaged, ec)) command.front() = packaged;
    }
    if (command.front().find('/') == std::string::npos) {
        std::string found = find_on_path(command.front());  // v1's launcher ran it by its name
        if (found.empty()) return Status{Code::invalid, 0, command.front() + " is not in the server's PATH"};
        command.front() = std::move(found);
    }
    broker::CommandSpec run;
    run.argv = drivers::registry_show_argv(command, ai);
    run.program = run.argv.front();
    // What nova-config reads of the server's environment (v1's launcher ran it in the server's own).
    for (const char* name : {"PATH", "HOME", "USER", "LOGNAME", "TMPDIR", "NOVA_CONFIG_DB", "NOVA_PG_DSN", "NOVA_PG_PASSWORD"}) {
        std::string value;
        if (core::platform::environment_value(name, value) && !value.empty()) run.env.push_back(std::string(name) + "=" + value);
    }
    AsyncJobSpec spec;
    spec.ai_name = server_job_owner(ai);  // a /restart stops the AI's jobs, and this is its start
    spec.session_id = session_id;
    spec.conn = committed_conn(session_id, ai);
    spec.tool_name = "registry_definition";
    spec.started_at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    spec.deadline_ms = spec.started_at_ms + kCommittedGitTimeoutMs + 1000;
    // Each reply is one byte, '+' or '-', then nova-config's answer or why there is none.
    spec.work = [run, runner = cfg_.registry_runner](const std::atomic<bool>&) -> std::string {
        broker::HostProcessRunner host;
        const broker::CommandOutput out =
            (runner != nullptr ? *runner : host).run(run, static_cast<int>(kCommittedGitTimeoutMs / 1000), {});
        if (!out.spawn_error.empty()) return "-it did not start: " + out.spawn_error;
        if (out.timed_out) return "-it did not answer in " + std::to_string(kCommittedGitTimeoutMs / 1000) + " s";
        if (out.exit_code != 0) return "-it exited " + std::to_string(out.exit_code);
        return "+" + out.stdout_text;
    };
    spec.on_reply = [this, landed = std::move(landed)](std::string reply) {
        const bool ok = !reply.empty() && reply.front() == '+';
        if (ok && git_grant_ != nullptr) git_grant_->learn(reply.substr(1));
        landed(ok, reply.empty() ? std::string("no answer") : reply.substr(1));
    };
    spec.make_timeout_reply = [] { return std::string("-it did not answer in time"); };
    spec.make_cancel_reply = [] { return std::string("-it was stopped"); };
    spec.make_stop_reply = [] { return std::string("-it was stopped"); };
    spec.make_error_reply = [](const std::string& error) { return "-" + error; };
    return jobs->submit(std::move(spec));
}

void UnifiedServerEngine::make_committed_loader() {
    CommittedLoadConfig lcfg;
    lcfg.git_program = cfg_.git_program.empty() ? find_git_program() : cfg_.git_program;
    auto done = [this](const std::string& session_id, std::uint64_t, const drivers::Status& status,
                       const drivers::CommittedInstructionsResult& result) {
        if (drivers_ == nullptr || drivers_->session(session_id) == nullptr) return;
        const std::string ai = drivers_->session(session_id)->config.ai_name;
        if (const auto read = committed_loader_->view(session_id); read && !read->pronouns.empty()) pronouns_[ai] = read->pronouns;
        const auto landed =
            drivers_->definition_landed(session_id, status, result, bus_clock_ ? bus_clock_->now_ms() : 0ULL);
        if (!landed.is_ok()) {
            std::fprintf(stderr, "nexus-server: %s's driver did not start: %s\n", ai.c_str(), landed.message().c_str());
        }
    };
    committed_loader_ = std::make_unique<CommittedDefinitionLoader>(
        *walled_runner_, [this](const std::string& id, const std::string& ai) { return committed_conn(id, ai); },
        std::move(lcfg), std::move(done), nullptr,
        [this](const std::string& id, const std::string& ai, RegistryLanded landed) {
            return ask_registry(id, ai, std::move(landed));
        });
}

void UnifiedServerEngine::read_wanted_definitions() {
    if (drivers_ == nullptr || walled_runner_ == nullptr) return;
    for (const std::string& id : drivers_->take_wanted_definitions()) {
        const auto* snap = drivers_->session(id);
        if (snap == nullptr) continue;
        if (committed_loader_ == nullptr) make_committed_loader();
        const std::string ai = snap->config.ai_name;
        const std::string harness(drivers::harness_name(snap->config.harness));
        if (cfg_.committed_definition_source) {
            if (auto def = cfg_.committed_definition_source(ai)) {
                pronouns_[ai] = def->pronouns;
                (void)committed_loader_->load(id, std::move(*def));
            } else {
                (void)drivers_->definition_landed(id, drivers::Status::refused("no definition for " + ai), {}, 0);
            }
            continue;
        }
        (void)committed_loader_->load_from_registry(id, ai, harness);
    }
}

std::optional<std::pair<std::string, std::string>> UnifiedServerEngine::async_connection_session(
    std::uint64_t connection_id) const {
    std::lock_guard<std::mutex> lk(async_conn_sessions_mu_);
    const auto it = async_conn_sessions_.find(connection_id);
    if (it == async_conn_sessions_.end()) return std::nullopt;
    return std::make_pair(it->second.ai_name, it->second.session_id);
}

void UnifiedServerEngine::on_async_connection_closed(std::uint64_t connection_id) {
    {
        std::lock_guard<std::mutex> lk(async_conn_sessions_mu_);
        async_conn_sessions_.erase(connection_id);
    }
    if (broker_) {
        const auto jobs = shared_async_jobs();
        const std::uint64_t generation = jobs ? jobs->active_generation(connection_id) : 0;
        broker_->forget_connection(std::to_string(connection_id) + "." + std::to_string(generation));
    }
    if (const auto jobs = shared_async_jobs()) jobs->on_connection_closed(connection_id);
    std::lock_guard<std::mutex> lock(async_conn_child_mu_);
    async_conn_child_.erase(connection_id);
}

bool UnifiedServerEngine::prompt_waits_for_jobs(const sync::PromptOutboxRecord& row, std::set<std::string>& held) {
    const auto* session = drivers_ ? drivers_->session(row.session_id) : nullptr;
    if (session == nullptr || !job_sweeps_) return false;
    const auto route = row.action.empty() ? route_slash_command(starlark_.get(), row.prompt) : std::optional<SlashRoute>{};
    if (held.count(row.session_id) != 0) {
        // In their order: a stop or a close waits for nothing, so what it is behind goes at the next pass, and then it.
        if (row.action == sync::kCmdSessionStop || row.action == sync::kCmdSessionClose ||
            (route && (route->op == "stop" || route->op == "restart"))) {
            job_sweeps_->stop_waiting(row.session_id);
        }
        return true;
    }
    if (!route || route->op != "prompt" || session->open_turn != 0) return false;
    const auto id = numeric_session_id(row.session_id);
    if (id == 0 || bus_->return_summary(id).empty() || !job_sweeps_->turn_waits(session->config.ai_name, row.session_id)) return false;
    held.insert(row.session_id);
    return true;
}

void UnifiedServerEngine::drop_declarations(const std::string& ai) {
    const std::string low = bus::ascii_lower(ai);
    std::vector<std::pair<std::string, std::string>> held;
    for (const jobs::OwnedEntry& own : owned_ledger_->entries()) {
        if (own.origin.empty() && bus::ascii_lower(own.owner) == low) held.emplace_back(own.owner, own.id);
    }
    for (const auto& [owner, id] : held) {
        if (const Status st = owned_ledger_->release(owner, id); !st.ok()) {
            std::fprintf(stderr, "nexus engine: %s of %s was not dropped with the stop: %s\n", id.c_str(), owner.c_str(), st.what.c_str());
        }
    }
    if (job_sweeps_) job_sweeps_->forget(ai);
}

broker::CallerContext UnifiedServerEngine::seat_caller(const std::string& ai) const {
    broker::CallerContext caller;
    caller.ai_name = ai;
    caller.owner = roster_owner_;
    caller.account = seat_account(ai);
    caller.workspace_org = roster_org_;
    caller.is_admin = seat_is_admin(ai);
    caller.session_id = "0";  // This authenticates the seat without an originating tab.
    return caller;
}

// The sweeps' own connection: no client's id (they are counted up from 1).
constexpr std::uint64_t kSweepConnectionId = ~std::uint64_t{0};

void UnifiedServerEngine::open_job_sweeps() {
    sweep_conn_ = open_async_connection(kSweepConnectionId);
    job_sweeps_ = std::make_unique<JobSweeps>(
        *owned_ledger_,
        [this](const std::string& ai, const std::string& host, const std::string& job, JobSweeps::Answer answer) {
            const broker::CallerContext caller = seat_caller(ai);
            if (!broker_ || !caller.is_valid()) return false;
            struct Restore {
                AsyncConnectionTag& slot;
                AsyncConnectionTag prev;
                ~Restore() { slot = prev; }
            } restore{active_async_conn_, active_async_conn_};
            active_async_conn_ = sweep_conn_;
            return broker_->look_at_ssh_job(caller, host, job, [answer = std::move(answer), job](const broker::CommandOutput* out) {
                if (out == nullptr || out->timed_out || !out->spawn_error.empty()) {
                    answer(broker::ssh_job::MachineAnswer{});  // the machine was not reached
                    return;
                }
                answer(broker::ssh_job::read_machine_answer(out->exit_code, out->stdout_text, job));
            });
        },
        [this] { return jobs_clock_->now_seconds(); }, load_ended_ssh_jobs(*store_),
        [this](const std::string& ai, const std::vector<std::string>& lines) {
            if (const Status st = save_ended_ssh_jobs(*store_, ai, lines); !st.ok()) {
                std::fprintf(stderr, "nexus engine: the ended jobs of %s were not kept: %s\n", ai.c_str(), st.what.c_str());
            }
        });
    bus_->set_left_running_fn([this](const std::string& ai) { return job_sweeps_ ? job_sweeps_->lines(ai) : std::vector<std::string>{}; },
                              [this](const std::string& ai, const std::vector<std::string>& lines) {
                                  if (job_sweeps_) job_sweeps_->told(ai, lines);
                              });
    open_return_summary();
    bus_->set_due_declarations_fn(
        [this](const std::string& ai) { return stored_owned_work_ ? stored_owned_work_->due(ai) : std::vector<std::string>{}; },
        [this](const std::string& ai, const std::vector<std::string>& lines) {
            if (stored_owned_work_) stored_owned_work_->asked(ai, lines);
        });
    bus_->set_summary_waits_fn([this](const std::string& ai, std::uint64_t session) {
        return job_sweeps_ && job_sweeps_->turn_waits(ai, std::to_string(session));
    });
    // Every conversation is owed a summary once: the server started again (v1).
    for (const std::string& sid : drivers_ ? drivers_->session_ids() : std::vector<std::string>{}) {
        const auto bus_sid = numeric_session_id(sid);
        const auto* snap = drivers_->session(sid);
        if (bus_sid == 0 || snap == nullptr) continue;
        bus::DriverSessionState state;
        state.restarted_since_last_turn = state.server_started = true;
        state.replied = has_answer(*snap);
        bus_->on_driver_state(bus_sid, state);
    }
    // What became of each AI's jobs while the server was away: known by its next turn's summary. One the person stopped
    // starts nothing.
    for (const std::string& ai : roster_ais_) {
        if (!bus_->stopped(ai)) job_sweeps_->turn_edge(ai);
    }
}

void UnifiedServerEngine::pause_job_sweeps() {
    if (!job_sweeps_) return;
    job_sweeps_->pause(60);
    if (const auto jobs = shared_async_jobs()) jobs->on_connection_closed(kSweepConnectionId);
    sweep_conn_ = open_async_connection(kSweepConnectionId);
}

void UnifiedServerEngine::stop_ai_async_jobs(std::string_view ai_name) {
    if (const auto jobs = shared_async_jobs()) jobs->on_ai_stopped(ai_name);
}

void UnifiedServerEngine::resume_ai_async_jobs(std::string_view ai_name) {
    if (const auto jobs = shared_async_jobs()) jobs->on_ai_resumed(ai_name);
}

std::size_t UnifiedServerEngine::check_async_deadlines() {
    const auto jobs = shared_async_jobs();
    if (!jobs) return 0;
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    return jobs->check_deadlines(now_ms);
}

std::size_t UnifiedServerEngine::drain_async_completions() {
    std::size_t count = 0;
    if (project_shell_) project_shell_->look_for_waiting_messages();
    if (git_grant_) git_grant_->look();
    if (walled_runner_) count += walled_runner_->drain_stream_chunks();
    const auto jobs = shared_async_jobs();
    if (jobs) count += jobs->drain_completions();
    read_wanted_definitions();
    return count;
}

void UnifiedServerEngine::wait_for_async_wakeup(int timeout_ms) {
    if (const auto jobs = shared_async_jobs()) jobs->wait_for_wakeup(timeout_ms);
}

std::size_t UnifiedServerEngine::running_async_job_count() const {
    const auto jobs = shared_async_jobs();
    return jobs ? jobs->running_job_count() : 0;
}

bool UnifiedServerEngine::has_active_async_work() const {
    const auto jobs = shared_async_jobs();
    return jobs && jobs->has_active_work();
}

bool UnifiedServerEngine::has_pending_async_completions() const {
    const auto jobs = shared_async_jobs();
    return jobs && jobs->has_pending_completions();
}

std::string UnifiedServerEngine::async_drain_refusal() const {
    const auto jobs = shared_async_jobs();
    if (!jobs) return {};
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    return jobs->format_drain_refusal(now_ms);
}


std::string UnifiedServerEngine::apply_script_effect(const ScriptEffect& effect, const std::string& upstream_id) {
    if (effect.op == ScriptEffect::Op::BusSend) {
        bus::SendRequest req;
        req.from_ai = effect.seat;
        req.to = effect.to;
        req.subject = effect.subject;
        req.body = effect.body;
        req.upstream_id = upstream_id;
        const auto rcpt = bus_->send(req);
        if (rcpt.status.ok || rcpt.status.code == "duplicate_upstream") return {};
        // By the bus's own code and words, never "sent".
        return "bus send refused: " + rcpt.status.code + ": " + rcpt.status.message;
    }
    std::lock_guard<std::mutex> g(game_mu_);
    const bool claim = effect.op == ScriptEffect::Op::Claim;
    const std::string failed = claim ? "reservation claim failed: " : "reservation release failed: ";
    // One claim per seat, as active_reserves_ keeps it: the seat's earlier claim leaves its ledger first, and the new
    // one is declared before it is reported. So a claim carried out twice is still one claim.
    if (const std::string why = release_sprint_claims(*owned_ledger_, effect.seat); !why.empty()) return failed + why;
    active_reserves_.erase(effect.seat);
    if (!claim) return {};
    jobs::OwnedEntry oe;
    if (const Status ds = owned_ledger_->declare(effect.seat, std::string(kSprintClaimWhat) + effect.card, "",
                                                 std::string(kSprintClaimHowToStop), oe,
                                                 std::string(kSprintClaimOrigin));
        !ds.ok()) {
        return failed + ds.what;
    }
    active_reserves_[effect.seat] = effect.card;
    return {};
}

bool UnifiedServerEngine::settle_script_outbox(std::string* refused) {
    const std::lock_guard<std::mutex> one(script_outbox_mu_);
    using Outcome = ScriptOutboxHands::Outcome;
    ScriptOutboxHands hands;
    hands.carry_out = [&](const ScriptEffect& effect, const std::string& upstream_id, std::string& why) {
        why = apply_script_effect(effect, upstream_id);
        if (why.empty()) return Outcome::Done;
        return store_->failed() ? Outcome::Owed : Outcome::Refused;
    };
    hands.refused = [&](const ScriptEffect& effect, const std::string& why) {
        if (refused != nullptr && refused->empty()) *refused = why;
        std::fprintf(stderr, "nexus engine: a sprint call's effect was refused after its commit: %s\n", why.c_str());
        if (jobs_audit_ != nullptr) {
            (void)jobs_audit_->record(jobs::AuditKind::capability_refused, effect.seat.empty() ? "-" : effect.seat,
                                      "sprint_outbox", "refused", why);
        }
    };
    hands.forget_ids = [&] { (void)bus_->forget_upstream_ids(kScriptUpstreamPrefix); };
#if defined(NEXUS_APP_ENGINE_TESTS)
    hands.stopped = [&](const char* step, const ScriptEffect*) {
        return cfg_.script_outbox_stop && cfg_.script_outbox_stop(step);
    };
#endif
    return engine::settle_script_outbox(*store_, hands);
}

starlark::CallResult UnifiedServerEngine::call_script(const std::string& module, const std::string& fn,
                                                      const std::string& args_json, bool exported_only,
                                                      const std::string& caller_ai, bool in_sprint_verb) {
    starlark::CallResult res;
    store::Status committed = store::Status::ok();
    // A call whose reads went stale before its commit has done nothing yet: it runs again on what is there now.
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!settle_script_outbox()) {
            res = {};
            res.error = "an earlier sprint call's messages are not sent yet: the store does not take writes";
            return res;
        }
        ScriptTx script(*store_);
        const starlark::CapabilityHost::CallContext ctx{caller_ai, in_sprint_verb, &script};
        res = exported_only ? starlark_->call_exported(module, fn, args_json, std::nullopt, ctx)
                            : starlark_->call(module, fn, args_json, std::nullopt, ctx);
        if (!res.ok) return res;
        committed = script.commit();
        if (committed.code() != store::Status::Code::Conflict) break;
    }
    if (!committed.is_ok()) {
        res.ok = false;
        res.result_json.clear();
        res.error = std::string("sprint store commit ") + store::code_name(committed.code()) + ": " + committed.message();
        return res;
    }
    (void)settle_script_outbox();
    return res;
}

bool UnifiedServerEngine::dispatch_starlark_capability(
    const std::string& cap,
    const std::string& args_json,
    const starlark::CapabilityHost::CallContext& call_ctx,
    std::string& out_json,
    bool& handled) {
    if (call_ctx.dispatcher_state != nullptr) {
        return dispatch_script_capability(cap, args_json, call_ctx, *static_cast<ScriptTx*>(call_ctx.dispatcher_state),
                                          out_json, handled);
    }
    // Outside a call_script the capability is a call of its own.
    ScriptTx script(*store_);
    if (!dispatch_script_capability(cap, args_json, call_ctx, script, out_json, handled)) return false;
    if (script.empty()) return true;
    if (const auto st = script.commit(); !st.is_ok()) {
        out_json = std::string("sprint store commit ") + store::code_name(st.code()) + ": " + st.message();
        return false;
    }
    std::string refused;
    if (!settle_script_outbox(&refused) && refused.empty()) refused = "the store does not take writes";
    if (!refused.empty()) out_json = refused;
    return refused.empty();
}

bool UnifiedServerEngine::dispatch_script_capability(
    const std::string& cap,
    const std::string& args_json,
    const starlark::CapabilityHost::CallContext& call_ctx,
    ScriptTx& script,
    std::string& out_json,
    bool& handled) {
    namespace jl = nexus::starlark::detail;
    const std::string& bound_caller = call_ctx.caller_ai;
    const bool in_sprint_verb = call_ctx.in_sprint_verb;
    jl::JsonValue parsed;
    std::string perr;
    if (!jl::parse_json(args_json, parsed, perr) || !parsed.is_object()) {
        handled = false;
        return false;
    }
    const auto& obj = *parsed.as_object();

    if (cap == "host_fault_mode") {
        handled = true;
        out_json = "\"\"";
        return true;
    }

    if (cap == "sprint_store_get") {
        handled = true;
        const auto it = obj.find("key");
        const std::string* key = (it != obj.end()) ? it->second.as_string() : nullptr;
        if (!key) { out_json = "missing key"; return false; }
        const auto rec = script.get(*key);
        if (!rec) {
            out_json = "{\"exists\":false,\"version\":0,\"value\":null}";
            return true;
        }
        out_json = "{\"exists\":true,\"version\":" + std::to_string(rec->version) + ",\"value\":" + rec->value + "}";
        return true;
    }

    if (cap == "sprint_store_prefix") {
        handled = true;
        const auto it = obj.find("prefix");
        const std::string* prefix = (it != obj.end()) ? it->second.as_string() : nullptr;
        if (!prefix) { out_json = "missing prefix"; return false; }
        const auto recs = script.list(*prefix);
        std::string arr = "[";
        for (std::size_t i = 0; i < recs.size(); ++i) {
            if (i > 0) arr += ",";
            arr += "{\"key\":" + jl::json_escape(recs[i].key) +
                   ",\"version\":" + std::to_string(recs[i].version) +
                   ",\"value\":" + recs[i].value + "}";
        }
        arr += "]";
        out_json = std::move(arr);
        return true;
    }

    if (cap == "sprint_store_cas_tx") {
        handled = true;
        const auto exp_it = obj.find("expected");
        const auto wr_it = obj.find("writes");
        const auto* exp_map = (exp_it != obj.end()) ? exp_it->second.as_object() : nullptr;
        const auto* wr_map = (wr_it != obj.end()) ? wr_it->second.as_object() : nullptr;
        if (!exp_map || !wr_map) { out_json = "expected/writes must be dicts"; return false; }
        auto refuse_cas = [&](const std::string& detail) {
            if (jobs_audit_ != nullptr) {
                (void)jobs_audit_->record(jobs::AuditKind::capability_refused,
                                          bound_caller.empty() ? "-" : bound_caller,
                                          cap, "refused", detail);
            }
        };
        if (bound_caller.empty()) {
            refuse_cas("no bound caller");
            out_json = "REFUSED: forbidden: sprint writes need a bound caller";
            return false;
        }
        const bool coordinates = has_grant(bound_caller, std::string(kSprintCoordinateGrant));
        if (!coordinates) {
            for (const auto& kv : *wr_map) {
                if (!sprint_key_writable_without_grant(bound_caller, kv.first)) {
                    refuse_cas("write to " + kv.first + " needs " + std::string(kSprintCoordinateGrant));
                    out_json = "REFUSED: forbidden: " + bound_caller + " lacks " +
                               std::string(kSprintCoordinateGrant) + " to write " + kv.first;
                    return false;
                }
                if (kv.first.rfind("sprint/row/", 0) != 0 && !in_sprint_verb) {
                    refuse_cas("write to " + kv.first + " outside a sprint verb");
                    out_json = "REFUSED: forbidden: " + bound_caller + " lacks " +
                               std::string(kSprintCoordinateGrant) + " to write " + kv.first +
                               " outside a sprint verb";
                    return false;
                }
            }
        }

        // Checked and staged against what this call sees: the store's records with the call's own writes over them.
        // The commit checks the store's again (ScriptTx::commit).
        for (const auto& kv : *exp_map) {
            const auto want_opt = jv_int(kv.second);
            const std::uint64_t want = want_opt ? static_cast<std::uint64_t>(*want_opt) : 0ULL;
            const auto cur = script.get(kv.first);
            if ((cur ? cur->version : 0ULL) != want) {
                out_json = "{\"ok\":false,\"conflict\":" + jl::json_escape(kv.first) + "}";
                return true;
            }
            script.expect(kv.first, want);
        }
        if (!coordinates) {
            std::map<std::string, std::optional<jl::JsonValue>> before;
            for (const auto& kv : *wr_map) {
                std::optional<jl::JsonValue> old;
                if (const auto cur = script.get(kv.first)) {
                    jl::JsonValue cv;
                    std::string cerr;
                    if (!jl::parse_json(cur->value, cv, cerr)) cv = jl::JsonValue(jl::JsonObject{});
                    old = std::move(cv);
                }
                before.emplace(kv.first, std::move(old));
            }
            if (const std::string why = sprint_write_refusal(bound_caller, before, *wr_map); !why.empty()) {
                refuse_cas(why);
                out_json = "REFUSED: forbidden: " + bound_caller + " lacks " + std::string(kSprintCoordinateGrant) +
                           ": " + why;
                return false;
            }
        }
        std::map<std::string, std::optional<std::string>> writes;
        for (const auto& kv : *wr_map) {
            if (!kv.second.is_null()) writes.emplace(kv.first, dump_jv(kv.second));
            else if (script.get(kv.first)) writes.emplace(kv.first, std::nullopt);
        }
        // Only a version conflict is a conflict the script may retry. Any other failure (a refused key, a closed
        // store) is the store's own answer, named, never "conflict".
        if (const auto st = script.write(writes); !st.is_ok()) {
            out_json = std::string("sprint store commit ") + store::code_name(st.code()) + ": " + st.message();
            return false;
        }
        // A record's version is the sequence of the transaction that wrote it: the one this call will commit.
        std::map<std::string, std::uint64_t> new_versions;
        for (const auto& kv : *wr_map) new_versions[kv.first] = kv.second.is_null() ? 0ULL : script.version();
        std::string vers = "{";
        bool first = true;
        for (const auto& kv : new_versions) {
            if (!first) vers += ",";
            first = false;
            vers += jl::json_escape(kv.first) + ":" + std::to_string(kv.second);
        }
        vers += "}";
        out_json = "{\"ok\":true,\"versions\":" + vers + "}";
        return true;
    }

    if (cap == "host_store_get") {
        handled = true;
        const auto kit = obj.find("kind");
        const auto nit = obj.find("name");
        const std::string* kind = (kit != obj.end()) ? kit->second.as_string() : nullptr;
        const std::string* name = (nit != obj.end()) ? nit->second.as_string() : nullptr;
        if (!kind || !name) { out_json = "missing kind/name"; return false; }
        store::Record rec;
        if (!store_->get_into("fleet_" + *kind, *name, rec)) {
            out_json = "null";
            return true;
        }
        out_json = bytes_to_str(rec.value);
        return true;
    }

    if (cap == "host_store_list") {
        handled = true;
        const auto kit = obj.find("kind");
        const std::string* kind = (kit != obj.end()) ? kit->second.as_string() : nullptr;
        if (!kind) { out_json = "missing kind"; return false; }
        const auto recs = store_->list("fleet_" + *kind);
        std::string arr = "[";
        for (std::size_t i = 0; i < recs.size(); ++i) {
            if (i > 0) arr += ",";
            arr += bytes_to_str(recs[i].value);
        }
        arr += "]";
        out_json = std::move(arr);
        return true;
    }

    if (cap == "host_store_commit") {
        handled = true;
        const auto oit = obj.find("ops");
        const auto dit = obj.find("dry_run");
        const auto* ops = (oit != obj.end()) ? oit->second.as_array() : nullptr;
        const bool dry_run = (dit != obj.end() && jv_bool(dit->second).value_or(false));
        if (!ops) { out_json = "ops must be list"; return false; }
        const std::string payload_actor =
            (obj.count("actor") && obj.at("actor").as_string()) ? *obj.at("actor").as_string() : "";
        if (bound_caller.empty() || (!payload_actor.empty() && payload_actor != bound_caller)) {
            if (jobs_audit_ != nullptr) {
                (void)jobs_audit_->record(jobs::AuditKind::capability_refused,
                                          bound_caller.empty() ? "-" : bound_caller,
                                          cap, "refused",
                                          bound_caller.empty() ? "no bound caller" : "actor '" + payload_actor + "' != caller");
            }
            out_json = "REFUSED: forbidden: fleet store commit actor is not the transport caller";
            return false;
        }
        for (const auto& item : *ops) {
            const auto* io = item.as_object();
            if (!io) continue;
            const std::string* op = io->count("op") ? io->at("op").as_string() : nullptr;
            const std::string* kind = io->count("kind") ? io->at("kind").as_string() : nullptr;
            if (op && kind && !has_grant(bound_caller, "registry." + *kind + "." + *op)) {
                if (jobs_audit_ != nullptr) {
                    (void)jobs_audit_->record(jobs::AuditKind::capability_refused, bound_caller, cap, "refused",
                                              "registry." + *kind + "." + *op);
                }
                out_json = "REFUSED: forbidden: " + bound_caller + " lacks registry." + *kind + "." + *op;
                return false;
            }
        }
        const std::string& actor = bound_caller;
        const std::string reason = (obj.count("reason") && obj.at("reason").as_string()) ? *obj.at("reason").as_string() : "";
        const std::uint64_t at_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        const std::uint64_t next_rev = store_->seq() + 1ULL;
        std::uint64_t committed_seq = 0;
        std::size_t op_idx = 0;
        // A dry run stages the same ops the commit would, so it is refused for whatever staging refuses (an
        // unknown op, a refused key or value), and then leaves the transaction without writing. Checks the store
        // makes only at commit (schema writability, journal limits, a closed or failed store) do not run: a dry
        // run that passes can still be refused by the commit.
        bool dry_run_staged = false;
        const store::Status st = store_->transact([&](store::Transaction& tx) -> store::Status {
            for (const auto& item : *ops) {
                const auto* io = item.as_object();
                if (!io) return store::Status::refused("op must be dict");
                const std::string* op = io->count("op") ? io->at("op").as_string() : nullptr;
                const std::string* kind = io->count("kind") ? io->at("kind").as_string() : nullptr;
                const std::string* name = io->count("name") ? io->at("name").as_string() : nullptr;
                if (!op || !kind || !name) return store::Status::refused("missing op/kind/name");
                if (*op != "add" && *op != "set" && *op != "remove") {
                    return store::Status::refused("invalid store op " + *op);
                }
                const auto prev_rec = tx.get("fleet_" + *kind, *name);
                const std::string before_s = prev_rec ? bytes_to_str(prev_rec->value) : "null";
                std::string after_s = "null";
                if (*op == "remove") {
                    if (auto es = tx.erase("fleet_" + *kind, *name); !es.is_ok()) return es;
                } else {
                    after_s = io->count("after") ? dump_jv(io->at("after")) : "null";
                    if (auto ps = tx.put("fleet_" + *kind, *name, str_to_bytes(after_s)); !ps.is_ok()) return ps;
                }
                char hkey[40];
                std::snprintf(hkey, sizeof(hkey), "%020llu_%06zu",
                              static_cast<unsigned long long>(next_rev), op_idx++);
                const std::string entry_json =
                    "{\"rev\":" + std::to_string(next_rev) +
                    ",\"at_ms\":" + std::to_string(at_ms) +
                    ",\"actor\":" + jl::json_escape(actor) +
                    ",\"reason\":" + jl::json_escape(reason) +
                    ",\"kind\":" + jl::json_escape(*kind) +
                    ",\"name\":" + jl::json_escape(*name) +
                    ",\"op\":" + jl::json_escape(*op) +
                    ",\"before\":" + before_s +
                    ",\"after\":" + after_s + "}";
                if (auto hs = tx.put("fleet_history", hkey, str_to_bytes(entry_json)); !hs.is_ok()) return hs;
            }
            if (dry_run) {
                dry_run_staged = true;
                return store::Status::refused("dry run");
            }
            return store::Status::ok();
        }, &committed_seq);
        if (dry_run_staged) {
            out_json = "{\"ok\":true,\"dry_run\":true,\"rev\":" + std::to_string(store_->seq()) +
                       ",\"planned\":" + std::to_string(ops->size()) + "}";
            return true;
        }
        if (!st.is_ok()) {
            out_json = st.message();
            return false;
        }
        const auto htotal = store_->list("fleet_history").size();
        out_json = "{\"ok\":true,\"dry_run\":false,\"rev\":" + std::to_string(committed_seq) +
                   ",\"history_count\":" + std::to_string(htotal) + "}";
        return true;
    }

    if (cap == "host_store_history") {
        handled = true;
        const std::string kind = (obj.count("kind") && obj.at("kind").as_string()) ? *obj.at("kind").as_string() : "";
        const std::string name = (obj.count("name") && obj.at("name").as_string()) ? *obj.at("name").as_string() : "";
        const std::int64_t since_ms = (obj.count("since_ms") && jv_int(obj.at("since_ms"))) ? *jv_int(obj.at("since_ms")) : 0;
        const std::int64_t max_count = (obj.count("max_count") && jv_int(obj.at("max_count"))) ? *jv_int(obj.at("max_count")) : 20;
        const std::int64_t after_rev = (obj.count("after_rev") && jv_int(obj.at("after_rev"))) ? *jv_int(obj.at("after_rev")) : 0;
        const auto recs = store_->list("fleet_history");
        std::vector<std::string> matched;
        for (auto it = recs.rbegin(); it != recs.rend(); ++it) {
            const std::string raw = bytes_to_str(it->value);
            jl::JsonValue hv;
            std::string herr;
            if (!jl::parse_json(raw, hv, herr) || !hv.is_object()) continue;
            const auto& ho = *hv.as_object();
            if (!kind.empty()) {
                const auto* hk = ho.count("kind") ? ho.at("kind").as_string() : nullptr;
                if (!hk || *hk != kind) continue;
            }
            if (!name.empty()) {
                const auto* hn = ho.count("name") ? ho.at("name").as_string() : nullptr;
                if (!hn || *hn != name) continue;
            }
            if (since_ms > 0) {
                const auto hm = ho.count("at_ms") ? jv_int(ho.at("at_ms")) : std::nullopt;
                if (!hm || *hm < since_ms) continue;
            }
            if (after_rev > 0) {
                const auto hr = ho.count("rev") ? jv_int(ho.at("rev")) : std::nullopt;
                if (!hr || *hr <= after_rev) continue;
            }
            matched.push_back(raw);
        }
        const bool more = max_count > 0 && static_cast<std::int64_t>(matched.size()) > max_count;
        if (more) matched.resize(static_cast<std::size_t>(max_count));
        std::string items = "[";
        for (std::size_t i = 0; i < matched.size(); ++i) {
            if (i > 0) items += ",";
            items += matched[i];
        }
        items += "]";
        out_json = "{\"items\":" + items + ",\"more\":" + (more ? "true" : "false") +
                   ",\"total\":" + std::to_string(recs.size()) + "}";
        return true;
    }

    if (cap == "host_caller") {
        handled = true;
        out_json = jl::json_escape(bound_caller);
        return true;
    }

    if (cap == "host_has_grant") {
        handled = true;
        // Transport principal is bound_caller. A non-empty message actor that is not
        // that principal is a deny. The grant looked up is the principal, never the payload actor.
        if (bound_caller.empty()) {
            out_json = "false";
            return true;
        }
        const std::string actor =
            (obj.count("actor") && obj.at("actor").as_string()) ? *obj.at("actor").as_string() : "";
        const std::string grant =
            (obj.count("grant") && obj.at("grant").as_string()) ? *obj.at("grant").as_string() : "";
        if (!actor.empty() && actor != bound_caller) {
            out_json = "false";
            return true;
        }
        out_json = has_grant(bound_caller, grant) ? "true" : "false";
        return true;
    }

    if (cap == "bus_send") {
        handled = true;
        const std::string to = (obj.count("to_seat") && obj.at("to_seat").as_string()) ? *obj.at("to_seat").as_string() : "";
        const std::string kind = (obj.count("kind") && obj.at("kind").as_string()) ? *obj.at("kind").as_string() : "sprint.notice";
        const std::string body = obj.count("body") ? dump_jv(obj.at("body")) : "{}";
        if (bound_caller.empty() || to.empty()) {
            out_json = bound_caller.empty() ? "bus send refused: no bound caller" : "bus send refused: missing to_seat";
            return false;
        }
        bus::SendRequest req;
        req.from_ai = bound_caller;
        req.to = to;
        req.subject = kind;
        req.body = body;
        // A refused send is told by the bus's own code and words, never "sent". One it would take is sent when this call
        // is committed.
        const auto st = bus_->check_send(req);
        if (st.ok) script.add(ScriptEffect{ScriptEffect::Op::BusSend, req.from_ai, req.to, req.subject, req.body, ""});
        return act_answer(wants_value(obj), st.ok, "bus send refused: " + st.code + ": " + st.message, out_json);
    }

    if (cap == "edges_fetch_and_merge") {
        handled = true;
        out_json = "a merge cannot run inside a script call: it would act before the call is committed";
        return false;
    }

    if (cap == "bus_who") {
        handled = true;
        const std::string seat = (obj.count("seat") && obj.at("seat").as_string()) ? *obj.at("seat").as_string() : "";
        // Live means a message sent now reaches it: an AI of this bus, not removed, with an open session, on duty or
        // available (the bus delivers to an available AI whenever no turn is open; off, it holds the mail). A name the bus does not
        // know is not live: presence alone answers On for any name (audit 2026-12-22, 06 M6).
        bus::BusState bst;
        bool known = false;
        if (!seat.empty() && bus_->snapshot_checked(bst).ok) {
            if (const bus::AiEndpoint* ai = bus::find_ai(bst, seat); ai != nullptr && !ai->removed) {
                for (const auto& sess : bst.sessions) {
                    if (sess.ai_uid == ai->ai_uid && !sess.archived) known = true;
                }
            }
        }
        const bool live = known && bus_->presence(seat).duty != bus::Duty::Off;
        out_json = jl::json_escape(live ? ("live-" + seat) : "");
        return true;
    }

    if (cap == "jobs_reserve_claim") {
        handled = true;
        const std::string payload_seat =
            (obj.count("seat") && obj.at("seat").as_string()) ? *obj.at("seat").as_string() : "";
        if (bound_caller.empty() || payload_seat.empty() ||
            (payload_seat != bound_caller && !has_grant(bound_caller, std::string(kSprintCoordinateGrant)))) {
            if (jobs_audit_ != nullptr) {
                (void)jobs_audit_->record(jobs::AuditKind::capability_refused,
                                          bound_caller.empty() ? "-" : bound_caller,
                                          cap, "refused",
                                          bound_caller.empty() ? "no bound caller" : "seat '" + payload_seat + "' is not the caller");
            }
            out_json = "REFUSED: forbidden: reservation seat '" + payload_seat + "' is not the caller";
            return false;
        }
        const std::string card = (obj.count("card_id") && obj.at("card_id").as_string()) ? *obj.at("card_id").as_string() : "";
        // A ledger that refuses is the answer; one that would take the claim is given it when this call is committed.
        const Status ds = owned_ledger_->check_declare(payload_seat, std::string(kSprintClaimWhat) + card,
                                                       std::string(kSprintClaimHowToStop));
        if (ds.ok()) script.add(ScriptEffect{ScriptEffect::Op::Claim, payload_seat, "", "", "", card});
        return act_answer(wants_value(obj), ds.ok(), "reservation claim failed: " + ds.what, out_json);
    }

    if (cap == "jobs_reserve_release") {
        handled = true;
        const std::string payload_seat =
            (obj.count("seat") && obj.at("seat").as_string()) ? *obj.at("seat").as_string() : "";
        if (bound_caller.empty() || payload_seat.empty() ||
            (payload_seat != bound_caller && !has_grant(bound_caller, std::string(kSprintCoordinateGrant)))) {
            if (jobs_audit_ != nullptr) {
                (void)jobs_audit_->record(jobs::AuditKind::capability_refused,
                                          bound_caller.empty() ? "-" : bound_caller,
                                          cap, "refused",
                                          bound_caller.empty() ? "no bound caller" : "seat '" + payload_seat + "' is not the caller");
            }
            out_json = "REFUSED: forbidden: reservation seat '" + payload_seat + "' is not the caller";
            return false;
        }
        // Nothing to give back is nothing the ledger can refuse.
        const auto held = owned_ledger_->list(payload_seat);
        const bool claims = std::any_of(held.begin(), held.end(), [](const jobs::OwnedEntry& e) {
            return e.origin == kSprintClaimOrigin;
        });
        const Status rs = claims ? owned_ledger_->check_release() : Status{};
        if (rs.ok()) script.add(ScriptEffect{ScriptEffect::Op::Release, payload_seat, "", "", "", ""});
        return act_answer(wants_value(obj), rs.ok(), "reservation release failed: " + rs.what, out_json);
    }

    if (cap == "jobs_active_reserves") {
        handled = true;
        std::map<std::string, std::string> held;
        {
            std::lock_guard<std::mutex> g(game_mu_);
            held = active_reserves_;
        }
        for (const ScriptEffect& e : script.effects()) {
            if (e.op == ScriptEffect::Op::Claim) held[e.seat] = e.card;
            if (e.op == ScriptEffect::Op::Release) held.erase(e.seat);
        }
        jl::JsonObject m;
        for (const auto& kv : held) m[kv.first] = jl::JsonValue(kv.second);
        out_json = dump_jv(jl::JsonValue(std::move(m)));
        return true;
    }

    if (cap == "jobs_now_ms") {
        handled = true;
        const std::uint64_t now = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        out_json = std::to_string(now);
        return true;
    }

    if (cap == "host_clock_now") {
        handled = true;
        const std::uint64_t now = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
        out_json = std::to_string(now);
        return true;
    }

    handled = false;
    return false;
}

std::size_t UnifiedServerEngine::loaded_starlark_modules() const {
    std::lock_guard<std::mutex> sl(starlark_state_mu_);
    return starlark_modules_;
}

std::size_t UnifiedServerEngine::passed_starlark_tests() const {
    std::lock_guard<std::mutex> sl(starlark_state_mu_);
    return starlark_tests_;
}

std::string UnifiedServerEngine::starlark_last_error() const {
    std::lock_guard<std::mutex> sl(starlark_state_mu_);
    return starlark_last_error_;
}

starlark::ReloadResult UnifiedServerEngine::reload_starlark_if_changed(bool* out_changed) {
    const std::string& s_root = cfg_.game_root();
    if (!starlark_ || s_root.empty()) {
        if (out_changed) *out_changed = false;
        return starlark::ReloadResult{};
    }
    bool changed = false;
    const auto rep = starlark_->reload_game_tree_if_changed(s_root, &changed);
    {
        std::lock_guard<std::mutex> sl(starlark_state_mu_);
        if (rep.ok) {
            starlark_last_error_.clear();
            if (changed) {
                starlark_modules_ = rep.module_count;
                starlark_tests_ = rep.test_count;
            }
        } else if (!rep.error.empty()) {
            starlark_last_error_ = rep.error;
        }
    }
    if (out_changed) *out_changed = changed;
    return rep;
}

namespace {

std::string first_error_line(const std::string& err) {
    const std::size_t pos = err.find_first_of("\r\n");
    std::string line = (pos == std::string::npos) ? err : err.substr(0, pos);
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
    return line;
}

} // namespace

Status UnifiedServerEngine::fail_stop() const {
    const char* health = store_ ? store_health(*store_) : "ok";
    if (std::string_view(health) == "ok") return Status{};
    return Status{Code::os, 0, health};
}

std::string UnifiedServerEngine::handle_rpc(const std::string& caller_ai, std::string_view request_json) {
    if (!open_) return R"({"ok":false,"error":"engine not open"})";
    if (const Status stop = fail_stop(); !stop.ok()) return fail_stop_reply(stop.what.c_str());
    std::string reply = handle_rpc_inner(caller_ai, request_json, default_async_conn_, {});
    if (const Status stop = fail_stop(); !stop.ok()) return fail_stop_reply(stop.what.c_str());
    reply = attach_starlark_error(std::move(reply), starlark_last_error());
    if (shared_redactor_ && !reply.empty()) {
        return shared_redactor_->scrub(reply);
    }
    return reply;
}

std::string UnifiedServerEngine::handle_rpc_async(
    const std::string& caller_ai, std::string_view request_json,
    AsyncConnectionTag conn, broker::McpServer::Reply on_reply) {
    if (!open_) return R"({"ok":false,"error":"engine not open"})";
    if (const Status stop = fail_stop(); !stop.ok()) return fail_stop_reply(stop.what.c_str());
    const AsyncConnectionTag resolved =
        (conn.connection_id == 0 && conn.generation == 0) ? default_async_conn_ : conn;
    broker::McpServer::Reply wrapped;
    if (on_reply) {
        wrapped = [this, user_reply = std::move(on_reply)](std::string late) mutable {
            if (!open_ || !fail_stop().ok()) return;  // fail stop: a late answer is never sent
            if (shared_redactor_ && !late.empty()) {
                late = shared_redactor_->scrub(late);
            }
            user_reply(std::move(late));
        };
    }
    std::string reply = handle_rpc_inner(caller_ai, request_json, resolved, std::move(wrapped));
    if (const Status stop = fail_stop(); !stop.ok()) return fail_stop_reply(stop.what.c_str());
    if (!reply.empty()) {
        reply = attach_starlark_error(std::move(reply), starlark_last_error());
        if (shared_redactor_) {
            reply = shared_redactor_->scrub(reply);
        }
    }
    return reply;
}

std::string UnifiedServerEngine::handle_rpc_inner(
    const std::string& caller_ai, std::string_view request_json,
    AsyncConnectionTag conn, broker::McpServer::Reply on_reply,
    std::string_view bound_session_id, bool bound_is_child,
    bool mcp_only) {
    namespace jl = nexus::starlark::detail;
    auto scrub_escape = [&](std::string_view raw) -> std::string {
        return jl::json_escape(shared_redactor_ ? shared_redactor_->scrub(raw) : std::string(raw));
    };
    // A refusal before the request is read: on a seat's MCP endpoint a JSON-RPC error with the request's id, or the
    // harness would wait for its answer until its own timeout.
    auto mcp_refusal = [&](const std::string& why) {
        jl::JsonValue doc;
        std::string err;
        std::string id = "null";
        if (jl::parse_json(request_json, doc, err) && doc.is_object() && doc.as_object()->count("id")) {
            const auto& idv = doc.as_object()->at("id");
            if (const std::string* str = idv.as_string()) id = scrub_escape(*str);
            else if (std::holds_alternative<int64_t>(idv.data)) id = dump_jv(idv);
        }
        return "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"error\":{\"code\":-32001,\"message\":" + scrub_escape(why) + "}}";
    };
    if (caller_ai.empty()) {
        return R"({"ok":false,"jsonrpc":"2.0","error":"REFUSED: missing caller identity"})";
    }
    if (mcp_only && is_seat_unusable(caller_ai)) {
        return mcp_refusal("REFUSED: seat '" + caller_ai + "' is unusable (failed vault load at startup)");
    }
    if (is_seat_unusable(caller_ai)) {
        return R"seat({"ok":false,"error":"REFUSED: seat ')seat" + caller_ai +
               R"seat(' is unusable (failed vault load at startup)"})seat";
    }
    if (roster_incomplete_ || !roster_ais_.empty()) {
        const bool owner_caller = !roster_owner_.empty() && caller_ai == roster_owner_;
        bool member = owner_caller;
        if (!member) {
            for (const std::string& name : roster_ais_) {
                if (name == caller_ai) {
                    member = true;
                    break;
                }
            }
        }
        if (!member) {
            if (mcp_only) return mcp_refusal("REFUSED: caller is not a configured seat");
            return R"({"ok":false,"error":"REFUSED: caller is not a configured seat"})";
        }
    }
    auto seat_is_admin = [&](const std::string& name) {
        return this->seat_is_admin(name);
    };

    jl::JsonValue req;
    std::string perr;
    if (!jl::parse_json(request_json, req, perr) || !req.is_object()) {
        if (mcp_only) {
            return R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error: invalid JSON request"}})";
        }
        return "{\"ok\":false,\"error\":\"invalid JSON request\"}";
    }
    const auto& obj = *req.as_object();

    if (mcp_only) {
        const bool is_jsonrpc2 =
            obj.count("jsonrpc") && obj.at("jsonrpc").as_string() && *obj.at("jsonrpc").as_string() == "2.0";
        if (!is_jsonrpc2 || obj.count("op")) {
            return R"({"jsonrpc":"2.0","id":null,"error":{"code":-32600,"message":"REFUSED: seat MCP endpoints accept JSON-RPC 2.0 MCP requests only"}})";
        }
    }

    // Standard JSON-RPC 2.0 ("jsonrpc": "2.0") -> route to A7 McpServer unless it's a Game Starlark tool!
    if (obj.count("jsonrpc")) {
        const std::string method = (obj.count("method") && obj.at("method").as_string()) ? *obj.at("method").as_string() : "";
        std::string rpc_tool;
        if (method == "tools/call" && obj.count("params") && obj.at("params").is_object()) {
            const auto& params = *obj.at("params").as_object();
            const std::string tool_name = (params.count("name") && params.at("name").as_string()) ? *params.at("name").as_string() : "";
            rpc_tool = tool_name;
            const std::string args_str = params.count("arguments") ? dump_jv(params.at("arguments")) : "{}";
            if (tool_name == "nexus_game_call" && params.count("arguments") && params.at("arguments").is_object()) {
                const std::string rpc_id = [&]() -> std::string {
                    if (!obj.count("id")) return "null";
                    const auto& idv = obj.at("id");
                    if (const std::string* s = idv.as_string()) return scrub_escape(*s);
                    if (idv.is_null() || std::holds_alternative<int64_t>(idv.data) ||
                        std::holds_alternative<uint64_t>(idv.data) || std::holds_alternative<double>(idv.data)) {
                        return dump_jv(idv);
                    }
                    return "null";
                }();
                if (bound_is_child) {
                    return "{\"jsonrpc\":\"2.0\",\"id\":" + rpc_id +
                           R"(,"error":{"code":-32000,"message":"REFUSED: child subagents cannot invoke direct Starlark RPCs"}})";
                }
                const auto& a = *params.at("arguments").as_object();
                const std::string mod = (a.count("module") && a.at("module").as_string()) ? *a.at("module").as_string() : "";
                const std::string fn = (a.count("fn") && a.at("fn").as_string()) ? *a.at("fn").as_string() : "";
                std::string fargs = a.count("args") ? dump_jv(a.at("args")) : "[]";
                bool is_extra = false;
                std::string auth_why;
                if (!authorize_starlark_rpc(caller_ai, mod, fn, fargs, is_extra, auth_why)) {
                    return "{\"jsonrpc\":\"2.0\",\"id\":" + rpc_id +
                           ",\"error\":{\"code\":-32000,\"message\":" + scrub_escape(auth_why) + "}}";
                }
                (void)reload_starlark_if_changed();
                const auto call_res =
                    call_script(mod, fn, fargs, !is_extra, caller_ai, is_sprint_verb_export(mod, fn));
                pump_sync();
                if (!call_res.ok) {
                    return "{\"jsonrpc\":\"2.0\",\"id\":" + rpc_id +
                           ",\"error\":{\"code\":-32000,\"message\":" + scrub_escape(call_res.error) + "}}";
                }
                return "{\"jsonrpc\":\"2.0\",\"id\":" + rpc_id + ",\"result\":" + call_res.result_json + "}";
            }
            (void)args_str;
        }
        broker::CallerContext caller;
        caller.ai_name = caller_ai;
        caller.owner = roster_owner_;
        caller.account = seat_account(caller_ai);
        caller.workspace_org = roster_org_;
        caller.is_admin = seat_is_admin(caller_ai);
        caller.session_id = bound_session_id.empty() ? "0" : std::string(bound_session_id);
        // The seat that accepted this socket, or the credential that endpoint was provisioned with.
        // The RPC JSON cannot set or clear the bit.
        caller.is_child = bound_is_child || async_connection_is_child(conn.connection_id);
        if (conn.connection_id != 0) {
            caller.connection = std::to_string(conn.connection_id) + "." + std::to_string(conn.generation);
        }
        if (const auto* tab = drivers_ ? drivers_->session(caller.session_id) : nullptr;
            tab != nullptr && tab->config.ai_name == caller_ai) {
            caller.harness = std::string(drivers::harness_name(tab->config.harness));
        }
        if (!caller.is_valid()) {
            return R"({"jsonrpc":"2.0","error":{"code":-32001,"message":"REFUSED: missing or invalid server-authenticated caller"}})";
        }
        struct RestoreConn {
            AsyncConnectionTag& slot;
            AsyncConnectionTag prev;
            ~RestoreConn() { slot = prev; }
        } restore_conn{active_async_conn_, active_async_conn_};
        active_async_conn_ = conn;
        if (rpc_tool == "nexus_health" || rpc_tool == "nexus_version") fill_caller_from_server(caller);
        // The AI is told once that its connection to these tools dropped and came back (app/drivers/tool_link.h). A call
        // that came before the drop has no note: its answer reaches nobody.
        const auto note = method == "tools/call" && !caller.is_child && drivers_ ? drivers_->tool_note(caller.session_id)
                                                                                 : nullptr;
        if (!note) return broker_->handle_json(caller, request_json, std::move(on_reply));
        const auto told = [note](std::string said) {
            if (!note->given && !said.empty()) note->given = drivers::join_tool_note(said, note->text);
            return said;
        };
        if (on_reply) {
            on_reply = [reply = std::move(on_reply), told](std::string late) { reply(told(std::move(late))); };
        }
        return told(broker_->handle_json(caller, request_json, std::move(on_reply)));
    }

    // Direct Engine / Game RPC (`{"op": "..."}`)
    if (bound_is_child) {
        return R"({"ok":false,"error":"REFUSED: child subagent endpoints only serve MCP tools"})";
    }
    const std::string op = (obj.count("op") && obj.at("op").as_string()) ? *obj.at("op").as_string() : "";
    if (op == "nova.cli.bridge") {
        if (!cfg_.day1_bridge_nova_clis) {
            return "{\"ok\":false,\"error\":\"day1_bridge_nova_clis disabled\"}";
        }
        const std::string tool = (obj.count("tool") && obj.at("tool").as_string()) ? *obj.at("tool").as_string() : "";
        // No checker means no bridge. Do not fall back to seat_is_admin.
        const bool bridge_allowed =
            cfg_.bridge_caps != nullptr && cfg_.bridge_caps->granted(caller_ai, "nova.cli.bridge");
        if (!bridge_allowed) {
            if (jobs_audit_ != nullptr) {
                (void)jobs_audit_->record(jobs::AuditKind::capability_refused, caller_ai,
                                          "nova.cli.bridge", "refused", tool);
            }
            return "{\"ok\":false,\"error\":\"nova.cli.bridge requires nova.cli.bridge capability\"}";
        }
        if (!is_allowed_day1_nova_tool(tool)) {
            return "{\"ok\":false,\"error\":\"disallowed nova bridge binary\"}";
        }
        if (!walled_runner_) {
            return "{\"ok\":false,\"error\":\"walled runner not open\"}";
        }
        std::vector<std::string> bargs;
        if (obj.count("args") && obj.at("args").as_array()) {
            for (const auto& av : *obj.at("args").as_array()) {
                if (av.as_string()) bargs.push_back(*av.as_string());
            }
        }
        WalledRunRequest wreq;
        wreq.caller_ai = caller_ai;
        wreq.conn = conn;
        wreq.tool_name = "nova.cli.bridge";
        wreq.mode = WalledRunMode::PinnedHelper;
        wreq.helper_name = tool;
        wreq.argv = std::move(bargs);
        wreq.timeout_ms = static_cast<std::uint64_t>(cfg_.bridge_deadline_ms > 0 ? cfg_.bridge_deadline_ms : 5000);
        OutputCapSpec bcap;
        bcap.head_bytes = 262144u;
        bcap.tail_bytes = 0;
        wreq.output_cap_override = bcap;

        if (!on_reply) {
            return R"({"ok":false,"error":"REFUSED: nova.cli.bridge requires async transport"})";
        }

        Status bst = walled_runner_->submit(
            std::move(wreq),
            [reply = std::move(on_reply), tool](WalledRunResult r) mutable {
                reply(format_day1_nova_bridge_reply(tool, r));
            });
        if (!bst.ok()) {
            const std::string msg = (bst.code == Code::not_found)
                ? "nova tool not found in configured bin dirs"
                : bst.what;
            return "{\"ok\":false,\"error\":" + jl::json_escape(msg) + "}";
        }
        return {};
    }
    if (op == "starlark.call") {
        const std::string mod = (obj.count("module") && obj.at("module").as_string()) ? *obj.at("module").as_string() : "";
        const std::string fn = (obj.count("fn") && obj.at("fn").as_string()) ? *obj.at("fn").as_string() : "";
        std::string fargs = obj.count("args") ? dump_jv(obj.at("args")) : "[]";
        bool is_extra = false;
        std::string auth_why;
        if (!authorize_starlark_rpc(caller_ai, mod, fn, fargs, is_extra, auth_why)) {
            return "{\"ok\":false,\"error\":" + scrub_escape(auth_why) + "}";
        }
        (void)reload_starlark_if_changed();
        const auto res = call_script(mod, fn, fargs, !is_extra, caller_ai, is_sprint_verb_export(mod, fn));
        pump_sync();
        if (!res.ok) {
            return "{\"ok\":false,\"error\":" + scrub_escape(res.error) + "}";
        }
        return "{\"ok\":true,\"result\":" + res.result_json + "}";
    }
    if (op == "starlark.reload") {
        bool changed = false;
        const auto rep = reload_starlark_if_changed(&changed);
        const std::uint64_t gen = starlark_ ? starlark_->live_generation() : 0;
        const bool has_live = starlark_ && (starlark_->live_bundle() != nullptr);
        return std::string("{\"ok\":") + (rep.ok ? "true" : "false") +
               ",\"changed\":" + (changed ? "true" : "false") +
               ",\"has_live\":" + (has_live ? "true" : "false") +
               ",\"generation\":" + std::to_string(gen) +
               ",\"modules\":" + std::to_string(loaded_starlark_modules()) +
               ",\"tests\":" + std::to_string(passed_starlark_tests()) + "}";
    }

    if (op == "bus.send") {
        bus::SendRequest sreq;
        sreq.from_ai = caller_ai;
        if (!(obj.count("to") && obj.at("to").as_string()) || obj.at("to").as_string()->empty()) {
            return R"({"ok":false,"error":"REFUSED: missing recipient"})";
        }
        sreq.to = *obj.at("to").as_string();
        sreq.subject = (obj.count("subject") && obj.at("subject").as_string()) ? *obj.at("subject").as_string() : "ping";
        sreq.body = (obj.count("body") && obj.at("body").as_string()) ? *obj.at("body").as_string() : "";
        const auto rcpt = bus_->send(sreq);
        pump_sync();
        if (!rcpt.status.ok) {
            return "{\"ok\":false,\"error\":" + scrub_escape(rcpt.status.message) + "}";
        }
        return "{\"ok\":true,\"message_id\":" + scrub_escape(rcpt.message_id) +
               ",\"status_line\":" + scrub_escape(rcpt.status_line) +
               ",\"seq\":" + std::to_string(rcpt.seq) + "}";
    }

    auto format_starlark_retention = [&]() -> std::string {
        const starlark::RetentionStats rs =
            starlark_caps_ ? starlark_caps_->retention_stats() : starlark::RetentionStats{};
        return "{\"dropped_audits\":" + std::to_string(rs.dropped_audits) +
               ",\"dropped_traces\":" + std::to_string(rs.dropped_traces) +
               ",\"dropped_jobs\":" + std::to_string(rs.dropped_jobs) +
               ",\"audit_first_retained_seq\":" + std::to_string(rs.audit_first_retained_seq) + "}";
    };

    if (op == "engine.status" || op == "starlark.status") {
        auto scrub_str = [&](std::string_view sv) -> std::string {
            return shared_redactor_ ? shared_redactor_->scrub(sv) : std::string(sv);
        };
        std::string corrupt_arr = "[";
        std::size_t corrupt_n = 0;
        if (drivers_) {
            const auto& cs = drivers_->corrupt_sessions();
            corrupt_n = cs.size();
            std::vector<std::size_t> order(cs.size());
            for (std::size_t i = 0; i < cs.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                if (cs[a].quarantined_at_ms != cs[b].quarantined_at_ms) {
                    return cs[a].quarantined_at_ms > cs[b].quarantined_at_ms;
                }
                return cs[a].quarantined_key > cs[b].quarantined_key;
            });
            for (std::size_t i = 0; i < order.size(); ++i) {
                const auto& rec = cs[order[i]];
                if (i > 0) corrupt_arr += ",";
                corrupt_arr += "{\"key\":" + jl::json_escape(scrub_str(rec.key)) +
                               ",\"error\":" + jl::json_escape(scrub_str(rec.error)) +
                               ",\"quarantined_key\":" + jl::json_escape(scrub_str(rec.quarantined_key)) +
                               ",\"quarantined_at_ms\":" + std::to_string(rec.quarantined_at_ms) + "}";
            }
        }
        corrupt_arr += "]";
        const std::uint64_t sl_gen = starlark_ ? starlark_->live_generation() : 0;
        const bool sl_has_live = starlark_ && (starlark_->live_bundle() != nullptr);
        const bool sl_healthy = starlark_last_error().empty();
        const std::string& sl_root = cfg_.game_root();
        return std::string("{\"ok\":true,\"has_live\":") + (sl_has_live ? "true" : "false") +
               ",\"healthy\":" + (sl_healthy ? "true" : "false") +
               ",\"generation\":" + std::to_string(sl_gen) +
               ",\"game_dir\":" + jl::json_escape(scrub_str(sl_root)) +
               ",\"starlark_modules\":" + std::to_string(loaded_starlark_modules()) +
               ",\"starlark_tests\":" + std::to_string(passed_starlark_tests()) +
               ",\"starlark_retention\":" + format_starlark_retention() +
               ",\"corrupt_sessions_count\":" + std::to_string(corrupt_n) +
               ",\"corrupt_sessions\":" + corrupt_arr + "}";
    }

    if (op == "driver.sign_in_complete") {
        // Fail closed until authenticated person caller identity lands (drivers.md C1);
        // the person's next prompt tries the login again (app/drivers/sign_in.cpp).
        return R"json({"ok":false,"error":"forbidden: driver.sign_in_complete requires authenticated person caller identity (see drivers.md C1)"})json";
    }

    if (op == "bus.status") {
        const std::string mid = (obj.count("message_id") && obj.at("message_id").as_string()) ? *obj.at("message_id").as_string() : "";
        std::string st = bus_->delivery_status(caller_ai, mid);
        if (!mid.empty() && st.empty()) st = "No message with that id was sent from this conversation's AI.";
        const auto name = obj.find("name");
        const std::string named = name != obj.end() && name->second.as_string() ? *name->second.as_string() : "";
        std::map<std::uint64_t, bus::BusEngine::TabSettings> settings;
        std::string failed;
        if (drivers_) {
            for (const auto& sid : drivers_->session_ids()) {
                const auto* snap = drivers_->session(sid);
                if (!snap || (!named.empty() && bus::ascii_lower(named) != bus::ascii_lower(snap->config.ai_name))) continue;
                if (!named.empty()) settings.emplace(numeric_session_id(sid),
                    bus::BusEngine::TabSettings{snap->config.model, snap->config.effort});
                if (snap->last_error_code == "driver_turn_failed") {
                    failed += "\ndriver\t" + snap->config.ai_name + "\t" + sid + "\tturn failed";
                }
            }
        }
        const std::string who = bus_->who(named, settings) + failed;
        return "{\"ok\":true,\"who\":" + scrub_escape(who) +
               ",\"delivery\":" + scrub_escape(st) +
               ",\"starlark_retention\":" + format_starlark_retention() + "}";
    }

    if (op == "capability.grant" || op == "capability.revoke" || op == "capability.list") {
        return handle_capability_rpc(caller_ai, request_json);
    }

    // Allow only "user.<name>" kinds up to 64 bytes for the full kind string
    // (5-byte "user." prefix + 1..59-byte <name>), where <name> starts with
    // ASCII [a-z0-9], contains only ASCII [a-z0-9._-], and has no "..".
    auto allowed_user_store_kind = [](std::string_view kind) {
        constexpr std::string_view kPrefix = "user.";
        if (kind.size() <= kPrefix.size() || kind.size() > 64 || kind.substr(0, kPrefix.size()) != kPrefix) {
            return false;
        }
        if (kind.find("..") != std::string_view::npos) {
            return false;
        }
        const std::string_view sub = kind.substr(kPrefix.size());
        const unsigned char first = static_cast<unsigned char>(sub[0]);
        if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) {
            return false;
        }
        for (const char ch : sub) {
            const unsigned char c = static_cast<unsigned char>(ch);
            const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                            c == '.' || c == '_' || c == '-';
            if (!ok) return false;
        }
        return true;
    };
    const bool owner_store_caller = !roster_owner_.empty() && caller_ai == roster_owner_;

    if (op == "store.put") {
        if (!owner_store_caller) {
            return R"({"ok":false,"error":"REFUSED: store.put requires the configured owner principal"})";
        }
        const std::string kind = (obj.count("kind") && obj.at("kind").as_string()) ? *obj.at("kind").as_string() : "";
        const std::string key = (obj.count("key") && obj.at("key").as_string()) ? *obj.at("key").as_string() : "";
        const std::string val = (obj.count("value") && obj.at("value").as_string()) ? *obj.at("value").as_string() : "";
        if (!allowed_user_store_kind(kind)) {
            return R"({"ok":false,"error":"REFUSED: store.put only accepts allow-listed user.* kinds"})";
        }
        std::uint64_t seq = 0;
        const auto st = store_->transact([&](store::Transaction& tx) {
            return tx.put(kind, key, str_to_bytes(val));
        }, &seq);
        pump_sync();
        if (!st.is_ok()) return "{\"ok\":false,\"error\":" + scrub_escape(st.message()) + "}";
        return "{\"ok\":true,\"seq\":" + std::to_string(seq) + "}";
    }

    if (op == "store.get") {
        if (!owner_store_caller) {
            return R"({"ok":false,"error":"REFUSED: store.get requires the configured owner principal"})";
        }
        const std::string kind = (obj.count("kind") && obj.at("kind").as_string()) ? *obj.at("kind").as_string() : "";
        const std::string key = (obj.count("key") && obj.at("key").as_string()) ? *obj.at("key").as_string() : "";
        if (!allowed_user_store_kind(kind)) {
            return R"({"ok":false,"error":"REFUSED: store.get only accepts allow-listed user.* kinds"})";
        }
        store::Record rec;
        if (!store_->get_into(kind, key, rec)) {
            return "{\"ok\":true,\"found\":false}";
        }
        return "{\"ok\":true,\"found\":true,\"version\":" + std::to_string(rec.version) +
               ",\"value\":" + scrub_escape(bytes_to_str(rec.value)) + "}";
    }

    if (op == "cursor.set_working") {
        const bool is_owner = !roster_owner_.empty() && caller_ai == roster_owner_;
        const std::uint64_t sid = static_cast<std::uint64_t>(
            obj.count("session_id") ? jv_int(obj.at("session_id")).value_or(0) : 0);
        if (!is_owner) {
            if (jobs_audit_ != nullptr) {
                (void)jobs_audit_->record(jobs::AuditKind::capability_refused, caller_ai,
                                          "cursor.set_working", "refused", std::to_string(sid));
            }
            return R"({"ok":false,"error":"REFUSED: cursor.set_working requires the configured owner principal"})";
        }
        const auto existing = (sid != 0 && cursor_ != nullptr) ? cursor_->inputs_for(sid) : std::nullopt;
        if (!existing.has_value()) {
            return R"({"ok":false,"error":"REFUSED: session not open"})";
        }
        sync::SessionActivityInputs in = *existing;
        in.open_turn = obj.count("open_turn") ? jv_bool(obj.at("open_turn")).value_or(true) : true;
        in.child_agents = static_cast<std::uint32_t>(obj.count("agents") ? jv_int(obj.at("agents")).value_or(3) : 3);
        const auto cs = cursor_->set_session_state(in);
        pump_sync();
        return cs.is_ok() ? "{\"ok\":true}" : "{\"ok\":false}";
    }

    return "{\"ok\":false,\"error\":\"unknown op\"}";
}

Status UnifiedServerEngine::save_handover(std::vector<std::uint8_t>& out) {
    out.clear();
    if (!cursor_ || !drivers_) return Status{Code::closed, 0, "server is not open"};
    // Swap row 3.10, as v1.0.80's drain (src/server/drain.h): the drain waits for work and stops nothing before its
    // quiet point; there every idle driver is ended gently, and the build hands over once none runs. Work still held
    // at the deadline is not cut: the drain is withdrawn. The refusals are v1's fixed words; like v1's they name no
    // AI (server.cpp:3352-3355).
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    const drivers::UpgradeDrain::Answer drain = upgrade_drain_.ask(*drivers_, now_ms);
    switch (drain.verdict) {
        case drivers::UpgradeDrain::Verdict::hand_over:
            break;
        case drivers::UpgradeDrain::Verdict::withdrawn:
            return Status{Code::busy, 0,
                          std::string(core::interface::kDrainWithdrawn) +
                              ": work was still running when its deadline passed (an open turn or a background "
                              "agent), so this build serves on; nothing was cut. Hand over again at a quiet point"};
        case drivers::UpgradeDrain::Verdict::wait:
            if (outside_bus_) outside_bus_->release_all();
            return Status{Code::busy, 0,
                          drain.work ? "draining: work is still running (an open turn or a background agent)"
                                     : "draining: the drivers are ending"};
    }
    // The L6 cursor frame cannot carry process handles or buffered driver I/O.
    // Only a separate, explicit detach/adopt can preserve those across a swap.
    for (const auto& id : drivers_->session_ids()) {
        if (drivers_->driver_pid(id) > 0) {
            if (outside_bus_) outside_bus_->release_all();
            return Status{Code::busy, 0, "live driver still owned by server; retry after driver exits"};
        }
    }
    const auto st = cursor_->save_handover(out);
    if (!st.is_ok()) return Status{Code::os, 0, st.message};
    handed_over_ = true;
    if (outside_bus_) outside_bus_->release_all();
    return Status{};
}

Status UnifiedServerEngine::drain_for_upgrade(std::vector<std::uint8_t>& out) {
    out.clear();
    pause_job_sweeps();
    if (const std::string busy = async_drain_refusal(); !busy.empty()) return Status{Code::busy, 0, busy};
    return save_handover(out);
}

Status UnifiedServerEngine::restore_handover(const std::vector<std::uint8_t>& data) {
    if (!cursor_ || data.empty()) return Status{};
    const auto st = cursor_->restore_handover(store::ByteSpan(data.data(), data.size()));
    if (!st.is_ok()) return Status{Code::invalid, 0, st.message};
    return Status{};
}

// ---------------------------------------------------------------------------
// UnifiedWindowEngine
// ---------------------------------------------------------------------------

static sync::TranscriptView transcript_view(const window::WindowShell& shell) {
    if (!shell.hide_mode()) return sync::TranscriptView::Full;
    return shell.hide_mode_config().peer_talk == window::PeerTalkMode::Fold
               ? sync::TranscriptView::FoldPeers : sync::TranscriptView::HideBus;
}

UnifiedWindowEngine::UnifiedWindowEngine(EngineConfig cfg)
    : cfg_(std::move(cfg)),
      shell_(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false) {
    if (cfg_.window_painter) window_host_ = std::make_unique<WindowHost>(cfg_.window_painter);
    // v1.0.80 src/main.cpp openExternal: an address the opener refuses hides nothing.
    if (cfg_.open_url) {
        cfg_.open_url = [this, open = std::move(cfg_.open_url)](const std::string& url) {
            if (!open(url)) return false;
            overlay_.hide(true);
            return true;
        };
    }
    if (cfg_.fold_peer_talk) shell_.hide_mode_config().peer_talk = window::PeerTalkMode::Fold;
    // The client lock is off (the desktop asks for no separate unlock), and the shell keeps its platform
    // authenticator, which never grants by itself: no stand-in that grants every request is compiled in here.
    shell_.set_viewport(
        window::FormFactor::Desktop,
        static_cast<float>(cfg_.viewport_w) / cfg_.scale,
        static_cast<float>(cfg_.viewport_h) / cfg_.scale);
    sounds_ = std::make_unique<WindowSounds>(
        cfg_.window_sound_output, cfg_.window_sound_thread,
        WindowSounds::Host{
            [this](const std::string& module, const std::string& fn, const std::string& args, std::string& out) {
                const auto result = call_view(module, fn, args);
                out = result.ok ? result.result_json : result.error;
                return result.ok;
            },
            [this] { return window_layer(); },
            [this] { return sound_scope(); },
            [this] { return shell_.client_lock().draws_content(); },
            [this] { return server_identity(); }});
    shell_.sounds().set_sink([this](const char* event) { sounds_->raise(event); });
    wire_session_archive();
}

UnifiedWindowEngine::~UnifiedWindowEngine() {
    if (prompt_file_pool_) prompt_file_pool_->shutdown();
    if (!terminals_handed_over_) save_terminals();      // else it is the next engine's, which may have written it since
}

// The terminals as they are now, at once.
void UnifiedWindowEngine::save_terminals() {
    if (!terminal_tabs_ || !terminals_file_) return;
    const auto kept = terminal_tabs_->kept(shell_);
    if (!kept) return;
    if (const auto status = terminals_file_->flush(*kept); !status.ok()) {
        std::fprintf(stderr, "nexus window: could not save the terminals: %s\n", status.what.c_str());
    }
}

// What a launch, or an engine before this one, left of them. `select`: the one that was selected is again.
void UnifiedWindowEngine::load_terminals(bool select) {
    if (!terminal_tabs_ || !terminals_file_) return;
    std::vector<WindowTerminals::Kept> kept;
    if (const auto status = terminals_file_->load(kept); !status.ok()) {
        std::fprintf(stderr, "nexus window: the terminals of the last launch: %s\n", status.what.c_str());
    }
    terminal_tabs_->restore(std::move(kept), select);
}

// The selected conversation, for /quiet and /loud (v1.0.80 src/frame_host.cpp soundScope): the session's id, its AI and
// its account; empty when no AI session is selected.
std::string UnifiedWindowEngine::sound_scope() const {
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai || tab->session_id == 0 || !win_sync_) return {};
    const auto info = sync::read_replicated_session_info(*win_sync_, tab->session_id);
    if (!info) return {};       // not heard yet: a choice kept without its account would never be found again
    return std::to_string(tab->session_id) + " " + tab->title + " " + info->account;
}

std::string UnifiedWindowEngine::server_identity() const {
    if (!win_sync_) return {};
    const auto held = win_sync_->get(kServerIdentityKind, kServerIdentityKey);
    return held ? bytes_to_str(held->value) : std::string{};
}

const std::string& UnifiedWindowEngine::window_layer() {
    static const std::string kShipped = "{}";
    return starlark_ ? window_layer_.json(*starlark_, win_sync_.get()) : kShipped;
}

WindowHost::Context UnifiedWindowEngine::window_host_context(std::uint64_t frame_seq) {
    // Real seconds, on the clock input is stamped with (route_input), or the test's held frame time.
    const auto at = cfg_.frame_time_override ? cfg_.frame_time_override(frame_seq) : AnimationClock::Clock::now();
    WindowHost::Context context{shell_, *starlark_};
    context.sync = win_sync_.get();
    context.layer_json = &window_layer();
    context.engine = this;
    context.open_url = &cfg_.open_url;
    context.version = NEXUS_WINDOW_VERSION;
    if (!cfg_.roster_selection_path.empty()) {
        context.home = std::filesystem::path(cfg_.roster_selection_path).parent_path().string();
    }
    context.terminals = terminal_tabs_.get();
    context.script_error = starlark_last_error();
    context.scripts = script_changes_;
    context.time_s = std::chrono::duration<double>(at.time_since_epoch()).count();
    context.notch = window_notch_;
    if (cfg_.window_comfort != nullptr &&
        (!window_comfort_at_ || context.time_s < *window_comfort_at_ || context.time_s - *window_comfort_at_ >= 1.0)) {
        window_comfort_ = cfg_.window_comfort();
        window_comfort_at_ = context.time_s;
    }
    context.comfort = window_comfort_;
    if (sync_transport_ != nullptr) {
        if (auto standing = sync_transport_->standing()) {
            context.elsewhere = WindowLinkElsewhere{std::move(standing->host), standing->connected, std::move(standing->problem)};
        }
    }
    if (cfg_.window_date_override) {
        context.calendar = local_calendar(cfg_.window_date_override());
    } else if (!cfg_.frame_time_override) {
        context.calendar = local_calendar(std::time(nullptr));
    }
    return context;
}

// The words, and the commands with no answer yet, that the last window on this server left behind; with `start` false, the
// file is only looked at, for a window that has them from the one before it. False where there is no file to go on with.
//
// What cannot be read is set aside and the window goes on, as v1.0.80 warns and goes on (src/client_home_keep.cpp:147).
bool UnifiedWindowEngine::start_from_checkpoint(ComposerCheckpoint& checkpoint, sync::WindowSync* synchronizer, bool start) {
    ComposerCheckpoint::Snapshot saved;
    auto status = checkpoint.load(saved);
    bool commands_alone = false;   // what could not be read is the commands that had no answer yet
    if (status.ok() && start && !saved.command_recovery.empty() && synchronizer != nullptr) {
        store::Reader reader(saved.command_recovery);
        status = restore_command_recovery(*synchronizer, reader);   // refused, it changes nothing: the text is still good
        commands_alone = !status.ok();
    }
    // Where the file has commands and there is no server to send them to, it stays as it is.
    bool usable = synchronizer != nullptr || saved.command_recovery.empty();
    if (!status.ok()) {
        std::fprintf(stderr, "nexus window: composer checkpoint: %s: %s\n", checkpoint.path().c_str(), status.what.c_str());
        std::string now_at;
        const auto moved = checkpoint.set_aside(now_at);
        usable = moved.ok();
        if (!usable) std::fprintf(stderr, "nexus window: composer checkpoint: not set aside: %s\n", moved.what.c_str());
        window_notices_.emplace_back(commands_alone ? "unsent_commands_text"
                                     : usable       ? "unsent_set_aside_text"
                                                    : "unsent_unreadable_text",
                                     "[" + starlark::detail::json_escape(usable ? now_at : checkpoint.path()) + "]");
    }
    if (!start) return usable;
    shell_.restore_composer_drafts(std::move(saved.drafts));
    // What could be read of a file set aside is written again, under its own name, by the first save.
    if (status.ok()) checkpoint_revision_ = shell_.composer_revision();
    if (synchronizer != nullptr && usable) {
        if (status.ok()) checkpoint_commands_ = synchronizer->command_checkpoint_range();
        checkpoint.adopt_persisted_commands(checkpoint_commands_);
        synchronizer->allow_checkpointed_commands(checkpoint_commands_);
    }
    return usable;
}

Status UnifiedWindowEngine::open(sync::ChannelTransport* sync_transport, bool await_handover) {
    if (open_) return Status{};
    std::unique_ptr<sync::WindowSync> pending;
    awaiting_window_handover_ = await_handover;
    if (sync_transport != nullptr) {
        sync::WindowOptions wopts;
        wopts.client_id = cfg_.sync_client_id;
        if (wopts.client_id.empty()) {
            // Whoever says this id to the server is this window (sync::WindowClaims): it is as hard to guess as a key.
            std::uint8_t bits[16];
            if (const auto st = core::platform::random_bytes(bits, sizeof bits); !st.ok()) return st;
            wopts.client_id = "window-" + core::crypto::bytes_to_hex(bits, sizeof bits);
        }
        wopts.view = transcript_view(shell_);
        wopts.history_on_request = true;
        wopts.app_version = std::string(engine_version());
        wopts.durable_commands = !cfg_.composer_checkpoint_path.empty();
        pending = std::make_unique<sync::WindowSync>(*sync_transport, wopts);
        sync_transport_ = sync_transport;
        sync_link_id_ = sync_transport->connection_id();
        terminal_link_ = std::make_unique<terminals::TerminalWindowLink>(*sync_transport);
        terminal_tabs_ = std::make_unique<WindowTerminals>(*terminal_link_);
    }

    // The client's home, where the window keeps what is this installation's alone: beside its other files.
    const std::string& kept_beside =
        cfg_.composer_checkpoint_path.empty() ? cfg_.roster_selection_path : cfg_.composer_checkpoint_path;
    const std::string client_home =
        kept_beside.empty() ? cfg_.state_dir : std::filesystem::path(kept_beside).parent_path().string();
    if (!client_home.empty()) sounds_->keep(client_home, cfg_.server_guid);

    if (!cfg_.composer_checkpoint_path.empty()) {
        auto checkpoint = std::make_unique<ComposerCheckpoint>(cfg_.composer_checkpoint_path);
        if (start_from_checkpoint(*checkpoint, pending.get(), !await_handover)) composer_checkpoint_ = std::move(checkpoint);
        // Without a file nothing is gated by one. (A window that goes on from another asks once it has its commands.)
        else if (pending && !await_handover) (void)pending->leave_checkpoint();
    }

    // Cold launch and live replacement must advertise the restored lineage first.
    if (pending && !await_handover && sync_transport->standing()) {
        // A server on another machine is reached later, or not at all for now: the hello goes with its first session,
        // and the window is there meanwhile.
        pending->on_link_reconnected();
    } else if (pending && !await_handover) {
        if (const auto st = pending->send_hello(); !st.is_ok()) {
            return Status{Code::os, 0, "WindowSync::send_hello failed: " + st.message};
        }
        terminal_link_->tick();     // its own hello, with the sync's
    }

    // No tab yet: the dashboards and the AIs are the server's, and come with its state (v1.0.80: src/main.cpp).
    if (!cfg_.roster_selection_path.empty()) {
        const auto home = std::filesystem::path(cfg_.roster_selection_path).parent_path();
        tab_order_ = std::make_unique<TabOrder>((home / "tab-order.txt").string());
        if (const auto status = tab_order_->load(); !status.ok()) {
            std::fprintf(stderr, "nexus window: the order of the tabs: %s\n", status.what.c_str());
        }
        text_scale_ = std::make_unique<TextScale>((home / "text-scale.txt").string());
        if (const auto status = text_scale_->load(shell_.text_steps()); !status.ok()) {
            std::fprintf(stderr, "nexus window: the text scale: %s\n", status.what.c_str());
        }
        tab_layout_ = std::make_unique<TabLayoutFile>((home / "tab-layout.json").string());
        std::string kept;
        const auto layout_read = tab_layout_->load(shell_.tab_places(), kept);
        kept_dashboard_.read(std::move(kept));
        if (const auto& status = layout_read; !status.ok()) {
            std::fprintf(stderr, "nexus window: the groups of the tabs: %s\n", status.what.c_str());
        }
        if (terminal_tabs_) {
            terminals_file_ = std::make_unique<TerminalsFile>((home / "terminals.json").string());
            load_terminals(true);
            for (const auto& place : shell_.tab_places()) {
                std::uint64_t tab = 0;
                if (place.key.compare(0, 9, "terminal:") != 0) continue;
                (void)std::from_chars(place.key.data() + 9, place.key.data() + place.key.size(), tab);
                terminal_tabs_->number_past(tab);
            }
        }
        hide_mode_file_ = std::make_unique<HideModeFile>((home / "hide-mode.txt").string());
        core::platform::Status hidden;
        shell_.hide_mode_config().enabled = hide_mode_file_->load(shell_.hide_mode(), hidden);
        if (!hidden.ok()) std::fprintf(stderr, "nexus window: %s\n", hidden.what.c_str());
        roster_selection_ = std::make_unique<RosterSelection>(cfg_.roster_selection_path);
        if (const auto status = roster_selection_->load(); !status.ok()) {
            std::fprintf(stderr, "nexus window: roster selection: %s\n", status.what.c_str());
        }
    }

    starlark_caps_ = std::make_unique<starlark::CapabilityHost>();
    starlark_caps_->set_custom_dispatcher(
        [this](const std::string& cap, const std::string& args, std::string& out, bool& handled) {
            return dispatch_view_capability(cap, args, out, handled);
        });
    starlark_ = std::make_unique<starlark::StarlarkHost>(*starlark_caps_);
    const std::string& w_root = cfg_.game_root();
    if (!w_root.empty()) {
        const auto rep = starlark_->load_game_tree(w_root);
        if (!rep.ok) {
            {
                std::lock_guard<std::mutex> sl(starlark_state_mu_);
                starlark_last_error_ = rep.error;
            }
            std::fprintf(stderr, "nexus window: Starlark load_game_tree failed (keeping window alive): %s\n",
                         rep.error.c_str());
        } else {
            std::lock_guard<std::mutex> sl(starlark_state_mu_);
            starlark_last_error_.clear();
        }
    }
    win_sync_ = std::move(pending);
    sync_transport_ = sync_transport;
    if (sync_transport != nullptr) open_window_secrets(*sync_transport);
    sync_link_id_ = terminals_link_id_ = sync_transport != nullptr ? sync_transport->connection_id() : 0;
    open_ = true;
    return Status{};
}

bool UnifiedWindowEngine::dispatch_view_capability(
    const std::string& cap,
    const std::string& args_json,
    std::string& out_json,
    bool& handled) {
    if (cap == "host_fault_mode") {
        handled = true;
        out_json = "\"\"";
        return true;
    }
    if (!win_sync_) {
        handled = false;
        return false;
    }
    namespace jl = nexus::starlark::detail;
    jl::JsonValue parsed;
    std::string perr;
    if (!jl::parse_json(args_json, parsed, perr) || !parsed.is_object()) {
        handled = false;
        return false;
    }
    const auto& obj = *parsed.as_object();

    // Locked, a script reads nothing of what the window holds, whatever it asks and wherever it is called from: the
    // answers are those of a window that holds nothing. The lock's own view needs none of it (window_state.h).
    if (!shell_.client_lock().draws_content() &&
        (cap == "sprint_store_get" || cap == "sprint_store_prefix" || cap == "sync_facts" || cap == "host_store_list")) {
        handled = true;
        out_json = cap == "sprint_store_get" ? "{\"exists\":false,\"version\":0,\"value\":null}" : "[]";
        return true;
    }

    if (cap == "sprint_store_get") {
        handled = true;
        const std::string key = (obj.count("key") && obj.at("key").as_string()) ? *obj.at("key").as_string() : "";
        const auto rec = win_sync_->get("sprint", key);
        if (!rec.has_value()) {
            out_json = "{\"exists\":false,\"version\":0,\"value\":null}";
            return true;
        }
        out_json = "{\"exists\":true,\"version\":" + std::to_string(rec->version) +
                   ",\"value\":" + bytes_to_str(rec->value) + "}";
        return true;
    }

    if (cap == "sprint_store_prefix") {
        handled = true;
        const std::string prefix = (obj.count("prefix") && obj.at("prefix").as_string()) ? *obj.at("prefix").as_string() : "";
        const auto recs = win_sync_->list("sprint", prefix);
        std::string arr = "[";
        for (std::size_t i = 0; i < recs.size(); ++i) {
            if (i > 0) arr += ",";
            arr += "{\"key\":" + jl::json_escape(recs[i].key) +
                   ",\"version\":" + std::to_string(recs[i].version) +
                   ",\"value\":" + bytes_to_str(recs[i].value) + "}";
        }
        arr += "]";
        out_json = std::move(arr);
        return true;
    }

    if (cap == "sync_facts") {
        handled = true;
        const std::string kind = (obj.count("kind") && obj.at("kind").as_string()) ? *obj.at("kind").as_string() : "";
        const std::string key = (obj.count("key") && obj.at("key").as_string()) ? *obj.at("key").as_string() : "";
        return sync_facts_json(*win_sync_, kind, key, out_json);
    }

    if (cap == "host_store_list") {
        handled = true;
        const std::string kind = (obj.count("kind") && obj.at("kind").as_string()) ? *obj.at("kind").as_string() : "";
        const auto recs = win_sync_->list("fleet_" + kind);
        std::string arr = "[";
        for (std::size_t i = 0; i < recs.size(); ++i) {
            if (i > 0) arr += ",";
            arr += bytes_to_str(recs[i].value);
        }
        arr += "]";
        out_json = std::move(arr);
        return true;
    }

    handled = false;
    return false;
}

starlark::CallResult UnifiedWindowEngine::call_view(const std::string& module, const std::string& fn,
                                                   const std::string& args_json) const {
    if (!starlark_) {
        starlark::CallResult none;
        none.ok = false;
        none.error = "window Starlark is not loaded";
        return none;
    }
    return starlark_->call(module, fn, args_json);
}

std::string UnifiedWindowEngine::starlark_last_error() const {
    std::lock_guard<std::mutex> sl(starlark_state_mu_);
    return starlark_last_error_;
}

starlark::ReloadResult UnifiedWindowEngine::reload_starlark_if_changed(bool* out_changed) {
    const std::string& w_root = cfg_.game_root();
    if (!starlark_ || w_root.empty()) {
        if (out_changed) *out_changed = false;
        return starlark::ReloadResult{};
    }
    bool changed = false;
    const auto rep = starlark_->reload_game_tree_if_changed(w_root, &changed);
    {
        std::lock_guard<std::mutex> sl(starlark_state_mu_);
        if (rep.ok) {
            starlark_last_error_.clear();
        } else if (!rep.error.empty()) {
            starlark_last_error_ = rep.error;
        }
    }
    if (changed) ++script_changes_;
    if (out_changed) *out_changed = changed;
    return rep;
}

void UnifiedWindowEngine::sync_tabs() {
    kept_dashboard_.look(shell_.tab_strip());
    sync_roster_tabs();      // the AIs first: on a first launch the first of them shows (v1.0.80: src/frame_host.cpp)
    sync_dashboard_tabs();
    if (const auto kept = kept_dashboard_.arrived(shell_.tab_strip()); kept != 0) {
        shell_.sounds().set_held(true);
        (void)shell_.select_tab(kept, 0.0);
        shell_.sounds().set_held(false);
    }
}

void UnifiedWindowEngine::sync_dashboard_tabs() {
    if (!win_sync_->ready()) return;
    const auto version = win_sync_->record_version(sync::kKindDashboards, sync::kDashboardsKey);
    if (dashboards_version_ == version) return;
    dashboards_version_ = version;
    std::vector<std::string> problems;
    const auto list = sync::read_replicated_dashboards(*win_sync_);
    apply_dashboard_tabs(shell_.tab_strip(), shown_dashboards(list.value_or(std::vector<sync::Dashboard>{}), &problems));
    for (const auto& why : problems) std::fprintf(stderr, "nexus window: %s\n", why.c_str());
}

void UnifiedWindowEngine::set_window_notch(float left, float top, float right, float bottom) {
    const bool there = std::isfinite(left) && std::isfinite(top) && std::isfinite(right) && std::isfinite(bottom) &&
                       right > left && bottom > top;
    window_notch_ = there ? std::optional<WindowNotch>(WindowNotch{left, top, right, bottom}) : std::nullopt;
}

void UnifiedWindowEngine::sync_roster_tabs() {
    if (!win_sync_->ready()) return;
    const auto revision = std::make_pair(win_sync_->snapshots_applied(), win_sync_->applied_seq());
    // Undo can restore a tab after its membership changed while it was closed.
    const auto visible_tab_count = shell_.tab_strip().tabs().size();
    if (roster_revision_ == revision && roster_visible_tab_count_ == visible_tab_count) {
        // Close and undo can both happen between frames, leaving the count unchanged after
        // WindowShell discarded the closed tab's session membership.
        const auto& visible = shell_.tab_strip().tabs();
        const auto missing_membership = [&](const window::TabState& tab) {
            return tab.group == window::TabGroup::Ai && !tab.ai_opened_secondary &&
                   shell_.tab_sessions(tab.tab_id) == nullptr;
        };
        if (std::none_of(visible.begin(), visible.end(), missing_membership)) return;
    }
    roster_visible_tab_count_ = visible_tab_count;
    roster_revision_ = revision;

    constexpr std::string_view primary_prefix = "primary:";
    constexpr std::string_view session_prefix = "session:";
    const auto parse_id = [](std::string_view value) {
        std::uint64_t id = 0;
        const char* end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, id);
        return parsed.ec == std::errc{} && parsed.ptr == end ? id : std::uint64_t{0};
    };
    const auto records = win_sync_->list("roster");
    std::vector<window::TabState> tabs;
    std::map<std::string, std::vector<std::uint64_t>> memberships;
    for (const auto& record : records) {
        const std::string_view key = record.key;
        if (key.substr(0, session_prefix.size()) == session_prefix) {
            const std::uint64_t id = parse_id(key.substr(session_prefix.size()));
            if (id != 0) memberships[bytes_to_str(record.value)].push_back(id);
            continue;
        }
        if (key.substr(0, primary_prefix.size()) != primary_prefix) continue;
        const std::uint64_t session_id = parse_id(bytes_to_str(record.value));
        if (session_id == 0 || session_id == std::numeric_limits<std::uint64_t>::max() ||
            key.size() == primary_prefix.size()) {
            std::fprintf(stderr, "nexus window: invalid primary session roster record\n");
            return;
        }
        window::TabState tab;
        tab.title = key.substr(primary_prefix.size());
        // The primary session can change when it is archived. Preserve the AI tab,
        // including a closed tab's identity, so membership fallback can use its prior order.
        const auto existing_id = shell_.tab_strip().roster_tab_id(tab.title);
        tab.tab_id = existing_id != 0 ? existing_id : session_id + 1;
        tab.session_id = session_id;
        tab.group = window::TabGroup::Ai;
        tabs.push_back(std::move(tab));
    }
    // In the server's order, which is ais.json's (v1.0.80: src/sync/ai_strip.cpp); one it says nothing of yet stands last.
    std::map<std::string, std::uint32_t> places;
    for (const auto& ai : sync::read_replicated_ai_infos(*win_sync_)) places[ai.ai] = ai.order;
    const auto place = [&](const window::TabState& tab) {
        const auto found = places.find(tab.title);
        return found == places.end() ? std::numeric_limits<std::uint32_t>::max() : found->second;
    };
    std::stable_sort(tabs.begin(), tabs.end(), [&](const auto& a, const auto& b) { return place(a) < place(b); });
    if (tab_order_) tab_order_->arrange(tabs);
    const auto status = shell_.tab_strip().reconcile_roster_tabs(tabs);
    if (!status.is_ok()) {
        std::fprintf(stderr, "nexus window: cannot reconcile roster tabs: %s\n", status.message().c_str());
        return;
    }
    if (std::exchange(order_handed_tabs_, false)) {
        // An older window's strip had them in the order of their names.
        const auto& all = shell_.tab_strip().tabs();
        auto at = static_cast<std::size_t>(
            std::find_if(all.begin(), all.end(), [](const auto& t) { return t.group == window::TabGroup::Ai; }) - all.begin());
        for (const auto& tab : tabs) {
            if (shell_.tab_strip().find_tab(tab.tab_id) != nullptr) (void)shell_.tab_strip().move_tab(tab.tab_id, at++);
        }
    }
    if (tab_order_) tab_order_->seen(shell_.tab_strip());
    roster_came_ = true;
    roster_visible_tab_count_ = shell_.tab_strip().tabs().size();
    for (const auto& tab : tabs) {
        if (shell_.tab_strip().find_tab(tab.tab_id) == nullptr) continue;
        auto& sessions = memberships[tab.title];
        sessions.push_back(tab.session_id);
        if (const auto* shown = shell_.tab_strip().find_tab(tab.tab_id); new_page(shown->session_id) != nullptr)
            sessions.push_back(shown->session_id);
        std::sort(sessions.rbegin(), sessions.rend());
        sessions.erase(std::unique(sessions.begin(), sessions.end()), sessions.end());
        const auto assigned = shell_.set_tab_sessions(tab.tab_id, std::move(sessions));
        if (!assigned.is_ok()) {
            std::fprintf(stderr, "nexus window: cannot assign tab sessions: %s\n",
                         assigned.message().c_str());
        }
    }
    shell_.keep_problem_lines();
    shell_.drop_files_of_no_tab();
    if (roster_selection_) {
        if (restore_roster_selection_) {
            shell_.sounds().set_held(true);     // the selection the window kept, not a press
            roster_selection_->restore(shell_);
            if (terminal_tabs_) terminal_tabs_->show_restored(shell_, 0.0);
            shell_.sounds().set_held(false);
        }
        restore_roster_selection_ = false;
        roster_selection_ready_ = true;
    }
}

void UnifiedWindowEngine::checkpoint_roster_selection() {
    if (text_scale_ && !awaiting_window_handover_) {
        if (const auto status = text_scale_->save(shell_.text_steps()); !status.ok()) {
            std::fprintf(stderr, "nexus window: could not save the text scale: %s\n", status.what.c_str());
        }
    }
    if (hide_mode_file_ && !awaiting_window_handover_) {
        if (const auto kept = hide_mode_file_->save(shell_.hide_mode()); !kept.ok())
            std::fprintf(stderr, "nexus window: the hide mode could not be saved: %s\n", kept.what.c_str());
    }
    if (!roster_selection_ready_ || awaiting_window_handover_) return;
    // A page whose session is on its way has no number to keep: what was kept stands until it is made.
    if (std::any_of(new_sessions_.begin(), new_sessions_.end(), [](const auto& made) { return made.on_page; })) return;
    const auto status = roster_selection_->save(shell_);
    if (!status.ok() && !reported_roster_selection_write_error_) {
        std::fprintf(stderr, "nexus window: could not save roster selection: %s\n", status.what.c_str());
    }
    reported_roster_selection_write_error_ = !status.ok();
    const auto ordered = tab_order_->save(shell_.tab_strip());
    if (!ordered.ok() && !reported_tab_order_write_error_) {
        std::fprintf(stderr, "nexus window: could not save the order of the tabs: %s\n", ordered.what.c_str());
    }
    reported_tab_order_write_error_ = !ordered.ok();
    if (const auto placed = tab_layout_->save(shell_.tab_places(), kept_dashboard_.to_keep(shell_.tab_strip())); !placed.ok()) {
        std::fprintf(stderr, "nexus window: could not save the groups of the tabs: %s\n", placed.what.c_str());
    }
}

Status UnifiedWindowEngine::render_surface_rgba(
    const std::string& default_module,
    const std::string& default_fn,
    const std::string& ctx_json,
    std::uint64_t frame_seq,
    std::uint32_t width_px,
    std::uint32_t height_px,
    std::vector<std::uint8_t>& out_rgba,
    float frame_scale,
    core::window::TextCaret* text_caret,
    bool follow_active_tab) {
    apply_prompt_file_inbox();
    const float scale = frame_scale > 0.0f ? frame_scale : cfg_.scale;
    const float width_points = static_cast<float>(width_px) / scale;
    const float height_points = static_cast<float>(height_px) / scale;
    shell_.set_viewport(
        window::FormFactor::Desktop,
        width_points,
        height_points);

    input_frame_seq_ = frame_seq;
    const auto animation = cfg_.frame_time_override
        ? animation_clock_.sample(cfg_.frame_time_override(frame_seq))
        : animation_clock_.sample();
    // The lock is asked for its time before anything of the frame is made: a window idle past it, with no input at all,
    // draws the lock from this frame on (v1.0.80 src/main.cpp, the idle check before the frame is built).
    const auto frame_at = cfg_.frame_time_override ? cfg_.frame_time_override(frame_seq) : AnimationClock::Clock::now();
    const double now_sec = std::chrono::duration<double>(frame_at.time_since_epoch()).count();
    shell_.tick_lock(now_sec);
    if (win_sync_) {
        (void)tick_window_sync();
        sync_tabs();
        window::AnimationPolicy anim{};
        const auto heard_at = cfg_.frame_time_override ? cfg_.frame_time_override(frame_seq) : AnimationClock::Clock::now();
        if (!awaiting_window_handover_) {
            link_now_ = last_heard_.read(sync_transport_->standing(), win_sync_->ready(), win_sync_->arrivals(),
                                         static_cast<std::uint64_t>(std::max<std::int64_t>(0,
                std::chrono::duration_cast<std::chrono::milliseconds>(heard_at.time_since_epoch()).count())));
            if (link_now_.ask) win_sync_->ask_heard();
        }
        shell_.sync_from_engine(*win_sync_, link_now_.phase, link_now_.heard_ms_ago, animation.delta_sec, anim);
        settle_sent_prompts();
        settle_early(now_sec);
    }

    checkpoint_composers();

    const auto* tab = shell_.tab_strip().active_tab();
    const bool show_ai = follow_active_tab && tab && tab->group == window::TabGroup::Ai && tab->session_id != 0;
    // With no tab there is no page: the window says what it waits for (scripts/views/window_empty.star).
    const std::string surface_module = show_ai ? "scripts/views/workspace.star" : follow_active_tab && !tab ? "" : default_module;
    const std::string surface_fn = show_ai ? "render_ai_session" : default_fn;

    bool rules_reloaded = false;
    if (!surface_module.empty()) {
        if (!panel_rt_ || panel_rt_->module_name() != surface_module || panel_rt_->fn_name() != surface_fn) {
            if (follow_active_tab) shell_.set_panel_tree(1, window::WidgetTree{});
            panel_rt_ = std::make_unique<ui_kit::UiPanelRuntime>("main.panel", surface_module, surface_fn);
            panel_rt_->reserve_steady_state();
        }

        (void)reload_starlark_if_changed();
        const std::string reload_err = starlark_last_error();
        ui_kit::LockedUiPolicy ui_pol{};
        const auto eval_out = panel_rt_->evaluate(*starlark_, ctx_json, ui_pol, height_points);
        if (!eval_out.ok && !eval_out.used_last_good) {
            const std::string detail = !reload_err.empty() ? reload_err : eval_out.error;
            shell_.set_panel_starlark_error(1, surface_module, "script error: " + first_error_line(detail), detail);
        } else {
            window::WidgetTree tree = arena_to_widget_tree(panel_rt_->last_good(), panel_rt_->reconciler());
            shell_.set_panel_tree(1, std::move(tree));
            if (!reload_err.empty()) {
                shell_.set_panel_starlark_error(
                    1,
                    surface_module,
                    "script error: " + first_error_line(reload_err) + " - showing the last good version",
                    reload_err);
            } else if (!eval_out.ok) {
                shell_.set_panel_starlark_error(
                    1,
                    surface_module,
                    "script error: " + first_error_line(eval_out.error) + " - showing the last good version",
                    eval_out.error);
            } else {
                shell_.clear_panel_starlark_error(1);
            }
        }
    } else if (follow_active_tab && panel_rt_) {
        shell_.set_panel_tree(1, window::WidgetTree{});
        panel_rt_.reset();
    }

    // Also what a look between frames found (refresh_overlay): an editor is in front while the overlay is hidden.
    rules_reloaded = std::exchange(drawn_scripts_, script_changes_) != script_changes_;
    if (rules_reloaded) unnamed_session_.clear();
    if (starlark_ && shell_.active_tab_menu() == window::TabMenuKind::SessionMenu && unnamed_session_.empty()) {
        const auto label = starlark_->call("scripts/views/session_labels.star", "session_unnamed", "[]");
        namespace jl = nexus::starlark::detail;
        jl::JsonValue parsed;
        std::string error;
        if (label.ok && jl::parse_json(label.result_json, parsed, error) && parsed.as_string()) {
            unnamed_session_ = *parsed.as_string();
        }
    }
    if (win_sync_ && starlark_) {
        auto& selected_fill = shell_.chrome_config().tab_style.selected_fill;
        const auto set_selected_alpha = [&](std::uint32_t alpha) {
            selected_fill = (selected_fill & 0xffffff00u) | alpha;
        };
        constexpr auto default_alpha = window::TabStyleConfig{}.selected_fill & 0xffu;
        const auto record = win_sync_->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey);
        if (!record) {
            if (ui_layer_version_) set_selected_alpha(default_alpha);
            ui_layer_version_.reset();
            canvas_rgba_ = ui_layer_store::kDefaultCanvas;
        } else if (record->version != ui_layer_version_ || rules_reloaded) {
            ui_layer_version_ = record->version;
            broker::JsonValue layer;
            std::string error;
            if (broker::parse_json(window_layer(), layer, error)) {
                const auto* settings = &layer;
                if (settings->is_object()) {
                    const auto* tab_style = settings->find("tab_style");
                    const auto* opacity = tab_style ? tab_style->find("selected_opacity") : nullptr;
                    const bool has_canvas = settings->find("ui_palette") || settings->find("ui_colors") ||
                        settings->find("theme_mode");
                    if (!has_canvas && !opacity) {
                        canvas_rgba_ = ui_layer_store::kDefaultCanvas;
                        set_selected_alpha(default_alpha);
                    } else {
                        const auto result = starlark_->call(
                            "scripts/views/theme.star", "drawn_theme", "[" + broker::ui_json(*settings) + "]");
                        broker::JsonValue resolved;
                        if (result.ok && broker::parse_json(result.result_json, resolved, error)) {
                            if (const auto* theme = resolved.find("theme")) {
                                canvas_rgba_ = has_canvas
                                    ? ui_layer_store::canvas_rgba(*theme).value_or(canvas_rgba_)
                                    : ui_layer_store::kDefaultCanvas;
                                if (!opacity) {
                                    set_selected_alpha(default_alpha);
                                } else if (const auto* resolved_tab = theme->find("tab_style")) {
                                    const auto* selected_opacity = resolved_tab->find("selected_opacity");
                                    if (selected_opacity && selected_opacity->is_number()) {
                                        const double alpha = selected_opacity->as_double();
                                        if (alpha >= 0.0 && alpha <= 1.0) {
                                            set_selected_alpha(static_cast<std::uint32_t>(std::lround(alpha * 255.0)));
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    follow_link(now_sec);
    const auto draw_by_hand = [&] {
        const window::RenderedFrame rf = shell_.render_active_frame(animation.step, win_sync_.get(),
                                                                     unnamed_session_, true);
        if (text_caret) *text_caret = composer_caret::capture(rf, width_px, height_px, scale);
        rasterize_rendered_frame(rf, width_px, height_px, out_rgba, scale, canvas_rgba_);
    };
    draw_by_hand();
    if (frame_target_ != nullptr) frame_target_->drawn = WindowHost::Target::Drawn::Pixels;
    if (window_host_ && starlark_) {
        if (surface_module.empty()) (void)reload_starlark_if_changed();   // the branch above did not
        // The Prax window draws the whole window, the hand-drawn picture where the game shows it (window_host.h).
        std::string why;
        const bool cards = shell_.painter_cards();
        const bool drawn = window_host_->paint(window_host_context(frame_seq), width_px, height_px, scale, out_rgba, why,
                                                frame_target_);
        // The picture above left the open card to the Prax window, which drew nothing: drawn again, with the card in it.
        if (!drawn && cards && !shell_.painter_cards()) draw_by_hand();
        if (!drawn && why != window_host_error_) {
            std::fprintf(stderr, "nexus window: the Prax window drew nothing: %s\n", why.c_str());
        }
        window_host_error_ = drawn ? std::string() : why;
        // Where an input method's own window goes: the caret of the field the Prax window edits.
        const auto asked = drawn ? window_host_->output() : WindowOutput{};
        if (text_caret && asked.has_caret) {
            const auto place = [scale](float at, std::uint32_t limit) {
                return static_cast<std::uint32_t>(std::lround(std::clamp(at * scale, 0.0f, static_cast<float>(limit))));
            };
            const std::uint32_t x = place(asked.caret_x, width_px), y = place(asked.caret_y, height_px);
            *text_caret = {x, y, std::max(1u, place(asked.caret_x + asked.caret_w, width_px) - x),
                           std::max(1u, place(asked.caret_y + asked.caret_h, height_px) - y)};
        }
    }
    secret_drawn_ = open_secret();
    return Status{};
}

bool UnifiedWindowEngine::handle_session_switch_key(const core::interface::Input& input, double now_sec) {
    const auto tab_id = shell_.tab_strip().active_tab_id();
    const auto* tab = shell_.tab_strip().find_tab(tab_id);
    if (starlark_ == nullptr || cfg_.game_root().empty() || !shell_.client_lock().draws_content() ||
        tab == nullptr || tab->group != window::TabGroup::Ai ||
        (shell_.secret_dialog_covers() && key_may_type(input))) {   // what is typed there is told to no script
        return false;
    }
    const bool menu_open = shell_.active_tab_menu() == window::TabMenuKind::SessionMenu;
    const auto action = key_rules_.session_key(*starlark_, window_layer(), key_chord(input), input.repeated, menu_open,
                                               !menu_open && !shell_.disconnected_holds() && shell_.is_prompt_suppressed());
    using Do = SessionKeyAction::Do;
    if (action.what == Do::NotTheirs) return false;
    // The painted window's session menu took its own keys before this (app/window_prax/elements/drop_menu.cpp): one that
    // came past it, under a card, does nothing.
    if (shell_.menus_painted() && action.what != Do::Stop) return true;
    if (!shell_.record_user_input(now_sec)) return true;
    if (action.close_menu) shell_.close_tab_menu(tab_id);
    if (action.what == Do::Step) {
        (void)shell_.step_session(tab_id, action.by, now_sec, action.wrap);
    } else if (action.what == Do::Pick) {
        (void)shell_.commit_session_selection(tab_id, now_sec);
    } else if (action.what == Do::Close) {
        (void)shell_.sounds().raise(window::sound_event::kSessionMenuDismissed, true);
        shell_.close_tab_menu(tab_id);
    } else if (action.what == Do::Stop && tab->session_id != 0) {
        cancel_uploads();
        const auto status = send_session_action(sync::kCmdSessionStop, tab->session_id);
        if (!status.is_ok()) {
            shell_.problem_lines().say(
                tab->session_id, view_words("scripts/views/window_prompt.star", "stop_refused_text", "[" + nexus::starlark::detail::json_escape(status.message) + "]"));
        }
    }
    return true;
}

namespace {
// The most of the sent messages' images the checkpoint has, half its file (the other half is the drafts'): past it a
// message is kept as the server was sent it, its files' places in its text.
constexpr std::size_t kSentImageBytes = ComposerCheckpoint::kMaxBytes / 2;
}

void UnifiedWindowEngine::checkpoint_composers() {
    if (!composer_checkpoint_ || awaiting_window_handover_) return;
    const auto commands = win_sync_ ? win_sync_->command_checkpoint_range() : sync::CommandCheckpointRange{};
    if (checkpoint_revision_ == shell_.composer_revision() &&
        checkpoint_commands_.last_sequence == commands.last_sequence &&
        checkpoint_commands_.acked_through == commands.acked_through &&
        !composer_checkpoint_->retry_due()) return;

    ComposerCheckpoint::Snapshot snapshot{kept_drafts(), {}, commands};
    // Commands that were let go unkept are in no file: a window that starts from it finds none, and takes a lineage of its own.
    if (commands.last_sequence != 0 && !commands_unkept_) {
        if (const auto status = save_command_recovery(*win_sync_, kSentImageBytes, snapshot.command_recovery); !status.ok()) {
            std::fprintf(stderr, "nexus window: composer checkpoint: %s\n", status.what.c_str());
            return;
        }
    }
    composer_checkpoint_->save(std::move(snapshot));
    checkpoint_revision_ = shell_.composer_revision();
    checkpoint_commands_ = commands;
}

Status UnifiedWindowEngine::flush_composer_checkpoint() {
    checkpoint_composers();
    if (composer_checkpoint_) return composer_checkpoint_->flush();
    return {};
}

void UnifiedWindowEngine::link_again() {
    sync_again();
    if (terminal_link_) terminal_link_->link_up();
}

void UnifiedWindowEngine::sync_again() {
    link_error_.reset();
    if (win_sync_) win_sync_->on_link_reconnected();
    if (secrets_) secrets_->link_lost();    // half a frame of the old link is never joined to the new one's
}

// A command goes once the file has it, so that the next window knows its number and whether it was answered. Where the
// file cannot be written, or there is none, a command does not wait for it (v1.0.80 sends whatever its store says,
// src/frame_host.cpp:101): from then on commands are in no file, under a lineage of their own, until a write succeeds.
void UnifiedWindowEngine::gate_commands() {
    if (cfg_.composer_checkpoint_path.empty()) return;
    if (commands_unkept_) {
        if (!composer_checkpoint_ || !composer_checkpoint_->saved()) return;
        win_sync_->rejoin_checkpoint();
        composer_checkpoint_->adopt_persisted_commands({0, win_sync_->command_checkpoint_range().acked_through});
        checkpoint_commands_ = {};   // so the next checkpoint has them
        commands_unkept_ = false;
        return;
    }
    if (!composer_checkpoint_) {
        commands_unkept_ = win_sync_->leave_checkpoint();
        return;
    }
    const auto kept = composer_checkpoint_->persisted_commands();
    win_sync_->allow_checkpointed_commands(kept);
    if (composer_checkpoint_->failing() && win_sync_->command_checkpoint_range().last_sequence > kept.last_sequence) {
        commands_unkept_ = win_sync_->leave_checkpoint();
    }
}

// What the window has to say of itself, in the conversation shown, once there is one.
void UnifiedWindowEngine::say_window_notices() {
    std::string why;
    int times = 0;
    const bool failing = composer_checkpoint_ && composer_checkpoint_->failing(&why, &times);
    // Said once for as long as it lasts: when it holds a command up, or did not pass by itself.
    if (failing && !said_not_kept_ && (commands_unkept_ || times > 1)) {
        said_not_kept_ = true;
        window_notices_.emplace_back("unsent_not_kept_text", "[" + starlark::detail::json_escape(composer_checkpoint_->path()) + "," +
                                                                 starlark::detail::json_escape(why) + "]");
    } else if (composer_checkpoint_ && composer_checkpoint_->saved()) {
        said_not_kept_ = false;
    }
    const auto sid = window_notices_.empty() ? 0 : shown_session();
    if (sid == 0) return;
    for (const auto& [fn, args] : std::exchange(window_notices_, {})) {
        const auto said = view_words("scripts/views/unsent_words.star", fn.c_str(), args);
        notices_said_ += said + "\n";
        shell_.problem_lines().say_too(sid, said);
    }
}

sync::Status UnifiedWindowEngine::tick_window_sync() {
    if (terminal_link_) {
        // A new connection has a new end of the terminals on the server, which says nothing before this window's hello.
        if (const auto link = sync_transport_->connection_id(); link != terminals_link_id_) {
            terminals_link_id_ = link;
            terminal_link_->link_up();
        }
        terminal_link_->tick();
    }
    if (!win_sync_ || awaiting_window_handover_) return sync::Status::ok();
    if (terminal_tabs_) {
        const auto at = cfg_.frame_time_override ? cfg_.frame_time_override(input_frame_seq_) : AnimationClock::Clock::now();
        const double now_s = std::chrono::duration<double>(at.time_since_epoch()).count();
        terminals_handed_over_ = false;
        terminal_tabs_->follow(shell_, now_s);
        if (const auto kept = terminal_tabs_->kept(shell_); terminals_file_ && kept) {
            if (const auto status = terminals_file_->save(*kept, now_s); !status.ok()) {
                std::fprintf(stderr, "nexus window: could not save the terminals: %s\n", status.what.c_str());
            }
        }
    }
    gate_commands();
    say_window_notices();
    if (const auto link = sync_transport_->connection_id(); link != sync_link_id_) {
        // The link came back as a new connection: what the old one had not answered is asked again. The terminals have
        // seen it above.
        sync_link_id_ = link;
        sync_again();
    }
    win_sync_->set_transcript_view(transcript_view(shell_));
    // Every session a tab shows is held whole, its newest entries first (v1 src/frame_host.cpp:898).
    for (const auto& tab : shell_.tab_strip().tabs()) {
        if (tab.group == window::TabGroup::Ai && tab.session_id != 0) win_sync_->want_history(tab.session_id);
    }
    const auto status = win_sync_->tick();
    link_status_ = status;
    if (!status.is_ok() && !link_refused()) link_failed(status.message);     // one it cannot read stays, and is said
    // This window and the server cannot read each other: the link says so, and asks as v1's did (remote_link.h).
    if (status.code == sync::Code::VersionMismatch) sync_transport_->refused(status.message, win_sync_->too_old());
    if (secrets_) {
        // A link that drops ends what the window was doing over it, and one that is back begins its sealed exchange anew.
        const bool lost = link_heard_ && (!status.is_ok() || !win_sync_->ready());
        if (lost != std::exchange(link_was_lost_, lost)) secrets_->link_lost();
        secrets_->tick();
        show_secret_ask();
    }
    advance_draft_uploads();
    apply_draft_submission_results();
    apply_session_action_results();
    step_notices(status.is_ok() && win_sync_->ready());
    checkpoint_composers();
    return status;
}

void UnifiedWindowEngine::step_notices(bool connected) {
    if (wanted_session_ != 0 && connected) show_wanted_session();
    if (!starlark_) return;
    const auto* tab = shell_.tab_strip().active_tab();
    const bool looks = has_keyboard_ && shell_.client_lock().draws_content() && tab != nullptr && tab->group == window::TabGroup::Ai;
    notices_.step(*win_sync_, *starlark_, window_layer(), looks ? tab->session_id : 0, connected,
                  static_cast<std::uint64_t>(std::max(0.0, input_now()) * 1000.0));
}

// A click on a notification: the tab that shows that session, else its AI's, made to show it (v1 FrameHost::showSession).
void UnifiedWindowEngine::show_wanted_session() {
    const auto& tabs = shell_.tab_strip().tabs();
    if (std::none_of(tabs.begin(), tabs.end(), [](const auto& tab) { return tab.group == window::TabGroup::Ai; })) return;  // not here yet
    const auto session = std::exchange(wanted_session_, 0);
    const auto info = win_sync_ ? sync::read_replicated_session_info(*win_sync_, session) : std::nullopt;
    const window::TabState* its = nullptr;
    for (const auto& tab : tabs) {
        if (tab.group != window::TabGroup::Ai) continue;
        if (tab.session_id == session) {
            its = &tab;
            break;
        }
        if (its == nullptr && info && tab.title == info->ai) its = &tab;
    }
    if (its == nullptr) return;
    const auto tab = its->tab_id;
    if (its->session_id != session && !shell_.select_session(tab, session, input_now()).is_ok()) return;
    (void)shell_.select_tab(tab, input_now());
}

bool UnifiedWindowEngine::overlay_heard(const core::interface::Channel& channel) {
    if (channel.name != overlay_channel::kFromCore) return false;
    if (const char* event = overlay_.heard(channel)) sounds_->raise(event, true);
    return true;
}

void UnifiedWindowEngine::refresh_overlay(bool reload) {
    if (cfg_.url_not_opened && cfg_.url_not_opened()) overlay_.show();
    if (!overlay_.asked() || !starlark_ || !win_sync_ || !win_sync_->ready()) return;
    if (const auto now = AnimationClock::Clock::now(); reload && now >= next_script_look_) {
        next_script_look_ = now + std::chrono::seconds(1);
        (void)reload_starlark_if_changed();
    }
    overlay_.refresh(*starlark_, window_layer());
}

// v1.0.80 src/frame_host.cpp stepDisconnect. Lost: the link gives no state, or what it gives cannot be read (another
// wire version), or the server is not heard (app/sync/link_heard.h, which asks the transport where that knows).
void UnifiedWindowEngine::follow_link(double now_sec) {
    if (!win_sync_ || awaiting_window_handover_) return;
    const bool lost = !link_status_.is_ok() || link_now_.lost();
    // A wire neither end can read says so in its own words, at once, whether a server was ever heard or not (v1.0.80
    // src/frame_host.cpp, View::refusal).
    shell_.set_link_refusal(link_status_.code == sync::Code::VersionMismatch ? link_status_.message : std::string());
    link_heard_ = link_heard_ || !lost;
    shell_.disconnect_notice().observe(link_heard_ && lost, static_cast<std::uint64_t>(std::max(0.0, now_sec) * 1000.0));
    if (shell_.disconnected_holds()) shell_.end_held_tab_input();
}

// The person types at once: into a window that has just come, before the server's tabs are in it, into a tab just chosen,
// before its first frame, and on while a secret card opens that he has not seen yet. It is for the prompt, which cannot take it.
bool UnifiedWindowEngine::prompt_is_coming() const {
    if (!win_sync_ || !shell_.client_lock().draws_content()) return false;
    if (shell_.secret_dialog_covers()) return secret_drawn_ != open_secret();
    if (shell_.is_prompt_suppressed()) return false;
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab != nullptr && tab->group != window::TabGroup::Ai) return false;     // it is typed into a terminal, say
    if (!roster_came_) return true;
    return tab != nullptr && tab->group == window::TabGroup::Ai && tab->session_id != 0 && !shell_.active_tab_drawn();
}

std::string UnifiedWindowEngine::open_secret() const {
    if (!shell_.secret_dialog_covers()) return {};
    const auto& card = shell_.secret_dialog().card();
    return card.request_id + '\n' + card.account + '\n' + card.pill.key_name + '\n' + std::to_string(card.tab_id);
}

// The session it is for, 0 when that is not known.
std::uint64_t UnifiedWindowEngine::early_target() const {
    if (awaiting_window_handover_) return 0;        // the drafts are the other window's still
    // A terminal is coming to the front, on a channel of its own, maybe after the tabs: what is typed is no AI's.
    if (terminal_tabs_ && terminal_tabs_->brings_selected()) return 0;
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab != nullptr && tab->group == window::TabGroup::Ai && tab->session_id != 0) return tab->session_id;
    return !roster_came_ && roster_selection_ ? roster_selection_->session() : 0;
}

// With no tab known (a new state, or a last window that was on no AI's tab) the words wait in memory, never on the disk, for
// the first roster, and a few seconds at most. With a card up, or the lock, they are gone.
void UnifiedWindowEngine::settle_early(double now_sec) {
    if (early_.text.empty() && early_line_ != kNoTabYet) return;
    const bool over = now_sec >= early_until_ || !shell_.client_lock().draws_content() || shell_.secret_dialog_covers() ||
                      (secrets_ && secrets_->ask());
    if (!over && !roster_came_) return;
    const auto session = over ? 0 : early_target();
    if (early_line_ == kNoTabYet) early_line_ = session;
    if (session != 0 && !early_.text.empty()) {
        auto& draft = shell_.draft_for_session(session);
        window::draft_edit::replace_selection(draft.text, draft.caret, draft.selection_anchor, early_.text);
        checkpoint_composers();
    }
    early_ = {};
}

// The words are in the draft at once, and so on the disk, whatever becomes of this window, or wait for the first tab
// (settle_early). Enter is not pressed for him: it would send, or accept, what he has not seen.
bool UnifiedWindowEngine::take_early(const core::interface::Input& input, double now_sec) {
    using core::interface::InputKind;
    namespace mod = core::interface::mod;
    constexpr std::uint32_t kBackspace = 8, kEnter = 13;
    constexpr std::size_t kPasteFileBytes = 4096;       // window_prompt.star PASTE_FILE_BYTES
    const auto sym = input.key_sym;
    // A key that writes comes with its text, and is nothing by itself. The two ranges are the keys that write none, X11's
    // and AppKit's (arrows, function keys): those, and a chord, do what they do.
    const bool writes = sym >= 32 && sym != 127 && (sym < 0xf700 || sym > 0xffff);
    const bool chord = (input.modifiers & (mod::super | mod::control | mod::alt)) != 0;
    const bool key = input.kind == InputKind::key_down && !chord && (sym == kEnter || sym == kBackspace || writes);
    // A paste of files or an image, or one that could not be read, is not words, and goes its own way.
    const bool words = !input.read_failed && input.files.empty() && input.image_bytes == 0;
    const bool text = !input.composing && (input.kind == InputKind::text || (input.kind == InputKind::paste && words));
    if (!(key || text)) return false;
    // The rest of a secret, typed on as its card went: until he has stopped for a moment, and so seen that it is gone.
    constexpr double kUnseen = 1;
    if (secret_went_ && now_sec - *secret_went_ < kUnseen && !shell_.secret_dialog_covers()) {
        secret_went_ = now_sec;
        return true;
    }
    secret_went_.reset();
    if (!prompt_is_coming() || !shell_.record_user_input(now_sec)) return false;     // the lock may be due
    const auto known = early_target();
    if (known == 0 && (roster_came_ || awaiting_window_handover_ || shell_.secret_dialog_covers() ||
                       (terminal_tabs_ && terminal_tabs_->brings_selected()))) return true;
    if (key && writes) return true;
    const auto session = known != 0 ? known : kNoTabYet;
    if (known == 0) {
        constexpr double kWaits = 5;
        settle_early(now_sec);
        if (early_.text.empty()) early_until_ = now_sec + kWaits;
    }
    if (key && sym == kEnter) {
        early_line_ = session;
        return true;
    }
    auto& draft = known != 0 ? shell_.draft_for_session(known) : early_;
    const auto put = [&draft](std::string_view words) {
        window::draft_edit::replace_selection(draft.text, draft.caret, draft.selection_anchor, words);
    };
    if (known != 0 && input.kind == InputKind::paste && input.text.size() >= kPasteFileBytes) {
        attach_pasted_text(known, input.text);
        checkpoint_composers();
        return true;
    }
    if (std::exchange(early_line_, 0) == session && text && !draft.text.empty()) put("\n");
    if (text) put(input.text);
    else window::draft_edit::erase(draft.text, draft.caret, draft.selection_anchor, false);
    if (known != 0) checkpoint_composers();
    return true;
}

namespace {
// Shift, Control, Caps Lock, Meta, Alt, Super and Hyper, left and right, as key_sym names them: X11's names, and on
// Windows its own key codes.
bool modifier_key(std::uint32_t key_sym) {
#if defined(_WIN32)
    if ((key_sym >= 0x10 && key_sym <= 0x12) || key_sym == 0x14 || key_sym == 0x5B || key_sym == 0x5C ||
        (key_sym >= 0xA0 && key_sym <= 0xA5)) {
        return true;
    }
#endif
    return key_sym >= 0xFFE1 && key_sym <= 0xFFEE;
}
}  // namespace

void UnifiedWindowEngine::route_input(const core::interface::Input& input) {
    if (input.kind == core::interface::InputKind::focus || input.kind == core::interface::InputKind::resize) has_keyboard_ = input.focused;
    const double now_sec = input_now();
    if (take_early(input, now_sec)) return;
    // The key's own release, or a Shift, is not what he did next.
    if (input.kind == core::interface::InputKind::pointer_down ||
        (input.kind == core::interface::InputKind::key_down && !modifier_key(input.key_sym))) early_line_ = 0;
    route_now(input, now_sec);
}

// The clock frames are drawn on: the test's held time where one is injected (frame_time_override), so a desktop test holds
// one time for paint and input alike.
double UnifiedWindowEngine::input_now() const {
    const auto at = cfg_.frame_time_override ? cfg_.frame_time_override(input_frame_seq_) : AnimationClock::Clock::now();
    return std::chrono::duration<double>(at.time_since_epoch()).count();
}

void UnifiedWindowEngine::route_now(const core::interface::Input& input, double now_sec) {
    using core::interface::InputKind;
    apply_prompt_file_inbox();
    shell_.archive_lit_session(0);
    // The window's own sentence goes at the person's next key in its conversation, a modifier alone being none.
    if ((input.kind == InputKind::key_down && !modifier_alone(input)) || input.kind == InputKind::paste ||
        (input.kind == InputKind::text && !input.composing)) {
        const auto* shown = shell_.tab_strip().active_tab();
        if (shown != nullptr && shown->group == window::TabGroup::Ai) shell_.problem_lines().person_acted(shown->session_id);
    }
    // Before the window host: a drawn lock card takes every key there is. Never one that may be of a password.
    if (input.kind == InputKind::key_down && !key_may_type(input) && !shell_.client_lock().draws_content() && starlark_ && !input.composing &&
        !input.repeated && overlay_.lock_key(*starlark_, window_layer(), key_chord(input))) return;
    // What the person does in a tab, a card over it included, ends its sign-in's notice; one that answers the same press comes
    // after. A modifier alone is no act: the code to type on a page stays while its browser is brought up.
    const bool acts = (input.kind == InputKind::key_down && !input.repeated && !modifier_key(input.key_sym)) ||
                      input.kind == InputKind::text || input.kind == InputKind::paste;
    if (secrets_ && acts && shown_session() != 0) secrets_->person_acted(shown_session());
    if (input.kind == InputKind::key_down && prompt_edit_key(input)) {
        checkpoint_composers();
        return;
    }
    // Files or a picture, before the painter, which would insert the text that comes with them. A paste belongs to what has
    // the keyboard, and its text goes there where that is not the prompt; a drop is the prompt's or nobody's.
    if (input.kind == InputKind::paste || input.kind == InputKind::drop) {
        const auto step = prompt_file_step(input.read_failed, !input.files.empty(), input.image_bytes > 0, !input.text.empty());
        const bool takes = prompt_accepts_attachments(input);
        if (takes && input.kind == InputKind::drop && step == PromptFileStep::Text) return drop_text(input);
        if (takes && step != PromptFileStep::Text && step != PromptFileStep::Nothing) {
            take_clipboard(input, core::platform::Handle{});
            checkpoint_roster_selection();
            return;
        }
        if (input.kind == InputKind::drop) return;
    }
    if (window_host_ && starlark_ && window_host_->input(window_host_context(input_frame_seq_), input)) {
        checkpoint_composers();
        checkpoint_roster_selection();
        return;
    }
    switch (input.kind) {
    case InputKind::pointer_down:
        if (input.button == 0) {
            const bool extend = (input.modifiers & core::interface::mod::shift) != 0;
            (void)shell_.click(input.x, input.y, now_sec, extend, true);
        }
        break;
    case InputKind::pointer_up:
        if (input.button == 0) {
            shell_.release_session_menu_pointer(input.x, input.y, now_sec);
            if (!shell_.update_transcript_drag(input.x, input.y, true, now_sec)) {
                shell_.move_prompt_selection(input.x, input.y, now_sec);
            }
            shell_.cancel_prompt_selection();
        }
        break;
    case InputKind::pointer_leave:
    case InputKind::pointer_move:
        shell_.move_session_menu_pointer(input.x, input.y);
        if (!shell_.update_transcript_drag(input.x, input.y, false, now_sec)) {
            shell_.move_prompt_selection(input.x, input.y, now_sec);
        }
        break;
    case InputKind::focus:
        if (input.focused) break;
        shell_.clear_composing_text();
        [[fallthrough]];
    case InputKind::pointer_cancel:
        shell_.cancel_session_menu_pointer();
        shell_.cancel_prompt_selection();
        shell_.cancel_transcript_drag();
        break;
    case InputKind::key_down: {
        if (input.composing || handle_session_switch_key(input, now_sec) ||
            window::handle_window_clipboard_key(shell_, input, now_sec)) break;
        if (shell_.focused_composer_session() != 0) {
            // The prompt's own keys, each once a press: a held key's repeats are its and do nothing.
            // While the find bar is open they send nothing: the keyboard is its.
            if (const auto name = prompt_key_name(key_chord(input)); !name.empty()) {
                if (!input.repeated && !shell_.transcript_control().find_open) (void)prompt_key(name, now_sec);
                break;
            }
        }
        if (shell_.key_press(window::window_key_event(input), now_sec).kind == window::UiActionKind::ShortcutNewSession)
            (void)new_session();
        break;
    }
    case InputKind::paste:
        if (!input.text.empty()) (void)shell_.insert_committed_text(input.text, now_sec);
        break;
    case InputKind::text:
        if (input.composing) shell_.update_composing_text(input.text, input.key_code, input.key_sym);
        else (void)shell_.insert_committed_text(input.text, now_sec);
        break;
    case InputKind::scroll:
        (void)shell_.scroll_transcript_at(input.x, input.y, input.dy, now_sec);
        break;
    case InputKind::resize:
        shell_.cancel_transcript_drag();
        break;
    case InputKind::key_up:
    case InputKind::drop:
        break;
    }
    checkpoint_roster_selection();
    checkpoint_composers();
}

namespace {
constexpr std::uint32_t kWindowEngineHandover = 0x3145574eu;  // NWE1
constexpr std::uint32_t kWindowHandoverOfHost = 0x3152574eu;  // NWR1: a server's host, and one of the above for it
constexpr std::uint32_t kPositionsByCommand = 0xffffffffu;
constexpr std::uint32_t kSentWithFiles = 0xfffffffeu;
// The most of the sent messages' images in a handover, a quarter of its one message: the prompts' own have half (window_shell.cpp).
constexpr std::size_t kHandedSentImageBytes = core::interface::kMaxFrameBytes / 4;
}

Status UnifiedWindowEngine::save_command_recovery(sync::WindowSync& synchronizer,
                                                  std::size_t most_image_bytes, store::Bytes& out) const {
    const auto unanswered = sent_prompts_.unanswered();
    if (unanswered.size() > 4096) return {Code::too_long, 0, "too many pending draft submissions"};
    store::Bytes sync_bytes;
    if (const auto status = synchronizer.save_handover(sync_bytes, false); !status.is_ok()) {
        return {Code::invalid, 0, status.message};
    }
    store::Writer w;
    w.bytes(sync_bytes);
    std::vector<const window::SentPrompt*> with_files;
    std::size_t image_bytes = 0;
    w.u32(static_cast<std::uint32_t>(unanswered.size()));
    for (const auto& sent : unanswered) {
        std::size_t bytes = 0;
        for (const auto& image : sent.images) bytes += window::quoted_bytes(image).size();
        const bool fits = bytes <= most_image_bytes - image_bytes;
        w.u64(sent.session);
        w.u64(sent.id);
        w.str(sent.with_files() && !fits ? sent.placed : sent.text);
        if (!sent.with_files() || !fits) continue;
        image_bytes += bytes;
        with_files.push_back(&sent);
    }
    const auto positions = std::count_if(unanswered.begin(), unanswered.end(),
                                         [](const auto& sent) { return sent.slash_position.has_value(); });
    if (positions != 0) {
        // Where no session has two on their way a position is its session's, as builds before this one read it; else its
        // command's, marked so.
        std::set<std::uint64_t> sessions;
        for (const auto& sent : unanswered) sessions.insert(sent.session);
        const bool by_command = sessions.size() != unanswered.size();
        if (by_command) w.u32(kPositionsByCommand);
        w.u32(static_cast<std::uint32_t>(positions));
        for (const auto& sent : unanswered) {
            if (!sent.slash_position) continue;
            w.u64(by_command ? sent.id : sent.session);
            w.u64(*sent.slash_position);
        }
    }
    // The words and images of a message whose files the server has: his again if it is refused.
    if (!with_files.empty()) {
        w.u32(kSentWithFiles);
        w.u32(static_cast<std::uint32_t>(with_files.size()));
        for (const auto* sent : with_files) {
            w.u64(sent->id);
            w.str(sent->typed);
            w.u32(static_cast<std::uint32_t>(sent->images.size()));
            for (const auto& image : sent->images) window::write_quoted_image(w, image);
        }
    }
    out = w.take();
    return {};
}

Status UnifiedWindowEngine::restore_command_recovery(sync::WindowSync& synchronizer, store::Reader& r) {
    const auto invalid = Status{Code::invalid, 0, "invalid window command recovery"};
    const auto sync_bytes = r.span_bytes();
    const auto count = r.u32();
    if (!r.ok() || sync_bytes.empty() || count > 4096) return invalid;
    std::vector<window::SentPrompt> sent;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto sid = r.u64();
        const auto seq = r.u64();
        auto text = r.str();
        const bool known = std::any_of(sent.begin(), sent.end(), [seq](const auto& p) { return p.id == seq; });
        if (!r.ok() || sid == 0 || seq == 0 || text.empty() || text.size() > sync::kMaxPromptBytes || known) return invalid;
        sent.push_back({seq, sid, std::move(text), std::nullopt, false});
    }
    std::uint32_t mark = r.done() ? 0 : r.u32();
    if (mark != 0 && mark != kSentWithFiles) {
        auto positions = mark;
        const bool by_command = positions == kPositionsByCommand;
        if (by_command) positions = r.u32();
        if (!r.ok() || positions == 0 || positions > count) return invalid;
        for (std::uint32_t i = 0; i < positions; ++i) {
            const auto of = r.u64();
            const auto it = std::find_if(sent.begin(), sent.end(),
                                         [&](const auto& p) { return (by_command ? p.id : p.session) == of; });
            const auto position = r.u64();
            if (!r.ok() || it == sent.end() || it->slash_position) return invalid;
            it->slash_position = position;
        }
        mark = r.done() ? 0 : r.u32();
    }
    if (mark == kSentWithFiles) {
        const auto with_files = r.u32();
        if (!r.ok() || with_files == 0 || with_files > count) return invalid;
        for (std::uint32_t i = 0; i < with_files; ++i) {
            const auto id = r.u64();
            const auto it = std::find_if(sent.begin(), sent.end(), [id](const auto& p) { return p.id == id; });
            auto typed = r.str();
            const auto images = r.u32();
            if (!r.ok() || it == sent.end() || it->with_files() || images == 0) return invalid;
            it->typed = std::move(typed);
            for (std::uint32_t k = 0; k < images; ++k) {
                window::QuotedImageRef image;
                (void)window::read_quoted_image(r, image);
                if (!r.ok()) return invalid;
                window::take_as_file(image);
                it->images.push_back(std::move(image));
            }
        }
    } else if (mark != 0) {
        return invalid;
    }
    if (!r.ok() || !r.done()) return invalid;
    if (const auto status = synchronizer.restore_handover(sync_bytes, true); !status.is_ok()) {
        return {Code::invalid, 0, status.message};
    }
    sent_prompts_.clear();
    for (auto& prompt : sent) {
        if (!prompt.slash_position) {
            shell_.press_prompt(prompt.session, prompt.id);
            shell_.own_prompt_sent(prompt.session);
        }
        sent_prompts_.sent(std::move(prompt));
    }
    return {};
}

Status UnifiedWindowEngine::save_handover(std::vector<std::uint8_t>& out) {
    checkpoint_roster_selection();
    save_terminals();
    terminals_handed_over_ = true;      // until this engine goes on after all
    apply_draft_submission_results();
    if (const auto status = flush_composer_checkpoint(); !status.ok() && win_sync_) {
        // The handover has all the file would, but the file does not know what was answered since: the window leaves it
        // first, and is refused only while a command of its lineage is unanswered (AppUnsentFile.tla TakeOver).
        gate_commands();   // what the last write put in the file
        commands_unkept_ = commands_unkept_ || win_sync_->leave_checkpoint();
        if (!commands_unkept_) return status;
    }
    sounds_->settle();      // the next window reads what /quiet was last told

    // A message whose files are still going is not sent, nor what waits for it: the next window has them in its prompt.
    for (auto& [sid, upload] : std::exchange(draft_uploads_, {})) take_back_upload(sid, std::move(upload));
    for (auto& [sid, waiting] : std::exchange(after_uploads_, {}))
        for (auto& next : waiting) take_back_waiting(shell_.draft_for_session(sid), std::move(next));
    for (auto& made : new_sessions_)
        if (made.on_page) {
            // What was entered for a session that is loaded is that session's, in the next window too.
            if (made.loads) {
                give_back_page(made, shell_.draft_for_session(made.made), std::exchange(shell_.draft_for_session(made.page), {}));
                made.entered.clear();
            }
            leave_new_page(made, "left");
        }
    auto shell_bytes = shell_.save_handover();
    if (!win_sync_) {
        out = std::move(shell_bytes);
        return {};
    }
    store::Bytes command_recovery;
    if (const auto status = save_command_recovery(*win_sync_, kHandedSentImageBytes, command_recovery); !status.ok()) return status;
    store::Writer w;
    w.u32(kWindowEngineHandover);
    w.bytes(shell_bytes);
    w.raw(command_recovery);
    w.u32(store::crc32c(w.out()));
    out = w.take();
    if (!cfg_.server_host.empty()) {
        store::Writer named;
        named.u32(kWindowHandoverOfHost);
        named.str(cfg_.server_host);
        named.bytes(out);
        out = named.take();
    }
    return {};
}

Status UnifiedWindowEngine::restore_handover(const std::vector<std::uint8_t>& data) {
    if (data.empty()) {
        awaiting_window_handover_ = false;
        return {};
    }
    // Whose window the old one was: a payload that names no host is of this machine's own server.
    std::string host;
    store::ByteSpan bytes(data);
    if (bytes.size() >= 4 && store::get_u32(bytes.data()) == kWindowHandoverOfHost) {
        store::Reader named(bytes.subspan(4, bytes.size() - 4));
        host = named.str();
        const auto rest = named.span_bytes();
        if (!named.ok() || !named.done() || host.empty()) return {Code::invalid, 0, "invalid window engine handover"};
        bytes = rest;
    }
    if (host != cfg_.server_host) {
        // The person named another server meanwhile. The old window's words, unanswered prompts and tabs are about the
        // server it had, by numbers that mean other conversations here, and it has written them in that server's folder.
        // This window starts as at a launch, from its own server's.
        std::fprintf(stderr, "nexus window: the server is another than the last window's: starting from what is kept for it\n");
        awaiting_window_handover_ = false;
        if (composer_checkpoint_ && !start_from_checkpoint(*composer_checkpoint_, win_sync_.get(), true)) composer_checkpoint_.reset();
        if (win_sync_) win_sync_->on_link_reconnected();    // its hello goes at the next tick
        return {};
    }
    window::WindowHandoverState shell_state;
    if (bytes.size() >= 4 && store::get_u32(bytes.data()) == kWindowEngineHandover) {
        const auto invalid = Status{Code::invalid, 0, "invalid window engine handover"};
        if (bytes.size() < 8 || !win_sync_) return invalid;
        const auto body = bytes.subspan(0, bytes.size() - 4);
        if (store::get_u32(bytes.data() + body.size()) != store::crc32c(body)) return invalid;
        store::Reader r(body.subspan(4, body.size() - 4));
        if (const auto st = window::decode_window_handover(r.span_bytes(), shell_state); !st.is_ok()) {
            return {Code::invalid, 0, st.message()};
        }
        if (const auto status = restore_command_recovery(*win_sync_, r); !status.ok()) return status;
        if (composer_checkpoint_ && awaiting_window_handover_) {
            // The sender drained its checkpoint. Advertise its known outcome floor,
            // but wait for the local checkpoint before sending any pending command.
            const auto range = win_sync_->command_checkpoint_range();
            composer_checkpoint_->adopt_persisted_commands({0, range.acked_through});
        } else if (!composer_checkpoint_) {
            win_sync_->allow_checkpointed_commands({0, win_sync_->command_checkpoint_range().acked_through});
        }
    } else {
        if (const auto st = window::decode_window_handover(bytes, shell_state); !st.is_ok()) {
            return {Code::invalid, 0, st.message()};
        }
        sent_prompts_.clear();
    }
    shell_.restore_handover_state(std::move(shell_state));
    load_terminals(false);      // as the engine before left them, after this one opened
    roster_revision_.reset();
    dashboards_version_.reset();   // an older window's strip may hold a tab this one has none for
    kept_dashboard_.handed_over(shell_.tab_strip());
    // A strip handed over before the server's state came has shown nothing yet: what is kept still counts.
    restore_roster_selection_ = shell_.tab_strip().tabs().empty();
    order_handed_tabs_ = true;
    roster_selection_ready_ = false;
    awaiting_window_handover_ = false;
    // What this window read at its start may be older than what the one before it did since.
    checkpoint_roster_selection();
    sounds_->read_again();      // the window before this one may have been told /quiet since this one started
    checkpoint_composers();
    return {};
}

// ---------------------------------------------------------------------------
// L6 IPC Runner (application.dylib / application.so & nexus-engine)
// ---------------------------------------------------------------------------

namespace {

struct BorrowedHandle {
    explicit BorrowedHandle(core::platform::native_handle raw) : handle(raw) {}
    BorrowedHandle(const BorrowedHandle&) = delete;
    BorrowedHandle& operator=(const BorrowedHandle&) = delete;
    ~BorrowedHandle() { (void)handle.release(); }
    Handle handle;
};

void write_opt_error(NexusAppRunOptions* options, const std::string& msg) {
    if (!options) return;
    const std::size_t cap = sizeof(options->error_buf) - 1;
    const std::size_t n = std::min(cap, msg.size());
    if (n > 0) std::memcpy(options->error_buf, msg.data(), n);
    options->error_buf[n] = '\0';
}

// Core only relays app.pair.* messages between the two children of one pair.
class L6SyncTransport final : public sync::ChannelTransport {
public:
    L6SyncTransport(runtime::AppHost& host, const Handle& conn) : host_(host), conn_(conn) {}

    static bool from_the_window(const core::interface::Channel& ch) { return ch.name.rfind("app.pair.", 0) == 0; }
    static bool handles(const core::interface::Channel& ch) {
        return ch.name == wire_name(sync::kChannelState) || ch.name == wire_name(sync::kChannelCmd) ||
               ch.name == wire_name(sync::kChannelBlob) || ch.name == wire_name(signin::kPrivateChannel) ||
               ch.name == wire_name(terminals::kChannelTerminals);
    }

    // Bytes of the sync the other child sent. An error is the other child's doing, and ends the link between the two and
    // nothing else (app/engine/pair_link.h).
    Status accept(const core::interface::Channel& ch) {
        if (ch.op != core::interface::ChannelOp::data || ch.payload.empty()) return Status{};
        if (ch.id != wire_id(ch.name)) return Status{Code::invalid, 0, "L6 sync: wrong channel id"};
        auto& queue = incoming_[ch.name];
        if (ch.payload.size() > sync::kMaxFrameBytes + kChunkBytes - queue.bytes)
            return Status{Code::too_long, 0, "L6 sync: receive queue exceeded for " + ch.name};
        queue.chunks.push_back(ch.payload);
        queue.bytes += ch.payload.size();
        return Status{};
    }
    std::size_t bytes_waiting() const {
        std::size_t n = 0;
        for (const auto& [name, queue] : incoming_) n += queue.bytes;
        return n;
    }

    // Forgets what came on the sync's own channels and nobody will read.
    void drop_sync_incoming() {
        for (const char* channel : {sync::kChannelState, sync::kChannelCmd, sync::kChannelBlob}) incoming_.erase(wire_name(channel));
    }

    sync::Status send(const std::string& channel, const void* data, std::size_t size) override {
        const auto name = wire_name(channel);
        const auto id = wire_id(name);
        if (id == 0) return sync::Status::make(sync::Code::Failed, "L6 sync: unknown channel " + channel);
        if (!up_) return sync::Status::make(sync::Code::Busy, "L6 sync: the link is down");
        if (!has_room()) return sync::Status::make(sync::Code::Busy, "L6 sync: the window has much to read already");
        // A server that takes over is not ready yet, and core is there: the sync keeps its frames, and the window opens the
        // exchange for secrets itself (app/signin/private_link.h).
        if (host_.phase() == runtime::AppPhase::adopting) return sync::Status::make(sync::Code::Busy, "L6 sync: not ready yet");
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        while (size != 0) {
            const auto n = std::min(size, kChunkBytes);
            core::interface::Channel ch{core::interface::ChannelOp::data, id, name, {}, {bytes, bytes + n}};
            if (host_.phase() == runtime::AppPhase::awaiting_hello) {
                // WindowSync prepares its hello during open(), before AppHost may write channels.
                before_ready_.push_back(std::move(ch));
            } else if (const Status st = host_.send_channel(conn_, ch); !st.ok()) {
                core_lost_ = st;
                return sync::Status::make(sync::Code::Closed, st.what);
            }
            bytes += n;
            size -= n;
        }
        return sync::Status::ok();
    }

    // The link is down: nothing is sent, what had come is forgotten, and what comes is dropped by the handler.
    void down() {
        up_ = false;
        incoming_.clear();
    }
    void again() {
        incoming_.clear();
        dropped_.reset();
        up_ = true;
    }
    // Says that the link ended, or that there is one again: its own words to the other child, on sync.state's channel.
    Status say(core::interface::ChannelOp op, const std::string& why = {}) {
        const auto name = wire_name(sync::kChannelState);
        return host_.send_channel(conn_, core::interface::Channel{op, wire_id(name), name, why, {}});
    }
    static bool about_the_link(const core::interface::Channel& ch) {
        return ch.name == wire_name(sync::kChannelState) && ch.op != core::interface::ChannelOp::data;
    }
    // The server's end: with this much on its way to core, which passes it on to the window, a frame is refused, and the
    // sync keeps it, up to its own bound (ServerOptions::max_outbox_bytes); past that the window's link ends. So no write
    // of this server's waits for a window, or for a core that does.
    void keep_unsent_below(std::size_t bytes) { most_unsent_ = bytes; }
    bool has_room() const { return most_unsent_ == 0 || host_.session().unsent() < most_unsent_; }
    // The sync gave up on the link, in a step or between two.
    void drop_link(const std::string& why) override { dropped_ = why; }
    std::optional<std::string> take_dropped() { return std::exchange(dropped_, std::nullopt); }
    // Core did not take what was sent: it is core that is gone, not the other child, and this one ends.
    const Status& core_lost() const noexcept { return core_lost_; }

    Status flush_startup() {
        for (const auto& ch : before_ready_) {
            if (const Status st = host_.send_channel(conn_, ch); !st.ok()) return st;
        }
        before_ready_.clear();
        return Status{};
    }

    sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
        got = 0;
        const auto it = incoming_.find(wire_name(channel));
        if (it == incoming_.end() || it->second.chunks.empty()) return sync::Status::ok();
        auto& queue = it->second;
        const auto& chunk = queue.chunks.front();
        got = std::min(capacity, chunk.size() - queue.offset);
        if (got == 0) return sync::Status::ok();
        std::memcpy(data, chunk.data() + queue.offset, got);
        queue.offset += got;
        queue.bytes -= got;
        if (queue.offset == chunk.size()) {
            queue.chunks.pop_front();
            queue.offset = 0;
        }
        return sync::Status::ok();
    }

private:
    // A10 frames can be larger than an L6 wire frame. Keep each write below both
    // the interface frame cap and the sync readers' per-tick work allowance.
    static constexpr std::size_t kChunkBytes = 64u * 1024u;
    struct ReceiveQueue {
        std::deque<std::vector<std::uint8_t>> chunks;
        std::size_t offset = 0;
        std::size_t bytes = 0;
    };

    static std::string wire_name(const std::string& channel) { return "app.pair." + channel; }

    static std::uint64_t wire_id(const std::string& name) {
        if (name == "app.pair.sync.state") return 256;
        if (name == "app.pair.sync.cmd") return 257;
        if (name == "app.pair.sync.blob") return 258;
        if (name == "app.pair.sync.private") return 259;
        if (name == "app.pair.sync.term") return 260;
        return 0;
    }

    runtime::AppHost& host_;
    const Handle& conn_;
    std::vector<core::interface::Channel> before_ready_;
    std::map<std::string, ReceiveQueue> incoming_;
    bool up_ = true;
    std::size_t most_unsent_ = 0;
    std::optional<std::string> dropped_;
    Status core_lost_;
};

// Why a link ended, for the log and the other child: one short line, whatever the other end had a hand in.
std::string link_words(const std::string& why) {
    std::string line = why.substr(0, 200);
    for (char& c : line) {
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) c = '?';
    }
    return line;
}

std::int64_t link_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

class L6ServerHandler final : public runtime::AppHandler {
public:
    L6ServerHandler(runtime::AppHost& host, const Handle& conn, UnifiedServerEngine& eng, L6SyncTransport& transport)
        : host_(host), conn_(conn), eng_(eng), transport_(transport), door_(eng) {
        transport_.keep_unsent_below(kMostUnsent);
    }

    // Windows on other machines (app/engine/window_door.h).
    WindowDoor& door() noexcept { return door_; }

    Status start_server(bool recovery) {
        {
            const OpeningNotice opening([this] { return host_.say_opening(conn_).ok(); });
            if (Status st = eng_.open(recovery); !st.ok()) return st;
        }
        opened_ = true;
        // Without its door the server still serves its own window: it says why, and no window elsewhere reaches it.
        if (Status ds = door_.open(eng_.state_dir()); !ds.ok()) {
            std::fprintf(stderr, "nexus engine: no window on another machine can link: %s\n", ds.what.c_str());
        }
        return start_link();
    }

    Status start_link() {
        sync::ServerOptions sync_options;
        sync_options.expose_kind = local_window_record_kind;
        sync_options.now_ms = link_now_ms;
        transport_.again();
        link_.started(link_now_ms());
        return eng_.start_sync_channel(transport_, std::move(sync_options));
    }

    // One step of the window's sync. Whatever it cannot take of the window's ends the window's link: never this server,
    // whose other windows and AIs go on. An error comes back only when the store failed or core is gone.
    Status step_link() {
        if (host_.phase() == runtime::AppPhase::ready && link_.due(link_now_ms())) {
            if (Status st = start_link(); !st.ok()) return end_link(st.what);
            if (Status st = transport_.say(core::interface::ChannelOp::open); !st.ok()) return st;
        }
        if (!link_.up() || !eng_.server_sync()) return Status{};
        if (const auto why = transport_.take_dropped()) return end_link(*why);
        heard_ = false;
        const sync::Status synced = eng_.server_sync()->tick();
        stepped_ms_ = link_now_ms();
        if (Status stop = eng_.fail_stop(); !stop.ok()) return stop;
        if (!transport_.core_lost().ok()) return transport_.core_lost();
        return synced.is_ok() ? Status{} : end_link(synced.message);
    }

    // The window sent something no step has taken yet, or has room again for what the sync kept: the loop goes round
    // without a wait.
    bool step_waits() const {
        return link_.up() && eng_.server_sync() &&
               (heard_ || eng_.server_sync()->more_to_read() || (transport_.has_room() && eng_.server_sync()->outbox_bytes() != 0));
    }

    // The step for it, in its turn. Core's beat and the AIs' calls come behind the window's messages, so these are only
    // taken in as they come, and a step is made when nothing else waits, when as long as a step takes has gone by since
    // the last, or when a step's worth of bytes is in.
    Status step_in_turn(bool idle) {
        if (!step_waits()) return Status{};
        if (!idle && link_now_ms() - stepped_ms_ < sync::kMsPerTick && transport_.bytes_waiting() < sync::kBytesPerTick) {
            return Status{};
        }
        if (Status st = step_link(); !st.ok()) return st;
        // The command first, then what it did: a prompt's bubble goes back in the step that took it.
        return push_drivers();
    }

    // Before an update takes this server's state: what the window sent is taken first, and a window that sends without end
    // loses its link for it rather than hold the update.
    Status settle_link_for_drain() {
        const auto until = link_now_ms() + kDrainSettlesMs;
        while (step_waits()) {
            if (link_now_ms() >= until) return end_link("it sent more than an update waits for");
            if (Status st = step_link(); !st.ok()) return st;
        }
        return Status{};
    }

    Status end_link(const std::string& why) {
        return link_.end(link_now_ms()) ? link_is_down(why) : Status{};
    }

    Status link_is_down(const std::string& why) {
        const std::string words = link_words(why);
        std::fprintf(stderr, "nexus engine: the window's link ended: %s\n", words.c_str());
        eng_.stop_sync_channel();
        transport_.down();
        return transport_.say(core::interface::ChannelOp::close, words);
    }

    // Another window on this connection: its link is there from the start. The one before may have lost its own just now,
    // and its rest is not the next one's.
    Status next_window() {
        transport_.again();
        heard_ = false;
        if (link_.up()) {
            eng_.sync_link_ended(transport_);
            link_.started(link_now_ms());
            return Status{};
        }
        if (Status st = start_link(); !st.ok()) return end_link(st.what);
        return Status{};
    }

    // What the window says of the link, or of its sync.
    Status hear_window(const core::interface::Channel& ch) {
        if (L6SyncTransport::about_the_link(ch)) {
            if (ch.op == core::interface::ChannelOp::close) return end_link("the window ended it: " + ch.reason);
            if (link_.open_heard(link_now_ms())) {
                if (Status st = link_is_down("the window asked for another"); !st.ok()) return st;
            }
            return step_link();
        }
        if (!link_.up()) return Status{};       // of the link that ended
        if (Status st = transport_.accept(ch); !st.ok()) return end_link(st.what);
        heard_ = true;
        return Status{};
    }

    Status on_handover(std::uint64_t generation, const std::vector<std::uint8_t>& payload) override {
        // A replacement can handshake while the old writer still owns the store.
        // Only run restart recovery once the supervisor delivers the handover.
        if (!eng_.server_sync()) {
            // After a crash core sends an explicit frame with no cursor snapshot.
            // The same exclusive open must succeed before either path can proceed.
            if (Status st = start_server(true); !st.ok()) {
                return Status{st.code, st.os_error, "L6 server: could not adopt writer: " + st.what};
            }
        }
        last_gen_ = generation;
        return eng_.restore_handover(payload);
    }

    // Fail stop (row 3.8, ENG-4): once the store has failed, nothing more is sent (no reply, ack or heartbeat) and
    // the handler's error ends run_unified_l6_side with Code::os, so the server exits and core restarts it
    // (Supervisor::step, Phase::running: an exited last_good is restarted) and its open recovers the store.
    Status on_heartbeat(const core::interface::Heartbeat& beat) override {
        if (Status stop = eng_.fail_stop(); !stop.ok()) return stop;
        if (Status st = host_.send_heartbeat(conn_, beat.round); !st.ok()) return st;
        if (Status fs = flush_deferred_replies(); !fs.ok()) return fs;
        return push_drivers();
    }

    // What the drivers have said, published and sent in this step: the publish first, then the push.
    Status push_drivers() {
        if (!opened_) return Status{};      // the AIs go on while the window's link is down
        (void)eng_.tick_bus();
        eng_.tick_terminals();
        if (Status stop = eng_.fail_stop(); !stop.ok()) return stop;
        door_.pump();
        return step_link();
    }

    bool has_deferred_replies() const noexcept {
        return deferred_replies_ && !deferred_replies_->empty();
    }

    Status flush_deferred_replies() {
        (void)eng_.pump_seat_endpoints();
        (void)eng_.check_async_deadlines();
        (void)eng_.drain_async_completions();
        (void)eng_.pump_seat_endpoints();
        if (Status stop = eng_.fail_stop(); !stop.ok()) return stop;
        while (deferred_replies_ && !deferred_replies_->empty()) {
            core::interface::Channel reply = std::move(deferred_replies_->front());
            deferred_replies_->pop_front();
            if (Status st = host_.send_channel(conn_, reply); !st.ok()) return st;
        }
        return Status{};
    }

    Status on_channel(const core::interface::Channel& ch) override {
        if (Status stop = eng_.fail_stop(); !stop.ok()) return stop;
        if (client_channel::is_link(ch, core::interface::ChannelOp::close)) {
            // The window is gone, and the next one comes on this connection with its hello. Core is answered first: until
            // then it drops what is said to the window, and a link that could not be made says so.
            if (Status st = host_.send_channel(conn_, client_channel::link_open()); !st.ok()) return st;
            return next_window();
        }
        if (L6SyncTransport::from_the_window(ch) && !L6SyncTransport::handles(ch)) {
            // Core passes on what the window calls app.pair.*. Under any other name than the sync's it means nothing here,
            // and its number is the window's own choice: it must not close or feed a connection of an AI's.
            return end_link("a channel that is not the sync's");
        }
        if (L6SyncTransport::handles(ch)) {
            return hear_window(ch);
        }
        if (ch.op == core::interface::ChannelOp::open) {
            if (ch.name == "nexus.mcp" || ch.name == "nexus.engine.rpc") {
                // Runs as the owner. The owner is not an admin seat, so the secrets gates refuse here anyway.
                (void)eng_.open_async_connection(ch.id, false);
            }
            return Status{};
        }
        if (ch.op == core::interface::ChannelOp::close) {
            eng_.on_async_connection_closed(ch.id);
            if (deferred_replies_) {
                for (auto it = deferred_replies_->begin(); it != deferred_replies_->end();) {
                    if (it->id == ch.id) it = deferred_replies_->erase(it);
                    else ++it;
                }
            }
            return Status{};
        }
        if (ch.op != core::interface::ChannelOp::data) return Status{};
        if (ch.name == "echo") {
            core::interface::Channel reply = ch;
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.mcp" || ch.name == "nexus.engine.rpc") {
            const std::string req_str(reinterpret_cast<const char*>(ch.payload.data()), ch.payload.size());
            const auto tag = eng_.ensure_async_connection(ch.id);
            auto outbox = deferred_replies_;
            const std::uint64_t cid = ch.id;
            const std::string cname = ch.name;
            const std::string resp_str = eng_.handle_rpc_async(
                eng_.transport_caller(), req_str, tag,
                [outbox, cid, cname](std::string late_resp) {
                    if (late_resp.empty() || !outbox) return;
                    core::interface::Channel deferred;
                    deferred.op = core::interface::ChannelOp::data;
                    deferred.id = cid;
                    deferred.name = cname;
                    deferred.payload.assign(late_resp.begin(), late_resp.end());
                    outbox->push_back(std::move(deferred));
                });
            if (Status stop = eng_.fail_stop(); !stop.ok()) return stop;
            if (resp_str.empty()) {
                return flush_deferred_replies();
            }
            core::interface::Channel reply;
            reply.op = core::interface::ChannelOp::data;
            reply.id = ch.id;
            reply.name = ch.name;
            reply.payload.assign(resp_str.begin(), resp_str.end());
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.runtime.drain") {
            if (Status ls = settle_link_for_drain(); !ls.ok()) return ls;
            if (Status fs = flush_deferred_replies(); !fs.ok()) return fs;
            // Refuse before entering the terminal drain path. Core leaves both
            // sides running and returns Code::busy to its swap caller.
            const auto refuse = [&](const std::string& reason) {
                return host_.send_channel(conn_, {core::interface::ChannelOp::close, ch.id, ch.name, reason, {}});
            };
            if (has_deferred_replies()) {
                return refuse("async deferred replies pending channel send");
            }
            core::interface::Message frame{};
            frame.kind = core::interface::MessageKind::handover;
            frame.handover.side = core::interface::Side::server;
            frame.handover.generation = last_gen_ + 1;
            auto& ho = frame.handover.payload;
            // The async jobs' refusal, then the engine's decision (UnifiedServerEngine::drain_for_upgrade).
            if (Status st = eng_.drain_for_upgrade(ho); !st.ok()) return refuse(st.what);
            if (!ch.payload.empty() && ch.payload != ho) return refuse("drain payload differs from current server state");
            // Check the encoded size while a refusal can still leave the writer running.
            std::vector<std::uint8_t> encoded;
            if (Status st = core::interface::encode_message(frame, host_.config().limits.max_frame_bytes, encoded);
                !st.ok()) return refuse(st.what);
            if (Status ds = host_.begin_drain(); !ds.ok()) return ds;
            if (Status fs = host_.flush_channels(conn_); !fs.ok()) return fs;
            // Each window elsewhere is told, and asks the server that comes next.
            door_.close();
            // Release the exclusive store lock before the supervisor receives the frame.
            eng_.close();
            return host_.emit_handover(conn_, frame.handover.generation, ho);
        }
        return Status{};
    }

private:
    runtime::AppHost& host_;
    const Handle& conn_;
    UnifiedServerEngine& eng_;
    L6SyncTransport& transport_;
    static constexpr std::int64_t kDrainSettlesMs = 500;
    static constexpr std::size_t kMostUnsent = 1024u * 1024u;
    PairServerEnd link_;
    bool heard_ = false;            // bytes of the window's came since the last step
    std::int64_t stepped_ms_ = 0;
    bool opened_ = false;
    WindowDoor door_;
    std::uint64_t last_gen_ = 0;
    std::shared_ptr<std::deque<core::interface::Channel>> deferred_replies_ =
        std::make_shared<std::deque<core::interface::Channel>>();
};

class L6WindowHandler final : public runtime::AppHandler {
public:
    // `link_elsewhere`: the window's server is on another machine, over a link that is not `transport`.
    L6WindowHandler(runtime::AppHost& host, const Handle& conn, UnifiedWindowEngine& win, L6SyncTransport& transport,
                    bool link_elsewhere)
        : host_(host), conn_(conn), win_(win), transport_(transport), link_elsewhere_(link_elsewhere) {}

    Status on_handover(std::uint64_t generation, const std::vector<std::uint8_t>& payload) override {
        last_gen_ = generation;
        return win_.restore_handover(payload);
    }

    Status on_input(const core::interface::Input& input) override {
        win_.route_input(input);
        return say_overlay();
    }

    Status on_clipboard(const core::interface::Input& input, Handle image) override {
        // The same refusal as other input while locked (WindowHost::locked_input). Nothing is attached.
        if (!win_.shell().client_lock().draws_content()) return say_overlay();
        const auto step = prompt_file_step(input.read_failed, !input.files.empty(), input.image_bytes > 0,
                                           !input.text.empty());
        // Text stays on the input path, so the painter can still quote it or file a long paste.
        // Files and a picture do too, unless the prompt has the keyboard (a drop: unless a card covers it).
        if (step == PromptFileStep::Text || step == PromptFileStep::Nothing ||
            !win_.prompt_accepts_attachments(input))
            return on_input(input);
        win_.take_clipboard(input, std::move(image));
        return say_overlay();
    }

    Status on_heartbeat(const core::interface::Heartbeat& beat) override {
        // Before the answer, so that core has the overlay's settings when it hears the first one.
        win_.refresh_overlay(/*reload=*/true);
        if (Status os = say_overlay(); !os.ok()) return os;
        if (Status st = host_.send_heartbeat(conn_, beat.round); !st.ok()) return st;
        (void)win_.tick_window_sync();
        return settle_link();
    }

    // The window's sync could not take something of the server's, at whichever tick: the link ends, and this window goes
    // on, showing what it had, until the server makes another. Were this child to exit, core would restart the server.
    Status settle_link() {
        if (win_.link_refused()) transport_.drop_sync_incoming();   // read no more, and must not fill
        const auto why = win_.take_link_error();
        if (link_elsewhere_) return Status{};   // on another machine nothing of the link ends the window: it asks again
        if (!transport_.core_lost().ok()) return transport_.core_lost();
        if (!why || !link_.end()) return Status{};
        const std::string words = link_words(*why);
        std::fprintf(stderr, "nexus window: the link to the server ended: %s\n", words.c_str());
        transport_.down();
        if (Status st = transport_.say(core::interface::ChannelOp::close, words); !st.ok()) return st;
        return transport_.say(core::interface::ChannelOp::open);
    }

    Status hear_server(const core::interface::Channel& ch) {
        if (L6SyncTransport::about_the_link(ch)) {
            if (ch.op == core::interface::ChannelOp::close) {
                if (!link_.close_heard()) return Status{};
                transport_.down();
                if (win_.link_refused()) return Status{};
                return transport_.say(core::interface::ChannelOp::open);
            }
            if (!link_.open_heard()) return Status{};
            transport_.again();
            win_.link_again();
        } else {
            if (!link_.up()) return Status{};   // of the link that ended
            if (Status st = transport_.accept(ch); !st.ok()) win_.link_failed(st.what);
        }
        (void)win_.tick_window_sync();
        return settle_link();
    }

    Status on_frame_tick(const core::interface::FrameTick& tick) override {
        const std::uint32_t w = tick.width_px > 0 ? tick.width_px : 640u;
        const std::uint32_t h = tick.height_px > 0 ? tick.height_px : 360u;
        const float scale = tick.scale > 0.0f ? tick.scale : 1.0f;
        if (Status gs = core::window::validate_geometry({w, h, scale, {}, false}); !gs.ok()) return gs;

        core::window::TextCaret* caret = nullptr;
#if defined(__APPLE__)
        core::window::TextCaret frame_caret{};
        caret = &frame_caret;
#endif
        win_.set_window_notch(tick.notch_left, tick.notch_top, tick.notch_right, tick.notch_bottom);
        if (!surface_) surface_ = application::make_surface_bridge();
        std::string error;
        // The last frame core took is still up, and it can be told so (interface minor 1).
        const bool minor1 = host_.agreed_minor() >= 1;
        const bool same_size = shown_.width_px == w && shown_.height_px == h && shown_.scale == scale;
        WindowHost::Target target;
        target.headroom = tick.headroom;
        target.potential_headroom = tick.potential_headroom;
        target.may_skip = minor1 && same_size && !tick.must_draw;
        // With a GPU the window is drawn straight into the surface core shows, in half floats where the display shows
        // light brighter than white (as v1's swap chain: Prax's PrGpuSwapChainIntent_Hdr).
        FrameSurface into;
        if (win_.draws_on_gpu()) {
            application::GpuSlot next;
            const auto depth = minor1 && tick.potential_headroom > 1.0f ? application::SurfaceDepth::rgba16f
                                                                        : application::SurfaceDepth::bgra8;
            if (surface_->resize_to(w, h, depth, error) && surface_->acquire_gpu_slot(next, error)) {
                into = {next.slot, next.io_surface, next.generation, depth == application::SurfaceDepth::rgba16f};
                target.surface = &into;
            }
        }
        win_.set_frame_target(&target);
        const Status rs = win_.render_surface_rgba(surface_mod_, surface_fn_, "", tick.frame_number, w, h, frame_rgba_, scale,
                                                   caret, /*follow_active_tab=*/true);
        win_.set_frame_target(nullptr);
        if (!rs.ok()) return rs;
        if (Status ls = settle_link(); !ls.ok()) return ls;
        // What the frame changed of the overlay is said though the frame shows nothing new.
        win_.refresh_overlay(/*reload=*/false);
        if (Status os = say_overlay(); !os.ok()) return os;

        using Drawn = WindowHost::Target::Drawn;
        const ShownFrame shown{w, h, scale, caret != nullptr ? *caret : core::window::TextCaret{}, win_.cursor(),
                               win_.secret_input(), win_.text_epoch()};
        if (target.drawn == Drawn::Unchanged ||
            (target.drawn == Drawn::Pixels && target.may_skip && shown == shown_ && frame_rgba_ == shown_rgba_)) {
            if (Status us = host_.submit_unchanged(conn_, tick.frame_number); !us.ok()) return us;
            return host_.send_heartbeat(conn_, tick.frame_number);
        }

        std::uint32_t slot = into.slot;
        if (target.drawn == Drawn::Pixels) {
            if (!surface_->resize_to(w, h, application::SurfaceDepth::bgra8, error)) return Status{Code::os, 0, error};
            std::uint8_t* bgra = nullptr;
            std::uint32_t stride = 0;
            if (!surface_->acquire_write_slot(slot, bgra, stride, error)) return Status{Code::os, 0, error};
            for (std::uint32_t y = 0; y < h; ++y) {
                const auto* src = frame_rgba_.data() + static_cast<std::size_t>(y) * w * 4u;
                auto* dst = bgra + static_cast<std::size_t>(y) * stride;
                for (std::uint32_t x = 0; x < w; ++x, src += 4, dst += 4) {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = src[3];
                }
            }
        }

        core::interface::Surface frame;
        Handle handle;
        if (!surface_->commit_and_export(slot, tick.frame_number, scale, frame, handle, error)) {
            return Status{Code::os, 0, error};
        }
        frame.caret_x = shown.caret.x;
        frame.caret_y = shown.caret.y;
        frame.caret_width = shown.caret.width;
        frame.caret_height = shown.caret.height;
        frame.cursor = shown.cursor;
        frame.secret_input = shown.secret;
        frame.text_epoch = shown.text_epoch;
#if defined(__APPLE__)
        if (host_.agreed_minor() < 1 && !(frame_caret == last_sent_caret_)) {   // core before minor 1: on a channel
            if (Status cs = host_.send_channel(conn_, composer_caret::encode(frame_caret)); !cs.ok()) return cs;
            last_sent_caret_ = frame_caret;
        }
#endif
        if (Status ss = host_.submit_surface(conn_, frame, std::move(handle)); !ss.ok()) return ss;
        shown_ = shown;
        if (target.drawn == Drawn::Pixels) shown_rgba_.swap(frame_rgba_);
        else shown_rgba_.clear();
        return host_.send_heartbeat(conn_, tick.frame_number);
    }

    Status on_channel(const core::interface::Channel& ch) override {
        if (L6SyncTransport::handles(ch)) return hear_server(ch);
        if (std::string why; client_channel::decode_restart_failed(ch, why)) {
            win_.window_restart_failed(why);
            return Status{};
        }
        if (std::uint64_t session = 0; notice_channel::decode_clicked(ch, session)) {
            win_.show_session(session);
            return Status{};
        }
        if (win_.overlay_heard(ch)) {
            win_.refresh_overlay(/*reload=*/false);
            return say_overlay();
        }
        if (ch.op != core::interface::ChannelOp::data) return Status{};
        if (ch.name == "echo") {
            core::interface::Channel reply = ch;
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.window.render") {
            std::vector<std::uint8_t> rgba;
            const std::string mod = surface_mod_.empty() ? "scripts/sprint/dashboard.star" : surface_mod_;
            const std::string fn = surface_fn_.empty() ? "build_sprint_dashboard" : surface_fn_;
            Status rs = win_.render_surface_rgba(mod, fn, "", ++frame_seq_, 320, 200, rgba);
            if (!rs.ok()) return rs;
            core::interface::Channel reply;
            reply.op = core::interface::ChannelOp::data;
            reply.id = ch.id;
            reply.name = ch.name;
            reply.payload = std::move(rgba);
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.runtime.drain") {
            // Saved, and found to fit, before the drain begins: a refusal leaves this window as it was, holding it all.
            const auto refuse = [&](const std::string& reason) {
                return host_.send_channel(conn_, {core::interface::ChannelOp::close, ch.id, ch.name, reason, {}});
            };
            core::interface::Message frame{};
            frame.kind = core::interface::MessageKind::handover;
            frame.handover.side = core::interface::Side::window;
            frame.handover.generation = last_gen_ + 1;
            auto& ho = frame.handover.payload;
            if (!ch.payload.empty()) ho = ch.payload;
            // Core holds what is typed from here on for the next window, whose prompt would have it: it has no card yet.
            else if (win_.card_takes_keys()) return refuse("a card is open that takes what is typed");
            else if (Status st = win_.save_handover(ho); !st.ok()) return refuse(st.what);
            std::vector<std::uint8_t> encoded;
            if (Status st = core::interface::encode_message(frame, host_.config().limits.max_frame_bytes, encoded);
                !st.ok()) return refuse(st.what);
            if (Status ds = host_.begin_drain(); !ds.ok()) return ds;
            if (Status fs = host_.flush_channels(conn_); !fs.ok()) return fs;
            return host_.emit_handover(conn_, frame.handover.generation, ho);
        }
        return Status{};
    }

    void set_default_surface(std::string mod, std::string fn) {
        surface_mod_ = std::move(mod);
        surface_fn_ = std::move(fn);
    }

private:
    runtime::AppHost& host_;
    const Handle& conn_;
    UnifiedWindowEngine& win_;
    L6SyncTransport& transport_;
    bool link_elsewhere_ = false;
    PairWindowEnd link_;
    std::unique_ptr<application::SurfaceBridge> surface_;
#if defined(__APPLE__)
    core::window::TextCaret last_sent_caret_{};
#endif
    // The last frame core took, and the one being drawn.
    struct ShownFrame {
        std::uint32_t width_px = 0, height_px = 0;
        float scale = 0.0f;
        core::window::TextCaret caret{};
        std::uint32_t cursor = 0;
        bool secret = false;
        std::uint32_t text_epoch = 0;
        bool operator==(const ShownFrame& other) const noexcept {
            return width_px == other.width_px && height_px == other.height_px && scale == other.scale && caret == other.caret &&
                   cursor == other.cursor && secret == other.secret && text_epoch == other.text_epoch;
        }
    };
    ShownFrame shown_{};
    std::vector<std::uint8_t> shown_rgba_, frame_rgba_;
    std::string surface_mod_;
    std::string surface_fn_;
    std::uint64_t frame_seq_ = 0;
    std::uint64_t last_gen_ = 0;

    // What the window asks of core: of its overlay, and of itself.
    Status say_overlay() {
        for (const auto& said : win_.overlay().take()) {
            if (Status st = host_.send_channel(conn_, said); !st.ok()) return st;
        }
        for (const auto request : win_.take_client_requests()) {
            if (Status st = host_.send_channel(conn_, client_channel::encode(request)); !st.ok()) return st;
        }
        for (const auto& said : win_.notices().take()) {
            if (Status st = host_.send_channel(conn_, said); !st.ok()) return st;
        }
        if (const auto hold = win_.take_update_hold()) {
            if (Status st = host_.send_channel(conn_, *hold); !st.ok()) return st;
        }
        return Status{};
    }
};

}  // namespace

const NexusAppManifest* unified_engine_manifest() noexcept {
    static const uint32_t kReadVersions[] = {1u};
    static const uint32_t kWrittenVersions[] = {1u};
    static const NexusAppManifest kManifest = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)),
        NEXUS_APP_ABI_VERSION,
        core::interface::kInterfaceMajor,
        0u,
        core::interface::kInterfaceMinor,
        core::interface::schema_build(),
        "2.0.0",
        kReadVersions,
        sizeof(kReadVersions) / sizeof(kReadVersions[0]),
        kWrittenVersions,
        sizeof(kWrittenVersions) / sizeof(kWrittenVersions[0]),
        1u,
    };
    return &kManifest;
}

Status resolve_state_dir(const std::string& given, const char* env_dir, const char* app_root, std::string& out) {
    namespace fs = std::filesystem;
    // Under core the state lives beside core's home: NEXUS_APP_ROOT is <root>/core and the store <root>/store, where
    // the cutover put it (~/.nexus/core -> ~/.nexus). No throwaway store: with no state dir, refuse.
    fs::path p(given);
    std::string from = "--state-dir";
    if (p.empty() && env_dir && *env_dir) p = env_dir, from = "NEXUS_ENGINE_STATE_DIR";
    if (p.empty() && app_root && *app_root) p = fs::path(app_root) / "..", from = "the parent of NEXUS_APP_ROOT";
    if (p.empty())
        return Status{Code::invalid, 0, "no durable state dir (core's NEXUS_APP_ROOT, --state-dir or "
                                        "NEXUS_ENGINE_STATE_DIR); refusing a throwaway store"};
    const fs::path q = p.lexically_normal();
    if (!q.is_absolute() || q == q.root_path())
        return Status{Code::invalid, 0, from + " must be an absolute path that is not a filesystem root, not '" +
                                            p.string() + "'"};
    out = q.string();
    // Every opener resolves its state dir here: an import that did not finish is refused before anything opens it.
    if (const migration::Status gate = migration::check_state_dir_openable(out); !gate.ok()) {
        return Status{Code::invalid, 0, gate.message + (gate.fix.empty() ? "" : "; " + gate.fix)};
    }
    return Status{};
}

int run_unified_l6_side(
    core::interface::Side side,
    NexusAppRunOptions* options,
    const EngineConfig& in_cfg) {
    if (options == nullptr) return static_cast<int>(Code::invalid);
    options->error_buf[0] = '\0';
    if (options->struct_size < sizeof(NexusAppRunOptions) || options->abi_version != NEXUS_APP_ABI_VERSION) {
        write_opt_error(options, "nexus_app_run: invalid options/ABI");
        return static_cast<int>(Code::invalid);
    }
    if (options->connection_handle == core::platform::invalid_handle) {
        write_opt_error(options, "nexus_app_run: invalid connection handle");
        return static_cast<int>(Code::invalid);
    }

    // No core file holds the vault's keys or any secret this process has (no_core_dumps.h; v1's src/no_core.h).
    if (!no_core_dumps()) {
        std::fprintf(stderr, "nexus: core dumps could not be turned off: %s\n", std::strerror(errno));
    }
    EngineConfig cfg = in_cfg;
    if (const auto* fold = std::getenv("NEXUS_FOLD_PEER_TALK"); fold && std::string_view(fold) == "1")
        cfg.fold_peer_talk = true;
    if (cfg.repo_root.empty()) {
        const char* env_root = std::getenv("NEXUS_REPO_ROOT");
        if (env_root && env_root[0] != '\0') cfg.repo_root = env_root;
    }
    if (cfg.game_dir.empty()) {
        const char* env_game = std::getenv("NEXUS_SCRIPTS_DIR");
        if (!env_game || !*env_game) env_game = std::getenv("NEXUS_GAME_DIR");
        if (env_game && env_game[0] != '\0') cfg.game_dir = env_game;
    }
    if (cfg.nova_bin_dir.empty()) {
        const char* env_nova = std::getenv("NEXUS_NOVA_BIN_DIR");
        if (env_nova && env_nova[0] != '\0') cfg.nova_bin_dir = env_nova;
    }
    // The core names the running build's folder and id (core/supervisor/cli_main.cpp run_app_host).
    if (const char* dir = std::getenv("NEXUS_APP_DIR"); cfg.app_dir.empty() && dir != nullptr) cfg.app_dir = dir;
    if (const char* id = std::getenv("NEXUS_APP_BUILD_ID"); cfg.build_id.empty() && id != nullptr) cfg.build_id = id;
    if (cfg.login_home.empty()) {
        // Row 1.16: the person's login home, as v1's server took it (its HOME), for each AI's memory and home root.
        const char* env_home = std::getenv("HOME");
        if (env_home && env_home[0] == '/') cfg.login_home = env_home;
    }
    runtime::HostConfig hcfg;
    hcfg.side = side;
    if (Status ms = runtime::manifest_from_c(unified_engine_manifest(), hcfg.manifest); !ms.ok()) {
        write_opt_error(options, ms.what);
        return static_cast<int>(ms.code);
    }
    hcfg.require_handover = (options->flags & NEXUS_APP_FLAG_EXPECT_HANDOVER) != 0u;
    hcfg.expected_held = options->expected_held;
    hcfg.heartbeat_timeout_ms = options->heartbeat_timeout_ms;

    BorrowedHandle borrowed(options->connection_handle);
    runtime::AppHost host(hcfg);
    L6SyncTransport transport(host, borrowed.handle);

    if (side == core::interface::Side::server) {
        // The hello first, which core gives two seconds: what follows can take longer, and says so, or is
        // refused, which core takes as that only from an application it has met.
        if (Status s = host.handshake(borrowed.handle); !s.ok()) {
            write_opt_error(options, s.what);
            return static_cast<int>(s.code);
        }
        // Said to whoever keeps this server (Nexus.app shows it), and in the exit and the line core reads.
        const auto refused = [&](const std::string& why) {
            (void)host.say_refused(borrowed.handle, why);
            write_opt_error(options, why);
            return core::interface::kOpenRefusedExit;
        };
        if (Status rs = resolve_state_dir(cfg.state_dir, std::getenv("NEXUS_ENGINE_STATE_DIR"),
                                          std::getenv("NEXUS_APP_ROOT"), cfg.state_dir);
            !rs.ok()) {
            return refused("nexus_app_run_server: " + rs.what);
        }
        {
            if (const vault::Status ws = give_server_wrap_store(cfg); !ws.ok()) {
                return refused("nexus_app_run_server: " + ws.format());
            }
        }
        // The L6 application host provides a local IPC connection. SSP constructs
        // its own engine and leaves roster-backed window prompts disabled.
        cfg.local_roster_window = true;
        UnifiedServerEngine server_eng(cfg);
        // Core asks this side to end by closing its connection (core/boot/ordered_stop.h): its drivers get their time, and
        // then the store closes. A side that failed, its store among it, ends at once, to be started again; but for a window
        // that stopped reading, whose dropped link reads as a closed one here.
        const auto asked_to_end = [&server_eng, &host, &borrowed](const Status& why) {
            if (why.code != Code::closed && !host.link_closed()) return;
            // Both launchers give the server the application link on 0 and the status pair on 1.
            // A host supplying a different application link owns its own standard output.
            server_eng.stop([&borrowed](std::uint64_t left) {
                if (borrowed.handle.get() != core::platform::standard_handle(0)) return;
                BorrowedHandle status(core::platform::standard_handle(1));
                if (core::platform::is_lifeline_handle(status.handle.get()))
                    core::boot::LoginSaveNotice::send(status.handle, left);
            });
        };
        L6ServerHandler handler(host, borrowed.handle, server_eng, transport);
        if (!hcfg.require_handover) {
            if (Status st = handler.start_server(false); !st.ok()) {
                asked_to_end(st);
                if (server_eng.open_refused()) return refused(st.what);
                write_opt_error(options, st.what);
                return static_cast<int>(st.code);
            }
        }
        while (!host.can_mark_ready()) {
            if (Status s = host.recv_once(borrowed.handle, handler); !s.ok()) {
                asked_to_end(s);
                if (server_eng.open_refused()) return refused(s.what);
                write_opt_error(options, s.what);
                return static_cast<int>(s.code);
            }
        }
        if (Status s = host.mark_ready(borrowed.handle, "nexus-engine-server-ready"); !s.ok()) {
            asked_to_end(s);
            write_opt_error(options, s.what);
            return static_cast<int>(s.code);
        }
        // What the waits below look at beside the parent and the seats: the windows on other machines, and the shells.
        const auto others = [&] {
            auto fds = handler.door().sockets();
            if (const int shells = server_eng.terminals_ready_fd(); shells >= 0) fds.push_back(shells);
            return fds;
        };
        bool idle = true;       // nothing of core's waited at the last look
        while (host.phase() == runtime::AppPhase::ready || host.phase() == runtime::AppPhase::draining) {
            if (Status fs = handler.flush_deferred_replies(); !fs.ok()) {
                asked_to_end(fs);
                if (fs.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
                write_opt_error(options, fs.what);
                return static_cast<int>(fs.code);
            }
            if (Status ls = handler.step_in_turn(idle); !ls.ok()) {
                asked_to_end(ls);
                if (ls.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
                write_opt_error(options, ls.what);
                return static_cast<int>(ls.code);
            }
            bool got_msg = false;
            Status s = host.poll_recv_once(borrowed.handle, handler, got_msg);
            if (!s.ok()) {
                asked_to_end(s);
                if (s.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
                write_opt_error(options, s.what);
                return static_cast<int>(s.code);
            }
            idle = !got_msg;
            if (Status fs = handler.flush_deferred_replies(); !fs.ok()) {
                asked_to_end(fs);
                if (fs.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
                write_opt_error(options, fs.what);
                return static_cast<int>(fs.code);
            }
            if (!got_msg) server_eng.tick_terminals();
            if (!got_msg && !handler.step_waits() &&
                (server_eng.has_active_async_work() || server_eng.has_open_seat_endpoints()) &&
                !server_eng.has_pending_async_completions() &&
                !handler.has_deferred_replies()) {
                // With something still to be sent, soon again: this wait does not see that core has read more.
                const int slice_ms = server_eng.has_active_async_work() ? 2
                    : handler.door().wait_ms(server_wait_ms(server_eng.drivers_at_work() || host.session().unsent() != 0));
                if (server_eng.wait_for_seat_or_async_wakeup(slice_ms, borrowed.handle.get(), others())) {
                    if (Status wfs = handler.flush_deferred_replies(); !wfs.ok()) {
                        asked_to_end(wfs);
                        if (wfs.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
                        write_opt_error(options, wfs.what);
                        return static_cast<int>(wfs.code);
                    }
                }
            }
            if (!got_msg && host.phase() == runtime::AppPhase::ready) {
                // Nothing from the parent: look at the drivers, on this loop's own pace and not the heartbeat's.
                if (Status ps = handler.push_drivers(); !ps.ok()) {
                    asked_to_end(ps);
                    if (ps.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
                    write_opt_error(options, ps.what);
                    return static_cast<int>(ps.code);
                }
                if (!server_eng.has_active_async_work() && !server_eng.has_open_seat_endpoints() &&
                    !handler.has_deferred_replies() && !handler.step_waits()) {
                    // For core to say something, a window elsewhere or a shell; with something still to be sent to core
                    // soon again, since this wait does not see that core has read more.
                    wait_for_message(borrowed.handle, handler.door().wait_ms(server_wait_ms(server_eng.drivers_at_work() ||
                                                                                           host.session().unsent() != 0)),
                                     others());
                }
            } else if (!got_msg) {
                core::platform::wait_ready(borrowed.handle, host.session().unsent() != 0, kDriversQuietWaitMs);
            }
        }
        // Sync can queue a failed send for retry and return success. The host already saw the close.
        asked_to_end(Status{});
        return 0;
    }

    if (cfg.composer_checkpoint_path.empty() || cfg.roster_selection_path.empty()) {
        std::string local_dir;
        if (resolve_state_dir(cfg.state_dir, std::getenv("NEXUS_ENGINE_STATE_DIR"),
                              std::getenv("NEXUS_APP_ROOT"), local_dir).ok()) {
            if (cfg.composer_checkpoint_path.empty()) {
                cfg.composer_checkpoint_path = local_dir + "/l6-composers.bin";
            }
            if (cfg.roster_selection_path.empty()) {
                cfg.roster_selection_path = local_dir + "/l6-roster-selection.bin";
            }
        }
    }
    // The server this window is for: core's own, or the one the person's client config names on another machine.
    std::unique_ptr<RemoteLink> elsewhere;
    {
        std::string client_dir;
        if (resolve_state_dir(cfg.state_dir, std::getenv("NEXUS_ENGINE_STATE_DIR"), std::getenv("NEXUS_APP_ROOT"),
                              client_dir).ok()) {
            if (Status cs = use_configured_server(client_dir, cfg); !cs.ok()) {
                write_opt_error(options, "nexus_app_run_window: " + cs.what);
                return static_cast<int>(cs.code);
            }
        }
        if (!cfg.server_host.empty()) {
            RemoteLink::Options link;
            link.bootstrap.target = cfg.server_host;
            link.bootstrap.ssh_program = "/usr/bin/ssh";
            link.bootstrap.remote_command = cfg.server_command;
            elsewhere = std::make_unique<RemoteLink>(std::move(link));
        }
    }
    sync::ChannelTransport& server_link =
        elsewhere ? static_cast<sync::ChannelTransport&>(*elsewhere) : static_cast<sync::ChannelTransport&>(transport);
    UnifiedWindowEngine win_eng(cfg);
    if (Status os = win_eng.open(&server_link, hcfg.require_handover); !os.ok()) {
        write_opt_error(options, os.what);
        return static_cast<int>(os.code);
    }
    L6WindowHandler handler(host, borrowed.handle, win_eng, transport, elsewhere != nullptr);
    if (!cfg.game_root().empty()) {
        handler.set_default_surface("scripts/sprint/dashboard.star", "build_sprint_dashboard");
    }
    if (Status s = host.handshake(borrowed.handle); !s.ok()) {
        write_opt_error(options, s.what);
        return static_cast<int>(s.code);
    }
    while (!host.can_mark_ready()) {
        if (Status s = host.recv_once(borrowed.handle, handler); !s.ok()) {
            write_opt_error(options, s.what);
            return static_cast<int>(s.code);
        }
    }
    if (Status s = host.mark_ready(borrowed.handle, "nexus-engine-window-ready"); !s.ok()) {
        write_opt_error(options, s.what);
        return static_cast<int>(s.code);
    }
    if (Status st = transport.flush_startup(); !st.ok()) {
        write_opt_error(options, st.what);
        return static_cast<int>(st.code);
    }
    std::size_t stuck_at = 0;       // what was unsent at the last turn that waited
    while (host.phase() == runtime::AppPhase::ready || host.phase() == runtime::AppPhase::draining) {
        // The parent may have nothing to say for as long as it likes (a menu held open, the Mac asleep): only a message
        // that has begun is timed.
        Status s;
        if (const auto waits = host.session().unsent(); waits != 0) {
            // And while it has not read all that this window said, that is sent as it reads.
            bool got = false;
            s = host.poll_recv_once(borrowed.handle, handler, got);
            if (s.ok() && !got) {
                // Room for a byte may be too little for what is next (a descriptor, on macOS). So room is watched for only
                // after a turn in which something went: never a tight loop.
                core::platform::wait_ready(borrowed.handle, waits != stuck_at, 5);
                stuck_at = waits;
            }
        } else {
            if (!wait_for_message(borrowed.handle, 1000)) continue;
            s = host.recv_once(borrowed.handle, handler);
        }
        if (!s.ok()) {
            if (s.code == Code::closed && host.phase() == runtime::AppPhase::closed) return 0;
            write_opt_error(options, s.what);
            return static_cast<int>(s.code);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Core Layer 4 SSP Server & Cross-OS Client E2E Runtime
// ---------------------------------------------------------------------------

namespace {

// An upload's chunk goes in one write, which the link refuses for ever when it is past its queue (session.cpp
// write_channel): the chunk with its header (ids, session, name, sizes) must fit.
static_assert(sync::kUploadChunkBytes + sync::kMaxUploadNameBytes + sync::kMaxUploadSessionBytes + 256u <=
                  core::link::kDefaultTxQueueLimit,
              "an upload chunk must fit the link's send queue");

}  // namespace

// The link binds loopback or this host's tailnet address (100.64.0.0/10, fd7a:115c:a1e0::/48) and nothing else. This
// is stricter than v1's rule for listeners (the fleet security check's "public" also lets link-local pass): link-local
// is refused here too, failing closed, since the link has no use for it. The unspecified address is refused however it
// is spelt, and a name or a scoped address (fe80::1%eth0) is not an address the link binds.
Status check_link_bind_address(const std::string& host) {
    using core::link::BindScope;
    const BindScope scope = core::link::udp_address_scope(host);
    if (host.empty() || host == "[::]" || host == "0" || host == "*" || scope == BindScope::Unspecified) {
        return Status{Code::invalid, 0, "the link binds a specific address (127.0.0.1, ::1 or this host's tailnet "
                                         "address), never a wildcard: '" + host + "' would take packets from every network"};
    }
    if (scope == BindScope::Unparsed) {
        return Status{Code::invalid, 0, "the link's bind address '" + host + "' is not an IPv4 or IPv6 address"};
    }
    if (scope != BindScope::Loopback && scope != BindScope::Tailnet) {
        return Status{Code::invalid, 0, "the link binds loopback (127.0.0.1, ::1) or this host's tailnet address "
                                         "(100.64.0.0/10, fd7a:115c:a1e0::/48), never another network's: '" + host + "'"};
    }
    return Status{};
}

namespace {

// A file holding a key is the owner's alone: refused if group or others may read or write it.
Status check_owner_only(const std::string& path) {
#if !defined(_WIN32)
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return Status{Code::not_found, errno, path + ": " + std::strerror(errno)};
    if ((st.st_mode & 077) != 0) {
        char mode[8];
        std::snprintf(mode, sizeof mode, "%03o", static_cast<unsigned>(st.st_mode & 0777));
        return Status{Code::invalid, 0, path + " holds a link key, so it is the owner's alone (0600); it is " + mode +
                                            ": chmod 600 it"};
    }
#else
    (void)path;
#endif
    return Status{};
}

}  // namespace

Status load_or_create_link_key(const std::string& path, std::vector<std::uint8_t>& out, bool* created) {
    out.clear();
    if (created != nullptr) *created = false;
    std::string bytes;
    const Status rs = core::platform::read_file(path, 64, bytes);
    if (rs.code == Code::not_found) {
        std::vector<std::uint8_t> key(core::link::kAes256KeyBytes);
        if (Status gs = core::platform::random_bytes(key.data(), key.size()); !gs.ok()) return gs;
        if (Status ws = core::platform::durable_replace(path, key.data(), key.size()); !ws.ok()) {
            core::link::secure_zero(key.data(), key.size());
            return ws;
        }
        out = std::move(key);
        if (created != nullptr) *created = true;
        return Status{};
    }
    if (!rs.ok()) return rs;
    if (Status ps = check_owner_only(path); !ps.ok()) {
        core::link::secure_zero(bytes.data(), bytes.size());
        return ps;
    }
    if (bytes.size() != core::link::kAes256KeyBytes) {
        core::link::secure_zero(bytes.data(), bytes.size());
        return Status{Code::invalid, 0, path + " is not a 32-byte link key; it is never replaced by nexus (a new key "
                                            "means every window bootstraps again): move it aside to make a new one"};
    }
    out.assign(bytes.begin(), bytes.end());
    core::link::secure_zero(bytes.data(), bytes.size());
    return Status{};
}

Status open_client_epoch_store(const std::string& state_dir, const std::vector<std::uint8_t>& key,
                               core::link::FileEpochStore& out) {
    const std::string path = state_dir + "/link-client.adopted";
    std::string salted = "nexus-link-client-adopted 1 ";
    salted.append(key.begin(), key.end());
    const std::string record = "nexus-link-client-adopted 1 " +
                               core::crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(salted.data()), salted.size()) + "\n";
    core::link::secure_zero(salted.data(), salted.size());
    std::string found;
    const Status rs = core::platform::read_file(path, 256, found);
    if (!rs.ok() && rs.code != Code::not_found) return rs;
    const bool first = rs.code == Code::not_found;
    if (!first && found != record) {
        return Status{Code::invalid, 0, path + " records another link key (or does not parse); the client's epochs are never "
                                            "reset (that could send a nonce twice): move the client's state directory aside "
                                            "only for a new key"};
    }
    // First adoption: the epoch file is made first, then the record, so a crash between leaves a store and no record,
    // which the next start adopts again with nothing reset.
    const auto es = core::link::FileEpochStore::open(state_dir + "/link-client.epochs", key, first, out);
    if (!es.ok()) return Status{Code::invalid, 0, es.what};
    return first ? core::platform::durable_replace(path, record.data(), record.size()) : Status{};
}

Status read_connect_file(const std::string& path, core::link::ConnectInfo& out) {
    out = core::link::ConnectInfo{};
    std::string text;
    if (Status rs = core::platform::read_file(path, 4096, text); !rs.ok()) return rs;
    Status result = check_owner_only(path);
    if (result.ok()) {
        if (const auto ps = core::link::parse_connect(text, out); !ps.ok()) {
            result = Status{Code::invalid, 0, path + ": " + ps.what};
        }
    }
    core::link::secure_zero(text.data(), text.size());
    return result;
}

int run_ssp_server_loop(
    UnifiedServerEngine& engine,
    const std::string& bind_host,
    std::uint16_t bind_port,
    const std::vector<std::uint8_t>& key,
    const std::string& ready_file,
    std::int64_t max_ms,
    const std::string& state_dir,
    bool key_is_new,
    bool print_connect,
    const std::string& text_session) {
    if (const auto bs = check_link_bind_address(bind_host); !bs.ok()) {
        std::fprintf(stderr, "SSP bind: %s\n", bs.what.c_str());
        return 2;
    }
    // The link's epochs and floor for this key, kept in the state directory across restarts (CoreLinkEpoch.tla):
    // without them a restarted server would send its nonces again under the same key. The file is made with the key
    // (key_is_new) and is refused missing under an older one.
    core::link::FileEpochStore epochs;
    if (const auto es = core::link::FileEpochStore::open(state_dir + "/link.epochs", key, key_is_new, epochs); !es.ok()) {
        std::fprintf(stderr, "SSP epoch store: %s\n", es.what.c_str());
        return 1;
    }
    core::link::Aes256OcbCipher cipher;
    if (const auto cs = core::link::Aes256OcbCipher::create(key, cipher); !cs.ok()) {
        std::fprintf(stderr, "SSP cipher error: %s\n", cs.what.c_str());
        return 1;
    }
    core::link::UdpSocket udp;
    if (const auto us = udp.open_bound(bind_host, bind_port); !us.ok()) {
        std::fprintf(stderr, "SSP bind error: %s\n", us.what.c_str());
        return 1;
    }

    std::string connect_line = core::link::format_connect_line(udp.local_port(), key);
    if (print_connect) std::printf("%s", connect_line.c_str());
    else std::printf("nexus-engine ssp-server: listening on %s port %u\n", bind_host.c_str(), static_cast<unsigned>(udp.local_port()));
    std::fflush(stdout);
    if (!ready_file.empty()) {
        const auto ws = core::platform::durable_replace(ready_file, connect_line.data(), connect_line.size());  // 0600
        core::link::secure_zero(connect_line.data(), connect_line.size());
        if (!ws.ok()) {
            std::fprintf(stderr, "SSP ready file: %s\n", ws.what.c_str());
            return 1;
        }
    }
    core::link::secure_zero(connect_line.data(), connect_line.size());

    core::link::SessionOptions sopts;
    sopts.role = core::link::Role::server;
    if (!text_session.empty()) sopts.max_diff_bytes = 900;
    sopts.pacing_ms = 1;
    sopts.initial_rto_ms = 40;
    sopts.epochs = &epochs;
    core::link::Session session(sopts, cipher, udp, core::link::system_clock());
    SspSyncBridge sync_bridge(session);
    bool sync_started = false;
    PairServerEnd window_link;      // a link that ended is made again after a rest (pair_link.h)
    bool resting = false;
    const auto now_ms = [] { return core::link::system_clock().now_ms(); };
    std::uint64_t restarts = 0;

    // A channel's line so far, never more than kMaxChannelLineBytes of it (channel_lines.h, line_buffer.h).
    ChannelLines rx_lines;
    std::set<core::link::ChannelId> live_mcp_cids;
    auto ssp_deferred_outbox =
        std::make_shared<std::deque<std::pair<core::link::ChannelId, std::string>>>();
    const std::int64_t deadline = core::link::system_clock().now_ms() + max_ms;
    while (core::link::system_clock().now_ms() < deadline) {
        (void)session.tick();
        if (session.peer_restarts() != restarts) {
            restarts = session.peer_restarts();
            for (core::link::ChannelId cid : live_mcp_cids) {
                engine.on_async_connection_closed(cid);
            }
            live_mcp_cids.clear();
            ssp_deferred_outbox->clear();
            engine.stop_sync_channel();
            sync_started = false;
            rx_lines.clear();
            sync_bridge.reset();
        }
        const auto link_ended = [&] {
            engine.stop_sync_channel();
            sync_started = false;
            (void)window_link.open_heard(now_ms());
            resting = true;
        };
        if (sync_bridge.relink() && sync_started) link_ended();
        if (session.connected() && !sync_started && (!resting || window_link.due(now_ms()))) {
            // Never replicate raw driver or bus records alongside the projected view.
            sync::ServerOptions remote;
            remote.text_session = text_session;
            remote.expose_kind = remote_window_record_kind;
            remote.now_ms = link_now_ms;
            if (engine.start_sync_channel(sync_bridge, std::move(remote)).ok()) {
                sync_started = true;
                window_link.started(now_ms());
                resting = false;
            }
        } else if (!session.connected() && sync_started) {
            engine.stop_sync_channel();
            sync_started = false;
            sync_bridge.set_connection_id(sync_bridge.connection_id() + 1);
        }
        if (sync_started) {
            engine.pump_sync();
            // The server gave up on the window's link, or could not take what came on it: the window loses that link and
            // nothing else, and is taken in again on the next.
            if (const auto why = engine.take_sync_error()) sync_bridge.drop_link(*why);
            if (sync_bridge.take_dropped() && engine.fail_stop().ok()) link_ended();
        } else {
            (void)engine.tick_bus();
        }
        // Fail stop (row 3.8, ENG-4): checked after every piece of engine work below, before anything is written.
        const auto stopped = [&engine]() {
            const auto stop = engine.fail_stop();
            if (!stop.ok()) std::fprintf(stderr, "nexus-engine ssp-server: store %s, exiting\n", stop.what.c_str());
            return !stop.ok();
        };
        if (stopped()) return static_cast<int>(Code::os);

        if (!text_session.empty()) {
            // Dedicated text listeners never serve the test control or MCP channels; the seats' own calls go on.
            (void)engine.check_async_deadlines();
            (void)engine.drain_async_completions();
            if (stopped()) return static_cast<int>(Code::os);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        bool shutdown_requested = false;
        std::set<core::link::ChannelId> seen_open_mcp;
        for (core::link::ChannelId cid : session.channels()) {
            core::link::ChannelStatus st;
            if (!session.channel_status(cid, st) || !st.open) continue;
            if (st.name == "nexus.mcp") {
                seen_open_mcp.insert(cid);
                live_mcp_cids.insert(cid);
                if (st.readable_bytes > 0) {
                    // A line past the limit is answered there and passed over; the channel stays open (v1.0.80).
                    // Fail stop (row 3.8, ENG-4): once the store has failed no answer is written, and no later line
                    // of this read is handled.
                    bool fail_stopped = false;
                    read_line_channel(session, cid, rx_lines, [&](std::string_view line) {
                        // Runs as the owner. The owner is not an admin seat, so the secrets gates refuse here anyway.
                        if (fail_stopped) return;
                        const auto tag = engine.ensure_async_connection(cid);
                        std::string resp = engine.handle_rpc_async(
                            engine.transport_caller(), line, tag,
                            [ssp_deferred_outbox, cid](std::string late_resp) {
                                if (late_resp.empty() || !ssp_deferred_outbox) return;
                                late_resp.push_back('\n');
                                ssp_deferred_outbox->emplace_back(cid, std::move(late_resp));
                            });
                        if (stopped()) {
                            fail_stopped = true;
                            return;
                        }
                        if (!resp.empty()) {
                            resp.push_back('\n');
                            (void)session.write_channel(cid, resp.data(), resp.size());
                        }
                    });
                    if (fail_stopped) return static_cast<int>(Code::os);
                }
            } else if (st.name == "nexus.control" && st.readable_bytes > 0) {
                std::string cmd;
                if (session.read_channel_string(cid, 1024, cmd).ok() && cmd.find("shutdown") != std::string::npos) {
                    const char ack[] = "bye\n";
                    (void)session.write_channel(cid, ack, sizeof(ack) - 1);
                    shutdown_requested = true;
                }
            }
        }
        for (auto it = live_mcp_cids.begin(); it != live_mcp_cids.end();) {
            if (seen_open_mcp.count(*it) == 0) {
                engine.on_async_connection_closed(*it);
                rx_lines.erase(*it);
                it = live_mcp_cids.erase(it);
            } else {
                ++it;
            }
        }
        (void)engine.pump_seat_endpoints();
        (void)engine.check_async_deadlines();
        (void)engine.drain_async_completions();
        (void)engine.pump_seat_endpoints();
        if (stopped()) return static_cast<int>(Code::os);
        while (!ssp_deferred_outbox->empty()) {
            auto [out_cid, payload] = std::move(ssp_deferred_outbox->front());
            ssp_deferred_outbox->pop_front();
            core::link::ChannelStatus out_st;
            if (session.channel_status(out_cid, out_st) && out_st.open) {
                (void)session.write_channel(out_cid, payload.data(), payload.size());
            }
        }
        if (shutdown_requested) {
            for (int i = 0; i < 15; ++i) {
                (void)session.tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (core::link::ChannelId cid : live_mcp_cids) {
        engine.on_async_connection_closed(cid);
    }
    engine.stop_sync_channel();
    return 0;
}

static Status text_roundtrip(core::link::Session& session, core::link::Clock& clock,
                             const EngineConfig& cfg, const SspClientOptions& options) {
    const auto sid = numeric_session_id(options.text_session);
    if (!sid) return {Code::invalid, 0, "invalid text session"};
    SspSyncBridge bridge(session);
    UnifiedWindowEngine window(cfg);
    if (const auto st = window.open(&bridge); !st.ok()) return st;
    auto& syncer = *window.window_sync();
    std::uint64_t cmd = 0, baseline = 0;
    bool accepted = false;
    const auto start = clock.now_ms();
    while (clock.now_ms() - start < options.timeout_ms) {
        if (auto st = session.tick(); !st.ok()) return {Code::os, 0, st.what};
        if (session.peer_restarts()) return {Code::busy, 0, "server restarted, check --read-latest before resending"};
        (void)bridge.relink();
        if (auto st = window.tick_window_sync(); !st.is_ok()) return {Code::os, 0, st.message};
        if (syncer.ready()) {
            std::uint64_t open = 0;
            std::vector<sync::SyncedTranscriptEntry> entries;
            if (!sync::read_replicated_session_transcript(syncer, sid, open, entries))
                return {Code::invalid, 0, "text session unavailable"};
            const auto last = entries.empty() ? 0 : entries.back().turn_id;
            if (!cmd && !options.prompt.empty()) {
                if (open) return {Code::busy, 0, "turn in progress, prompt not sent"};
                baseline = last;
                const auto st = window.submit_session_prompt(options.text_session, options.prompt, &cmd);
                if (!st.is_ok()) return {Code::invalid, 0, st.message};
            }
            if (cmd && !accepted) {
                if (const auto ack = syncer.take_command_result(cmd)) {
                    if (!ack->accepted) return {Code::invalid, 0, "prompt refused"};
                    accepted = true;
                    std::fprintf(stderr, "Prompt accepted by Studio.\n");
                }
            }
            if (!cmd || (accepted && last > baseline && last != open)) {
                if (!last) return {Code::busy, 0, "no completed reply yet"};
                for (const auto& e : entries) {
                    if (e.turn_id != last || e.peer || !e.sealed || e.kind != sync::SyncedTranscriptKind::Ai) continue;
                    for (unsigned char c : e.text) {
                        if (c == '\n' || c == '\t' || (c >= 32 && c != 127)) std::putchar(c);
                    }
                }
                std::putchar('\n');
                return {};
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return {Code::busy, 0, !cmd ? "connection timeout, no prompt sent" :
        (accepted ? "reply pending, use --read-latest" : "delivery uncertain, check before resending")};
}

Status run_ssp_client(
    const EngineConfig& client_cfg,
    const std::string& server_host,
    std::uint16_t server_port,
    const std::vector<std::uint8_t>& key,
    bool send_shutdown,
    SspClientReport& out_report,
    const SspClientOptions& options) {
    out_report = SspClientReport{};
    if (client_cfg.state_dir.empty()) {
        return Status{Code::invalid, 0, "ssp-client: a state directory is required: the link keeps its epochs there"};
    }
    std::error_code dir_ec;
    std::filesystem::create_directories(client_cfg.state_dir, dir_ec);
    if (dir_ec) return Status{Code::os, dir_ec.value(), "ssp-client: " + client_cfg.state_dir + ": " + dir_ec.message()};
    core::link::FileEpochStore epochs;
    if (const auto es = open_client_epoch_store(client_cfg.state_dir, key, epochs); !es.ok()) {
        return Status{Code::os, 0, "ssp-client epoch store: " + es.what};
    }

    std::string resolved_ip;
    if (const auto rs = core::link::resolve_host_address(server_host, resolved_ip); !rs.ok()) {
        if (!options.gateway_port) return Status{Code::os, 0, "resolve_host_address failed: " + rs.what};
        resolved_ip.clear();
    }

    core::link::Aes256OcbCipher cipher;
    if (const auto cs = core::link::Aes256OcbCipher::create(key, cipher); !cs.ok()) {
        return Status{Code::invalid, 0, cs.what};
    }
    core::link::UdpSocket udp;
    const bool is_v6 = resolved_ip.find(':') != std::string::npos;
    if (const auto us = udp.open_client(is_v6); !us.ok()) {
        if (!options.gateway_port) return Status{Code::os, 0, us.what};
        resolved_ip.clear();
    }

    core::link::SessionOptions sopts;
    sopts.role = core::link::Role::client;
    sopts.peer = core::link::Endpoint{resolved_ip, server_port};
    sopts.pacing_ms = 1;
    sopts.initial_rto_ms = 40;
    sopts.epochs = &epochs;
    core::link::UdpSocket local;
    auto& clock = core::link::system_clock();
    const core::link::Endpoint gateway{"127.0.0.1", options.gateway_port};
    core::link::FallbackTransport routes(udp, local, clock, sopts.peer, gateway);
    core::link::DatagramTransport* transport = &udp;
    if (options.gateway_port) {
        if (options.gateway_port < 1024 || options.gateway_port == 65535)
            return Status{Code::invalid, 0, "invalid gateway port"};
        const auto st = local.open_bound(gateway.host, options.gateway_port + 1);
        if (!st.ok()) return Status{Code::os, 0, st.what};
        transport = &routes;
        sopts.max_diff_bytes = 900; // keep independent packets on separate TCP lanes
        sopts.observer = &routes;
        if (!sopts.peer.valid()) sopts.peer = gateway;
    }
    core::link::Session session(sopts, cipher, *transport, clock);
    if (!options.text_session.empty()) return text_roundtrip(session, clock, client_cfg, options);

    core::link::ChannelId mcp_cid = 0;
    if (const auto os = session.open_channel("nexus.mcp", mcp_cid); !os.ok()) {
        return Status{Code::os, 0, os.what};
    }

    SspSyncBridge sync_bridge(session);
    UnifiedWindowEngine win_eng(client_cfg);
    if (Status ws = win_eng.open(&sync_bridge); !ws.ok()) return ws;

    // One turn of the window's end of the link: whichever end lets go of it, there is another.
    const auto turn = [&] {
        (void)sync_bridge.tick_link();
        (void)sync_bridge.relink();
        (void)win_eng.tick_window_sync();
        if (win_eng.take_link_error()) sync_bridge.let_go();
    };
    auto rpc_roundtrip = [&](const std::string& json_line, std::string& reply_out) -> bool {
        const std::string payload = json_line + "\n";
        if (!session.write_channel(mcp_cid, payload.data(), payload.size()).ok()) return false;
        const std::int64_t dl = core::link::system_clock().now_ms() + (options.gateway_port ? 30000 : 5000);
        std::string accum;
        while (core::link::system_clock().now_ms() < dl) {
            turn();
            std::string chunk;
            if (session.read_channel_string(mcp_cid, 262144, chunk).ok() && !chunk.empty()) {
                accum.append(chunk);
                const auto nl = accum.find('\n');
                if (nl != std::string::npos) {
                    reply_out = accum.substr(0, nl);
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };

    // 1. S2 Policy check over A7 -> A13 -> scripts/policy/credentials.star
    std::string r_pol;
    if (!rpc_roundtrip(
            "{\"op\":\"starlark.call\",\"module\":\"scripts/policy/credentials.star\","
            "\"fn\":\"classify_domain\",\"args\":[\"github.com/robotgamedevelopers/nexus\"]}",
            r_pol)) {
        return Status{Code::busy, 0, "SSP S2 policy RPC timed out"};
    }
    out_report.connected = session.connected();
    out_report.policy_ok = r_pol.find("\"ok\":true") != std::string::npos;

    // 2. S5/S6 Fleet machine add over A7 -> A13 -> scripts/fleet/records.star -> A2 Store
    std::string r_fleet;
    if (!rpc_roundtrip(
            "{\"op\":\"starlark.call\",\"module\":\"scripts/fleet/records.star\","
            "\"fn\":\"api_write\",\"args\":[{\"op\":\"add\",\"kind\":\"machine\",\"name\":\"vision\","
            "\"actor\":\"pat\",\"reason\":\"e2e\",\"fields\":{\"user\":\"pat\",\"os\":\"linux\",\"arch\":\"x86_64\",\"cores\":64,\"roles\":[\"bench\"]}}]}",
            r_fleet)) {
        return Status{Code::busy, 0, "SSP S5 fleet RPC timed out"};
    }

    // 3. S7/S8/S9 Sprint stream + card lifecycle over A7 -> A13 -> scripts/sprint/mcp_verbs.star -> A2 Store + A9 Bus
    std::string r_init;
    if (!rpc_roundtrip(
            "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
            "\"args\":[\"identity\",{\"name\":\"Pat Operator\",\"email\":\"pat@example.com\",\"reason\":\"e2e\"}]}",
            r_init)) {
        return Status{Code::busy, 0, "SSP S7 set_identity timed out"};
    }
    std::string r_stream;
    (void)rpc_roundtrip(
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
        "\"args\":[\"stream add\",{\"stream\":\"v2-cutover\",\"repo\":\"robotgamedevelopers/nexus\",\"base\":\"v2\","
        "\"base_sha\":\"4c76c609ddb335520242f03306f0fbd9bcf654c7\"}]}",
        r_stream);
    std::string r_card;
    (void)rpc_roundtrip(
        "{\"op\":\"starlark.call\",\"module\":\"scripts/sprint/mcp_verbs.star\",\"fn\":\"dispatch\","
        "\"args\":[\"add\",{\"stream\":\"v2-cutover\",\"card\":\"c-unified\",\"paths\":[\"app/\"],"
        "\"done_when\":[\"ctest --output-on-failure\"]}]}",
        r_card);
    std::string r_cursor;
    (void)rpc_roundtrip("{\"op\":\"cursor.set_working\",\"session_id\":1,\"open_turn\":true,\"agents\":3}", r_cursor);

    out_report.sprint_landed = r_card.find("\"ok\":true") != std::string::npos &&
                               r_card.find("\"ok\":false") == std::string::npos;
    out_report.server_reply_summary = r_card;

    // 4. Pump A10 WindowSync until A2 Store records replicate over SSP
    const std::int64_t sync_dl = core::link::system_clock().now_ms() + (options.gateway_port ? 30000 : 5000);
    while (core::link::system_clock().now_ms() < sync_dl) {
        turn();
        if (win_eng.window_sync()) {
            if (win_eng.window_sync()->ready() &&
                !win_eng.window_sync()->list("sprint").empty() &&
                win_eng.window_sync()->get("fleet_machine", "vision").has_value()) {
                out_report.sync_replicated = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }

    // 5. Render S9 Sprint Dashboard over replicated A10 WindowSync into Core Layer 8 Presenter (IOSurface on macOS!)
    core::window::Presenter presenter;
    core::window::WindowOptions wopts;
    wopts.headless = true;
    wopts.overlay = true;
    wopts.initial.width_px = client_cfg.viewport_w;
    wopts.initial.height_px = client_cfg.viewport_h;
    wopts.initial.scale = client_cfg.scale;
    if (Status ps = presenter.open(wopts); !ps.ok()) return ps;
    if (Status as = presenter.activate_initial(1); !as.ok()) return as;
    out_report.window_backend = core::window::backend_name(presenter.backend());

    std::vector<std::uint8_t> rgba;
    if (Status rs = win_eng.render_surface_rgba(
            "scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
            1, client_cfg.viewport_w, client_cfg.viewport_h, rgba);
        !rs.ok()) {
        return rs;
    }

    core::window::SurfaceDesc sdesc;
    sdesc.frame_number = 1;
    sdesc.width_px = client_cfg.viewport_w;
    sdesc.height_px = client_cfg.viewport_h;
    sdesc.scale = client_cfg.scale;
#if defined(__APPLE__)
    sdesc.kind = core::interface::SurfaceKind::iosurface;
#else
    sdesc.kind = core::interface::SurfaceKind::shm;
#endif
    sdesc.stride = client_cfg.viewport_w * 4u;
    sdesc.format = core::window::PixelFormat::rgba8;
    if (Status subs = presenter.submit_surface(1, sdesc, rgba.data()); !subs.ok()) return subs;
    core::interface::FrameTick tick{};
    if (Status ts = presenter.tick_frame(tick); !ts.ok()) return ts;

    std::vector<std::uint8_t> readback;
    if (Status rbs = presenter.readback_presented(out_report.rendered_w, out_report.rendered_h, readback); !rbs.ok()) {
        return rbs;
    }
    std::size_t non_bg = 0;
    for (std::size_t i = 0; i + 3 < readback.size(); i += 4u) {
        if (readback[i] != 0x13 || readback[i + 1] != 0x16 || readback[i + 2] != 0x1B) {
            ++non_bg;
        }
    }
    out_report.non_bg_pixels = non_bg;

    // 6. C3 check: broken .star at startup does NOT brick server/window open(), live edits reload, broken live edit keeps last-good.
    {
        namespace fs = std::filesystem;
        const fs::path c3_base = fs::path(client_cfg.state_dir.empty() ? "." : client_cfg.state_dir) / "c3_check";
        const fs::path c3_root = c3_base / "repo";
        std::error_code ec;
        fs::remove_all(c3_base, ec);
        fs::create_directories(c3_root / "scripts" / "policy", ec);
        {
            std::ofstream f(c3_root / "scripts" / "policy" / "credentials.star", std::ios::binary);
            f << "def classify_domain(:\n    return 1\n";
        }
        EngineConfig c3_scfg;
        c3_scfg.state_dir = (c3_base / "srv_data").string();
        c3_scfg.repo_root = c3_root.string();
        c3_scfg.server_guid = "0193a2b4-7c8d-7000-8000-0000000000c3";
        UnifiedServerEngine c3_srv(c3_scfg);
        if (Status os = c3_srv.open(); !os.ok()) return os;
        if (c3_srv.starlark_last_error().empty()) {
            return Status{Code::invalid, 0, "C3: expected starlark_last_error on broken startup script"};
        }
        // RPC reply while startup is broken MUST carry starlark_error.
        const std::string r_broken_start = c3_srv.handle_rpc("c3-caller", "{\"op\":\"bus.status\"}");
        if (r_broken_start.find("\"starlark_error\":") == std::string::npos) {
            return Status{Code::invalid, 0, "C3: RPC reply missing starlark_error on broken startup: " + r_broken_start};
        }

        fs::create_directories(c3_root / "scripts" / "views", ec);
        {
            std::ofstream f(c3_root / "scripts" / "views" / "c3_panel.star", std::ios::binary);
            f << "def surface(ctx):\n"
                 "    return {\"id\":\"c3\",\"title\":\"C3\",\"watches\":[],\"root\":{\"kind\":\"column\",\"key\":\"r\",\"children\":[{\"kind\":\"text\",\"key\":\"t\",\"value\":\"ok\"}]}}\n";
        }
        EngineConfig c3_wcfg;
        c3_wcfg.state_dir = (c3_base / "win_data").string();
        c3_wcfg.repo_root = c3_root.string();
        UnifiedWindowEngine c3_win(c3_wcfg);
        if (Status ws = c3_win.open(); !ws.ok()) return ws;
        if (c3_win.starlark_last_error().empty()) {
            return Status{Code::invalid, 0, "C3: expected window starlark_last_error on broken startup script"};
        }
        // Never-good startup: window banner MUST show actual compile error, NOT "no active Starlark bundle loaded".
        std::vector<std::uint8_t> c3_rgba;
        (void)c3_win.render_surface_rgba("scripts/views/c3_panel.star", "surface", "{}", 1, 320, 200, c3_rgba);
        {
            const auto& diags = c3_win.shell().diagnostics();
            if (diags.empty() || !diags[0].active ||
                diags[0].error_detail.find("no active Starlark bundle loaded") != std::string::npos ||
                diags[0].error_detail.find("credentials.star") == std::string::npos) {
                return Status{Code::invalid, 0,
                              "C3: never-good window banner did not show compile error: " +
                                  (diags.empty() ? std::string("<none>") : diags[0].error_detail)};
            }
        }
        // Fix script live -> picked up automatically on next RPC & window frame without restart!
        {
            std::ofstream f(c3_root / "scripts" / "policy" / "credentials.star", std::ios::binary);
            f << "__exports__ = (\"classify_domain\",)\ndef classify_domain(d):\n    return \"pong-v1\"\n";
        }
        const std::string r1 = c3_srv.handle_rpc(
            "c3-caller", "{\"op\":\"starlark.call\",\"module\":\"scripts/policy/credentials.star\",\"fn\":\"classify_domain\",\"args\":[\"x\"]}");
        if (r1.find("pong-v1") == std::string::npos || r1.find("\"starlark_error\":") != std::string::npos) {
            return Status{Code::invalid, 0, "C3: live fix not picked up cleanly: " + r1};
        }
        (void)c3_win.render_surface_rgba("scripts/views/c3_panel.star", "surface", "{}", 2, 320, 200, c3_rgba);
        if (!c3_win.shell().diagnostics().empty() && c3_win.shell().diagnostics()[0].active) {
            return Status{Code::invalid, 0, "C3: window banner did not clear after live fix"};
        }
        // Edit script live -> picked up automatically!
        {
            std::ofstream f(c3_root / "scripts" / "policy" / "credentials.star", std::ios::binary);
            f << "__exports__ = (\"classify_domain\",)\ndef classify_domain(d):\n    return \"pong-v2-live\"\n";
        }
        const std::string r2 = c3_srv.handle_rpc(
            "c3-caller", "{\"op\":\"starlark.call\",\"module\":\"scripts/policy/credentials.star\",\"fn\":\"classify_domain\",\"args\":[\"x\"]}");
        if (r2.find("pong-v2-live") == std::string::npos) {
            return Status{Code::invalid, 0, "C3: live edit not picked up: " + r2};
        }
        // Break script live -> last-good pong-v2-live keeps serving, RPC carries starlark_error,
        // AND window shows "script error: ... - showing the last good version" banner!
        {
            std::ofstream f(c3_root / "scripts" / "policy" / "credentials.star", std::ios::binary);
            f << "def classify_domain(: broken\n";
        }
        const std::string r3 = c3_srv.handle_rpc(
            "c3-caller", "{\"op\":\"starlark.call\",\"module\":\"scripts/policy/credentials.star\",\"fn\":\"classify_domain\",\"args\":[\"x\"]}");
        if (r3.find("pong-v2-live") == std::string::npos ||
            r3.find("\"starlark_error\":") == std::string::npos ||
            c3_srv.starlark_last_error().empty()) {
            return Status{Code::invalid, 0, "C3: broken live edit did not keep last-good + surface starlark_error: " + r3};
        }
        (void)c3_win.render_surface_rgba("scripts/views/c3_panel.star", "surface", "{}", 3, 320, 200, c3_rgba);
        {
            const auto& diags = c3_win.shell().diagnostics();
            if (diags.empty() || !diags[0].active ||
                diags[0].summary.find("script error:") == std::string::npos ||
                diags[0].summary.find("showing the last good version") == std::string::npos) {
                return Status{Code::invalid, 0,
                              "C3: last-good window banner missing on broken live edit: " +
                                  (diags.empty() ? std::string("<none>") : diags[0].summary)};
            }
        }
        c3_srv.close();
        fs::remove_all(c3_base, ec);
    }
    out_report.iosurface_or_shm_presented =
        (out_report.rendered_w == client_cfg.viewport_w &&
         out_report.rendered_h == client_cfg.viewport_h &&
         non_bg > 500);
    presenter.close();

    if (send_shutdown) {
        core::link::ChannelId ctrl_cid = 0;
        if (session.open_channel("nexus.control", ctrl_cid).ok()) {
            const char msg[] = "shutdown\n";
            (void)session.write_channel(ctrl_cid, msg, sizeof(msg) - 1);
            for (int i = 0; i < 20; ++i) {
                (void)session.tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
    }
    return Status{};
}


core::platform::Status give_handover_owner(migration::HandoverOptions& opts) {
    if (!opts.owner.empty() && !opts.mas_owner.empty()) return core::platform::Status{};
    ConfiguredRoster roster;
    if (core::platform::Status rs = load_configured_roster(opts.v1.v1_server_dir, roster); !rs.ok()) return rs;
    // An install is moved from files that are right; what is wrong in them is mended first.
    if (roster.incomplete && !roster.notices.empty()) {
        return core::platform::Status{core::platform::Code::invalid, 0, roster.notices.front()};
    }
    if (opts.owner.empty()) opts.owner = std::move(roster.owner);
    if (opts.mas_owner.empty()) opts.mas_owner = std::move(roster.mas_owner);
    return core::platform::Status{};
}

core::platform::Status run_unified_cutover(
    const UnifiedCutoverConfig& cfg,
    migration::HandoverReport& out_report) {
    using core::platform::Code;
    using core::platform::Status;
    migration::HandoverEngine mig;
    const auto give_owner = [&out_report](migration::HandoverOptions& opts) -> Status {
        Status os = give_handover_owner(opts);
        if (!os.ok()) {
            out_report = migration::HandoverReport{};
            out_report.status = migration::Status::Refused("cutover: " + os.what);
        }
        return os;
    };
    if (cfg.dry_run) {
        migration::HandoverOptions dry_opts = cfg.handover;
        if (Status os = give_owner(dry_opts); !os.ok()) return os;
        out_report = mig.dry_run(dry_opts);
        if (!out_report.status.ok()) {
            return Status{Code::invalid, 0, out_report.status.message};
        }
        return Status{};
    }
    if (cfg.handover.service_controller != nullptr &&
        dynamic_cast<migration::DryRunServiceController*>(cfg.handover.service_controller) != nullptr) {
        out_report = migration::HandoverReport{};
        out_report.status = migration::Status::Refused(
            "live cutover refuses DryRunServiceController when dry_run is false: "
            "launchd/systemd and unit files on disk must never diverge");
        return Status{Code::invalid, 0, out_report.status.message};
    }
    migration::PosixSubprocessServiceController live_ctrl(cfg.subprocess_service_cfg);
    migration::HandoverOptions live_opts = cfg.handover;
    if (live_opts.service_controller == nullptr) {
        live_opts.service_controller = &live_ctrl;
    }
    // A build with no live cutover says so itself (execute_cutover), before anything about the config.
    if (migration::HandoverEngine::cutover_enabled_in_build()) {
        if (Status os = give_owner(live_opts); !os.ok()) return os;
    }
    // The handover stages the vault with its seat keys wrapped under the key the v2 server will use (a failure
    // here leaves it unset: the handover then makes the file store itself, or refuses and says why).
    if (!live_opts.vault_wrap_store && !live_opts.v2_root_dir.empty()) {
        (void)vault::make_server_wrap_key_store(live_opts.v2_root_dir, live_opts.vault_wrap_store);
    }
    out_report = mig.execute_cutover(
        live_opts,
        [&](const std::string& v2_root_dir, std::string& failure_reason) -> bool {
            EngineConfig pcfg;
            pcfg.state_dir = v2_root_dir + "/cutover_probe_engine";
            pcfg.repo_root = cfg.repo_root;
            pcfg.day1_bridge_nova_clis = true;
            // The probe's vault holds a server seat key too: wrapped, under a key of its own that goes with it, never
            // the server's store or the keychain.
            const std::string probe_wrap_dir = pcfg.state_dir + "-vault-wrap";
            pcfg.vault_wrap_store = std::make_shared<vault::FileWrapKeyStore>(probe_wrap_dir);
            UnifiedServerEngine peng(pcfg);
            const auto remove_probe = [&] {
                std::error_code ec_rm;
                std::filesystem::remove_all(pcfg.state_dir, ec_rm);
                std::filesystem::remove_all(probe_wrap_dir, ec_rm);
            };
            if (const auto st = peng.open(false); !st.ok()) {
                failure_reason = st.what;
                peng.close();
                remove_probe();
                return false;
            }
            const bool modules_ok = peng.loaded_starlark_modules() >= 35 &&
                                    peng.passed_starlark_tests() >= 45;
            peng.close();
            remove_probe();
            if (!modules_ok) {
                failure_reason = "unified Starlark S1-S9 self-test gate did not reach 35/45";
                return false;
            }
            return true;
        });
    if (!out_report.status.ok()) {
        return Status{Code::invalid, 0, out_report.status.message};
    }
    return Status{};
}

core::platform::Status run_unified_rollback(
    const UnifiedCutoverConfig& cfg,
    std::string_view reason) {
    using core::platform::Code;
    using core::platform::Status;
    if (cfg.dry_run) {
        return Status{Code::invalid, 0, "rollback requires live mode (omit --dry-run)"};
    }
    if (cfg.handover.service_controller != nullptr &&
        dynamic_cast<migration::DryRunServiceController*>(cfg.handover.service_controller) != nullptr) {
        return Status{Code::invalid, 0,
                      "live rollback refuses DryRunServiceController: launchd/systemd and unit files must never diverge"};
    }
    migration::PosixSubprocessServiceController live_ctrl(cfg.subprocess_service_cfg);
    migration::HandoverOptions live_opts = cfg.handover;
    if (live_opts.service_controller == nullptr) {
        live_opts.service_controller = &live_ctrl;
    }
    migration::HandoverEngine mig;
    const auto st = mig.rollback_to_v1(live_opts, reason);
    if (!st.ok()) {
        return Status{Code::invalid, 0, st.message};
    }
    return Status{};
}

}  // namespace nexus::app::engine
