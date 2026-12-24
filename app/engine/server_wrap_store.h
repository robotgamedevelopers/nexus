// The server's vault wrapping-key store for an engine about to open (t-sp-later-vault). Every engine that opens a
// real state directory goes through this: the server (run_unified_l6_side), nexus-engine self-check and ssp-server.
// The cutover's probe engine makes a file store of its own, removed with its state directory. Only tests build an
// EngineConfig with no store, and their vaults stay as they are.
#pragma once

#include "app/engine/engine.h"
#include "app/vault/include/nexus/vault/wrap_platform.h"

namespace nexus::app::engine {

// Gives cfg the server's store for cfg.state_dir (vault::make_server_wrap_key_store) unless it already has one.
// Refused, with the reason, when that store cannot be made; cfg is then unchanged.
[[nodiscard]] inline vault::Status give_server_wrap_store(EngineConfig& cfg) {
    if (cfg.vault_wrap_store) return vault::Status::success();
    std::shared_ptr<vault::WrapKeyStore> store;
    if (vault::Status ws = vault::make_server_wrap_key_store(cfg.state_dir, store); !ws.ok()) return ws;
    cfg.vault_wrap_store = std::move(store);
    return vault::Status::success();
}

}  // namespace nexus::app::engine
