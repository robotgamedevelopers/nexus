// nexus's own copy of Codex, fetched for this machine's platform and verified before it is kept, as v1 does
// (drivers/rpc/nexus_rpc/harness_fetch.py on rowan/harness-update-busy-fleet, functions codex and fetch_harness: the
// specification, read, never compiled). The updater of a Codex nexus holds in its own folder (vendor_update.h own_copy)
// runs it, through Ports::fetch, in place of `codex update`, which refuses such an install.
//
// Codex <version> (its newest without one): the GitHub release JSON for tag rust-v<version> (the latest without a
// version) must name that tag, and exactly one asset codex-<target>.tar.gz, at
// https://github.com/openai/codex/releases/download/..., with a `digest` of sha256:<64 hex>; the archive downloaded must
// have that SHA-256 (the checksum Codex's own installer holds its download to); the program is the one regular member
// codex-<target> (or ./codex-<target>) of the tar inside the gzip, read from memory, never extracted. It is placed at
// <harness-binaries>/codex-<version>-<os>-<arch>/codex: a copy already there with the same SHA-256 is kept as it is;
// otherwise it is written to a temporary file in that directory (O_EXCL, mode 0700, fsync) and renamed over it.
//
// All network goes through one port, Get (the real one runs /usr/bin/curl through the walled runner, off the engine's
// loop); every refusal is a Note, said by scripts/policy/vendor_updates.star. It BLOCKS: never on the engine's loop.

#pragma once

#include "vendor_update.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers::vendor_update {

// v1's bounds: no vendor program is a gigabyte (a body larger is refused, and so is a program that inflates past it);
// a release's JSON is at most 16 MiB; a fetch may take 300 s.
inline constexpr std::size_t kFetchLimit = std::size_t{1} << 30;
inline constexpr std::size_t kReleaseLimit = std::size_t{1} << 24;
inline constexpr int kFetchSeconds = 300;
inline constexpr std::string_view kCodexReleases = "https://api.github.com/repos/openai/codex/releases";
inline constexpr std::string_view kCodexDownloads = "https://github.com/openai/codex/releases/download/";

// The body at `url`, at most `limit` bytes (a larger one is refused, with why). Only https:// addresses are asked for.
using Get = std::function<bool(const std::string& url, std::size_t limit, std::string* body, Note* why)>;

// A platform in v1's words: os linux or macos, arch x86_64 or aarch64.
struct Platform {
    std::string os;
    std::string arch;
};
// This machine's, as it was built for; none (with why) where nexus fetches no vendor build.
std::optional<Platform> this_platform(Note* why);
// Codex's release target for a platform (v1's CODEX_TARGETS), or "".
std::string codex_target(const Platform& p);
// v1's VERSION: [0-9][0-9A-Za-z.-]{0,63}, whole.
bool fetch_version(std::string_view v);

struct Fetched {
    std::string version;   // the release's own version (the one asked for, or the newest)
    std::string program;   // the program's bytes
    std::string sha256;    // their SHA-256, lowercase hex
};
// Codex `version` (its newest when empty) for `p`, verified; nothing is written.
bool fetch_codex(const Platform& p, const std::string& version, const Get& get, Fetched* out, Note* why);

// `program` placed at `dir`/`name` (dir made, mode 0700, its parents as needed): a regular file there with the same
// SHA-256 is kept; otherwise a temporary file beside it is written whole and renamed over it. Its path in `path`.
bool place(const std::string& dir, const std::string& name, const std::string& program, const std::string& sha256,
           std::string* path, Note* why);

// The fetch and the place: Codex `version` (newest when empty) for `p` at <binaries>/codex-<version>-<os>-<arch>/codex.
bool fetch_and_place(const std::string& binaries, const Platform& p, const std::string& version, const Get& get,
                     std::string* placed, std::string* found, Note* why);

// The Ports::fetch of the server's harness updater: for Codex, fetch_and_place into `binaries` for this machine; any
// other harness is refused (nexus fetches only Codex here).
std::function<bool(const std::string& harness, const std::string& version, std::string* placed, Note* why)>
fetch_port(std::string binaries, Get get);

} // namespace nexus::app::drivers::vendor_update
