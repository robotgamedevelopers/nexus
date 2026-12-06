// nexus core, layer 7: durable record store over layer 3 (good_ring, ballast, ping-pong slots),
// SHA-256 content addressing, hybrid ML-DSA-65 + Ed25519 manifest verification, and automatic apps/ GC.
#include "supervisor/supervisor.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "crypto/pq_sign.h"
#include "interface/interface.h"

namespace nexus::core::supervisor {

using platform::Code;
using platform::Lock;
using platform::Status;
using platform::durable_make_directory;
using platform::durable_replace;
using platform::read_file;

namespace {

constexpr std::size_t kMaxAppBinaryBytes = std::size_t(256) << 20;
constexpr std::size_t kMaxManifestBytes = 32768;

Status refuse(Code code, const std::string& what) {
    Status s;
    s.code = code;
    s.what = what;
    return s;
}

bool exists(const std::string& path) {
    std::string bytes;
    Status s = read_file(path, 0, bytes);
    return s.ok() || s.code == Code::too_long;
}

std::vector<std::string> split_spaces(const std::string& line) {
    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (pos < line.size()) {
        std::size_t sp = line.find(' ', pos);
        if (sp == std::string::npos) {
            parts.push_back(line.substr(pos));
            break;
        }
        parts.push_back(line.substr(pos, sp - pos));
        pos = sp + 1;
    }
    return parts;
}

bool parse_u64(const std::string& s, std::uint64_t& out) {
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false;
    errno = 0;
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (errno == ERANGE || end == nullptr || *end != '\0') return false;
    out = static_cast<std::uint64_t>(v);
    return true;
}

bool parse_u32(const std::string& s, std::uint32_t& out) {
    std::uint64_t v = 0;
    if (!parse_u64(s, v) || v > 0xffffffffull) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}

void push_be32(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>(v & 0xffu));
}

void push_be64(std::vector<std::uint8_t>& buf, std::uint64_t v) {
    for (int i = 7; i >= 0; --i) buf.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xffu));
}

void push_len_bytes(std::vector<std::uint8_t>& buf, const std::string& s) {
    push_be32(buf, static_cast<std::uint32_t>(s.size()));
    buf.insert(buf.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
               reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

crypto::Bytes package_signing_payload(const std::string& content_hash, const AppPackage& pkg) {
    const auto srv_sha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.server_bytes.data()),
                                        pkg.server_bytes.size());
    const auto win_sha = crypto::sha256(reinterpret_cast<const std::uint8_t*>(pkg.window_bytes.data()),
                                        pkg.window_bytes.size());
    return crypto::build_app_signing_payload(content_hash, pkg.schema.major, pkg.schema.minor,
                                             pkg.min_readable_state_epoch, pkg.current_state_epoch,
                                             srv_sha, win_sha);
}

class HybridPackageVerifier : public PackageVerifier {
public:
    Status verify(const std::string& content_hash, const AppPackage& pkg) override {
        if (!valid_build_id(content_hash)) {
            return refuse(Code::invalid, "verify package: invalid content hash");
        }
        if (pkg.server_bytes.empty() || pkg.window_bytes.empty()) {
            return refuse(Code::invalid, "verify package " + content_hash + ": server or window payload is empty");
        }
        if (pkg.schema.major == 0) {
            return refuse(Code::invalid, "verify package " + content_hash + ": schema major must be >= 1");
        }
        if (pkg.min_readable_state_epoch > pkg.current_state_epoch) {
            return refuse(Code::invalid, "verify package " + content_hash + ": inverted state_epoch");
        }
        if (pkg.signature.empty() || pkg.signature == "-") {
            return refuse(Code::invalid, "verify package " + content_hash + ": unsigned package refused");
        }
        return Status{};
    }

    Status verify_for_root(const std::string& root, const std::string& content_hash, const AppPackage& pkg) override {
        Status s = verify(content_hash, pkg);
        if (!s.ok()) return s;
        std::vector<crypto::TrustedKey> keys;
        s = crypto::load_trusted_keys(root, keys);
        if (!s.ok()) return s;
        const crypto::Bytes payload = package_signing_payload(content_hash, pkg);
        return crypto::verify_app_signature(keys, payload, pkg.signature);
    }
};

record::BuildInfo make_build_info(const std::string& root, const std::string& id) {
    if (id.empty()) return {};
    record::BuildInfo bi;
    bi.id = id;
    bi.path = root + "/apps/" + id;
    bi.iface_major = interface::kInterfaceMajor;
    bi.iface_minor = interface::kInterfaceMinor;
    return bi;
}

record::CoreRecord to_core_record(const std::string& root, const SupervisorRecord& s) {
    record::CoreRecord r;
    r.last_good = make_build_info(root, s.last_good);
    for (const std::string& id : s.good_ring) {
        if (!id.empty() && r.good_ring.size() < record::max_good_ring) r.good_ring.push_back(make_build_info(root, id));
    }
    if (!r.last_good.id.empty() && r.good_ring.empty()) r.good_ring.push_back(r.last_good);
    if (!s.probation.empty()) {
        r.probation.active = true;
        r.probation.candidate = make_build_info(root, s.probation);
        r.probation.previous_last_good = s.last_good;
    }
    for (const ShunEntry& sh : s.shun) {
        r.shun.push_back({sh.id, sh.reason, sh.at_ms, 1});
    }
    for (const std::string& hid : s.held_ids) {
        if (!hid.empty()) r.held_processes.push_back({hid, "held", "", 0, 0, 0, {}});
    }
    if (!s.handover.empty()) {
        r.has_handover = true;
        r.handover = s.handover;
    }
    r.rescue_build = s.rescue_build;
    r.rescue_reason = s.rescue_reason;
    r.next_frame_seq = s.next_frame_seq == 0 ? 1 : s.next_frame_seq;
    return r;
}

SupervisorRecord from_core_record(const record::CoreRecord& r) {
    SupervisorRecord s;
    s.last_good = r.last_good.id;
    for (const auto& g : r.good_ring) {
        if (!g.id.empty() && s.good_ring.size() < kMaxGoodRing) s.good_ring.push_back(g.id);
    }
    if (!s.last_good.empty() && s.good_ring.empty()) s.good_ring.push_back(s.last_good);
    if (r.probation.active) s.probation = r.probation.candidate.id;
    for (const auto& sh : r.shun) s.shun.push_back({sh.id, sh.reason, sh.at_ms});
    for (const auto& hp : r.held_processes) {
        if (!hp.id.empty()) s.held_ids.push_back(hp.id);
    }
    if (r.has_handover) s.handover = r.handover;
    s.rescue_build = r.rescue_build;
    s.rescue_reason = r.rescue_reason;
    s.next_frame_seq = r.next_frame_seq == 0 ? 1 : r.next_frame_seq;
    return s;
}

}  // namespace

PackageVerifier& default_verifier() {
    static HybridPackageVerifier v;
    return v;
}

bool valid_build_id(const std::string& id) {
    return id.size() >= 16 && id.size() <= 64 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string hash_package(const AppPackage& pkg) {
    std::vector<std::uint8_t> buf;
    buf.reserve(32 + pkg.server_bytes.size() + pkg.window_bytes.size());
    push_be32(buf, pkg.schema.major);
    push_be32(buf, pkg.schema.minor);
    push_be64(buf, pkg.min_readable_state_epoch);
    push_be64(buf, pkg.current_state_epoch);
    push_len_bytes(buf, pkg.server_bytes);
    push_len_bytes(buf, pkg.window_bytes);
    const crypto::Bytes d = crypto::sha256(buf.data(), buf.size());
    return crypto::bytes_to_hex(d.data(), d.size());
}

FileRecordStore::FileRecordStore(std::string root, record::SurvivalOptions survival, bool init_slots)
    : root_(std::move(root)), survival_(survival), init_slots_(init_slots) {}

Status FileRecordStore::init_survival() {
    return record::init_survival_storage(root_, survival_);
}

Status FileRecordStore::release_ballast(bool* released) {
    return record::release_ballast(root_, released);
}

std::string FileRecordStore::app_dir(const std::string& build_id) const {
    return root_ + "/apps/" + build_id;
}

bool RecordStore::build_placed(const std::string& root, const std::string& build_id) const {
    return FileRecordStore(root).is_placed(build_id);
}

Status RecordStore::read_build_manifest(const std::string& root, const std::string& build_id, SchemaVersion& out) const {
    return FileRecordStore(root).read_manifest_version(build_id, out);
}

bool FileRecordStore::build_placed(const std::string& root, const std::string& build_id) const {
    return (root == root_) ? is_placed(build_id) : FileRecordStore(root).is_placed(build_id);
}

Status FileRecordStore::read_build_manifest(const std::string& root, const std::string& build_id, SchemaVersion& out) const {
    return (root == root_) ? read_manifest_version(build_id, out) : FileRecordStore(root).read_manifest_version(build_id, out);
}

Status RecordStore::read_build_manifest_info(const std::string& root, const std::string& build_id,
                                             ManifestInfo& out) const {
    out = ManifestInfo{};
    out.min_readable_state_epoch = 1;
    out.current_state_epoch = 1;
    return read_build_manifest(root, build_id, out.schema);
}

Status RecordStore::verify_build_placed(const std::string&, const std::string&, PackageVerifier&) const {
    return Status{};
}

Status FileRecordStore::read_build_manifest_info(const std::string& root, const std::string& build_id,
                                                 ManifestInfo& out) const {
    return (root == root_) ? read_manifest_info(build_id, out)
                           : FileRecordStore(root).read_manifest_info(build_id, out);
}

Status FileRecordStore::verify_build_placed(const std::string& root, const std::string& build_id,
                                            PackageVerifier& verifier) const {
    return (root == root_) ? verify_placed_package(build_id, verifier)
                           : FileRecordStore(root).verify_placed_package(build_id, verifier);
}

bool FileRecordStore::is_placed(const std::string& build_id) const {
    std::string placed_bytes;
    SchemaVersion ignored;
    return valid_build_id(build_id) && read_file(app_dir(build_id) + "/placed", 128, placed_bytes).ok() &&
           placed_bytes == build_id + "\n" && exists(app_dir(build_id) + "/server") &&
           exists(app_dir(build_id) + "/window") && read_manifest_version(build_id, ignored).ok();
}

Status FileRecordStore::read_manifest_info(const std::string& build_id, ManifestInfo& out) const {
    out = ManifestInfo{};
    if (!valid_build_id(build_id)) {
        return refuse(Code::invalid, "manifest " + build_id + ": invalid build id");
    }
    std::string text;
    Status s = read_file(app_dir(build_id) + "/manifest", kMaxManifestBytes, text);
    if (!s.ok()) return s;
    if (text.empty() || text.back() != '\n') {
        return refuse(Code::invalid, "manifest " + build_id + ": truncated or missing newline");
    }
    std::size_t start = 0;
    bool saw_header = false, saw_hash = false, saw_schema = false, saw_sig = false;
    while (start <= text.size()) {
        std::size_t nl = text.find('\n', start);
        std::string line = nl == std::string::npos ? text.substr(start) : text.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            std::vector<std::string> p = split_spaces(line);
            if (!saw_header) {
                if (p.size() != 1 || p[0] != "NXAPP1") {
                    return refuse(Code::invalid, "manifest " + build_id + ": bad header");
                }
                saw_header = true;
            } else if (p.size() == 2 && p[0] == "hash") {
                if (p[1] != build_id) return refuse(Code::invalid, "manifest " + build_id + ": hash mismatch");
                saw_hash = true;
            } else if ((p.size() == 3 || p.size() == 4) && p[0] == "schema") {
                if (!parse_u32(p[1], out.schema.major) || !parse_u32(p[2], out.schema.minor)) {
                    return refuse(Code::invalid, "manifest " + build_id + ": invalid schema version");
                }
                if (p.size() == 4) {
                    if (!parse_u32(p[3], out.schema.min_minor)) {
                        return refuse(Code::invalid, "manifest " + build_id + ": invalid schema min_minor");
                    }
                } else {
                    out.schema.min_minor = out.schema.minor;
                }
                if (out.schema.min_minor > out.schema.minor) {
                    return refuse(Code::invalid, "manifest " + build_id + ": invalid schema version");
                }
                saw_schema = true;
            } else if (p.size() == 3 && p[0] == "state_epoch") {
                if (!parse_u64(p[1], out.min_readable_state_epoch) || !parse_u64(p[2], out.current_state_epoch) ||
                    out.min_readable_state_epoch > out.current_state_epoch) {
                    return refuse(Code::invalid, "manifest " + build_id + ": invalid state_epoch");
                }
            } else if (p.size() >= 2 && p[0] == "signature") {
                out.signature = line.substr(std::strlen("signature "));
                if (out.signature == "-") out.signature.clear();
                saw_sig = true;
            } else {
                return refuse(Code::invalid, "manifest " + build_id + ": unknown field");
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return (saw_header && saw_hash && saw_schema && saw_sig)
               ? Status{}
               : refuse(Code::invalid, "manifest " + build_id + ": truncated manifest");
}

Status FileRecordStore::read_manifest_version(const std::string& build_id, SchemaVersion& out) const {
    ManifestInfo info;
    Status s = read_manifest_info(build_id, info);
    if (s.ok()) out = info.schema;
    return s;
}

Status FileRecordStore::load_placed_package(const std::string& build_id, AppPackage& out) const {
    out = AppPackage{};
    ManifestInfo mf;
    Status s = read_manifest_info(build_id, mf);
    if (!s.ok()) return s;
    const std::string dir = app_dir(build_id);
    std::string srv, win;
    s = read_file(dir + "/server", kMaxAppBinaryBytes, srv);
    if (!s.ok()) return s;
    s = read_file(dir + "/window", kMaxAppBinaryBytes, win);
    if (!s.ok()) return s;
    out.schema = mf.schema;
    out.min_readable_state_epoch = mf.min_readable_state_epoch;
    out.current_state_epoch = mf.current_state_epoch;
    out.server_bytes = std::move(srv);
    out.window_bytes = std::move(win);
    out.signature = mf.signature;
    return Status{};
}

Status FileRecordStore::verify_placed_package(const std::string& build_id, PackageVerifier& verifier) const {
    AppPackage pkg;
    Status s = load_placed_package(build_id, pkg);
    if (!s.ok()) return s;
    const std::string computed = hash_package(pkg);
    if (computed != build_id) {
        return refuse(Code::invalid, "verify placed " + build_id + ": content hash mismatch (got " + computed + ")");
    }
    return verifier.verify_placed(root_, build_id, pkg);
}

Status FileRecordStore::load(SupervisorRecord& out) {
    out = SupervisorRecord{};
    record::CoreRecord rec;
    record::LoadInfo info;
    Status s = record::load(root_, rec, &info, true);
    if (!s.ok()) return s;
    if (info.found) out = from_core_record(rec);
    return Status{};
}

Status FileRecordStore::save(const SupervisorRecord& record) {
    if (init_slots_) {
        record::StorageStatus st;
        Status is = record::inspect_storage(root_, st);
        if (!is.ok()) return is;
        if (!st.slots_present) {
            is = init_survival();
            if (!is.ok()) return is;
        }
    }
    record::CoreRecord rec = to_core_record(root_, record);
    record::WriteOptions opts;
    opts.fd_reserve = fd_reserve_;
    return record::save(root_, rec, opts);
}

namespace {
Status gc_apps_dir_all(const std::string& root, const std::vector<SupervisorRecord>& recs,
                       const std::string& keep_extra) {
    const std::string apps_root = root + "/apps";
    std::vector<std::string> entries;
    Status s = platform::list_directory(apps_root, entries);
    if (s.code == Code::not_found) return Status{};
    if (!s.ok()) return s;
    auto keep = [&](const std::string& name) {
        if (name == "place.lock" || name.rfind(".tmp", 0) == 0 || (!keep_extra.empty() && name == keep_extra)) {
            return true;
        }
        for (const SupervisorRecord& rec : recs) {
            if (name == rec.last_good || name == rec.probation || name == rec.rescue_build) return true;
            for (const std::string& g : rec.good_ring) if (name == g) return true;
        }
        return false;
    };
    for (const std::string& name : entries) {
        if (!keep(name)) {
            Status rs = platform::remove_tree(apps_root + "/" + name);
            if (!rs.ok()) return rs;
        }
    }
    return Status{};
}
}  // namespace

Status gc_apps_dir(const std::string& root, const SupervisorRecord& rec, const std::string& keep_extra) {
    return gc_apps_dir_all(root, {rec}, keep_extra);
}

Status place_package(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg,
                     std::string& out_id) {
    if (pkg.server_bytes.size() > kMaxAppBinaryBytes || pkg.window_bytes.size() > kMaxAppBinaryBytes) {
        return refuse(Code::too_long, "place package: payload exceeds 256 MiB limit");
    }
    if (pkg.min_readable_state_epoch > pkg.current_state_epoch) {
        return refuse(Code::invalid, "place package: min_readable_state_epoch exceeds current_state_epoch");
    }
    out_id = hash_package(pkg);
    Status s = verifier.verify_for_root(root, out_id, pkg);
    if (!s.ok()) return s;

    s = durable_make_directory(root);
    if (!s.ok()) return s;
    const std::string apps_root = root + "/apps";
    s = durable_make_directory(apps_root);
    if (!s.ok()) return s;

    Lock lock;
    s = Lock::try_acquire(apps_root + "/place.lock", lock);
    if (!s.ok()) return s;

    SupervisorRecord rec;
    s = store.load(rec);
    if (!s.ok()) return s;
    for (const ShunEntry& e : rec.shun) {
        if (e.id == out_id) {
            return refuse(Code::invalid,
                          "place " + out_id + ": build is shunned (" + (e.reason.empty() ? "unknown" : e.reason) + ")");
        }
    }

    std::vector<SupervisorRecord> retained{rec};
    std::vector<record::CoreRecord> disk_recs;
    s = record::load_all_recoverable(root, disk_recs);
    if (!s.ok()) return s;
    for (const record::CoreRecord& dr : disk_recs) {
        retained.push_back(from_core_record(dr));
        if (dr.probation.active && !dr.probation.previous_last_good.empty()) {
            SupervisorRecord prev;
            prev.last_good = dr.probation.previous_last_good;
            retained.push_back(std::move(prev));
        }
    }

    // Automatic apps/ GC under place.lock retaining builds across all recoverable record generations.
    s = gc_apps_dir_all(root, retained, out_id);
    if (!s.ok()) return s;

    const std::string dir = apps_root + "/" + out_id;
    if (FileRecordStore(root).is_placed(out_id)) {
        return Status{};
    }

    s = durable_make_directory(dir);
    if (!s.ok()) return s;
    s = durable_replace(dir + "/server", pkg.server_bytes.data(), pkg.server_bytes.size(), true);
    if (!s.ok()) return s;
    s = durable_replace(dir + "/window", pkg.window_bytes.data(), pkg.window_bytes.size(), true);
    if (!s.ok()) return s;

    std::string manifest = "NXAPP1\n";
    manifest += "hash " + out_id + "\n";
    manifest += "schema " + std::to_string(pkg.schema.major) + " " + std::to_string(pkg.schema.minor) + " " +
                std::to_string(pkg.schema.min_minor) + "\n";
    manifest += "state_epoch " + std::to_string(pkg.min_readable_state_epoch) + " " +
                std::to_string(pkg.current_state_epoch) + "\n";
    manifest += "signature " + (pkg.signature.empty() ? std::string("-") : pkg.signature) + "\n";
    s = durable_replace(dir + "/manifest", manifest.data(), manifest.size());
    if (!s.ok()) return s;

    const std::string marker = out_id + "\n";
    return durable_replace(dir + "/placed", marker.data(), marker.size());
}

}  // namespace nexus::core::supervisor
