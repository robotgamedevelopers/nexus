// Roadmap 3.4: a broken script at boot starts the server on the last good Starlark bundle, kept in the store.
//
// "Good" means the bundle compiled under the game tree's limits and passed its own self-checks: StarlarkHost answered
// ok when it went live. A bundle is recorded as good only after the open that put it live succeeded (opened(), then
// keep()), or after a live reload put it live on an open server (reloaded(), then keep()): never before.
//
// The kept bundle is one A2 store record (kind kLastGoodKind, key kLastGoodKey), written in one transaction: a magic,
// its format version, the SHA-256 of its body, and the body: the scripts tree's root and the modules. A crash during
// the write leaves the record that was there before, whole (the store commits a transaction as one journal batch); a
// record whose hash is not its own body's is refused by name and never goes live.
//
// The state machine (source: none, disk or kept; the pending candidate; what boot told) is
// app/engine/models/EngineLastGood.tla, bound to this class by app/tests/engine_last_good_walk.cpp.
#pragma once

#include "app/starlark/starlark.h"
#include "app/store/store.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::engine {

inline constexpr const char* kLastGoodKind = "starlark.last_good";
inline constexpr const char* kLastGoodKey = "bundle";
// Format 2 records the scripts tree's root (format 1 had none and is refused, by name).
inline constexpr std::uint32_t kLastGoodFormat = 2;

// What the person is told when the server starts on the kept bundle is the kept bundle's own words: this function of
// it, called with the facts (a JSON object: disk_error, kept_sha256, modules). A bundle that went live has compiled and
// passed its checks, so it can draw them while the tree on disk cannot. A kept bundle without the function (kept by an
// older build) leaves the notice empty, and the facts are said as data only.
inline constexpr const char* kLastGoodNoticeModule = "scripts/views/boot_notice.star";
inline constexpr const char* kLastGoodNoticeFn = "kept_bundle_notice";

struct KeptBundle {
    std::uint32_t format = 0;
    std::string root;    // the scripts tree it was kept from (canonical_game_root)
    std::string sha256;  // lower-case hex, of the modules (modules_sha256)
    std::vector<starlark::ModuleSource> modules;
};

// The SHA-256 of a module list, in order, each name and source length-prefixed: equal lists, equal hashes.
[[nodiscard]] std::string modules_sha256(const std::vector<starlark::ModuleSource>& modules);
// The root as it is recorded and compared: made absolute and canonical where it exists, so one tree has one name.
[[nodiscard]] std::string canonical_game_root(const std::string& root);
// The record: a mark, the format, the SHA-256 of the body, and the body (the root, then the modules).
[[nodiscard]] store::Bytes encode_kept_bundle(const std::string& root,
                                              const std::vector<starlark::ModuleSource>& modules);
// Refuses, saying why: a record that is not one (magic), a format this build does not read, a short or long record, or
// a hash that is not its body's.
[[nodiscard]] bool decode_kept_bundle(const store::Bytes& value, KeptBundle& out, std::string& why);

// Where the live bundle came from: the tree on disk, the kept last good bundle, or the release's own scripts built into
// the server (app/engine/packaged_scripts.h).
enum class BundleSource { None, Disk, Kept, Packaged };
// What boot told: nothing (the tree on disk is live), that it started on the kept bundle, that it started on the
// packaged scripts, or that nothing could start (each refusal named).
enum class BootTold { Nothing, Kept, Packaged, NoKept };

// The packaged scripts, when the server carries them; empty when there are none.
using PackagedScripts = std::function<std::vector<starlark::ModuleSource>()>;

[[nodiscard]] const char* bundle_source_name(BundleSource s) noexcept;
[[nodiscard]] const char* boot_told_name(BootTold t) noexcept;

// Test seams for the model's trace walk, each a reversed witness made real; never set in production.
struct LastGoodFaults {
    bool no_fallback = false;      // a refused tree at boot leaves nothing live although a kept bundle exists
    bool keep_before_open = false; // keep() writes the candidate before opened()
    bool no_packaged = false;      // the packaged scripts are never started on
};

class LastGoodBundle {
public:
    explicit LastGoodBundle(LastGoodFaults faults = {}, PackagedScripts packaged = {})
        : faults_(faults), packaged_(std::move(packaged)) {}

    LastGoodBundle(const LastGoodBundle&) = delete;
    LastGoodBundle& operator=(const LastGoodBundle&) = delete;

    // Opens the game tree at root on host. The tree on disk goes live when it is good, and is the candidate unless it
    // is the kept bundle already or has no modules (an empty or half-made scripts/ never replaces the last good). A
    // kept bundle recorded for another root is refused, by name, as if there were none.
    // When the tree on disk is refused, the kept bundle goes live, compiled and checked under the game tree's limits
    // (told() Kept); when there is no usable kept bundle, the packaged scripts this server carries do (told()
    // Packaged). Either way the answer is ok and its error is the refusal of the tree on disk. When all of them are
    // refused nothing is live: the answer is not ok, its error is the refusal of the tree on disk, told() is NoKept,
    // and kept_error() and packaged_error() name why.
    [[nodiscard]] starlark::ReloadResult boot(starlark::StarlarkHost& host, const store::Store& store,
                                              const std::string& root);
    // The open that ran boot() succeeded: from now on the candidate may be kept.
    void opened();
    // Back to before boot(): a new open starts here, so no earlier open's candidate is kept by it.
    void forget();
    // A live reload on an open server put this tree live from disk: it is the candidate (unless it is kept already or
    // has no modules),
    // and the tree on disk is no longer refused. False, and nothing changes, before opened().
    bool reloaded(std::vector<starlark::ModuleSource> modules);
    // Writes the candidate to the store as the kept bundle, in one transaction, and forgets it. Refused before
    // opened().
    // Ok with nothing to write. A failed write keeps the candidate pending and the kept bundle as it was.
    [[nodiscard]] store::Status keep(store::Store& store);

    [[nodiscard]] BundleSource source() const;
    [[nodiscard]] BootTold told() const;
    [[nodiscard]] bool booted() const;
    [[nodiscard]] bool is_opened() const;
    [[nodiscard]] bool has_pending() const;
    [[nodiscard]] std::string pending_sha256() const;
    [[nodiscard]] std::string live_sha256() const;
    [[nodiscard]] std::string kept_sha256() const;
    [[nodiscard]] std::string disk_error() const;
    [[nodiscard]] std::string kept_error() const;
    // Why the packaged scripts were not started on, when boot needed them and they were refused.
    [[nodiscard]] std::string packaged_error() const;
    // The kept bundle's own words for the person when the server started on it; empty otherwise.
    [[nodiscard]] std::string notice() const;
    // {"source":...,"told":...,"pending":bool,"root":...,"live_sha256":...,"kept_sha256":...,"disk_error":...,
    //  "kept_error":...,"notice":...}: the facts for starlark.status.
    [[nodiscard]] std::string status_json() const;

    // Reads the kept record: false with why ("no_kept_bundle", or the record's refusal) when there is none to use.
    [[nodiscard]] static bool read_kept(const store::Store& store, KeptBundle& out, std::string& why);

private:
    void forget_locked();

    const LastGoodFaults faults_;
    const PackagedScripts packaged_;
    mutable std::mutex mu_;
    bool booted_ = false;
    bool opened_ = false;
    BundleSource source_ = BundleSource::None;
    BootTold told_ = BootTold::Nothing;
    std::optional<std::vector<starlark::ModuleSource>> pending_;
    std::string pending_sha_;
    std::string live_sha_;
    std::string kept_sha_;
    std::string disk_error_;
    std::string kept_error_;
    std::string notice_;
    std::string root_;
    std::string packaged_error_;
};

}  // namespace nexus::app::engine
