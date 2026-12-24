// nexus engine: the outbound tools' wiring (roadmap row 1.11, part 2b). nexus_mail runs as an async job, off the
// engine's loop, for the calling AI only (identity from its connection), on that AI's own mailbox as the credentials
// policy chooses it from nexus-config/credentials.json (scripts/policy/mail_credentials.star, v1's for_mail), with its
// password leased from the vault at the moment of use (app/outbound). nexus_discord and nexus_bsky run the same way.
//
// On the loop: the arguments are checked (v1's words), the file is read (owner-only, at most 1 MiB, as v1 read it) and
// the policy decides; then the job's worker runs the IMAP or SMTP sessions. With no TLS library linked the job ends
// in words that say so.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "app/broker/json.h"
#include "app/broker/traits.h"
#include "app/engine/engine.h"
#include "app/outbound/bsky.h"
#include "app/outbound/discord.h"
#include "app/outbound/mail.h"

namespace nexus::app::engine {

// Calls a Starlark function with JSON arguments and answers its JSON result (the engine's host, on the loop only).
using StarlarkCallFn =
    std::function<bool(const std::string& module, const std::string& fn, const std::string& args_json,
                       std::string& out_json, std::string& why)>;

struct OutboundTools {
    std::string credentials_path;  // <state_dir>/nexus-config/credentials.json
    StarlarkCallFn starlark;
    std::unique_ptr<outbound::TlsBackend> backend;  // null: no TLS library is linked (no_backend_why says so)
    std::string no_backend_why;
    std::unique_ptr<outbound::SecretSource> secrets;
    std::unique_ptr<outbound::AnswerRoom> room;  // every call's large answers share it; before the clients that use it
    std::shared_ptr<const outbound::MailClient> mail;  // null with backend
    std::shared_ptr<const outbound::DiscordClient> discord;  // null with backend
    std::shared_ptr<const outbound::BskyClient> bsky;  // null with backend
};

// The tools of a server whose state is in `state_dir`, its vault at <state_dir>/vault, opened with the wrapping-key store
// and the mas_owner the engine's own store has.
std::shared_ptr<OutboundTools> make_outbound_tools(const std::string& state_dir,
                                                   std::shared_ptr<vault::WrapKeyStore> wrap_store,
                                                   const std::string& mas_owner, StarlarkCallFn starlark);

// The async plan for an outbound tool's call (nexus_mail, nexus_discord, nexus_bsky), or nullopt for any other tool.
std::optional<AsyncMcpToolPlan> plan_outbound_tool(const std::shared_ptr<OutboundTools>& tools,
                                                   const broker::CallerContext& caller, const std::string& tool,
                                                   const broker::JsonValue& args);

// v1 parseMailRequestJson (src/server/mail_call.cpp): the arguments to a request, or why not in v1's words.
bool parse_mail_arguments(const broker::JsonValue& args, outbound::MailRequest& out, std::string& why);

// nexus_discord's arguments to a request, or why not in v1's words (v1 validateDiscordHouse).
bool parse_discord_arguments(const broker::JsonValue& args, outbound::DiscordRequest& out, std::string& why);

// v1 parseBskyRequestJson: nexus_bsky's arguments to a request, or why not in v1's words.
bool parse_bsky_arguments(const broker::JsonValue& args, outbound::BskyRequest& out, std::string& why);

// v1 readCredentialsFile: absent is present=false; a file not this login's only, or over 1 MiB, is refused.
bool read_credentials_file(const std::string& path, std::string& text, bool& present, std::string& why);

// `ai`'s own mailbox, as the policy chooses it from the file's text; false with why (v1's refusal words).
bool resolve_mail_account(const OutboundTools& tools, const std::string& ai, const std::string& file_text,
                          bool present, outbound::MailAccount& out, std::string& why);

// `ai`'s own Discord bot, the same way.
bool resolve_discord_account(const OutboundTools& tools, const std::string& ai, const std::string& file_text,
                             bool present, outbound::DiscordAccount& out, std::string& why);

// `ai`'s own Bluesky account, the same way.
bool resolve_bsky_account(const OutboundTools& tools, const std::string& ai, const std::string& file_text,
                          bool present, outbound::BskyAccount& out, std::string& why);

}  // namespace nexus::app::engine
