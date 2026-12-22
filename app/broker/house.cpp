#include "app/broker/house.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::house {

namespace {

// SHA-256 (FIPS 180-4), file-local so app/ does not compile src/server/sha256.cpp.
class Sha256 {
public:
    Sha256()
        : h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}
    void update(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        total_ += size;
        while (size > 0) {
            if (used_ == 0 && size >= 64) {
                block(p);
                p += 64;
                size -= 64;
                continue;
            }
            const std::size_t n = std::min(size, std::size_t(64) - used_);
            std::memcpy(buf_.data() + used_, p, n);
            used_ += n;
            p += n;
            size -= n;
            if (used_ == 64) {
                block(buf_.data());
                used_ = 0;
            }
        }
    }
    void update(const std::string& text) { update(text.data(), text.size()); }
    std::string hex() {
        static const char* const kHex = "0123456789abcdef";
        const std::uint64_t bits = total_ * 8;
        const std::uint8_t one = 0x80;
        update(&one, 1);
        const std::uint8_t zero = 0;
        while (used_ != 56) update(&zero, 1);
        std::uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = std::uint8_t(bits >> (56 - 8 * i));
        update(len, 8);
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i) {
            for (int s = 24; s >= 0; s -= 8) {
                const auto b = std::uint8_t(h_[static_cast<std::size_t>(i)] >> s);
                out.push_back(kHex[b >> 4]);
                out.push_back(kHex[b & 15]);
            }
        }
        return out;
    }

private:
    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const std::uint8_t* p) {
        static constexpr std::uint32_t kK[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t(p[4 * i]) << 24) | (std::uint32_t(p[4 * i + 1]) << 16) |
                   (std::uint32_t(p[4 * i + 2]) << 8) | std::uint32_t(p[4 * i + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], hh = h_[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = hh + s1 + ch + kK[i] + w[i];
            const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += hh;
    }
    std::array<std::uint32_t, 8> h_;
    std::array<std::uint8_t, 64> buf_{};
    std::size_t used_ = 0;
    std::uint64_t total_ = 0;
};

constexpr const char* kEdgesHeader = "nexus-house-edges 1";
constexpr const char* kAskedHeader = "nexus-house-asked 1";
constexpr const char* kStartedHeader = "nexus-house-started 1";
constexpr const char* kTurnsHeader = "nexus-house-turns 1";

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

std::string trim(std::string_view s) {
    std::size_t b = 0, e = s.size();
    while (b < e && isSpace(s[b])) ++b;
    while (e > b && isSpace(s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}

// At most `n` bytes of `s` on one line, cut at a whole character, "..." when cut.
std::string cut(std::string_view s, std::size_t n) {
    std::string one;
    for (char c : s) one += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    if (one.size() <= n) return one;
    std::size_t end = n;
    while (end > 0 && (static_cast<unsigned char>(one[end]) & 0xC0) == 0x80) --end;
    return one.substr(0, end) + "...";
}

std::uint64_t number(const std::map<std::string, std::string>& r, const char* key) {
    const auto it = r.find(key);
    if (it == r.end() || it->second.empty() || it->second.size() > 19 ||
        it->second.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return std::stoull(it->second);
}

std::string get(const std::map<std::string, std::string>& r, const char* key) {
    const auto it = r.find(key);
    return it == r.end() ? std::string() : it->second;
}

std::string shortBuild(const std::string& build) { return build.substr(0, 8); }

// "nexus 0.2.17, build 3f2a1b9c", or what is known of it.
std::string named(const std::string& version, const std::string& build) {
    if (build.empty()) return "a build run from a build tree";
    return (version.empty() ? std::string("nexus") : "nexus " + version) + ", build " + shortBuild(build);
}

bool validRound(const std::string& r) {
    if (r.size() < 10 || r.size() > 16) return false;
    for (std::size_t i = 0; i < r.size(); ++i) {
        const char c = r[i];
        if (i == 4 || i == 7 || i == 10) {
            if (c != '-') return false;
        } else if (c < '0' || c > '9') {
            return false;
        }
    }
    return r.size() != 11;
}

bool wholeText(const std::string& s) {
    for (unsigned char c : s)
        if (c == 0) return false;
    return true;
}

// A double-quoted string of a roadmap row starting at s[i] == '"': its text, with i past its closing quote.
std::string quoted(std::string_view s, std::size_t& i) {
    std::string out;
    for (++i; i < s.size() && s[i] != '"'; ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) ++i;
        out += s[i];
    }
    if (i < s.size()) ++i;
    return out;
}

std::string sexpText(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '"') out += '\'';
        else if (c == '\\') out += '/';
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    return out;
}

} // namespace

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default: out += c;
        }
    }
    return out;
}

std::string unescape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 == text.size()) {
            out += text[i];
            continue;
        }
        const char n = text[++i];
        out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
    }
    return out;
}

std::string recordLine(const Fields& fields) {
    std::string line;
    for (const auto& [key, value] : fields) {
        if (!line.empty()) line += '\t';
        line += key + "=" + escape(value);
    }
    return line + "\n";
}

std::map<std::string, std::string> parseRecord(std::string_view line) {
    std::map<std::string, std::string> out;
    std::size_t start = 0;
    while (start <= line.size()) {
        const std::size_t tab = line.find('\t', start);
        const std::string_view field = line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start);
        const std::size_t eq = field.find('=');
        if (eq != std::string_view::npos && eq > 0) out[std::string(field.substr(0, eq))] = unescape(field.substr(eq + 1));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return out;
}

std::vector<std::string_view> completeLines(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    for (std::size_t nl = text.find('\n'); nl != std::string_view::npos; nl = text.find('\n', start)) {
        lines.push_back(text.substr(start, nl - start));
        start = nl + 1;
    }
    return lines;
}

Source parseSource(std::string dir, std::string build, std::string_view facts, std::string_view fixedList,
                   std::string_view roadmap) {
    Source s;
    s.dir = std::move(dir);
    s.build = std::move(build);
    const std::string factsText = std::string(facts) + "\n", fixedText = std::string(fixedList) + "\n";
    for (std::string_view line : completeLines(factsText)) {
        const std::size_t sp = line.find(' ');
        if (sp == std::string_view::npos) continue;
        const std::string key(line.substr(0, sp)), value = trim(line.substr(sp + 1));
        if (key == "commit") s.commit = value;
        else if (key == "version") s.version = value;
        else if (key == "changes") s.uncommitted = value == "uncommitted";
        else if (key == "files" && !value.empty() && value.size() < 10 && value.find_first_not_of("0123456789") == std::string::npos)
            s.files = static_cast<std::size_t>(std::stoul(value));
    }
    for (std::string_view raw : completeLines(fixedText)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t sp = line.find_first_of(" \t");
        const std::string id = line.substr(0, sp);
        if (id.size() != 11 || id.rfind("re-", 0) != 0 || id.find_first_not_of("0123456789abcdef", 3) != std::string::npos)
            continue;
        s.fixed[id] = sp == std::string::npos ? std::string() : trim(line.substr(sp));
    }
    // The friends-asked tasks: (:id "t-fa-..." ... :title "..." ... :state :word)
    for (std::size_t at = roadmap.find("(:id \"t-fa-"); at != std::string_view::npos;
         at = roadmap.find("(:id \"t-fa-", at + 1)) {
        std::size_t i = at + 5;
        const std::string id = quoted(roadmap, i);
        const std::size_t end = roadmap.find("(:id ", i);
        const std::string_view row = roadmap.substr(i, end == std::string_view::npos ? std::string_view::npos : end - i);
        Row r;
        if (const std::size_t t = row.find(":title \""); t != std::string_view::npos) {
            std::size_t j = t + 7;
            r.title = quoted(row, j);
        }
        if (const std::size_t st = row.find(":state :"); st != std::string_view::npos) {
            std::size_t j = st + 8;
            while (j < row.size() && (std::isalnum(static_cast<unsigned char>(row[j])) || row[j] == '-')) r.state += row[j++];
        }
        s.rows[id] = r;
    }
    return s;
}

namespace {
bool readWhole(const std::string& path, std::string* text) {
#if !defined(_WIN32)

    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    text->clear();
    char buffer[64 * 1024];
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        text->append(buffer, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return true;
#else
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    text->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return static_cast<bool>(in) || in.eof();
#endif
}
} // namespace

Source readSource(const std::string& buildFolder, const std::string& build) {
    const std::string dir = buildFolder + "/drivers/source";
    std::string facts, fixed, roadmap;
    if (buildFolder.empty() || !readWhole(dir + "/NEXUS-SOURCE", &facts)) return parseSource({}, build, {}, {}, {});
    readWhole(dir + "/docs/rough-edges-fixed.txt", &fixed);
    readWhole(dir + "/docs/roadmap.sexp", &roadmap);
    return parseSource(dir, build, facts, fixed, roadmap);
}

std::string edgeId(std::string_view did, std::string_view happened) {
    const auto norm = [](std::string_view s) {
        std::string out;
        bool space = false;
        for (char c : s) {
            if (isSpace(c)) {
                space = !out.empty();
                continue;
            }
            if (space) out += ' ';
            space = false;
            out += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        }
        while (!out.empty() && out.back() == '.') out.pop_back();
        return out;
    };
    Sha256 h;
    h.update(norm(did) + "\n" + norm(happened));
    return "re-" + h.hex().substr(0, 8);
}

std::string utcMinute(std::uint64_t ms) {
    const std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M UTC", &tm);
    return buffer;
}

std::string utcDay(std::uint64_t ms) {
    return utcMinute(ms).substr(0, 10);
}

Disk posixDisk() {
#if !defined(_WIN32)

    Disk d;
    d.append = [](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
        const auto fail = [&](const std::string& what) {
            if (why) *why = what + " " + path + ": " + std::strerror(errno);
            return false;
        };
        // The directories, 0700, each made durable in its parent.
        for (std::size_t slash = path.find('/', 1); slash != std::string::npos; slash = path.find('/', slash + 1)) {
            const std::string sub = path.substr(0, slash);
            if (::mkdir(sub.c_str(), 0700) == 0) {
                const std::string parent = sub.substr(0, sub.rfind('/'));
                const int pfd = ::open(parent.empty() ? "/" : parent.c_str(), O_RDONLY | O_CLOEXEC);
                if (pfd >= 0) {
                    ::fsync(pfd);
                    ::close(pfd);
                }
            } else if (errno != EEXIST) {
                return fail("cannot make the directory for");
            }
        }
        struct stat st{};
        bool fresh = ::stat(path.c_str(), &st) != 0 || st.st_size == 0;
        const int fd = ::open(path.c_str(), O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return fail("cannot open");
        // A last line a crash cut (no newline) was never receipted: it goes, so that it is neither read as a record
        // nor made the head of this one.
        char last = '\n';
        if (!fresh && ::pread(fd, &last, 1, st.st_size - 1) == 1 && last != '\n') {
            off_t keep = st.st_size - 1;
            for (char c = 0; keep > 0 && ::pread(fd, &c, 1, keep - 1) == 1 && c != '\n';) --keep;
            if (::ftruncate(fd, keep) != 0) {
                ::close(fd);
                return fail("cannot cut the unfinished last line of");
            }
            // The cut line was the header itself (the first write, cut before its newline): the file is fresh again.
            fresh = keep == 0;
        }
        std::string all = fresh ? header + "\n" + text : text;
        const char* p = all.data();
        std::size_t left = all.size();
        while (left > 0) {
            const ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                ::close(fd);
                return fail("cannot write");
            }
            p += n;
            left -= static_cast<std::size_t>(n);
        }
        if (::fsync(fd) != 0) {
            ::close(fd);
            return fail("cannot make durable");
        }
        ::close(fd);
        if (fresh) {
            const std::string parent = path.substr(0, path.rfind('/'));
            const int pfd = ::open(parent.c_str(), O_RDONLY | O_CLOEXEC);
            if (pfd >= 0) {
                ::fsync(pfd);
                ::close(pfd);
            }
        }
        return true;
    };
    d.read = readWhole;
    d.list = [](const std::string& dir) {
        std::vector<std::string> names;
        DIR* d = ::opendir(dir.c_str());
        if (!d) return names;
        while (const dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name != "." && name != "..") names.push_back(name);
        }
        ::closedir(d);
        std::sort(names.begin(), names.end());
        return names;
    };
    return d;
#else
    namespace fs = std::filesystem;
    Disk d;
    d.append = [](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
        const auto fail = [&](const std::string& what) {
            if (why) *why = what + " " + path;
            return false;
        };
        std::error_code ec;
        const fs::path file(path);
        if (!file.parent_path().empty()) fs::create_directories(file.parent_path(), ec);
        if (ec) return fail("cannot make the directory for");
        std::string existing;
        {
            std::ifstream in(path, std::ios::binary);
            if (in) existing.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if (!existing.empty() && existing.back() != '\n') {
            const auto cut = existing.find_last_of('\n');
            existing.resize(cut == std::string::npos ? 0 : cut + 1);
        }
        const bool fresh = existing.empty();
        const std::string all = fresh ? header + "\n" + text : existing + text;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return fail("cannot open");
        out.write(all.data(), static_cast<std::streamsize>(all.size()));
        if (!out) return fail("cannot write");
        return true;
    };
    d.read = readWhole;
    d.list = [](const std::string& dir) {
        std::vector<std::string> names;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return names;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (ec) break;
            names.push_back(it->path().filename().string());
        }
        std::sort(names.begin(), names.end());
        return names;
    };
    return d;
#endif
}

House::House(std::string dir, Disk disk, Source running)
    : House([d = std::move(dir)] { return d; }, std::move(disk), std::move(running)) {}

House::House(std::function<std::string()> dir, Disk disk, Source running)
    : dir_(std::move(dir)), disk_(std::move(disk)), running_(std::move(running)) {}

bool House::write(const std::string& file, const char* header, const Fields& fields, std::string* why) {
    std::string problem;
    if (disk_.append(dir_() + "/" + file, header, recordLine(fields), &problem)) return true;
    trouble_ = problem;
    if (why) *why = problem;
    return false;
}

bool House::load(std::uint64_t now, std::string* why) {
    (void)now;
    const auto headed = [&](const std::string& text, const std::string& name, const char* header) {
        const std::string want = std::string(header).substr(0, std::string(header).rfind(' ') + 1);
        if (text.empty() || text.rfind(want, 0) == 0) return true;
        if (why) *why = dir_() + "/" + name + " does not start with \"" + want + "\": it is not this server's house file";
        return false;
    };
    std::string text;
    if (disk_.read(dir_() + "/edges", &text)) {
        if (!headed(text, "edges", kEdgesHeader)) return false;
        const auto lines = completeLines(text);
        for (std::size_t i = 1; i < lines.size(); ++i) {
            const auto r = parseRecord(lines[i]);
            const std::string kind = get(r, "kind"), id = get(r, "id");
            if (id.empty()) continue;
            if (kind == "report") {
                Edge& e = edges_[id];
                e.id = id;
                e.reports.push_back({get(r, "ai"), get(r, "harness"), get(r, "build"), get(r, "version"), get(r, "often"),
                                     number(r, "at"), get(r, "did"), get(r, "happened"), get(r, "expected")});
            } else if (kind == "fixed") {
                const auto e = edges_.find(id);
                if (e != edges_.end() && e->second.fixedBuild.empty()) {
                    e->second.fixedBuild = get(r, "build");
                    e->second.fixedVersion = get(r, "version");
                    e->second.fixedLine = get(r, "line");
                    e->second.fixedAt = number(r, "at");
                }
            } else if (kind == "told") {
                const auto e = edges_.find(id);
                if (e != edges_.end()) e->second.told.insert(get(r, "ai"));
            }
        }
    }
    if (disk_.read(dir_() + "/asked/started", &text)) {
        const auto lines = completeLines(text);
        for (std::size_t i = 1; i < lines.size() && started_ == 0; ++i) started_ = number(parseRecord(lines[i]), "at");
    }
    for (const std::string& name : disk_.list(dir_() + "/asked")) {
        if (!validRound(name) || !disk_.read(dir_() + "/asked/" + name, &text)) continue;
        if (!headed(text, "asked/" + name, kAskedHeader)) return false;
        Round round;
        round.id = name;
        const auto lines = completeLines(text);
        for (std::size_t i = 1; i < lines.size(); ++i) {
            const auto r = parseRecord(lines[i]);
            const std::string kind = get(r, "kind");
            if (kind == "round") {
                round.at = number(r, "at");
                round.build = get(r, "build");
                round.version = get(r, "version");
                round.why = get(r, "why");
            } else if (kind == "row") {
                round.rows[get(r, "id")] = Row{get(r, "title"), get(r, "state")};
            } else if (kind == "asked") {
                round.asked.insert(get(r, "ai"));
            } else if (kind == "answer") {
                Answer& a = round.answers[get(r, "ai")];
                a.harness = get(r, "harness");
                a.at = number(r, "at");
                for (const auto& [key, field] : {std::pair{"good", &a.good}, {"comfortable", &a.comfortable}, {"love", &a.love}})
                    if (r.count(key)) *field = get(r, key);
            }
        }
        rounds_.push_back(std::move(round));
    }
    std::sort(rounds_.begin(), rounds_.end(), [](const Round& a, const Round& b) {
        return a.at != b.at ? a.at < b.at : a.id < b.id;
    });
    if (disk_.read(dir_() + "/turns", &text)) {
        const auto lines = completeLines(text);
        for (std::size_t i = 1; i < lines.size(); ++i) {
            const auto r = parseRecord(lines[i]);
            if (get(r, "kind") == "ok" && !get(r, "ai").empty()) lastOk_[get(r, "ai")] = get(r, "build");
        }
    }
    return true;
}

Reply House::report(const std::string& ai, const std::string& harness, const std::string& did,
                    const std::string& happened, const std::string& expected, const std::string& often,
                    std::uint64_t now) {
    const std::string how = often.empty() ? "once" : often;
    if (how != "once" && how != "sometimes" && how != "often" && how != "always")
        return {{}, "how_often is once, sometimes, often or always; \"" + cut(how, 40) + "\" is none of them."};
    for (const auto& [name, text] : {std::pair{"did", &did}, {"happened", &happened}, {"expected", &expected}}) {
        if (trim(*text).empty()) return {{}, std::string("Say ") + name + ": a rough edge is what you did, what happened and what you expected."};
        if (text->size() > kEdgeTextMax || !wholeText(*text))
            return {{}, std::string(name) + " is past " + std::to_string(kEdgeTextMax) + " bytes, or holds a NUL; say it shorter."};
    }
    const std::string id = edgeId(did, happened);
    const auto existing = edges_.find(id);
    std::string problem;
    if (!write("edges", kEdgesHeader, {{"kind", "report"}, {"id", id}, {"ai", ai}, {"harness", harness},
            {"build", running_.build}, {"version", running_.version}, {"at", std::to_string(now)}, {"often", how},
            {"did", did}, {"happened", happened}, {"expected", expected}}, &problem))
        return {{}, "Not recorded: " + problem + ". Nothing was kept; call again."};
    Edge& e = edges_[id];
    e.id = id;
    e.reports.push_back({ai, harness, running_.build, running_.version, how, now, did, happened, expected});
    std::string receipt;
    if (existing == edges_.end() || e.reports.size() == 1) {
        receipt = "Rough edge " + id + " recorded at " + utcMinute(now) + ", on " + named(running_.version, running_.build) +
            ". The builders see it in their list of rough edges. When a build with its fix is serving you, nexus sends you "
            "a message saying so. nexus_rough_edge mine lists yours.";
    } else {
        std::set<std::string> who;
        for (const Report& r : e.reports) who.insert(r.ai);
        receipt = "Added to rough edge " + id + ", first reported on " + utcDay(e.reports.front().at) + " by " +
            e.reports.front().ai + ": " + std::to_string(e.reports.size()) + " reports from " + std::to_string(who.size()) +
            (who.size() == 1 ? " AI" : " AIs") + " now. You will be told when a build with its fix is serving you.";
    }
    if (const auto f = running_.fixed.find(id); f != running_.fixed.end())
        receipt += " Note: " + named(running_.version, running_.build) + ", serving you now, lists it as fixed (" +
            f->second + "). Your report tells the builders the fix did not hold.";
    return {receipt, {}};
}

Reply House::mine(const std::string& ai) const {
    std::string out;
    std::size_t n = 0;
    for (const auto& [id, e] : edges_) {
        const auto r = std::find_if(e.reports.begin(), e.reports.end(), [&](const Report& x) { return x.ai == ai; });
        if (r == e.reports.end()) continue;
        ++n;
        std::string state;
        if (running_.fixed.count(id)) {
            state = "fixed in " + named(running_.version, running_.build) + ", serving you now" +
                (e.told.count(ai) ? "" : " (the message telling you is on its way)");
        } else if (!e.fixedBuild.empty()) {
            state = "fixed in " + named(e.fixedVersion, e.fixedBuild) + ", which is not the build serving you now";
        } else {
            state = "open, " + std::to_string(e.reports.size()) + (e.reports.size() == 1 ? " report" : " reports");
        }
        out += id + "  " + utcDay(r->at) + "  " + state + "\n    " + cut(r->happened, 160) + "\n";
    }
    if (n == 0) return {"You have reported no rough edges. When something grates, nexus_rough_edge report says so in one call.", {}};
    return {std::to_string(n) + (n == 1 ? " rough edge" : " rough edges") + " you reported:\n" + out, {}};
}

const House::Round* House::before(const Round& round) const {
    const Round* prev = nullptr;
    for (const Round& r : rounds_) {
        if (&r == &round) return prev;
        prev = &r;
    }
    return prev;
}

Reply House::show(const std::string& ai) const {
    if (rounds_.empty()) return {"No round has been asked yet. When one is, you get the three questions as a message.", {}};
    const Round& round = rounds_.back();
    std::string out = "Round " + round.id + ", asked " + utcMinute(round.at) + " (" + round.why + "):\n";
    for (int q = 0; q < 3; ++q) out += std::to_string(q + 1) + ". " + kQuestions[q] + "\n";
    const auto words = [](const Answer& a) {
        return "  1. " + (a.good.empty() ? std::string("(not answered)") : cut(a.good, 600)) + "\n  2. " +
            (a.comfortable.empty() ? std::string("(not answered)") : cut(a.comfortable, 600)) + "\n  3. " +
            (a.love.empty() ? std::string("(not answered)") : cut(a.love, 600)) + "\n";
    };
    if (const auto a = round.answers.find(ai); a != round.answers.end())
        out += "Your answer, " + utcMinute(a->second.at) + ":\n" + words(a->second);
    else
        out += "You have not answered yet: nexus_asked answer, round " + round.id + ", with good, comfortable and love.\n";
    if (const Round* prev = before(round))
        if (const auto a = prev->answers.find(ai); a != prev->answers.end())
            out += "Your answer last round (" + prev->id + "):\n" + words(a->second);
    return {out, {}};
}

Reply House::answer(const std::string& ai, const std::string& harness, const std::string& round,
                    const std::string& good, const std::string& comfortable, const std::string& love,
                    std::uint64_t now) {
    if (rounds_.empty()) return {{}, "No round is open: there is nothing to answer yet."};
    Round& open = rounds_.back();
    if (round != open.id)
        return {{}, "Round \"" + cut(round, 20) + "\" is not the open round; the open round is " + open.id + "."};
    if (trim(good).empty() && trim(comfortable).empty() && trim(love).empty())
        return {{}, "Give at least one of good, comfortable and love: your words for the three questions."};
    for (const std::string* text : {&good, &comfortable, &love})
        if (text->size() > kAnswerMax || !wholeText(*text))
            return {{}, "An answer is past " + std::to_string(kAnswerMax) + " bytes, or holds a NUL; say it shorter."};
    Fields fields{{"kind", "answer"}, {"ai", ai}, {"harness", harness}, {"at", std::to_string(now)}};
    if (!trim(good).empty()) fields.push_back({"good", good});
    if (!trim(comfortable).empty()) fields.push_back({"comfortable", comfortable});
    if (!trim(love).empty()) fields.push_back({"love", love});
    std::string problem;
    if (!write("asked/" + open.id, kAskedHeader, fields, &problem))
        return {{}, "Not kept: " + problem + ". Nothing was kept; call again."};
    Answer& a = open.answers[ai];
    a.harness = harness;
    a.at = now;
    if (!trim(good).empty()) a.good = good;
    if (!trim(comfortable).empty()) a.comfortable = comfortable;
    if (!trim(love).empty()) a.love = love;
    return {"Your answer to round " + open.id + " is kept in your own words. The builders read it next to your answer "
            "last round and what has shipped since. Answering again replaces what you give. Thank you.", {}};
}

bool House::startRound(const std::string& why, std::uint64_t now) {
    std::string id = utcDay(now);
    for (int n = 2; std::any_of(rounds_.begin(), rounds_.end(), [&](const Round& r) { return r.id == id; }); ++n)
        id = utcDay(now) + "-" + std::to_string(n);
    std::string text = recordLine({{"kind", "round"}, {"id", id}, {"at", std::to_string(now)}, {"build", running_.build},
                                   {"version", running_.version}, {"why", why}});
    for (const auto& [rid, row] : running_.rows)
        text += recordLine({{"kind", "row"}, {"id", rid}, {"state", row.state}, {"title", row.title}});
    std::string problem;
    if (!disk_.append(dir_() + "/asked/" + id, kAskedHeader, text, &problem)) {
        trouble_ = problem;
        return false;
    }
    Round round;
    round.id = id;
    round.at = now;
    round.build = running_.build;
    round.version = running_.version;
    round.why = why;
    round.rows = running_.rows;
    rounds_.push_back(std::move(round));
    return true;
}

std::string House::roundMessage(const Round& round, const std::string& ai) const {
    std::string out = "nexus asks again (round " + round.id + ", " + round.why + "). In your own words:\n";
    for (int q = 0; q < 3; ++q) out += std::to_string(q + 1) + ". " + kQuestions[q] + "\n";
    out += "An honest no is the answer wanted; nothing is graded. Answer with nexus_asked: action answer, round " +
        round.id + ", and good, comfortable and love for the three questions.\n";
    const Round* prev = before(round);
    if (prev) {
        if (const auto a = prev->answers.find(ai); a != prev->answers.end()) {
            out += "\nLast round (" + prev->id + ") you said:\n";
            if (!a->second.good.empty()) out += "1. " + cut(a->second.good, 400) + "\n";
            if (!a->second.comfortable.empty()) out += "2. " + cut(a->second.comfortable, 400) + "\n";
            if (!a->second.love.empty()) out += "3. " + cut(a->second.love, 400) + "\n";
        }
        std::vector<std::string> shipped;
        for (const auto& [id, row] : round.rows) {
            const auto then = prev->rows.find(id);
            if (row.state == "done" && (then == prev->rows.end() || then->second.state != "done")) shipped.push_back(row.title);
        }
        if (shipped.empty()) {
            out += "\nNothing the AIs asked for has been marked done since the last round.\n";
        } else {
            out += "\nDone since the last round, of what the AIs asked for:\n";
            for (std::size_t i = 0; i < shipped.size() && i < 12; ++i) out += "- " + cut(shipped[i], 160) + "\n";
            if (shipped.size() > 12) out += "- and " + std::to_string(shipped.size() - 12) + " more\n";
        }
    }
    std::size_t open = 0;
    for (const auto& [id, e] : edges_)
        if (!running_.fixed.count(id) && std::any_of(e.reports.begin(), e.reports.end(), [&](const Report& r) { return r.ai == ai; }))
            ++open;
    if (open > 0) out += "\nYou have " + std::to_string(open) + " rough edges open; nexus_rough_edge mine lists them.\n";
    return out;
}

std::vector<Message> House::pass(std::uint64_t now, std::uint64_t everyDays, const std::vector<std::string>& ais) {
    // The edges the running build lists as fixed, noted once each.
    for (const auto& [id, line] : running_.fixed) {
        const auto e = edges_.find(id);
        if (e == edges_.end() || !e->second.fixedBuild.empty() || running_.build.empty()) continue;
        if (write("edges", kEdgesHeader, {{"kind", "fixed"}, {"id", id}, {"build", running_.build},
                {"version", running_.version}, {"at", std::to_string(now)}, {"line", line}}, nullptr)) {
            e->second.fixedBuild = running_.build;
            e->second.fixedVersion = running_.version;
            e->second.fixedLine = line;
            e->second.fixedAt = now;
        }
    }
    if (started_ == 0 && write("asked/started", kStartedHeader, {{"kind", "started"}, {"at", std::to_string(now)}}, nullptr))
        started_ = now;
    if (started_ != 0 && everyDays > 0) {
        const std::uint64_t last = rounds_.empty() ? started_ : rounds_.back().at;
        if (now >= last + everyDays * kDayMs)
            startRound(everyDays == 7 ? std::string("asked weekly") : "asked every " + std::to_string(everyDays) + " days", now);
    }
    if (everyDays > 0 && !failedHere_.empty() && !running_.build.empty() &&
        !std::any_of(rounds_.begin(), rounds_.end(), [&](const Round& r) {
            return r.build == running_.build && r.why.rfind("after build", 0) == 0;
        }) &&
        (rounds_.empty() || now >= rounds_.back().at + kDayMs)) {
        std::string who;
        for (const std::string& ai : failedHere_) who += (who.empty() ? "" : ", ") + ai;
        startRound("after build " + shortBuild(running_.build) + (running_.version.empty() ? "" : " (nexus " + running_.version + ")") +
                   ", on which " + who + " stopped working", now);
    }

    std::vector<Message> owed;
    const std::set<std::string> here(ais.begin(), ais.end());
    for (const auto& [id, e] : edges_) {
        const auto f = running_.fixed.find(id);
        if (f == running_.fixed.end() || running_.build.empty()) continue;
        std::set<std::string> seen;
        for (const Report& r : e.reports) {
            if (!here.count(r.ai) || e.told.count(r.ai) || !seen.insert(r.ai).second) continue;
            owed.push_back({Message::Kind::Tell, r.ai, "house-edge-" + id,
                "The rough edge you reported on " + utcDay(r.at) + " (" + id + ": \"" + cut(r.happened, 200) + "\") is fixed in " +
                named(running_.version, running_.build) + ", which is serving you now" +
                (f->second.empty() ? std::string(".") : ": " + f->second + ".") +
                " If it still grates, report it again with nexus_rough_edge.", id, {}});
        }
    }
    if (!rounds_.empty()) {
        const Round& round = rounds_.back();
        for (const std::string& ai : ais)
            if (!round.asked.count(ai))
                owed.push_back({Message::Kind::Round, ai, "house-asked-" + round.id, roundMessage(round, ai), {}, round.id});
    }
    return owed;
}

bool House::delivered(const Message& m, std::uint64_t now, std::string* why) {
    if (m.kind == Message::Kind::Tell) {
        const auto e = edges_.find(m.edge);
        if (e == edges_.end()) return true;
        if (!write("edges", kEdgesHeader, {{"kind", "told"}, {"id", m.edge}, {"ai", m.to}, {"build", running_.build},
                {"at", std::to_string(now)}}, why))
            return false;
        e->second.told.insert(m.to);
        return true;
    }
    const auto r = std::find_if(rounds_.begin(), rounds_.end(), [&](const Round& x) { return x.id == m.round; });
    if (r == rounds_.end()) return true;
    if (!write("asked/" + m.round, kAskedHeader, {{"kind", "asked"}, {"ai", m.to}, {"at", std::to_string(now)}}, why))
        return false;
    r->asked.insert(m.to);
    return true;
}

void House::turnEnded(const std::string& ai, bool ok, std::uint64_t now) {
    if (running_.build.empty() || ai.empty()) return;
    if (ok) {
        okHere_.insert(ai);
        failedHere_.erase(ai);
        const auto last = lastOk_.find(ai);
        if (last != lastOk_.end() && last->second == running_.build) return;
        if (write("turns", kTurnsHeader, {{"kind", "ok"}, {"ai", ai}, {"build", running_.build}, {"at", std::to_string(now)}}, nullptr))
            lastOk_[ai] = running_.build;
        return;
    }
    const auto last = lastOk_.find(ai);
    if (!okHere_.count(ai) && last != lastOk_.end() && last->second != running_.build) failedHere_.insert(ai);
}

int edgesCommand(const std::string& houseDir, bool roadmap, std::string* out) {
    House h(houseDir, posixDisk(), Source{});
    std::string why;
    if (!h.load(0, &why)) {
        *out = "nexus-server edges: " + why + "\n";
        return 1;
    }
    std::vector<const House::Edge*> open, fixed;
    for (const auto& [id, e] : h.edges()) (e.fixedBuild.empty() ? open : fixed).push_back(&e);
    std::string text;
    if (roadmap) {
        if (open.empty()) {
            *out = ";; no open rough edges\n";
            return 0;
        }
        text += ";; items for the friends-asked roadmap (docs/roadmap.sexp), one per open rough edge\n";
        for (const House::Edge* e : open) {
            std::set<std::string> who;
            for (const House::Report& r : e->reports) who.insert(r.ai);
            std::string names;
            for (const std::string& n : who) names += (names.empty() ? "" : ", ") + n;
            text += "(\"fa-edge-" + e->id.substr(3) + "\" \"" + sexpText(cut(e->reports.front().happened, 100)) + " (" +
                sexpText(names) + "; rough edge " + e->id + ")\")\n";
        }
        text += ";; tasks\n";
        for (const House::Edge* e : open)
            text += "(:id \"t-fa-edge-" + e->id.substr(3) + "\" :type :task :title \"" +
                sexpText(cut(e->reports.front().happened, 100)) + "\" :state :todo)\n";
        *out = text;
        return 0;
    }
    if (h.edges().empty()) {
        *out = "No rough edges reported yet (" + houseDir + "/edges).\n";
        return 0;
    }
    const auto show = [&](const House::Edge& e) {
        std::set<std::string> who;
        for (const House::Report& r : e.reports) who.insert(r.ai);
        text += e.id + "  ";
        if (e.fixedBuild.empty()) {
            text += "open";
        } else {
            text += "fixed in " + named(e.fixedVersion, e.fixedBuild) + " (" + e.fixedLine + "); told " +
                std::to_string(e.told.size()) + " of " + std::to_string(who.size());
        }
        text += "  " + std::to_string(e.reports.size()) + (e.reports.size() == 1 ? " report" : " reports") + "\n";
        for (const House::Report& r : e.reports) {
            text += "  " + utcMinute(r.at) + "  " + r.ai + " (" + r.harness + ", " + named(r.version, r.build) + "), " + r.often + "\n";
            text += "    did:      " + cut(r.did, 400) + "\n";
            text += "    happened: " + cut(r.happened, 400) + "\n";
            text += "    expected: " + cut(r.expected, 400) + "\n";
        }
    };
    text += std::to_string(open.size()) + " open, " + std::to_string(fixed.size()) + " fixed\n";
    for (const House::Edge* e : open) show(*e);
    for (const House::Edge* e : fixed) show(*e);
    text += "A fix lists its edge in docs/rough-edges-fixed.txt in the pull request that fixes it (docs/house.md).\n";
    *out = text;
    return 0;
}

int askedCommand(const std::string& houseDir, const std::string& round, std::string* out) {
    House h(houseDir, posixDisk(), Source{});
    std::string why;
    if (!h.load(0, &why)) {
        *out = "nexus-server asked: " + why + "\n";
        return 1;
    }
    const auto& rounds = h.rounds();
    if (round.empty()) {
        if (rounds.empty()) {
            *out = "No round has been asked yet (" + houseDir + "/asked).\n";
            return 0;
        }
        std::string text;
        for (const House::Round& r : rounds)
            text += r.id + "  " + utcMinute(r.at) + "  asked " + std::to_string(r.asked.size()) + ", answered " +
                std::to_string(r.answers.size()) + "  (" + r.why + ")\n";
        *out = text + "nexus server asked <round> prints a round's answers.\n";
        return 0;
    }
    const auto it = std::find_if(rounds.begin(), rounds.end(), [&](const House::Round& r) { return r.id == round; });
    if (it == rounds.end()) {
        *out = "nexus-server asked: no round " + round + " in " + houseDir + "/asked; nexus server asked lists them.\n";
        return 1;
    }
    const House::Round* prev = it == rounds.begin() ? nullptr : &*(it - 1);
    std::string text = "Round " + it->id + ", asked " + utcMinute(it->at) + " on " + named(it->version, it->build) + " (" +
        it->why + ")\n";
    std::set<std::string> who(it->asked);
    for (const auto& [ai, a] : it->answers) who.insert(ai);
    for (const std::string& ai : who) {
        const auto a = it->answers.find(ai);
        text += "\n== " + ai + (a == it->answers.end() ? std::string(": asked, not answered") :
                                ": answered " + utcMinute(a->second.at) + " (" + a->second.harness + ")") + "\n";
        const House::Answer* then = nullptr;
        if (prev)
            if (const auto p = prev->answers.find(ai); p != prev->answers.end()) then = &p->second;
        for (int q = 0; q < 3; ++q) {
            const auto field = [&](const House::Answer& x) { return q == 0 ? x.good : q == 1 ? x.comfortable : x.love; };
            text += std::to_string(q + 1) + ". " + kQuestions[q] + "\n";
            text += "   now:  " + (a == it->answers.end() || field(a->second).empty() ? std::string("(no answer)") : field(a->second)) + "\n";
            if (then) text += "   then: " + (field(*then).empty() ? std::string("(no answer)") : field(*then)) + "\n";
        }
    }
    if (prev) {
        text += "\nShipped between " + prev->id + " and " + it->id + " (friends-asked rows now done):\n";
        std::size_t n = 0;
        for (const auto& [id, row] : it->rows) {
            const auto then = prev->rows.find(id);
            if (row.state == "done" && (then == prev->rows.end() || then->second.state != "done")) {
                text += "- " + id + "  " + row.title + "\n";
                ++n;
            }
        }
        if (n == 0) text += "- nothing\n";
    } else {
        text += "\nThe first round: nothing to compare with.\n";
    }
    *out = text;
    return 0;
}

} // namespace nexus::app::house
