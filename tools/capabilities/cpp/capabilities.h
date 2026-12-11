// Standalone C++17 implementation of tools/capabilities:
// owner-only tool-grants ACL checks, ReadOwned, capability refusal/way-out formatting,
// nova-* -> nexus_* hint rewriting, and nova-registry.json loading.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus::capabilities {

// Returns true when `s` matches ^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$.
bool is_grant_identifier(std::string_view s);

// Returns true when `s` matches ^[A-Za-z_][A-Za-z0-9_]*$.
bool is_secret_name(std::string_view s);

// Checks <dir>/tool-grants (regular file, 0600/0400/0200/0000 owner-only perm&0077==0,
// owned by geteuid(), st_nlink == 1, <= 64 KiB, all non-comment lines valid 2-field rows)
// and returns true iff `(principal, capability)` is present.
bool granted(std::string_view dir, std::string_view principal, std::string_view capability);

struct ReadOwnedResult {
    bool ok = false;
    bool not_found = false;
    std::string data;
    std::string error;
};

// Reads a regular file (not a symlink) owned by geteuid() and writable by no one else
// (perm & 0022 == 0) up to `limit` bytes. Missing file sets `not_found = true`.
ReadOwnedResult read_owned(std::string_view path, std::size_t limit);

// Formats the common end of every capability refusal given to an AI.
std::string way_out(std::string_view how, std::string_view what);

// Formats the one-line refusal for a missing capability in <dir>/tool-grants.
std::string refusal(std::string_view dir, std::string_view principal, std::string_view capability);

// Rewrites `next:` / `run:` nova-(sprint|sandbox|fleet|config) hints to nexus_* calls.
std::string nexus_hints(std::string_view text);

// Maps `nova-<family> <rest>` to its nexus_* tool call, returning false if unmappable.
bool hint_call(std::string_view family, std::string_view rest, std::string& out);

struct Registry {
    std::string dsn;
    std::string password_secret;
};

// Default fleet registry when <server_dir>/nova-registry.json does not exist.
Registry default_registry();

struct ReadRegistryResult {
    bool ok = false;
    Registry registry;
    std::string error;
};

// Reads <server_dir>/nova-registry.json via read_owned (64 KiB limit), or default_registry() if absent.
ReadRegistryResult read_registry(std::string_view server_dir);

// Shell wrapper passing the registry secret as NOVA_PG_PASSWORD and unsetting the source variable.
std::string password_script(const Registry& r);

}  // namespace nexus::capabilities
