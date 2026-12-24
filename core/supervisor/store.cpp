// nexus core, layer 7: durable record store over layer 3 (good_ring, ballast, ping-pong slots),
// SHA-256 content addressing, hybrid ML-DSA-65 + Ed25519 manifest verification, and automatic apps/ GC.
#include "supervisor/supervisor.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "crypto/pq_sign.h"
#include "interface/interface.h"

namespace nexus::core::supervisor {

using platform::Code; using platform::Lock; using platform::Status; using platform::durable_make_directory; using platform::durable_replace; using platform::read_file;

namespace {

constexpr std::size_t kMaxAppBinaryBytes = std::size_t(256) << 20; constexpr std::size_t kMaxManifestBytes = 32768;

Status refuse(Code code, const std::string& what) { return {code, 0, what}; }
bool exists(const std::string& path) { std::string b; Status s = read_file(path, 0, b); return s.ok() || s.code == Code::too_long; }

std::vector<std::string> split_spaces(const std::string& line) { std::vector<std::string> parts; for (std::size_t pos = 0; pos < line.size();) {
        std::size_t sp = line.find(' ', pos);
        if (sp == std::string::npos) { parts.push_back(line.substr(pos)); break; }
        parts.push_back(line.substr(pos, sp - pos)); pos = sp + 1; } return parts; }

bool parse_u64(const std::string& s, std::uint64_t& out) { if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false;
    errno = 0; char* end = nullptr; unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (errno == ERANGE || end == nullptr || *end != '\0') return false;
    out = static_cast<std::uint64_t>(v); return true; }
bool parse_u32(const std::string& s, std::uint32_t& out) { std::uint64_t v = 0; if (!parse_u64(s, v) || v > 0xffffffffull) return false; out = static_cast<std::uint32_t>(v); return true; }

void push_be32(std::vector<std::uint8_t>& buf, std::uint32_t v) { const std::uint8_t b[4] = {static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)}; buf.insert(buf.end(), b, b + 4); }
void push_be64(std::vector<std::uint8_t>& buf, std::uint64_t v) { std::uint8_t b[8]; for (int i = 0; i < 8; ++i) b[i] = static_cast<std::uint8_t>(v >> ((7 - i) * 8)); buf.insert(buf.end(), b, b + 8); }
void push_len_bytes(std::vector<std::uint8_t>& buf, const std::string& s) { push_be32(buf, static_cast<std::uint32_t>(s.size()));
    buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(s.data()), reinterpret_cast<const std::uint8_t*>(s.data()) + s.size()); }

crypto::Bytes package_signing_payload(const std::string& content_hash, const AppPackage& pkg) {
    const auto srv_sha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.server_bytes.data()), pkg.server_bytes.size());
    const auto win_sha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.window_bytes.data()), pkg.window_bytes.size());
    return crypto::build_app_signing_payload(content_hash, pkg.schema.major, pkg.schema.minor, pkg.min_readable_state_epoch, pkg.current_state_epoch, srv_sha, win_sha); }

class HybridPackageVerifier : public PackageVerifier { public: Status verify(const std::string& content_hash, const AppPackage& pkg) override {
        if (!valid_build_id(content_hash)) return refuse(Code::invalid, "verify package: invalid content hash");
        if (pkg.server_bytes.empty() || pkg.window_bytes.empty()) return refuse(Code::invalid, "verify package " + content_hash + ": server or window payload is empty");
        if (pkg.schema.major == 0) return refuse(Code::invalid, "verify package " + content_hash + ": schema major must be >= 1");
        if (pkg.min_readable_state_epoch > pkg.current_state_epoch) return refuse(Code::invalid, "verify package " + content_hash + ": inverted state_epoch");
        if (pkg.signature.empty() || pkg.signature == "-") return refuse(Code::invalid, "verify package " + content_hash + ": unsigned package refused");
        return Status{}; } Status verify_for_root(const std::string& root, const std::string& content_hash, const AppPackage& pkg) override {
        Status s = verify(content_hash, pkg); if (!s.ok()) return s;
        std::vector<crypto::TrustedKey> keys;
        if (!(s = crypto::load_trusted_keys(root, keys)).ok()) return s;
        return crypto::verify_app_signature(keys, package_signing_payload(content_hash, pkg), pkg.signature); } };

record::BuildInfo make_build_info(const std::string& root, const std::string& id) { if (id.empty()) return {};
    return {id, root + "/apps/" + id, interface::kInterfaceMajor, interface::kInterfaceMinor, 0, 0}; }

bool is_held_placeholder(const record::HeldProcess& hp) {
    return hp.kind == "held" && hp.tag.empty() && hp.pid == 0 && hp.start_token == 0 &&
           hp.generation == 0 && hp.metadata.empty();
}

record::CoreRecord to_core_record(const std::string& root, const SupervisorRecord& s,
                                 const record::CoreRecord& existing) { record::CoreRecord r;
    r.last_good = make_build_info(root, s.last_good);
    for (const std::string& id : s.good_ring) if (!id.empty() && r.good_ring.size() < record::max_good_ring) r.good_ring.push_back(make_build_info(root, id));
    if (!r.last_good.id.empty() && r.good_ring.empty()) r.good_ring.push_back(r.last_good);
    if (!s.probation.empty()) { r.probation.active = true; r.probation.candidate = make_build_info(root, s.probation); r.probation.previous_last_good = s.last_good; }
    for (const ShunEntry& sh : s.shun) r.shun.push_back({sh.id, sh.reason, sh.at_ms, 1});
    for (const std::string& hid : s.held_ids) {
        if (hid.empty()) continue;
        const auto matches_id = [&](const record::HeldProcess& hp) { return hp.id == hid; };
        const auto current = std::find_if(existing.held_processes.begin(), existing.held_processes.end(), matches_id);
        if (current != existing.held_processes.end()) {
            r.held_processes.push_back(*current);
            continue;
        }
        const auto snapshot = std::find_if(s.held_processes.begin(), s.held_processes.end(), matches_id);
        // The held table owns managed rows. An absent row seen in a snapshot has been removed.
        if (snapshot != s.held_processes.end() && !is_held_placeholder(*snapshot)) continue;
        r.held_processes.push_back({hid, "held", "", 0, 0, 0, {}});
    }
    for (const auto& hp : existing.held_processes) {
        if (is_held_placeholder(hp)) continue;
        const auto present = std::any_of(r.held_processes.begin(), r.held_processes.end(),
                                         [&](const record::HeldProcess& row) { return row.id == hp.id; });
        if (!present) r.held_processes.push_back(hp);
    }
    if (!s.handover.empty()) { r.has_handover = true; r.handover = s.handover; }
    r.rescue_build = s.rescue_build; r.rescue_reason = s.rescue_reason;
    r.next_frame_seq = s.next_frame_seq == 0 ? 1 : s.next_frame_seq;
    return r; }

SupervisorRecord from_core_record(const record::CoreRecord& r) { SupervisorRecord s;
    s.last_good = r.last_good.id; for (const auto& g : r.good_ring) if (!g.id.empty() && s.good_ring.size() < kMaxGoodRing) s.good_ring.push_back(g.id);
    if (!s.last_good.empty() && s.good_ring.empty()) s.good_ring.push_back(s.last_good);
    if (r.probation.active) s.probation = r.probation.candidate.id;
    for (const auto& sh : r.shun) s.shun.push_back({sh.id, sh.reason, sh.at_ms});
    for (const auto& hp : r.held_processes) if (!hp.id.empty()) s.held_ids.push_back(hp.id);
    s.held_processes = r.held_processes;
    if (r.has_handover) s.handover = r.handover;
    s.rescue_build = r.rescue_build; s.rescue_reason = r.rescue_reason;
    s.next_frame_seq = r.next_frame_seq == 0 ? 1 : r.next_frame_seq;
    return s; }

std::uint64_t pack_held_state(const held::HeldRecord& r) { std::uint64_t v = static_cast<std::uint64_t>(r.state) & 0xffu;
    if (r.has_exit_status) { v |= (1ull << 8) | (r.exit_status.signaled ? (1ull << 9) : 0ull);
        v |= (static_cast<std::uint64_t>(static_cast<std::uint32_t>(r.exit_status.code)) << 16); } return v; } void unpack_held_state(std::uint64_t v, held::HeldRecord& r) {
    const auto st = static_cast<int>(v & 0xffu);
    r.state = (st >= 1 && st <= 4) ? static_cast<held::State>(st) : (r.pid > 0 ? held::State::running : held::State::lost);
    r.has_exit_status = (v & (1ull << 8)) != 0;
    if (r.has_exit_status) { r.exit_status.signaled = (v & (1ull << 9)) != 0; r.exit_status.code = static_cast<int>(static_cast<std::uint32_t>((v >> 16) & 0xffffffffull)); } }

}  // namespace

Status RecordHeldTable::load(held::HeldSnapshot& out) { out = held::HeldSnapshot{};
    record::CoreRecord rec;
    if (Status s = record::load(root_, rec, nullptr, true); !s.ok()) return s;
    std::string meta;
    if (read_file(root_ + "/held.meta", 256, meta).ok()) { while (!meta.empty() && (meta.back() == '\n' || meta.back() == '\r')) meta.pop_back();
        const auto parts = split_spaces(meta);
        if (parts.size() == 2) { (void)parse_u64(parts[0], out.next_id); (void)parse_u64(parts[1], out.last_core_epoch); } }
    for (const auto& hp : rec.held_processes) { held::HeldId hid = 0;
        if (!parse_u64(hp.id, hid) || hid == 0) continue;
        held::HeldRecord r;
        r.id = hid; r.core_epoch = hp.generation; r.token = hp.tag; r.pid = static_cast<std::int64_t>(hp.pid); r.kind = hp.kind;
        unpack_held_state(hp.start_token, r);
        out.records.push_back(std::move(r));
        if (hid >= out.next_id) out.next_id = hid + 1;
        if (hp.generation > out.last_core_epoch) out.last_core_epoch = hp.generation; }
    return Status{}; }

Status RecordHeldTable::save_meta(held::HeldId next_id, held::Epoch core_epoch) { if (Status s = durable_make_directory(root_); !s.ok()) return s;
    const std::string line = std::to_string(next_id) + " " + std::to_string(core_epoch) + "\n";
    return durable_replace(root_ + "/held.meta", line.data(), line.size()); }

Status RecordHeldTable::upsert(const held::HeldRecord& r) { record::HeldProcess hp{std::to_string(r.id), r.kind.empty() ? "held" : r.kind, r.token,
                           r.pid > 0 ? static_cast<std::uint64_t>(r.pid) : 0ull, pack_held_state(r), r.core_epoch, {}};
    return record::update(root_, [&](record::CoreRecord& rec) { return record::upsert_held(rec, hp); }); }

Status RecordHeldTable::remove(held::HeldId id) { return record::update(root_, [&](record::CoreRecord& rec) { Status s = record::remove_held(rec, std::to_string(id));
        return s.code == Code::not_found ? Status{} : s; }); }

void ManagerHeldHost::bind_pair_channel(PairId pair, platform::Handle conn) { channels_[pair] = std::move(conn); }

std::vector<std::string> ManagerHeldHost::list_held() const { std::vector<std::string> ids; for (const auto& info : mgr_.list())
        if (info.record.state == held::State::running || info.record.state == held::State::exited) ids.push_back(std::to_string(info.record.id));
    return ids; }

Status ManagerHeldHost::lend_to(PairId pair) { if (pair == 0) return refuse(Code::invalid, "ManagerHeldHost::lend_to: invalid pair 0");
    if (Status s = mgr_.poll_all(); !s.ok()) return s;
    staged_.insert(pair);
    return Status{}; }

Status ManagerHeldHost::activate(PairId pair) { if (staged_.count(pair) == 0) return refuse(Code::invalid, "ManagerHeldHost::activate: pair was not staged");
    held::Epoch ep = 0;
    if (Status s = mgr_.begin_app(ep); !s.ok()) return s;
    active_pair_ = pair;
    if (lender_) {
        for (const auto& info : mgr_.list()) {
            if (info.record.core_epoch != mgr_.core_epoch()) continue;
            if (info.record.state != held::State::running && info.record.state != held::State::exited) continue;
            if (Status ls = lender_(pair, info.record.id); !ls.ok()) return ls;
        }
        return Status{};
    }
    auto it = channels_.find(pair);
    if (it != channels_.end() && it->second.valid()) { for (const auto& info : mgr_.list()) { if (info.record.core_epoch != mgr_.core_epoch()) continue;
            if (info.record.state != held::State::running && info.record.state != held::State::exited) continue;
            held::LendResult lr;
            if (Status ls = mgr_.lend(info.record.id, it->second, lr); !ls.ok()) return ls; } }
    return Status{}; }

void ManagerHeldHost::revoke(PairId pair) { staged_.erase(pair); channels_.erase(pair);
    if (active_pair_ == pair) { active_pair_ = 0;
        if (mgr_.app_connected()) (void)mgr_.disconnect_app(); } }

const char* application_library_name() {
#if defined(__APPLE__)
    return "application.dylib";
#elif defined(_WIN32)
    return "application.dll";
#else
    return "application.so";
#endif
}
const char* window_module_name() {
#if defined(_WIN32)
    return "application_window.dll";
#else
    return "application_window.so";  // CMake's MODULE suffix on macOS and Linux alike
#endif
}
PackageVerifier& default_verifier() { static HybridPackageVerifier v; return v; }
bool valid_build_id(const std::string& id) { return id.size() >= 16 && id.size() <= 64 && id.find_first_not_of("0123456789abcdef") == std::string::npos; }

std::string hash_package(const AppPackage& pkg) { std::vector<std::uint8_t> buf; buf.reserve(32 + pkg.server_bytes.size() + pkg.window_bytes.size());
    push_be32(buf, pkg.schema.major); push_be32(buf, pkg.schema.minor); push_be64(buf, pkg.min_readable_state_epoch); push_be64(buf, pkg.current_state_epoch);
    push_len_bytes(buf, pkg.server_bytes); push_len_bytes(buf, pkg.window_bytes); const crypto::Bytes d = crypto::sha256(buf.data(), buf.size());
    return crypto::bytes_to_hex(d.data(), d.size()); }

FileRecordStore::FileRecordStore(std::string root, record::SurvivalOptions survival, bool init_slots) : root_(std::move(root)), survival_(survival), init_slots_(init_slots) {}

Status FileRecordStore::init_survival() { return record::init_survival_storage(root_, survival_); }
Status FileRecordStore::release_ballast(bool* released) { return record::release_ballast(root_, released); }
std::string FileRecordStore::app_dir(const std::string& build_id) const { return root_ + "/apps/" + build_id; }

bool RecordStore::build_placed(const std::string&, const std::string&) const { return false; }
Status RecordStore::read_build_manifest(const std::string&, const std::string&, SchemaVersion&) const {
    return refuse(Code::invalid, "RecordStore::read_build_manifest: unimplemented"); }
Status RecordStore::read_build_manifest_info(const std::string&, const std::string&, ManifestInfo&) const {
    return refuse(Code::invalid, "RecordStore::read_build_manifest_info: unimplemented"); }
Status RecordStore::verify_build_placed(const std::string&, const std::string&, PackageVerifier&) const {
    return refuse(Code::invalid, "RecordStore::verify_build_placed: unimplemented"); }

bool FileRecordStore::build_placed(const std::string& root, const std::string& build_id) const {
    return (root == root_) ? is_placed(build_id) : FileRecordStore(root).is_placed(build_id); }
Status FileRecordStore::read_build_manifest(const std::string& root, const std::string& build_id, SchemaVersion& out) const {
    return (root == root_) ? read_manifest_version(build_id, out) : FileRecordStore(root).read_manifest_version(build_id, out); }
Status FileRecordStore::read_build_manifest_info(const std::string& root, const std::string& build_id, ManifestInfo& out) const {
    return (root == root_) ? read_manifest_info(build_id, out) : FileRecordStore(root).read_manifest_info(build_id, out); }
Status FileRecordStore::verify_build_placed(const std::string& root, const std::string& build_id, PackageVerifier& verifier) const {
    return (root == root_) ? verify_placed_package(build_id, verifier) : FileRecordStore(root).verify_placed_package(build_id, verifier); }

bool FileRecordStore::is_placed(const std::string& build_id) const { const std::string dir = app_dir(build_id); std::string placed_bytes; ManifestInfo mf;
    return valid_build_id(build_id) && read_file(dir + "/placed", 128, placed_bytes).ok() && placed_bytes == build_id + "\n" &&
           (exists(dir + "/manifest.bin") ? exists(dir + "/" + application_library_name()) : (exists(dir + "/server") && exists(dir + "/window"))) &&
           read_manifest_info(build_id, mf).ok() && (mf.window_module_sha256.empty() || exists(dir + "/" + window_module_name())); }

Status FileRecordStore::read_manifest_info(const std::string& build_id, ManifestInfo& out) const { out = ManifestInfo{};
    if (!valid_build_id(build_id)) return refuse(Code::invalid, "manifest " + build_id + ": invalid build id");
    const std::string dir = app_dir(build_id), mpath = exists(dir + "/manifest.bin") ? (dir + "/manifest.bin") : (dir + "/manifest"); std::string text;
    if (Status s = read_file(mpath, kMaxManifestBytes, text); !s.ok()) return s;
    if (text.empty() || text.back() != '\n') return refuse(Code::invalid, "manifest " + build_id + ": truncated or missing newline");
    std::size_t start = 0;
    bool saw_header = false, saw_hash = false, saw_schema = false, saw_sig = false;
    while (start <= text.size()) { std::size_t nl = text.find('\n', start);
        std::string line = nl == std::string::npos ? text.substr(start) : text.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            std::vector<std::string> p = split_spaces(line);
            if (!saw_header) {
                if (p.size() != 1 || p[0] != "NXAPP1") return refuse(Code::invalid, "manifest " + build_id + ": bad header");
                saw_header = true;
            } else if (p.size() == 2 && p[0] == "hash") {
                if (p[1] != build_id) return refuse(Code::invalid, "manifest " + build_id + ": hash mismatch");
                saw_hash = true;
            } else if ((p.size() == 3 || p.size() == 4) && p[0] == "schema") {
                if (!parse_u32(p[1], out.schema.major) || !parse_u32(p[2], out.schema.minor)) return refuse(Code::invalid, "manifest " + build_id + ": invalid schema version");
                if (p.size() == 4) { if (!parse_u32(p[3], out.schema.min_minor)) return refuse(Code::invalid, "manifest " + build_id + ": invalid schema min_minor"); }
                else out.schema.min_minor = out.schema.minor;
                if (out.schema.min_minor > out.schema.minor) return refuse(Code::invalid, "manifest " + build_id + ": invalid schema version");
                saw_schema = true;
            } else if (p.size() == 3 && p[0] == "state_epoch") {
                if (!parse_u64(p[1], out.min_readable_state_epoch) || !parse_u64(p[2], out.current_state_epoch) || out.min_readable_state_epoch > out.current_state_epoch)
                    return refuse(Code::invalid, "manifest " + build_id + ": invalid state_epoch");
            } else if (p.size() == 3 && p[0] == "window") {
                // The window role's own module (row 4.3), beside the library: only in a unified application's manifest.bin.
                if (mpath != dir + "/manifest.bin" || !out.window_module_sha256.empty() || p[1] != window_module_name() ||
                    p[2].size() != 64 || p[2].find_first_not_of("0123456789abcdef") != std::string::npos)
                    return refuse(Code::invalid, "manifest " + build_id + ": invalid window module");
                out.window_module_sha256 = p[2];
            } else if (p.size() >= 2 && p[0] == "signature") {
                out.signature = line.substr(std::strlen("signature "));
                if (out.signature == "-") out.signature.clear();
                saw_sig = true;
            } else return refuse(Code::invalid, "manifest " + build_id + ": unknown field");
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return (saw_header && saw_hash && saw_schema && saw_sig) ? Status{} : refuse(Code::invalid, "manifest " + build_id + ": truncated manifest");
}

Status FileRecordStore::read_manifest_version(const std::string& build_id, SchemaVersion& out) const {
    ManifestInfo info; Status s = read_manifest_info(build_id, info);
    if (s.ok()) out = info.schema;
    return s;
}

Status FileRecordStore::load_placed_package(const std::string& build_id, AppPackage& out) const {
    out = AppPackage{}; ManifestInfo mf;
    Status s = read_manifest_info(build_id, mf); if (!s.ok()) return s;
    const std::string dir = app_dir(build_id);
    if (exists(dir + "/manifest.bin")) {
        if (!(s = read_file(dir + "/" + application_library_name(), kMaxAppBinaryBytes, out.server_bytes)).ok()) return s;
        if (mf.window_module_sha256.empty()) {
            out.window_bytes = out.server_bytes;
        } else {
            if (!(s = read_file(dir + "/" + window_module_name(), kMaxAppBinaryBytes, out.window_bytes)).ok()) return s;
            const std::string got = crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(out.window_bytes.data()), out.window_bytes.size());
            if (got != mf.window_module_sha256) return refuse(Code::invalid, "placed " + build_id + ": window module hash mismatch (got " + got + ")");
        }
    } else if (!(s = read_file(dir + "/server", kMaxAppBinaryBytes, out.server_bytes)).ok() ||
               !(s = read_file(dir + "/window", kMaxAppBinaryBytes, out.window_bytes)).ok()) return s;
    out.schema = mf.schema; out.min_readable_state_epoch = mf.min_readable_state_epoch;
    out.current_state_epoch = mf.current_state_epoch; out.signature = mf.signature;
    return Status{};
}

Status FileRecordStore::verify_placed_package(const std::string& build_id, PackageVerifier& verifier) const {
    AppPackage pkg;
    if (Status s = load_placed_package(build_id, pkg); !s.ok()) return s;
    const std::string computed = hash_package(pkg);
    if (computed != build_id) return refuse(Code::invalid, "verify placed " + build_id + ": content hash mismatch (got " + computed + ")");
    return verifier.verify_placed(root_, build_id, pkg);
}

Status FileRecordStore::load(SupervisorRecord& out) {
    out = SupervisorRecord{}; record::CoreRecord rec; record::LoadInfo info;
    if (Status s = record::load(root_, rec, &info, true); !s.ok()) return s;
    if (info.found) out = from_core_record(rec);
    known_shuns_.clear();
    for (const auto& sh : out.shun) known_shuns_.insert(sh.id);
    return Status{};
}

Status FileRecordStore::save(const SupervisorRecord& record) {
    if (init_slots_) {
        record::StorageStatus st; Status is = record::inspect_storage(root_, st);
        if (!is.ok()) return is;
        if (!st.slots_present && !(is = init_survival()).ok()) return is;
    }
    record::WriteOptions opts;
    std::set<std::string> committed_shuns;
    Status s = record::update(root_, [&](record::CoreRecord& cur) {
        record::CoreRecord next = to_core_record(root_, record, cur);
        for (const auto& dsh : cur.shun) {
            if (known_shuns_.count(dsh.id) > 0 || dsh.id == next.last_good.id) continue;
            bool has = false;
            for (const auto& nsh : next.shun) if (nsh.id == dsh.id) { has = true; break; }
            if (!has) {
                next.shun.push_back(dsh);
                for (auto it = next.good_ring.begin(); it != next.good_ring.end();)
                    it = (it->id == dsh.id && dsh.id != next.last_good.id) ? next.good_ring.erase(it) : std::next(it);
            }
        }
        if (Status vs = record::validate(next); !vs.ok()) return vs;
        committed_shuns.clear();
        for (const auto& sh : next.shun) committed_shuns.insert(sh.id);
        cur = std::move(next);
        return Status{};
    }, opts);
    if (s.ok()) known_shuns_ = std::move(committed_shuns);
    return s;
}

namespace {
Status gc_apps_dir_all(const std::string& root, const std::vector<SupervisorRecord>& recs, const std::string& keep_extra) {
    const std::string apps_root = root + "/apps";
    std::vector<std::string> entries;
    Status s = platform::list_directory(apps_root, entries);
    if (s.code == Code::not_found) return Status{};
    if (!s.ok()) return s;
    // Read the pending swap before the claimed swap because the daemon renames it in that direction.
    std::set<std::string> queued_swaps;
    for (const char* queue_file : {"/swap.next", "/swap.inflight"}) {
        std::string queued;
        Status qs = read_file(root + queue_file, 256, queued);
        if (qs.code == Code::not_found) continue;
        if (!qs.ok()) return qs;
        while (!queued.empty() && (queued.back() == '\n' || queued.back() == '\r')) {
            queued.pop_back();
        }
        queued_swaps.insert(std::move(queued));
    }
    auto keep = [&](const std::string& name) {
        if (name == "place.lock" || name.rfind(".tmp", 0) == 0 ||
            (!keep_extra.empty() && name == keep_extra) ||
            queued_swaps.count(name) != 0) return true;
        for (const SupervisorRecord& rec : recs) {
            if (name == rec.last_good || name == rec.probation || name == rec.rescue_build) return true;
            for (const std::string& g : rec.good_ring) if (name == g) return true;
        }
        return false;
    };
    for (const std::string& name : entries) if (!keep(name)) { if (Status rs = platform::remove_tree(apps_root + "/" + name); !rs.ok()) return rs; }
    return Status{};
}
}  // namespace


Status place_impl(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg, std::string& out_id, bool single_lib) {
    // A unified application is one library for both roles; window bytes of their own are its window module (row 4.3).
    const bool window_module = single_lib && pkg.window_bytes != pkg.server_bytes;
    if (pkg.server_bytes.size() > kMaxAppBinaryBytes || pkg.window_bytes.size() > kMaxAppBinaryBytes) return refuse(Code::too_long, "place package: payload exceeds 256 MiB limit");
    if (pkg.min_readable_state_epoch > pkg.current_state_epoch) return refuse(Code::invalid, "place package: min_readable_state_epoch exceeds current_state_epoch");
    out_id = hash_package(pkg);
    Status s = verifier.verify_for_root(root, out_id, pkg); if (!s.ok()) return s;
    if (!(s = durable_make_directory(root)).ok()) return s;
    const std::string apps_root = root + "/apps";
    if (!(s = durable_make_directory(apps_root)).ok()) return s;
    Lock lock;
    if (!(s = Lock::try_acquire(apps_root + "/place.lock", lock)).ok()) return s;
    SupervisorRecord rec;
    if (!(s = store.load(rec)).ok()) return s;
    for (const ShunEntry& e : rec.shun) if (e.id == out_id) return refuse(Code::invalid, "place " + out_id + ": build is shunned (" + (e.reason.empty() ? "unknown" : e.reason) + ")");
    std::vector<SupervisorRecord> retained{rec};
    std::vector<record::CoreRecord> disk_recs;
    if (!(s = record::load_all_recoverable(root, disk_recs)).ok()) return s;
    for (const record::CoreRecord& dr : disk_recs) {
        retained.push_back(from_core_record(dr));
        if (dr.probation.active && !dr.probation.previous_last_good.empty()) { SupervisorRecord prev; prev.last_good = dr.probation.previous_last_good; retained.push_back(std::move(prev)); }
    }
    if (!(s = gc_apps_dir_all(root, retained, out_id)).ok()) return s;
    const std::string dir = apps_root + "/" + out_id;
    const std::string manifest = "NXAPP1\nhash " + out_id + "\nschema " + std::to_string(pkg.schema.major) + " " + std::to_string(pkg.schema.minor) + " " +
                                 std::to_string(pkg.schema.min_minor) + "\nstate_epoch " + std::to_string(pkg.min_readable_state_epoch) + " " +
                                 std::to_string(pkg.current_state_epoch) + "\n" +
                                 (window_module ? std::string("window ") + window_module_name() + " " +
                                                      crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(pkg.window_bytes.data()), pkg.window_bytes.size()) + "\n"
                                                : std::string()) +
                                 "signature " + (pkg.signature.empty() ? std::string("-") : pkg.signature) + "\n";
    const std::string manifest_path = dir + (single_lib ? "/manifest.bin" : "/manifest");
    if (FileRecordStore fs_existing(root); fs_existing.is_placed(out_id)) {
        std::string existing_manifest;
        if (read_file(manifest_path, 65536, existing_manifest).ok() &&
            existing_manifest == manifest &&
            fs_existing.verify_placed_package(out_id, verifier).ok()) {
            return Status{};
        }
        if (!(s = durable_replace(manifest_path, manifest.data(), manifest.size())).ok()) return s;
        return fs_existing.verify_placed_package(out_id, verifier);
    }
    if (!(s = durable_make_directory(dir)).ok()) return s;
    if (single_lib) {
        if (!(s = durable_replace(dir + "/" + application_library_name(), pkg.server_bytes.data(), pkg.server_bytes.size(), true)).ok()) return s;
        if (window_module && !(s = durable_replace(dir + "/" + window_module_name(), pkg.window_bytes.data(), pkg.window_bytes.size(), true)).ok()) return s;
    } else if (!(s = durable_replace(dir + "/server", pkg.server_bytes.data(), pkg.server_bytes.size(), true)).ok() ||
               !(s = durable_replace(dir + "/window", pkg.window_bytes.data(), pkg.window_bytes.size(), true)).ok()) return s;
    if (!(s = durable_replace(manifest_path, manifest.data(), manifest.size())).ok()) return s;
    const std::string marker = out_id + "\n";
    return durable_replace(dir + "/placed", marker.data(), marker.size());
}

Status place_package(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg, std::string& out_id) { return place_impl(root, store, verifier, pkg, out_id, false); }
Status place_application(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg, std::string& out_id) { return place_impl(root, store, verifier, pkg, out_id, true); }

}  // namespace nexus::core::supervisor
