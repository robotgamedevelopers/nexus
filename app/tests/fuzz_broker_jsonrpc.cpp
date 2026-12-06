// LibFuzzer target exercising A7 MCP JSON-RPC parser, caller binding, secret redaction, R241/R242, and framing.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/traits.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

using namespace nexus::app::broker;

class FuzzVaultPrompt final : public VaultPromptHost {
public:
    VaultPromptAnswer prompt_secret(const VaultPromptRequest& req) override {
        VaultPromptAnswer a;
        if (req.key_name == "CANCEL_KEY") {
            a.outcome = VaultPromptOutcome::Cancelled;
            return a;
        }
        if (req.key_name == "FAIL_KEY") {
            a.outcome = VaultPromptOutcome::Refused;
            a.reason = "error with FUZZ_SECRET_SENTINEL_123 inside";
            a.secret_value = "FUZZ_SECRET_SENTINEL_123";
            return a;
        }
        a.outcome = VaultPromptOutcome::Stored;
        a.secret_value = "FUZZ_SECRET_SENTINEL_123";
        return a;
    }
};

class FuzzVaultStore final : public VaultSecretStore {
public:
    bool write_secret(std::string_view, std::string_view, std::string_view, std::string&) override {
        return true;
    }
};

class FuzzSessionHost final : public SessionManagerHost {
public:
    SessionOpenResult open_secondary_session(const SessionOpenRequest& req) override {
        SessionOpenResult r;
        r.ok = !req.focus_steal && !req.auto_close_on_turn_end;
        r.session_id = "fuzz-sec-1";
        return r;
    }
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr) return 0;
    const std::string_view raw(reinterpret_cast<const char*>(data), size);

    JsonValue parsed;
    std::string why;
    (void)parse_json(raw, parsed, why, /*reject_duplicate_keys=*/true);

    FuzzVaultPrompt prompt;
    FuzzVaultStore store;
    FuzzSessionHost sess;
    BrokerConfig cfg;
    cfg.vault_prompt_host = &prompt;
    cfg.vault_store = &store;
    cfg.session_host = &sess;
    cfg.directory.raw_secrets_for_tests["SEED_SECRET"] = "FUZZ_SECRET_SENTINEL_123";

    McpServer srv(std::move(cfg));
    CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "mas-bandwidth";
    caller.is_admin = true;
    caller.session_id = "fuzz-sess";

    const std::string resp = srv.handle_json(caller, raw);
    if (resp.find("FUZZ_SECRET_SENTINEL_123") != std::string::npos) {
        __builtin_trap();
    }
    return 0;
}
