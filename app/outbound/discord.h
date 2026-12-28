// nexus application: nexus_discord's calls (roadmap row 1.11), as v1.0.80 made them (src/server/discord_call.cpp): the
// bot is checked first (GET /users/@me must say it is one), then the one action's request, each over HttpsClient, so
// hybrid post-quantum only, with the bot's token leased from the vault for each request and wiped after it. Answers and
// errors are v1's words. It blocks: it runs on a job's worker, never on the engine's loop.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "app/outbound/answer_room.h"
#include "app/outbound/outbound.h"

namespace nexus::app::outbound {

inline constexpr std::size_t kDiscordMaxTextChars = 2000;
inline constexpr std::size_t kDiscordMaxEmojiBytes = 128;
inline constexpr int kDiscordMaxLimit = 50;
inline constexpr std::uint64_t kDiscordTimeoutMs = 20000;            // v1's DEADLINE, over the whole call
inline constexpr std::size_t kDiscordMaxResponseBytes = 1u << 20;    // v1's MAX_RESP
inline constexpr const char* kDiscordDefaultApi = "https://discord.com/api/v10";
inline constexpr const char* kDiscordCrossAiRefusal =
    "Refused: nexus_discord uses only this AI's own server-held Discord bot credential; naming another AI or "
    "credential is not allowed.";

struct DiscordRequest {
    std::string action;  // guilds, channels, read, send, reply, react
    std::string guild_id, channel_id, message_id, text, emoji;
    int limit = 0;  // 0: not given
};

// The calling AI's own bot, as the credentials policy names it.
struct DiscordAccount {
    std::string seat;         // the AI's vault seat
    std::string secret_name;  // DISCORD_...
    std::string api = kDiscordDefaultApi;
};

struct DiscordAnswer {
    Outcome outcome = Outcome::failed;
    std::string text;   // when ok
    std::string error;  // otherwise; never the token
};

// v1 validateDiscordHouse: which fields each action takes and their bounds, in v1's words.
bool validate_discord_request(const DiscordRequest& req, std::string& why);

class DiscordClient {
public:
    // `room`: where a large answer waits its turn to be parsed.
    DiscordClient(TlsBackend& backend, SecretSource* secrets, ClockMsFn clock, AnswerRoom* room = nullptr)
        : backend_(backend), secrets_(secrets), clock_(std::move(clock)), room_(room) {}
    DiscordAnswer run(const DiscordAccount& account, const DiscordRequest& req, const std::atomic<bool>& cancel,
                      engine::JobPause* pause = nullptr) const;

private:
    TlsBackend& backend_;
    SecretSource* secrets_;
    ClockMsFn clock_;
    AnswerRoom* room_;
};

}  // namespace nexus::app::outbound
