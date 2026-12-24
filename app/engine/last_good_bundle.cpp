#include "app/engine/last_good_bundle.h"

#include "app/starlark/json_lite.h"
#include "core/crypto/pq_sign.h"

#include <filesystem>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

// "NXLG": a kept-bundle record, and nothing else.
constexpr std::uint8_t kMagic[4] = {'N', 'X', 'L', 'G'};
constexpr std::size_t kShaBytes = 32;

void write_modules(store::Writer& w, const std::vector<starlark::ModuleSource>& modules) {
    w.u32(static_cast<std::uint32_t>(modules.size()));
    for (const auto& m : modules) {
        w.str(m.name);
        w.str(m.source);
    }
}

std::string first_line(const std::string& s) {
    const std::size_t end = s.find_first_of("\r\n");
    return end == std::string::npos ? s : s.substr(0, end);
}

}  // namespace

std::string modules_sha256(const std::vector<starlark::ModuleSource>& modules) {
    store::Writer w;
    write_modules(w, modules);
    const store::Bytes& b = w.out();
    return core::crypto::sha256_hex(b.data(), b.size());
}

std::string canonical_game_root(const std::string& root) {
    std::error_code ec;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(std::filesystem::path(root), ec);
    return (ec ? std::filesystem::path(root) : canonical).lexically_normal().generic_string();
}

store::Bytes encode_kept_bundle(const std::string& root, const std::vector<starlark::ModuleSource>& modules) {
    store::Writer body;
    body.str(root);
    write_modules(body, modules);
    const store::Bytes sum = core::crypto::sha256(body.out().data(), body.out().size());
    store::Writer w;
    w.raw(store::ByteSpan(kMagic));
    w.u32(kLastGoodFormat);
    w.raw(store::ByteSpan(sum));
    w.raw(store::ByteSpan(body.out()));
    return w.take();
}

bool decode_kept_bundle(const store::Bytes& value, KeptBundle& out, std::string& why) {
    out = KeptBundle{};
    const std::size_t head = sizeof(kMagic) + 4 + kShaBytes;
    if (value.size() < head) {
        why = "the kept bundle record is too short to be one (" + std::to_string(value.size()) + " bytes)";
        return false;
    }
    for (std::size_t i = 0; i < sizeof(kMagic); ++i) {
        if (value[i] != kMagic[i]) {
            why = "the kept bundle record is not a kept bundle (no NXLG mark)";
            return false;
        }
    }
    store::Reader r(store::ByteSpan(value.data() + sizeof(kMagic), value.size() - sizeof(kMagic)));
    out.format = r.u32();
    if (out.format != kLastGoodFormat) {
        why = "the kept bundle record is format " + std::to_string(out.format) + ", which this build does not read";
        return false;
    }
    const std::uint8_t* stored_sum = value.data() + sizeof(kMagic) + 4;
    const std::uint8_t* body = stored_sum + kShaBytes;
    const std::size_t body_len = value.size() - head;
    if (core::crypto::bytes_to_hex(stored_sum, kShaBytes) != core::crypto::sha256_hex(body, body_len)) {
        why = "the kept bundle record's hash is not its content's: the record is damaged";
        return false;
    }
    store::Reader br(store::ByteSpan(body, body_len));
    out.root = br.str();
    const std::uint32_t count = br.u32();
    // Each module takes at least its two length words: a count the body cannot hold is refused before reserving.
    if (!br.ok() || count > br.remaining() / 8u) {
        why = "the kept bundle record's module count does not fit its content";
        return false;
    }
    out.modules.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        starlark::ModuleSource m;
        m.name = br.str();
        m.source = br.str();
        if (!br.ok()) {
            why = "the kept bundle record ends inside module " + std::to_string(i);
            out.modules.clear();
            return false;
        }
        out.modules.push_back(std::move(m));
    }
    if (!br.done()) {
        why = "the kept bundle record has bytes after its last module";
        out.modules.clear();
        return false;
    }
    out.sha256 = modules_sha256(out.modules);
    return true;
}

const char* bundle_source_name(BundleSource s) noexcept {
    switch (s) {
    case BundleSource::None:
        return "none";
    case BundleSource::Disk:
        return "disk";
    case BundleSource::Kept:
        return "kept";
    case BundleSource::Packaged:
        return "packaged";
    }
    return "none";
}

const char* boot_told_name(BootTold t) noexcept {
    switch (t) {
    case BootTold::Nothing:
        return "nothing";
    case BootTold::Kept:
        return "kept";
    case BootTold::Packaged:
        return "packaged";
    case BootTold::NoKept:
        return "no_kept";
    }
    return "nothing";
}

bool LastGoodBundle::read_kept(const store::Store& store, KeptBundle& out, std::string& why) {
    const auto record = store.get(kLastGoodKind, kLastGoodKey);
    if (!record) {
        why = "no_kept_bundle";
        return false;
    }
    return decode_kept_bundle(record->value, out, why);
}

void LastGoodBundle::forget_locked() {
    booted_ = false;
    opened_ = false;
    source_ = BundleSource::None;
    told_ = BootTold::Nothing;
    pending_.reset();
    pending_sha_.clear();
    live_sha_.clear();
    kept_sha_.clear();
    disk_error_.clear();
    kept_error_.clear();
    notice_.clear();
    root_.clear();
    packaged_error_.clear();
}

void LastGoodBundle::forget() {
    std::lock_guard<std::mutex> lock(mu_);
    forget_locked();
}

starlark::ReloadResult LastGoodBundle::boot(starlark::StarlarkHost& host, const store::Store& store,
                                            const std::string& root) {
    std::lock_guard<std::mutex> lock(mu_);
    forget_locked();
    booted_ = true;
    root_ = canonical_game_root(root);

    KeptBundle kept;
    std::string kept_why;
    bool have_kept = read_kept(store, kept, kept_why);
    // A state directory pointed at another scripts tree never starts on that tree's bundle.
    if (have_kept && kept.root != root_) {
        have_kept = false;
        kept_why = "the kept bundle is of another scripts tree (" + kept.root + "), not " + root_;
    }
    if (have_kept) kept_sha_ = kept.sha256;

    std::vector<starlark::ModuleSource> disk_modules;
    starlark::ReloadResult disk = host.load_game_tree(root, std::nullopt, &disk_modules);
    if (disk.ok) {
        source_ = BundleSource::Disk;
        live_sha_ = modules_sha256(disk_modules);
        // A tree with no modules (an empty or half-made scripts/) goes live but is never kept over the last good.
        if (!disk_modules.empty() && (!have_kept || live_sha_ != kept_sha_)) {
            pending_sha_ = live_sha_;
            pending_ = std::move(disk_modules);
        }
        return disk;
    }

    disk_error_ = disk.error;
    told_ = BootTold::NoKept;
    // The order: the tree on disk, then the kept bundle, then the release's own scripts built into the server.
    starlark::ReloadResult fallback;
    std::string fallback_sha;
    if (!have_kept || faults_.no_fallback) {
        kept_error_ = have_kept ? "no_fallback" : kept_why;
    } else {
        fallback = host.load_kept_game_tree(kept.modules);
        if (fallback.ok) {
            source_ = BundleSource::Kept;
            told_ = BootTold::Kept;
            fallback_sha = kept.sha256;
        } else {
            kept_error_ = "the kept bundle was refused: " + fallback.error;
        }
    }
    if (source_ == BundleSource::None && packaged_ && !faults_.no_packaged) {
        std::vector<starlark::ModuleSource> floor = packaged_();
        if (floor.empty()) {
            packaged_error_ = "this build carries no packaged scripts";
        } else {
            fallback = host.load_kept_game_tree(floor, std::nullopt, /*provisional=*/true);
            if (fallback.ok) {
                source_ = BundleSource::Packaged;
                told_ = BootTold::Packaged;
                fallback_sha = modules_sha256(floor);
            } else {
                packaged_error_ = "the packaged scripts were refused: " + fallback.error;
            }
        }
    }
    if (source_ == BundleSource::None) return disk;
    live_sha_ = fallback_sha;
    fallback.error = disk.error;

    const std::string fact = std::string("{\"from\":\"") + bundle_source_name(source_) +
                             "\",\"disk_error\":" + jl::json_escape(first_line(disk.error)) +
                             ",\"kept_error\":" + jl::json_escape(first_line(kept_error_)) +
                             ",\"sha256\":" + jl::json_escape(fallback_sha) +
                             ",\"modules\":" + std::to_string(fallback.module_count) + "}";
    const starlark::CallResult said = host.call(kLastGoodNoticeModule, kLastGoodNoticeFn, "[" + fact + "]");
    jl::JsonValue value;
    std::string parse_why;
    if (said.ok && jl::parse_json(said.result_json, value, parse_why)) {
        if (const auto* text = value.as_string()) notice_ = *text;
    }
    return fallback;
}

void LastGoodBundle::opened() {
    std::lock_guard<std::mutex> lock(mu_);
    if (booted_) opened_ = true;
}

bool LastGoodBundle::reloaded(std::vector<starlark::ModuleSource> modules) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!opened_) return false;
    source_ = BundleSource::Disk;
    told_ = BootTold::Nothing;
    disk_error_.clear();
    kept_error_.clear();
    packaged_error_.clear();
    notice_.clear();
    live_sha_ = modules_sha256(modules);
    if (!modules.empty() && live_sha_ != kept_sha_) {
        pending_sha_ = live_sha_;
        pending_ = std::move(modules);
    } else {
        pending_.reset();
        pending_sha_.clear();
    }
    return true;
}

store::Status LastGoodBundle::keep(store::Store& store) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!pending_) return store::Status::ok();
    if (!opened_ && !faults_.keep_before_open) {
        return store::Status::refused("the candidate bundle is kept only after the open that put it live succeeded");
    }
    store::Bytes value = encode_kept_bundle(root_, *pending_);
    const store::Status written = store.transact([&](store::Transaction& tx) {
        return tx.put(kLastGoodKind, kLastGoodKey, std::move(value));
    });
    if (!written.is_ok()) return written;
    kept_sha_ = pending_sha_;
    pending_.reset();
    pending_sha_.clear();
    return store::Status::ok();
}

BundleSource LastGoodBundle::source() const {
    std::lock_guard<std::mutex> lock(mu_);
    return source_;
}

BootTold LastGoodBundle::told() const {
    std::lock_guard<std::mutex> lock(mu_);
    return told_;
}

bool LastGoodBundle::booted() const {
    std::lock_guard<std::mutex> lock(mu_);
    return booted_;
}

bool LastGoodBundle::is_opened() const {
    std::lock_guard<std::mutex> lock(mu_);
    return opened_;
}

bool LastGoodBundle::has_pending() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pending_.has_value();
}

std::string LastGoodBundle::pending_sha256() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pending_sha_;
}

std::string LastGoodBundle::live_sha256() const {
    std::lock_guard<std::mutex> lock(mu_);
    return live_sha_;
}

std::string LastGoodBundle::kept_sha256() const {
    std::lock_guard<std::mutex> lock(mu_);
    return kept_sha_;
}

std::string LastGoodBundle::disk_error() const {
    std::lock_guard<std::mutex> lock(mu_);
    return disk_error_;
}

std::string LastGoodBundle::kept_error() const {
    std::lock_guard<std::mutex> lock(mu_);
    return kept_error_;
}

std::string LastGoodBundle::packaged_error() const {
    std::lock_guard<std::mutex> lock(mu_);
    return packaged_error_;
}

std::string LastGoodBundle::notice() const {
    std::lock_guard<std::mutex> lock(mu_);
    return notice_;
}

std::string LastGoodBundle::status_json() const {
    std::lock_guard<std::mutex> lock(mu_);
    return std::string("{\"source\":\"") + bundle_source_name(source_) + "\",\"told\":\"" + boot_told_name(told_) +
           "\",\"pending\":" + (pending_ ? "true" : "false") + ",\"root\":" + jl::json_escape(root_) +
           ",\"live_sha256\":" + jl::json_escape(live_sha_) +
           ",\"kept_sha256\":" + jl::json_escape(kept_sha_) + ",\"disk_error\":" + jl::json_escape(disk_error_) +
           ",\"kept_error\":" + jl::json_escape(kept_error_) +
           ",\"packaged_error\":" + jl::json_escape(packaged_error_) + ",\"notice\":" + jl::json_escape(notice_) + "}";
}

}  // namespace nexus::app::engine
