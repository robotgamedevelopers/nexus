// /goal, from what the person typed to the session's driver (app/drivers/goal_command.cpp). The forms, the words and how
// often a kept goal goes again are the game's: scripts/policy/goal.star.
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <variant>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;
constexpr const char* kScript = "scripts/policy/goal.star";

std::optional<jl::JsonValue> ask(starlark::StarlarkHost* host, const char* fn, const std::string& args) {
    if (host == nullptr) return std::nullopt;
    const auto called = host->call(kScript, fn, args);
    jl::JsonValue value;
    std::string why;
    if (called.ok && jl::parse_json(called.result_json, value, why)) return value;
    std::fprintf(stderr, "nexus engine: %s %s failed: %s\n", kScript, fn, called.ok ? why.c_str() : called.error.c_str());
    return std::nullopt;
}

// 0 with no answer: a kept goal is then neither set nor sent.
std::uint64_t remind_ms(starlark::StarlarkHost* host) {
    const auto value = ask(host, "remind_ms", "[]");
    const auto* ms = value ? std::get_if<std::int64_t>(&value->data) : nullptr;
    return ms != nullptr && *ms > 0 ? static_cast<std::uint64_t>(*ms) : 0;
}

}  // namespace

bool sets_goal(starlark::StarlarkHost* host, const std::string& text) {
    const auto value = ask(host, "sets_goal", "[" + jl::json_escape(text) + "]");
    const auto* sets = value ? std::get_if<bool>(&value->data) : nullptr;
    return sets != nullptr && *sets;
}

drivers::Status UnifiedServerEngine::goal_command(const std::string& sid, const std::string& text, std::uint64_t now_ms,
                                                  bool& set) {
    const auto* snap = drivers_->session(sid);
    if (snap == nullptr) return drivers::Status::not_found("unknown session: " + sid);
    const auto answer = ask(starlark_.get(), "goal_command",
                            "[{\"text\":" + jl::json_escape(text) + ",\"goal\":" + jl::json_escape(snap->goal) +
                                ",\"kept\":" + (snap->goal_next_ms != 0 ? "true" : "false") + "}]");
    const auto* fields = answer ? answer->as_object() : nullptr;
    const auto field = [&](const char* name) -> const std::string* {
        if (fields == nullptr) return nullptr;
        const auto found = fields->find(name);
        return found == fields->end() ? nullptr : found->second.as_string();
    };
    if (const auto* say = field("say")) return drivers_->append_answer(sid, *say);
    const auto* goal = field("set");
    if (goal == nullptr) return drivers::Status::refused("goal.star gave no answer");
    const std::uint64_t interval = remind_ms(starlark_.get());
    if (interval == 0) return drivers::Status::refused("goal.star gave no interval");
    set = !goal->empty();
    return drivers_->set_goal(sid, *goal, interval, now_ms);
}

void UnifiedServerEngine::remind_goals(std::uint64_t now_ms) {
    std::uint64_t interval = 0;
    for (const auto& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        if (snap->goal_next_ms == 0 || now_ms < snap->goal_next_ms || snap->closed) continue;
        if (interval == 0 && (interval = remind_ms(starlark_.get())) == 0) return;
        if (const auto sent = drivers_->remind_goal(sid, interval, now_ms); !sent.is_ok()) {
            std::fprintf(stderr, "nexus engine: session %s: its goal's reminder was not sent: %s\n", sid.c_str(),
                         sent.message().c_str());
        }
    }
}

}  // namespace nexus::app::engine
