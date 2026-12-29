#include "app/engine/window_notices.h"

#include "app/broker/json.h"
#include "app/starlark/json_lite.h"
#include "app/sync/attention_record.h"
#include "app/sync/session_info.h"

#include <cmath>
#include <cstdio>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;
using broker::JsonValue;

struct Settings {
    sync::NotifyRules rules;
    bool sound = true, when_active = true;
};

bool read_settings(const starlark::StarlarkHost& game, const std::string& layer, Settings& out, std::string& why) {
    const auto said = game.call(kWindowNoticesModule, "settings", "[" + layer + "]");
    JsonValue value;
    why = said.error;
    if (!said.ok || !broker::parse_json(said.result_json, value, why)) return false;
    Settings s;
    const auto* seconds = value.is_object() ? value.find("interval_seconds") : nullptr;
    const auto* quiet = value.is_object() ? value.find("quiet_ais") : nullptr;
    if (seconds == nullptr || !seconds->is_number() || quiet == nullptr || !quiet->is_array() ||
        !value.get_bool("enabled", s.rules.enabled) || !value.get_bool("sound", s.sound) ||
        !value.get_bool("when_active", s.when_active)) {
        why = "a setting is missing or of the wrong kind";
        return false;
    }
    const double least = seconds->as_double();
    if (!std::isfinite(least) || least < 0 || least > 86400) {
        why = "notification_interval_seconds is out of its range";
        return false;
    }
    s.rules.minIntervalMs = static_cast<std::uint64_t>(least * 1000);
    for (const auto& ai : quiet->array_val) {
        if (ai.is_string()) s.rules.quiet.insert(ai.string_val);
    }
    out = std::move(s);
    return true;
}

std::uint64_t number_of(const sync::WindowSync& sync, const char* kind, const std::string& key) {
    const auto record = sync.get(kind, key);
    std::uint64_t value = 0;
    return record && sync::decode_attention_number(record->value, value) ? value : 0;
}

}  // namespace

// The window says it once for each change, and once more when the server, having heard it, holds another view: it was
// started again, or the link is a new one.
void WindowNotices::report(sync::WindowSync& sync, std::uint64_t looks_at, bool connected) {
    if (asked_) {
        if (const auto answer = sync.take_command_result(*asked_)) {
            if (answer->accepted) name_.assign(answer->payload.begin(), answer->payload.end());
            asked_.reset();
        }
    }
    const std::uint64_t believed = name_.empty() ? 0 : number_of(sync, sync::kKindWindowView, name_);
    const std::uint64_t next = asked_ ? *asked_ : sync.acked_command_watermark() + 1;
    const auto view = reporter_.step(looks_at, believed, next, connected);
    if (!view) return;
    std::uint64_t seq = 0;
    if (!sync.send_command(sync::kCmdWindowView, sync::encode_attention_number(*view), &seq).is_ok()) return;
    reporter_.sent(*view, seq);
    asked_ = seq;
}

void WindowNotices::step(sync::WindowSync& sync, const starlark::StarlarkHost& game, const std::string& layer,
                         std::uint64_t looks_at, bool connected, std::uint64_t now_ms) {
    report(sync, looks_at, connected);
    if (!connected) return;
    const auto now = std::pair{sync.applied_seq(), looks_at};
    if (seen_ == now) return;
    std::vector<sync::NotifySession> sessions;
    for (const auto& record : sync.list(sync::kKindAttention)) {
        sync::AttentionRecord mark;
        if (!sync::decode_attention_record(record.value, mark)) continue;
        const auto info = sync::read_replicated_session_info(sync, mark.session_id);
        if (!info) return;      // its facts are on their way: the mark is judged with them
        sessions.push_back({mark.session_id, info->ai, mark.mark});
    }
    seen_ = now;
    Settings settings;
    if (std::string why; !sessions.empty() && !read_settings(game, layer, settings, why)) {
        if (why != std::exchange(reported_, why)) std::fprintf(stderr, "nexus window: the notifications' settings: %s\n", why.c_str());
        settings = {};
    }
    notifier_.serverRun(number_of(sync, sync::kKindServerRun, sync::kServerRunKey));
    const auto step = notifier_.step(sessions, looks_at, now_ms, settings.rules);
    for (const auto session : step.withdraw) out_.push_back(notice_channel::encode({session, true, {}, {}, false, false}));
    for (const auto& n : step.post) post(game, layer, n, settings.sound, settings.when_active);
}

void WindowNotices::post(const starlark::StarlarkHost& game, const std::string& layer, const sync::Notification& n, bool sound,
                         bool when_active) {
    const auto said = game.call(kWindowNoticesModule, "notice",
                                "[" + jl::json_escape(sync::attention_reason_name(n.reason)) + "," + jl::json_escape(n.ai) + "," +
                                    jl::json_escape(n.text) + "," + layer + "]");
    JsonValue value;
    std::string why = said.error;
    notice_channel::Notice notice{n.session, false, {}, {}, sound, when_active};
    if (!said.ok || !broker::parse_json(said.result_json, value, why) || !value.is_object() ||
        !value.get_string("title", notice.title) || !value.get_string("body", notice.body) || notice.title.empty() ||
        notice.title.size() > notice_channel::kMostText || notice.body.size() > notice_channel::kMostText) {
        std::fprintf(stderr, "nexus window: a notification has no words: %s\n", why.c_str());
        return;
    }
    out_.push_back(notice_channel::encode(notice));
}

}  // namespace nexus::app::engine
