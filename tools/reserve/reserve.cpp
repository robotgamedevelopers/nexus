// Ledger, grants, and mcp-call for nexus-reserve. Run and --watch live in run.cpp.
#include "reserve.h"
#include "internal.h"

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::reserve {

struct Json {
    struct Entry;
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool b = false;
    std::string text;
    std::vector<Json> arr;
    std::vector<Entry> obj;
    Json();
    ~Json();
    Json(const Json&);
    Json(Json&&) noexcept;
    Json& operator=(const Json&);
    Json& operator=(Json&&) noexcept;
};

struct Json::Entry {
    std::string first;
    Json second;
    Entry(std::string f, Json s) : first(std::move(f)), second(std::move(s)) {}
};

inline Json::Json() = default;
inline Json::~Json() = default;
inline Json::Json(const Json&) = default;
inline Json::Json(Json&&) noexcept = default;
inline Json& Json::operator=(const Json&) = default;
inline Json& Json::operator=(Json&&) noexcept = default;

struct Parser {
    std::string_view in;
    std::size_t i = 0;
    int depth = 0;
    bool ok = true;

    void fail() { ok = false; }

    void skip() {
        while (ok && i < in.size()) {
            const unsigned char c = static_cast<unsigned char>(in[i]);
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
            ++i;
        }
    }

    bool eat(char c) {
        skip();
        if (!ok || i >= in.size() || in[i] != c) {
            fail();
            return false;
        }
        ++i;
        return true;
    }

    static int hex_val(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    void append_cp(std::string& out, unsigned cp) {
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            fail();
            return;
        }
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    std::string parse_string() {
        std::string out;
        if (!eat('"')) return out;
        while (ok && i < in.size()) {
            const unsigned char c = static_cast<unsigned char>(in[i++]);
            if (c == '"') return out;
            if (c < 0x20u) {
                fail();
                return {};
            }
            if (c != '\\') {
                if (c < 0x80u) {
                    out.push_back(static_cast<char>(c));
                    continue;
                }
                // Continuation of a UTF-8 sequence started by c. i already advanced past c.
                const std::size_t start = i - 1;
                int need = 0;
                if ((c & 0xE0u) == 0xC0u) need = 1;
                else if ((c & 0xF0u) == 0xE0u) need = 2;
                else if ((c & 0xF8u) == 0xF0u) need = 3;
                else {
                    fail();
                    return {};
                }
                if (i + static_cast<std::size_t>(need) > in.size()) {
                    fail();
                    return {};
                }
                for (int k = 0; k < need; ++k) {
                    const unsigned char cc = static_cast<unsigned char>(in[i++]);
                    if ((cc & 0xC0u) != 0x80u) {
                        fail();
                        return {};
                    }
                }
                out.append(in.substr(start, static_cast<std::size_t>(need) + 1));
                continue;
            }
            if (i >= in.size()) {
                fail();
                return {};
            }
            const char e = in[i++];
            switch (e) {
            case '"':
            case '\\':
            case '/':
                out.push_back(e);
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                if (i + 4 > in.size()) {
                    fail();
                    return {};
                }
                unsigned cp = 0;
                for (int k = 0; k < 4; ++k) {
                    const int h = hex_val(in[i++]);
                    if (h < 0) {
                        fail();
                        return {};
                    }
                    cp = (cp << 4) | static_cast<unsigned>(h);
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (i + 6 <= in.size() && in[i] == '\\' && in[i + 1] == 'u') {
                        i += 2;
                        unsigned lo = 0;
                        for (int k = 0; k < 4; ++k) {
                            const int h = hex_val(in[i++]);
                            if (h < 0) {
                                fail();
                                return {};
                            }
                            lo = (lo << 4) | static_cast<unsigned>(h);
                        }
                        if (lo < 0xDC00u || lo > 0xDFFFu) {
                            fail();
                            return {};
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    } else {
                        fail();
                        return {};
                    }
                }
                append_cp(out, cp);
                break;
            }
            default:
                fail();
                return {};
            }
        }
        fail();
        return {};
    }

    std::string parse_number() {
        const std::size_t start = i;
        if (i < in.size() && in[i] == '-') ++i;
        if (i >= in.size() || in[i] < '0' || in[i] > '9') {
            fail();
            return {};
        }
        if (in[i] == '0') {
            ++i;
        } else {
            while (i < in.size() && in[i] >= '0' && in[i] <= '9') ++i;
        }
        if (i < in.size() && in[i] == '.') {
            ++i;
            if (i >= in.size() || in[i] < '0' || in[i] > '9') {
                fail();
                return {};
            }
            while (i < in.size() && in[i] >= '0' && in[i] <= '9') ++i;
        }
        if (i < in.size() && (in[i] == 'e' || in[i] == 'E')) {
            ++i;
            if (i < in.size() && (in[i] == '+' || in[i] == '-')) ++i;
            if (i >= in.size() || in[i] < '0' || in[i] > '9') {
                fail();
                return {};
            }
            while (i < in.size() && in[i] >= '0' && in[i] <= '9') ++i;
        }
        return std::string(in.substr(start, i - start));
    }

    Json parse_value() {
        Json j;
        skip();
        if (!ok || i >= in.size()) {
            fail();
            return j;
        }
        const char c = in[i];
        if (c == 'n') {
            if (in.substr(i, 4) != "null") fail();
            else i += 4;
            j.kind = Json::Kind::Null;
            return j;
        }
        if (c == 't') {
            if (in.substr(i, 4) != "true") fail();
            else i += 4;
            j.kind = Json::Kind::Bool;
            j.b = true;
            return j;
        }
        if (c == 'f') {
            if (in.substr(i, 5) != "false") fail();
            else i += 5;
            j.kind = Json::Kind::Bool;
            j.b = false;
            return j;
        }
        if (c == '"') {
            j.kind = Json::Kind::String;
            j.text = parse_string();
            return j;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            j.kind = Json::Kind::Number;
            j.text = parse_number();
            return j;
        }
        if (c == '[') {
            if (depth >= 8) {
                fail();
                return j;
            }
            ++depth;
            ++i;
            j.kind = Json::Kind::Array;
            skip();
            if (ok && i < in.size() && in[i] == ']') {
                ++i;
                --depth;
                return j;
            }
            while (ok) {
                j.arr.push_back(parse_value());
                skip();
                if (!ok || i >= in.size()) {
                    fail();
                    break;
                }
                if (in[i] == ',') {
                    ++i;
                    continue;
                }
                if (in[i] == ']') {
                    ++i;
                    break;
                }
                fail();
                break;
            }
            --depth;
            return j;
        }
        if (c == '{') {
            if (depth >= 8) {
                fail();
                return j;
            }
            ++depth;
            ++i;
            j.kind = Json::Kind::Object;
            skip();
            if (ok && i < in.size() && in[i] == '}') {
                ++i;
                --depth;
                return j;
            }
            while (ok) {
                skip();
                std::string key = parse_string();
                if (!eat(':')) break;
                Json val = parse_value();
                j.obj.emplace_back(std::move(key), std::move(val));
                skip();
                if (!ok || i >= in.size()) {
                    fail();
                    break;
                }
                if (in[i] == ',') {
                    ++i;
                    continue;
                }
                if (in[i] == '}') {
                    ++i;
                    break;
                }
                fail();
                break;
            }
            --depth;
            return j;
        }
        fail();
        return j;
    }
};

bool parse_json(std::string_view raw, Json& out) {
    Parser p;
    p.in = raw;
    out = p.parse_value();
    p.skip();
    if (!p.ok || p.i != raw.size()) return false;
    return true;
}

std::string lower_key(std::string_view key) {
    std::string o(key);
    for (char& c : o) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return o;
}

bool json_i64(const std::string& text, std::int64_t& out) {
    if (text.empty()) return false;
    std::size_t i = 0;
    bool neg = false;
    if (text[0] == '+' || text[0] == '-') {
        neg = text[0] == '-';
        i = 1;
    }
    if (i >= text.size() || text[i] < '0' || text[i] > '9') return false;
    if (text[i] == '0' && i + 1 != text.size()) return false;
    unsigned long long mag = 0;
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        const unsigned d = static_cast<unsigned>(text[i] - '0');
        if (mag > (18446744073709551615ull - d) / 10ull) return false;
        mag = mag * 10ull + d;
    }
    if (!neg) {
        if (mag > static_cast<unsigned long long>(INT64_MAX)) return false;
        out = static_cast<std::int64_t>(mag);
        return true;
    }
    if (mag > static_cast<unsigned long long>(INT64_MAX) + 1ull) return false;
    if (mag == static_cast<unsigned long long>(INT64_MAX) + 1ull) out = INT64_MIN;
    else out = -static_cast<std::int64_t>(mag);
    return true;
}

bool json_int(const std::string& text, int& out) {
    std::int64_t v = 0;
    if (!json_i64(text, v) || v > INT_MAX || v < INT_MIN) return false;
    out = static_cast<int>(v);
    return true;
}

bool fill_request(const Json& j, Request& req) {
    if (j.kind != Json::Kind::Object) return false;
    for (const auto& field : j.obj) {
        const std::string key = lower_key(field.first);
        const Json& v = field.second;
        if (key == "action") {
            if (v.kind != Json::Kind::String) return false;
            req.action = v.text;
        } else if (key == "lease") {
            if (v.kind != Json::Kind::String) return false;
            req.lease = v.text;
        } else if (key == "argv") {
            if (v.kind == Json::Kind::Null) {
                req.argv.clear();
                continue;
            }
            if (v.kind != Json::Kind::Array) return false;
            req.argv.clear();
            for (const Json& item : v.arr) {
                if (item.kind != Json::Kind::String) return false;
                req.argv.push_back(item.text);
            }
        } else if (key == "slots" || key == "minutes" || key == "seconds" || key == "waitseconds") {
            std::optional<int>* dest = nullptr;
            if (key == "slots") dest = &req.slots;
            else if (key == "minutes") dest = &req.minutes;
            else if (key == "seconds") dest = &req.seconds;
            else dest = &req.wait_seconds;
            if (v.kind == Json::Kind::Null) {
                dest->reset();
                continue;
            }
            if (v.kind != Json::Kind::Number) return false;
            int n = 0;
            if (!json_int(v.text, n)) return false;
            *dest = n;
        } else if (key == "exclusive") {
            if (v.kind == Json::Kind::Null) {
                req.exclusive.reset();
                continue;
            }
            if (v.kind != Json::Kind::Bool) return false;
            req.exclusive = v.b;
        } else {
            return false;
        }
    }
    return true;
}

std::string json_string(std::string_view s) {
    std::string o;
    o.push_back('"');
    for (std::size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"' || c == '\\') {
            o.push_back('\\');
            o.push_back(static_cast<char>(c));
        } else if (c == '\n') {
            o += "\\n";
        } else if (c == '\r') {
            o += "\\r";
        } else if (c == '\t') {
            o += "\\t";
        } else if (c < 0x20u || c == '<' || c == '>' || c == '&') {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            o += buf;
        } else if (c == 0xE2u && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x80u &&
                   (static_cast<unsigned char>(s[i + 2]) == 0xA8u || static_cast<unsigned char>(s[i + 2]) == 0xA9u)) {
            o += static_cast<unsigned char>(s[i + 2]) == 0xA8u ? "\\u2028" : "\\u2029";
            i += 2;
        } else {
            o.push_back(static_cast<char>(c));
        }
    }
    o.push_back('"');
    return o;
}

std::string encode_held(const Held& h) {
    std::string o = "{";
    o += "\"lease\":" + json_string(h.lease);
    o += ",\"expires_unix\":" + std::to_string(h.until);
    o += ",\"exclusive\":";
    o += h.exclusive ? "true" : "false";
    if (h.slots != 0) o += ",\"slots\":" + std::to_string(h.slots);
    if (h.job) o += ",\"job\":true";
    o += "}";
    return o;
}

std::string encode_reply(const Reply& r) {
    std::string o = "{";
    o += "\"state\":" + json_string(r.state);
    o += ",\"pool\":" + json_string(r.pool);
    o += ",\"capacity\":" + std::to_string(r.capacity);
    o += ",\"available\":" + std::to_string(r.available);
    if (r.held) o += ",\"your_lease\":" + encode_held(*r.held);
    o += "}\n";
    return o;
}

std::string encode_lease(const Lease& l) {
    std::string o = "{";
    if (l.job) o += "\"job\":true,";
    o += "\"token\":" + json_string(l.token);
    o += ",\"expires_unix\":" + std::to_string(l.until);
    o += ",\"exclusive\":";
    o += l.exclusive ? "true" : "false";
    if (l.slots != 0) o += ",\"slots\":" + std::to_string(l.slots);
    o += "}";
    return o;
}

std::string encode_leases(const std::map<std::string, Lease>& leases) {
    std::string o = "{";
    bool first = true;
    for (const auto& row : leases) {
        if (!first) o += ",";
        first = false;
        o += json_string(row.first);
        o += ":";
        o += encode_lease(row.second);
    }
    o += "}";
    return o;
}

bool is_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string trim_copy(std::string_view s) {
    std::size_t a = 0;
    while (a < s.size() && is_ws(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && is_ws(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool grant_id(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    auto alnum = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    if (!alnum(static_cast<unsigned char>(s[0]))) return false;
    for (unsigned char c : s) {
        if (!alnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

std::string go_quote(const std::string& s) {
    std::string o = "\"";
    o += s;
    o += "\"";
    return o;
}

std::string grants_path(const std::string& dir) {
    if (dir.empty() || dir == "/") return "/tool-grants";
    return dir + "/tool-grants";
}

bool parse_u64(const std::string& s, std::uint64_t& out) {
    if (s.empty()) return false;
    std::uint64_t v = 0;
    for (unsigned char c : s) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
        if (v > (UINT64_MAX - d) / 10ull) return false;
        v = v * 10ull + d;
    }
    out = v;
    return true;
}

bool hex_token(const std::string& s) {
    if (s.size() != 32) return false;
    for (unsigned char c : s) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return false;
    }
    return true;
}

std::string clean_abs(const std::string& in) {
    std::vector<std::string> parts;
    std::string cur;
    auto flush = [&] {
        if (cur.empty() || cur == ".") {
            cur.clear();
            return;
        }
        if (cur == "..") {
            if (!parts.empty()) parts.pop_back();
        } else {
            parts.push_back(cur);
        }
        cur.clear();
    };
    for (char c : in) {
        if (c == '/') flush();
        else cur.push_back(c);
    }
    flush();
    if (parts.empty()) return "/";
    std::string o;
    for (const std::string& part : parts) {
        o += "/";
        o += part;
    }
    return o;
}

bool split_session(std::string_view context, std::string& dir, std::string& owner) {
    if (context.empty() || context[0] != '/' || context.find('\0') != std::string_view::npos) return false;
    const std::string cleaned = clean_abs(std::string(context));
    if (cleaned == "/") return false;
    const auto slash = cleaned.rfind('/');
    owner = cleaned.substr(slash + 1);
    dir = slash == 0 ? std::string("/") : cleaned.substr(0, slash);
    std::uint64_t id = 0;
    return parse_u64(owner, id);
}

enum class ReadKind { Ok, Missing, Error };

ReadKind read_file(const std::string& path, std::string& data, std::string& err) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return ReadKind::Missing;
        err = std::strerror(errno);
        return ReadKind::Error;
    }
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } closer{fd};
    char buf[8192];
    while (data.size() < (4u << 20)) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::strerror(errno);
            return ReadKind::Error;
        }
        if (n == 0) return ReadKind::Ok;
        data.append(buf, static_cast<std::size_t>(n));
    }
    err = "unreadable reservation ledger";
    return ReadKind::Error;
}

bool write_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

CallStatus replace_file(const std::string& dir, const std::string& name, const std::string& data) {
    std::string tmpl = dir + "/.replace-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    const int fd = ::mkstemp(buf.data());
    if (fd < 0) return CallStatus{std::strerror(errno), false};
    const std::string tmp(buf.data());
    struct Temp {
        int fd;
        std::string path;
        bool armed = true;
        ~Temp() {
            if (fd >= 0) ::close(fd);
            if (armed) ::unlink(path.c_str());
        }
    } temp{fd, tmp, true};
    if (!write_all(fd, data) || ::fsync(fd) != 0) return CallStatus{std::strerror(errno), false};
    if (::close(fd) != 0) {
        temp.fd = -1;
        return CallStatus{std::strerror(errno), false};
    }
    temp.fd = -1;
    const std::string dest = dir + "/" + name;
    if (::rename(tmp.c_str(), dest.c_str()) != 0) return CallStatus{std::strerror(errno), false};
    temp.armed = false;
    const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return CallStatus{std::strerror(errno), false};
    const int rc = ::fsync(dfd);
    const int saved = errno;
    ::close(dfd);
    if (rc != 0) return CallStatus{std::strerror(saved), false};
    return {};
}

CallStatus mkdir_all(const std::string& path) {
    if (path.empty() || path[0] != '/') return CallStatus{"invalid reservation context", false};
    struct stat st {};
    if (::stat(path.c_str(), &st) == 0) {
        if (S_ISDIR(st.st_mode)) return {};
        return CallStatus{"invalid reservation context", false};
    }
    if (path == "/") return {};
    const auto slash = path.rfind('/');
    const std::string parent = (slash == 0 || slash == std::string::npos) ? std::string("/") : path.substr(0, slash);
    CallStatus up = mkdir_all(parent);
    if (!up.ok()) return up;
    if (::mkdir(path.c_str(), 0700) == 0) return {};
    if (errno == EEXIST && ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return {};
    return CallStatus{std::strerror(errno), false};
}

struct Lock {
    int fd = -1;
    ~Lock() {
        if (fd >= 0) ::close(fd);
    }
};

CallStatus lock_dir(const std::string& dir, Lock& lock) {
    CallStatus made = mkdir_all(dir);
    if (!made.ok()) return made;
    const std::string path = dir + "/lock";
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return CallStatus{std::strerror(errno), false};
    lock.fd = fd;
    for (;;) {
        if (::flock(fd, LOCK_EX) == 0) return {};
        if (errno != EINTR) return CallStatus{std::strerror(errno), false};
    }
}

bool atoi_full(const std::string& text, int& out) {
    if (text.empty()) return false;
    std::size_t i = 0;
    int sign = 1;
    if (text[0] == '+' || text[0] == '-') {
        sign = text[0] == '-' ? -1 : 1;
        i = 1;
    }
    if (i >= text.size()) return false;
    long long v = 0;
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        v = v * 10 + (text[i] - '0');
        if (v > static_cast<long long>(INT_MAX) + 1) return false;
    }
    if (sign < 0) v = -v;
    if (v > INT_MAX || v < INT_MIN) return false;
    out = static_cast<int>(v);
    return true;
}

enum class LedgerKind { Ok, Unreadable, Invalid };

LedgerKind parse_ledger(std::string_view raw, std::map<std::string, Lease>& leases) {
    Json j;
    if (!parse_json(raw, j) || j.kind != Json::Kind::Object) return LedgerKind::Unreadable;
    std::map<std::string, Lease> out;
    for (const auto& row : j.obj) {
        if (row.second.kind != Json::Kind::Object) return LedgerKind::Unreadable;
        Lease lease;
        bool saw_token = false;
        bool saw_until = false;
        for (const auto& field : row.second.obj) {
            const std::string key = field.first;
            const Json& v = field.second;
            if (key == "job") {
                if (v.kind != Json::Kind::Bool) return LedgerKind::Unreadable;
                lease.job = v.b;
            } else if (key == "token") {
                if (v.kind != Json::Kind::String) return LedgerKind::Unreadable;
                lease.token = v.text;
                saw_token = true;
            } else if (key == "expires_unix") {
                if (v.kind != Json::Kind::Number) return LedgerKind::Unreadable;
                if (!json_i64(v.text, lease.until)) return LedgerKind::Unreadable;
                saw_until = true;
            } else if (key == "exclusive") {
                if (v.kind != Json::Kind::Bool) return LedgerKind::Unreadable;
                lease.exclusive = v.b;
            } else if (key == "slots") {
                if (v.kind != Json::Kind::Number) return LedgerKind::Unreadable;
                if (!json_int(v.text, lease.slots)) return LedgerKind::Unreadable;
            }
        }
        std::uint64_t id = 0;
        if (!saw_token || !saw_until || !parse_u64(row.first, id) || !hex_token(lease.token) || lease.until <= 0) {
            return LedgerKind::Invalid;
        }
        out[row.first] = std::move(lease);
    }
    leases = std::move(out);
    return LedgerKind::Ok;
}

int free_slots(const std::map<std::string, Lease>& leases, int capacity) {
    long long used = 0;
    for (const auto& row : leases) used += row.second.taken(capacity);
    if (used >= capacity) return 0;
    return static_cast<int>(capacity - used);
}

bool add_minutes(std::int64_t now, int minutes, std::int64_t& out) {
    if (minutes < 0) return false;
    const std::int64_t span = static_cast<std::int64_t>(minutes) * 60;
    if (now > INT64_MAX - span) return false;
    out = now + span;
    return true;
}

std::string hex16(const unsigned char* b) {
    static const char* kHex = "0123456789abcdef";
    std::string o(32, '0');
    for (int i = 0; i < 16; ++i) {
        o[static_cast<std::size_t>(i * 2)] = kHex[b[i] >> 4];
        o[static_cast<std::size_t>(i * 2 + 1)] = kHex[b[i] & 0xF];
    }
    return o;
}

std::int64_t now_of(const CallOptions* opt) {
    if (opt != nullptr && opt->now) return opt->now();
    const std::time_t t = std::time(nullptr);
    if (t < 0) return -1;
    return static_cast<std::int64_t>(t);
}

bool random_of(const CallOptions* opt, unsigned char* dst, std::size_t n) {
    if (opt != nullptr && opt->random) return opt->random(dst, n);
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    std::size_t got = 0;
    while (got < n) {
        const ssize_t r = ::read(fd, dst + got, n - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        if (r == 0) {
            ::close(fd);
            return false;
        }
        got += static_cast<std::size_t>(r);
    }
    ::close(fd);
    return true;
}

Outcome fail_out(Reply reply, std::string error) {
    Outcome o;
    o.reply = std::move(reply);
    o.status.error = std::move(error);
    return o;
}

Outcome ok_out(Reply reply, bool changed) {
    Outcome o;
    o.reply = std::move(reply);
    o.changed = changed;
    return o;
}

std::string json_quote(std::string_view text) { return json_string(text); }

int Lease::taken(int capacity) const {
    if (exclusive) return capacity;
    return slots < 1 ? 1 : slots;
}

std::string no_slot_message(int want, int capacity, int free_slots_n, int waited) {
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  "no slot: the run asked for %d of this host's %d slots, %d were free after waiting %d s; "
                  "the command did not run. Try again later, or give waitSeconds to wait longer",
                  want, capacity, free_slots_n, waited);
    return buf;
}

Outcome transition(const Request& req, const std::string& owner, std::map<std::string, Lease>& leases, int capacity,
                   std::int64_t now, const std::function<bool(unsigned char*, std::size_t)>& random) {
    Reply out;
    out.state = "status";
    out.pool = kPool;
    out.capacity = capacity;
    int minutes = 15;
    if (req.minutes) {
        if (req.action != "acquire" && req.action != "renew") {
            return fail_out(out, "minutes applies to acquire or renew");
        }
        minutes = *req.minutes;
    }
    if (minutes < 1 || minutes > 120) return fail_out(out, "minutes must be between 1 and 120");
    if (req.exclusive && req.action != "acquire") return fail_out(out, "exclusive applies to acquire");
    const bool lease_action = req.action == "renew" || req.action == "release";
    if (lease_action != !req.lease.empty()) return fail_out(out, "supply the lease only for renew or release");
    int want = 1;
    if (req.slots) {
        if (req.action != "acquire") return fail_out(out, "slots applies to set, acquire or run");
        if (req.exclusive && *req.exclusive) {
            return fail_out(out, "exclusive takes every slot; give slots or exclusive, not both");
        }
        want = *req.slots;
        if (want < 1 || want > capacity) {
            char buf[160];
            std::snprintf(buf, sizeof buf,
                          "slots is the number of slots to take, 1 to this host's capacity, %d; %d asked", capacity,
                          want);
            return fail_out(out, buf);
        }
    }
    std::vector<std::string> dead;
    for (const auto& row : leases) {
        if (row.second.until <= now) dead.push_back(row.first);
    }
    for (const std::string& key : dead) leases.erase(key);
    out.available = free_slots(leases, capacity);
    auto it = leases.find(owner);
    bool exists = it != leases.end();
    Lease mine;
    if (exists) mine = it->second;
    bool changed = false;
    if (req.action == "status") {
    } else if (req.action == "acquire") {
        const bool exclusive = req.exclusive && *req.exclusive;
        if (exists) {
            if (req.job || mine.job) {
                out.state = "busy";
                return ok_out(out, false);
            }
            if (req.exclusive && exclusive != mine.exclusive) {
                return fail_out(out, "release your current reservation before changing its mode");
            }
            if (req.slots && !mine.exclusive && want != mine.taken(capacity)) {
                return fail_out(out, "release your current reservation before changing its slots");
            }
        } else {
            if (out.available < want || (exclusive && out.available != capacity)) {
                out.state = "busy";
                return ok_out(out, false);
            }
            unsigned char token[16];
            if (!random || !random(token, 16)) return fail_out(out, "reserve: no random bytes");
            std::int64_t until = 0;
            if (!add_minutes(now, minutes, until)) return fail_out(out, "reservation timestamp overflow");
            mine = Lease{};
            mine.token = hex16(token);
            mine.until = until;
            mine.exclusive = exclusive;
            mine.job = req.job;
            if (!exclusive && want > 1) mine.slots = want;
            leases[owner] = mine;
            exists = true;
            changed = true;
            out.available = free_slots(leases, capacity);
        }
        out.state = "held";
    } else if (req.action == "renew" || req.action == "release") {
        if (exists && mine.job && !req.job) return fail_out(out, "the command owns this lease");
        if (!exists) {
            if (req.action == "release") {
                out.state = "no_lease";
                return ok_out(out, false);
            }
            return fail_out(out, "no active reservation to renew");
        }
        if (mine.token != req.lease) return fail_out(out, "the lease does not match the active reservation");
        changed = true;
        if (req.action == "release") {
            leases.erase(owner);
            exists = false;
            out.state = "released";
            out.available = free_slots(leases, capacity);
        } else {
            std::int64_t until = 0;
            if (!add_minutes(now, minutes, until)) return fail_out(out, "reservation timestamp overflow");
            mine.until = until;
            leases[owner] = mine;
            out.state = "held";
        }
    } else {
        return fail_out(out, "unknown reservation action");
    }
    if (exists) {
        Held held;
        held.lease = mine.token;
        held.until = mine.until;
        held.exclusive = mine.exclusive;
        held.slots = mine.slots;
        held.job = mine.job;
        out.held = held;
    }
    return ok_out(std::move(out), changed);
}

bool granted(const std::string& dir, const std::string& principal, const std::string& capability) {
    if (!grant_id(principal) || !grant_id(capability)) return false;
    const std::string path = grants_path(dir);
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } closer{fd};
    struct stat st {};
    if (::fstat(fd, &st) != 0) return false;
    if (!S_ISREG(st.st_mode) || (st.st_mode & static_cast<mode_t>(0077)) != static_cast<mode_t>(0)) return false;
    if (st.st_uid != static_cast<uid_t>(::geteuid()) || st.st_nlink != static_cast<nlink_t>(1)) return false;
    std::string raw;
    char buf[4096];
    while (raw.size() <= 65536) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
    }
    if (raw.size() > 65536) return false;
    bool allow = false;
    std::size_t line = 0;
    while (line <= raw.size()) {
        std::size_t end = raw.find('\n', line);
        if (end == std::string::npos) end = raw.size();
        const std::string row = trim_copy(std::string_view(raw).substr(line, end - line));
        line = end + 1;
        if (end == raw.size()) line = raw.size() + 1;
        if (row.empty() || row[0] == '#') continue;
        std::string a;
        std::string b;
        std::size_t i = 0;
        while (i < row.size() && is_ws(static_cast<unsigned char>(row[i]))) ++i;
        std::size_t start = i;
        while (i < row.size() && !is_ws(static_cast<unsigned char>(row[i]))) ++i;
        a = row.substr(start, i - start);
        while (i < row.size() && is_ws(static_cast<unsigned char>(row[i]))) ++i;
        start = i;
        while (i < row.size() && !is_ws(static_cast<unsigned char>(row[i]))) ++i;
        b = row.substr(start, i - start);
        while (i < row.size() && is_ws(static_cast<unsigned char>(row[i]))) ++i;
        if (a.empty() || b.empty() || i != row.size() || !grant_id(a) || !grant_id(b)) return false;
        if (a == principal && b == capability) allow = true;
    }
    return allow;
}

std::string refusal(const std::string& dir, const std::string& principal, const std::string& capability) {
    const std::string who = principal.empty() ? std::string("this AI") : principal;
    const std::string line =
        principal.empty() ? ("<your AI name> " + capability) : (principal + " " + capability);
    const std::string how = "adding the line " + go_quote(line) + " to " + grants_path(dir);
    const std::string way =
        "the person, or the AI marked admin in ais.json, grants it by " + how +
        "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming " + capability +
        " and what you need it for";
    return "requires the " + capability + " capability, which " + who + " does not hold; " + way;
}

CallStatus operate(const std::string& dir, const std::string& owner, Request req, std::string* json, Reply* reply,
                   const std::vector<std::string>& principal, const CallOptions* opt) {
    Lock lock;
    CallStatus locked = lock_dir(dir, lock);
    if (!locked.ok()) return locked;
    int capacity = 1;
    {
        std::string data;
        std::string err;
        const ReadKind kind = read_file(dir + "/capacity", data, err);
        if (kind == ReadKind::Error) {
            if (err == "unreadable reservation ledger") return CallStatus{"server reservation capacity must be 1 to 1024", false};
            return CallStatus{err, false};
        }
        if (kind == ReadKind::Ok) {
            const std::string text = trim_copy(data);
            if (!atoi_full(text, capacity) || capacity < 1 || capacity > 1024) {
                return CallStatus{"server reservation capacity must be 1 to 1024", false};
            }
        }
    }
    std::map<std::string, Lease> leases;
    {
        std::string data;
        std::string err;
        const ReadKind kind = read_file(dir + "/leases.json", data, err);
        if (kind == ReadKind::Error) {
            if (err == "unreadable reservation ledger") return CallStatus{err, false};
            return CallStatus{err, false};
        }
        if (kind == ReadKind::Ok) {
            const LedgerKind parsed = parse_ledger(data, leases);
            if (parsed == LedgerKind::Unreadable) return CallStatus{"unreadable reservation ledger", false};
            if (parsed == LedgerKind::Invalid) return CallStatus{"invalid lease in reservation ledger", false};
        }
    }
    const bool set = req.action == "set";
    if (set) {
        const std::string who = principal.size() == 1 ? principal[0] : std::string();
        if (principal.size() != 1 || !granted(dir.substr(0, dir.rfind('/')), who, "reserve.set")) {
            const std::string parent = dir == "/" ? std::string("/") : dir.substr(0, dir.rfind('/'));
            const std::string grants_dir = parent.empty() ? std::string("/") : parent;
            return CallStatus{refusal(grants_dir, who, "reserve.set"), false};
        }
        if (!req.slots || *req.slots < 1 || *req.slots > 1024) {
            return CallStatus{"slots must be between 1 and 1024", false};
        }
        capacity = *req.slots;
        req.action = "status";
        req.slots.reset();
    }
    const std::int64_t now = now_of(opt);
    if (now < 0) return CallStatus{"reservation clock unavailable", false};
    auto random = [&](unsigned char* dst, std::size_t n) { return random_of(opt, dst, n); };
    Outcome step = transition(req, owner, leases, capacity, now, random);
    if (!step.status.ok()) return step.status;
    if (set) {
        CallStatus wrote = replace_file(dir, "capacity", std::to_string(capacity) + "\n");
        if (!wrote.ok()) return wrote;
        step.reply.state = "configured";
    }
    if (step.changed) {
        CallStatus wrote = replace_file(dir, "leases.json", encode_leases(leases));
        if (!wrote.ok()) return wrote;
    }
    if (json != nullptr) *json = encode_reply(step.reply);
    if (reply != nullptr) *reply = step.reply;
    return {};
}

CallStatus call(std::string_view context, std::string_view raw, std::string& out, Reply* reply,
                const std::vector<std::string>& extra, const CallOptions* opt) {
    std::string dir;
    std::string owner;
    if (!split_session(context, dir, owner)) return CallStatus{"invalid reservation context", false};
    if (raw.size() > 65536) return CallStatus{"invalid reservation request", false};
    Json parsed;
    if (!parse_json(raw, parsed)) return CallStatus{"invalid reservation request", false};
    Request req;
    if (!fill_request(parsed, req)) return CallStatus{"invalid reservation arguments", false};
    if (req.action == "run" || req.action == "sandbox") {
        if (extra.size() != 2) return CallStatus{"missing bound project", false};
        return run_project(dir, owner, extra[1], req, out, opt);
    }
    if (!req.argv.empty() || req.wait_seconds || req.seconds) {
        return CallStatus{"execution arguments apply only to a job", false};
    }
    std::vector<std::string> principal = extra;
    if (principal.size() > 1) principal.resize(1);
    return operate(dir, owner, std::move(req), &out, reply, principal, opt);
}

int mcp_main(int argc, char** argv, std::string_view stdin_data, std::string& stdout_text, std::string& stderr_text) {
    if (argc < 3 || argc > 5 || argv == nullptr || std::string(argv[1]) != "mcp-call") {
        stderr_text = "expected mcp-call and session context\n";
        return 2;
    }
    std::vector<std::string> extra;
    for (int i = 3; i < argc; ++i) extra.emplace_back(argv[i] == nullptr ? "" : argv[i]);
    Reply reply;
    const CallStatus st = call(argv[2] == nullptr ? std::string_view{} : std::string_view(argv[2]), stdin_data,
                               stdout_text, &reply, extra, nullptr);
    if (!st.ok()) {
        stderr_text = st.error;
        if (stderr_text.empty() || stderr_text.back() != '\n') stderr_text.push_back('\n');
        return st.no_slot ? kNoSlotExit : 1;
    }
    return 0;
}

int watch_invocation(int argc, char** argv, int& ppid, int& pgid, std::string& scratch, std::string& err) {
    if ((argc != 4 && argc != 5) || argv == nullptr || argv[1] == nullptr || std::string(argv[1]) != "--watch") {
        return 0;
    }
    int parent = 0;
    int group = 0;
    if (argv[2] == nullptr || argv[3] == nullptr || !atoi_full(argv[2], parent) || !atoi_full(argv[3], group) ||
        group <= 1) {
        err = "nova-reserve: --watch is internal: <ppid> <pgid>\n";
        return 2;
    }
    ppid = parent;
    pgid = group;
    scratch = (argc == 5 && argv[4] != nullptr) ? std::string(argv[4]) : std::string{};
    return 1;
}

int watch_invocation(int argc, char** argv, int& ppid, int& pgid, std::string& err) {
    std::string ignored;
    return watch_invocation(argc, argv, ppid, pgid, ignored, err);
}

}  // namespace nexus::reserve
