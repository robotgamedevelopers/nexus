// nexus core, layer 7: durable record store, SHA-256 content addressing, and package placement over layer 1.
#include "supervisor/supervisor.h"

#include <cstdio>
#include <cerrno>
#include <cstdlib>

namespace nexus::core::supervisor {

using platform::Code;
using platform::Lock;
using platform::Status;
using platform::durable_make_directory;
using platform::durable_replace;
using platform::read_file;

namespace {

constexpr std::size_t kMaxAppBinaryBytes = std::size_t(256) << 20;
constexpr std::size_t kMaxHandoverBytes = std::size_t(2) << 20;
constexpr std::size_t kMaxRecordMetadataBytes = std::size_t(1) << 20;
constexpr std::size_t kMaxRecordBytes = 2 * kMaxHandoverBytes + kMaxRecordMetadataBytes;
constexpr std::size_t kMaxManifestBytes = 4096;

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

std::string hex_encode(const std::uint8_t* data, std::size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(digits[(data[i] >> 4) & 0xf]);
        out.push_back(digits[data[i] & 0xf]);
    }
    return out;
}

std::string hex_encode_str(const std::string& s) {
    return hex_encode(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool hex_decode(const std::string& hex, std::vector<std::uint8_t>& out) {
    if (hex == "-") {
        out.clear();
        return true;
    }
    if (hex.size() % 2 != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = hex_nibble(hex[i]);
        int lo = hex_nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool hex_decode_str(const std::string& hex, std::string& out) {
    std::vector<std::uint8_t> bytes;
    if (!hex_decode(hex, bytes)) return false;
    out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return true;
}

class Sha256 {
public:
    Sha256() = default;

    void update(const void* data, std::size_t len) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < len; ++i) {
            buf_[buf_len_++] = p[i];
            total_bits_ += 8;
            if (buf_len_ == 64) {
                compress();
                buf_len_ = 0;
            }
        }
    }

    void update_u32(std::uint32_t v) {
        std::uint8_t b[4] = {
            static_cast<std::uint8_t>((v >> 24) & 0xff),
            static_cast<std::uint8_t>((v >> 16) & 0xff),
            static_cast<std::uint8_t>((v >> 8) & 0xff),
            static_cast<std::uint8_t>(v & 0xff),
        };
        update(b, 4);
    }

    void update_len_bytes(const std::string& s) {
        update_u32(static_cast<std::uint32_t>(s.size()));
        if (!s.empty()) update(s.data(), s.size());
    }

    std::string digest_hex() {
        buf_[buf_len_++] = 0x80;
        if (buf_len_ > 56) {
            while (buf_len_ < 64) buf_[buf_len_++] = 0;
            compress();
            buf_len_ = 0;
        }
        while (buf_len_ < 56) buf_[buf_len_++] = 0;
        for (int i = 7; i >= 0; --i) {
            buf_[buf_len_++] = static_cast<std::uint8_t>((total_bits_ >> (i * 8)) & 0xff);
        }
        compress();
        std::uint8_t out[32];
        for (int i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<std::uint8_t>((h_[i] >> 24) & 0xff);
            out[i * 4 + 1] = static_cast<std::uint8_t>((h_[i] >> 16) & 0xff);
            out[i * 4 + 2] = static_cast<std::uint8_t>((h_[i] >> 8) & 0xff);
            out[i * 4 + 3] = static_cast<std::uint8_t>(h_[i] & 0xff);
        }
        return hex_encode(out, sizeof(out));
    }

private:
    static std::uint32_t rotr(std::uint32_t x, std::uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void compress() {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t(buf_[i * 4]) << 24) | (std::uint32_t(buf_[i * 4 + 1]) << 16) |
                   (std::uint32_t(buf_[i * 4 + 2]) << 8) | std::uint32_t(buf_[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], hh = h_[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            std::uint32_t ch = (e & f) ^ ((~e) & g);
            std::uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t t2 = s0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h_[0] += a;
        h_[1] += b;
        h_[2] += c;
        h_[3] += d;
        h_[4] += e;
        h_[5] += f;
        h_[6] += g;
        h_[7] += hh;
    }

    std::uint32_t h_[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                           0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::uint8_t buf_[64]{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_bits_ = 0;
};

class DefaultVerifier : public PackageVerifier {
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
        return Status{};
    }
};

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

bool parse_i64(const std::string& s, std::int64_t& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') return false;
    out = static_cast<std::int64_t>(v);
    return true;
}

bool parse_u32(const std::string& s, std::uint32_t& out) {
    std::uint64_t v = 0;
    if (!parse_u64(s, v) || v > 0xffffffffull) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}

}  // namespace

PackageVerifier& default_verifier() {
    static DefaultVerifier v;
    return v;
}

bool valid_build_id(const std::string& id) {
    return id.size() >= 16 && id.size() <= 64 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string hash_package(const AppPackage& pkg) {
    Sha256 h;
    h.update_u32(pkg.schema.major);
    h.update_u32(pkg.schema.minor);
    h.update_len_bytes(pkg.server_bytes);
    h.update_len_bytes(pkg.window_bytes);
    return h.digest_hex();
}

FileRecordStore::FileRecordStore(std::string root) : root_(std::move(root)) {}

std::string FileRecordStore::app_dir(const std::string& build_id) const {
    return root_ + "/apps/" + build_id;
}

bool FileRecordStore::is_placed(const std::string& build_id) const {
    return valid_build_id(build_id) && exists(app_dir(build_id) + "/placed") &&
           exists(app_dir(build_id) + "/server") && exists(app_dir(build_id) + "/window") &&
           exists(app_dir(build_id) + "/manifest");
}

Status FileRecordStore::read_manifest_version(const std::string& build_id, SchemaVersion& out) const {
    if (!valid_build_id(build_id)) {
        return refuse(Code::invalid, "manifest " + build_id + ": invalid build id");
    }
    std::string text;
    Status s = read_file(app_dir(build_id) + "/manifest", kMaxManifestBytes, text);
    if (!s.ok()) return s;
    std::size_t start = 0;
    bool saw_header = false;
    bool saw_schema = false;
    while (start <= text.size()) {
        std::size_t nl = text.find('\n', start);
        std::string line = nl == std::string::npos ? text.substr(start) : text.substr(start, nl - start);
        if (!line.empty()) {
            std::vector<std::string> p = split_spaces(line);
            if (!saw_header) {
                if (p.size() != 1 || p[0] != "NXAPP1") {
                    return refuse(Code::invalid, "manifest " + build_id + ": bad header");
                }
                saw_header = true;
            } else if (p.size() == 3 && p[0] == "schema") {
                if (!parse_u32(p[1], out.major) || !parse_u32(p[2], out.minor)) {
                    return refuse(Code::invalid, "manifest " + build_id + ": invalid schema version");
                }
                saw_schema = true;
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return (saw_header && saw_schema)
               ? Status{}
               : refuse(Code::invalid, "manifest " + build_id + ": missing schema version");
}

Status FileRecordStore::load(SupervisorRecord& out) {
    out = SupervisorRecord{};
    const std::string path = root_ + "/supervisor/record";
    std::string text;
    Status s = read_file(path, kMaxRecordBytes, text);
    if (s.code == Code::not_found) return Status{};
    if (!s.ok()) return s;

    std::size_t start = 0;
    bool saw_header = false;
    while (start <= text.size()) {
        std::size_t nl = text.find('\n', start);
        std::string line = nl == std::string::npos ? text.substr(start) : text.substr(start, nl - start);
        if (!line.empty()) {
            std::vector<std::string> p = split_spaces(line);
            if (!saw_header) {
                if (p.size() != 1 || p[0] != "NXSUP1") {
                    return refuse(Code::invalid, "supervisor record " + path + ": bad header");
                }
                saw_header = true;
            } else if (p.size() == 2 && p[0] == "last_good") {
                if (p[1] != "-") {
                    if (!valid_build_id(p[1])) return refuse(Code::invalid, "supervisor record: bad last_good id");
                    out.last_good = p[1];
                }
            } else if (p.size() == 2 && p[0] == "probation") {
                if (p[1] != "-") {
                    if (!valid_build_id(p[1])) return refuse(Code::invalid, "supervisor record: bad probation id");
                    out.probation = p[1];
                }
            } else if (p.size() == 2 && p[0] == "rescue_build") {
                if (p[1] != "-") {
                    if (!valid_build_id(p[1])) return refuse(Code::invalid, "supervisor record: bad rescue_build id");
                    out.rescue_build = p[1];
                }
            } else if (p.size() == 2 && p[0] == "rescue_reason") {
                if (!hex_decode_str(p[1], out.rescue_reason)) {
                    return refuse(Code::invalid, "supervisor record: bad rescue_reason");
                }
            } else if (p.size() == 2 && p[0] == "next_frame_seq") {
                if (!parse_u64(p[1], out.next_frame_seq)) {
                    return refuse(Code::invalid, "supervisor record: bad next_frame_seq");
                }
            } else if (p.size() == 4 && p[0] == "shun") {
                ShunEntry e;
                e.id = p[1];
                if (!valid_build_id(e.id) || !parse_i64(p[2], e.at_ms) || !hex_decode_str(p[3], e.reason)) {
                    return refuse(Code::invalid, "supervisor record: bad shun entry");
                }
                out.shun.push_back(std::move(e));
            } else if (p.size() == 2 && p[0] == "held") {
                std::string hid;
                if (!hex_decode_str(p[1], hid)) return refuse(Code::invalid, "supervisor record: bad held id");
                out.held_ids.push_back(std::move(hid));
            } else if (p.size() == 2 && p[0] == "handover") {
                if (!hex_decode(p[1], out.handover)) return refuse(Code::invalid, "supervisor record: bad handover bytes");
            } else {
                return refuse(Code::invalid, "supervisor record: unknown record field");
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return saw_header ? Status{} : refuse(Code::invalid, "supervisor record " + path + ": empty file");
}

Status FileRecordStore::save(const SupervisorRecord& record) {
    if (record.handover.size() > kMaxHandoverBytes) {
        return refuse(Code::too_long, "supervisor save: handover bytes exceed limit");
    }

    std::string out = "NXSUP1\n";
    out += "last_good " + (record.last_good.empty() ? std::string("-") : record.last_good) + "\n";
    out += "probation " + (record.probation.empty() ? std::string("-") : record.probation) + "\n";
    out += "rescue_build " + (record.rescue_build.empty() ? std::string("-") : record.rescue_build) + "\n";
    out += "rescue_reason " + (record.rescue_reason.empty() ? std::string("-") : hex_encode_str(record.rescue_reason)) + "\n";
    out += "next_frame_seq " + std::to_string(record.next_frame_seq) + "\n";
    for (const ShunEntry& e : record.shun) {
        if (!valid_build_id(e.id)) return refuse(Code::invalid, "supervisor save: invalid shun build id");
        out += "shun " + e.id + " " + std::to_string(e.at_ms) + " " +
               (e.reason.empty() ? std::string("-") : hex_encode_str(e.reason)) + "\n";
    }
    for (const std::string& h : record.held_ids) {
        out += "held " + (h.empty() ? std::string("-") : hex_encode_str(h)) + "\n";
    }
    out += "handover " +
           (record.handover.empty() ? std::string("-") : hex_encode(record.handover.data(), record.handover.size())) +
           "\n";
    if (out.size() > kMaxRecordBytes) {
        return refuse(Code::too_long, "supervisor save: serialized record exceeds " + std::to_string(kMaxRecordBytes) + " bytes");
    }

    Status s = durable_make_directory(root_);
    if (!s.ok()) return s;
    const std::string sup_dir = root_ + "/supervisor";
    s = durable_make_directory(sup_dir);
    if (!s.ok()) return s;
    Lock lock;
    s = Lock::try_acquire(sup_dir + "/store.lock", lock);
    if (!s.ok()) return s;

    return durable_replace(sup_dir + "/record", out.data(), out.size());
}

Status place_package(const std::string& root, RecordStore& store, PackageVerifier& verifier, const AppPackage& pkg,
                     std::string& out_id) {
    if (pkg.server_bytes.size() > kMaxAppBinaryBytes || pkg.window_bytes.size() > kMaxAppBinaryBytes) {
        return refuse(Code::too_long, "place package: payload exceeds 256 MiB limit");
    }
    out_id = hash_package(pkg);
    Status s = verifier.verify(out_id, pkg);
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

    s = durable_make_directory(root);
    if (!s.ok()) return s;
    const std::string apps_root = root + "/apps";
    s = durable_make_directory(apps_root);
    if (!s.ok()) return s;

    Lock lock;
    s = Lock::try_acquire(apps_root + "/place.lock", lock);
    if (!s.ok()) return s;

    const std::string dir = apps_root + "/" + out_id;
    if (exists(dir + "/placed") && exists(dir + "/server") && exists(dir + "/window") && exists(dir + "/manifest")) {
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
    manifest += "schema " + std::to_string(pkg.schema.major) + " " + std::to_string(pkg.schema.minor) + "\n";
    manifest += "signature " + (pkg.signature.empty() ? std::string("-") : hex_encode_str(pkg.signature)) + "\n";
    s = durable_replace(dir + "/manifest", manifest.data(), manifest.size());
    if (!s.ok()) return s;

    const std::string marker = out_id + "\n";
    return durable_replace(dir + "/placed", marker.data(), marker.size());
}

}  // namespace nexus::core::supervisor
