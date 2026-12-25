// The person's commands that nexus answers itself, never the AI: /info, /agents, /compact and /update (v1.0.80
// src/sync/hub.cpp Hub::applyMessage). Which text is one is scripts/views/workspace.star's; what each says is
// scripts/views/command_answers.star's, from the facts gathered here. Each is answered in every state of the session:
// out of credits, signed out and in the middle of a turn.
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"
#include "app/sync/picker_info.h"
#include "app/sync/sync_facts.h"

#include <algorithm>
#include <cstdio>
#include <optional>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;

constexpr char kAnswers[] = "scripts/views/command_answers.star";

// nullopt when the script failed, said in the log: the caller then answers nothing.
std::optional<jl::JsonValue> ask(starlark::StarlarkHost* host, const char* fn, const std::string& args) {
    if (host == nullptr) return std::nullopt;
    const auto called = host->call(kAnswers, fn, args);
    jl::JsonValue value;
    std::string why = called.error;
    if (called.ok && jl::parse_json(called.result_json, value, why)) return value;
    std::fprintf(stderr, "nexus engine: %s %s failed: %s\n", kAnswers, fn, why.c_str());
    return std::nullopt;
}

std::string member(const char* name, const std::string& text) {
    return "\"" + std::string(name) + "\":" + jl::json_escape(text) + ",";
}

const char* login_code(AiFacts::Login login) {
    switch (login) {
    case AiFacts::Login::SignedIn: return "in";
    case AiFacts::Login::SignedOut: return "out";
    case AiFacts::Login::Unconfirmed: return "unconfirmed";
    case AiFacts::Login::Unknown: break;
    }
    return "";
}

}  // namespace

bool UnifiedServerEngine::answers_command(std::string_view op) {
    return op == "info" || op == "agents" || op == "compact" || op == "update";
}

drivers::Status UnifiedServerEngine::answer_command(const std::string& sid, std::string_view op, std::uint64_t now_ms) {
    const auto* snap = drivers_->session(sid);
    if (snap == nullptr) return drivers::Status::not_found("unknown session: " + sid);
    // A script that fails (said in the log by ask) still answers: in words naming the command, never the
    // driver. A failed dispatch would tell the person "The driver could not accept this prompt."
    // (scripts/views/session_labels.star), blaming the driver for the command's own script.
    const auto say = [&](const std::optional<jl::JsonValue>& answer) {
        const auto* text = answer ? answer->as_string() : nullptr;
        if (text != nullptr) return drivers_->append_answer(sid, *text);
        return drivers_->append_answer(sid, "/" + std::string(op) + " could not be answered.");
    };

    if (op == "compact") {
        using Compacted = drivers::DriverSessionManager::Compacted;
        auto what = Compacted::Done;
        if (const auto done = drivers_->compact_session(sid, now_ms, what); !done.is_ok()) return done;
        if (what == Compacted::Done) return drivers::Status::ok();
        return say(ask(starlark_.get(), "compact_not_now", what == Compacted::Starting ? "[true]" : "[false]"));
    }

    if (op == "update") {
        std::string failed;
        if (harness_update_) {
            if (const auto asked = harness_update_(); !asked.is_ok()) failed = asked.message();
        }
        const auto lines = ask(starlark_.get(), "update_answers",
                               std::string("[") + (harness_update_ ? "true" : "false") + "," + jl::json_escape(failed) + "]");
        const auto* each = lines ? lines->as_array() : nullptr;
        if (each == nullptr) return say(std::nullopt);
        for (const auto& line : *each) {
            if (const auto said = say(line); !said.is_ok()) return said;
        }
        return drivers::Status::ok();
    }

    // /agents is of the turn that runs, not of an account chosen and waiting for its end.
    const bool agents = op == "agents";
    const std::string harness(drivers::harness_name(agents ? snap->config.harness : snap->shown_harness()));
    const std::string account = agents ? snap->config.account : snap->shown_account();
    std::string catalog = "{}";
    if (const auto held = store_->get(sync::kKindModelCatalog, sync::model_catalog_key(harness, account)))
        catalog = sync::record_facts_json(sync::kKindModelCatalog, *held).value_or("{}");
    std::string state = "[{" + member("harness", harness) + "\"catalog\":" + catalog + ",";

    if (op == "info") {
        const auto known = std::find_if(roster_account_records_.begin(), roster_account_records_.end(),
                                        [&](const auto& a) { return a.name == account; });
        // A session held for its sign-in has no login, though this run of the server saw no refusal of it yet.
        auto login = ai_facts_ ? ai_facts_->login(account) : AiFacts::Login::Unknown;
        if (login == AiFacts::Login::SignedIn && snap->sign_in_held && account == snap->config.account) login = AiFacts::Login::SignedOut;
        const auto pronouns = pronouns_.find(snap->config.ai_name);
        state += member("ai", snap->config.ai_name) + member("model", snap->shown_model()) + member("effort", snap->shown_effort()) +
                 member("account_email", known == roster_account_records_.end() ? std::string() : known->email) +
                 member("login", login_code(login)) +
                 // The home's repository and the row's other directories have no source here yet: they are in the AI's
                 // row of the fleet's registry.
                 "\"identity\":{" + member("pronouns", pronouns == pronouns_.end() ? std::string() : pronouns->second) +
                 member("repository", {}) + "\"directories\":[" +
                 (snap->config.project_dir.empty() ? std::string() : jl::json_escape(snap->config.project_dir)) + "]}}]";
        return say(ask(starlark_.get(), "session_info", state));
    }

    // A child its harness did not name still counts.
    std::string runs;
    for (std::size_t i = 0; i < snap->child_labels.size() || i < snap->child_models.size(); ++i) {
        runs += std::string(i == 0 ? "" : ",") + "[" +
                jl::json_escape(i < snap->child_models.size() ? snap->child_models[i] : std::string()) + "," +
                jl::json_escape(i < snap->child_efforts.size() ? snap->child_efforts[i] : std::string()) + "]";
    }
    state += member("model", snap->config.model) + member("effort", snap->config.effort) + "\"own\":" +
             (snap->open_turn != 0 ? "1" : "0") + ",\"children\":" + std::to_string(snap->child_count) + ",\"runs\":[" + runs + "]}]";
    return say(ask(starlark_.get(), "agents_table", state));
}

}  // namespace nexus::app::engine
