// Server-brokered Discord Bot REST v10 calls (`nexus_discord`, roadmap t-v1-discord-min).
//
// Each AI uses strictly its own Discord Bot token held in nova-secrets seat `nexus-server`, mapped from
// `nexus-config/credentials.json` via `decideCredential(op="discord")`. No AI process ever sees a token or can name
// another AI's credential. The server validates arguments in C++ before resolving credentials or spawning
// `nova-secrets exec --only <KEY> ... python3 -I -c ...`, enforces `/users/@me` (`bot: true`), disables redirects and
// mass-mention parsing, and frames read messages as untrusted external data.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#include "command.h"
#include "driver/protocol.h"
#include "server/credentials.h"

namespace nexus::server {

inline constexpr std::size_t kDiscordMaxTextChars = 2000;
inline constexpr std::size_t kDiscordMaxEmojiBytes = 128;
inline constexpr int kDiscordMaxLimit = 50;
inline constexpr int kDiscordDefaultLimit = 20;
inline constexpr int kDiscordCommandTimeoutSeconds = 25;
inline constexpr const char* kDiscordDefaultApi = "https://discord.com/api/v10";
inline constexpr const char* kDiscordCrossAiRefusal =
    "Refused: nexus_discord uses only this AI's own server-held Discord bot credential; naming another AI or "
    "credential is not allowed.";

// Where credentials, policy, nova-secrets and the command runner come from; `runner` and `apiBaseOverride` are seams
// for offline unit and loopback tests.
struct DiscordEnvironment {
    std::string credentialsPath;
    std::string bundlePath;
    std::string novaSecrets = "nova-secrets";
    std::string store;
    std::string keyFile;
    std::string seat = "nexus-server";
    std::string sops;
    std::string python = "python3";
    std::string apiBaseOverride;
    CommandRunner runner{};
    std::function<void(const std::string&)> log{};
};

// Validated request fields extracted from a `house` line whose action is `"discord"`.
struct DiscordCall {
    std::string action;     // guilds | channels | read | send | reply | react
    std::string guildId;
    std::string channelId;
    std::string messageId;
    std::string text;
    std::string emoji;
    int limit = kDiscordDefaultLimit;
};

// Checks `h` (a driver `house` line with action `"discord"`), refusing cross-AI selectors and invalid arguments before
// touching credentials or spawning anything.
bool validateDiscordHouse(const driver::House& h, DiscordCall& out, std::string& why);

// The embedded isolated Python REST v10 client executed via `nova-secrets exec` (exposed for command inspection and
// offline loopback tests).
std::string_view discordPythonScript();

// Builds the `nova-secrets exec --only <KEY> ... -- /bin/sh -c ... python3 -I -c <script> <payload>` invocation for an
// authorized `"discord"` `CredentialAnswer` and validated `DiscordCall`. Never embeds the token in argv.
bool discordCommand(const DiscordEnvironment& env, const CredentialAnswer& cred, const DiscordCall& call, Command& out,
                    std::string& why);

// Default server runtime paths for `discordCall`.
DiscordEnvironment defaultDiscordEnvironment(const std::string& serverDir, const std::string& home,
                                             const std::string& binDir);

// Executes one `nexus_discord` call for `ai`, returning a `BusResult` carrying the same nonce as `h`.
driver::BusResult discordCall(const DiscordEnvironment& env, const std::string& ai, const driver::House& h);

} // namespace nexus::server
