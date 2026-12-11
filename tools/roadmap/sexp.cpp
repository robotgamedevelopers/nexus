#include "sexp.hpp"

#include <cstdint>
#include <limits>

namespace {

SexpError refuse(const std::string& file, const std::string& reason) {
    SexpError e;
    e.file = file;
    e.reason = reason;
    if (file.empty()) e.text = "sexp: " + reason;
    else e.text = "sexp file=" + file + ": " + reason;
    return e;
}

ReadOut fail(const std::string& file, const std::string& reason) {
    ReadOut o;
    o.error = refuse(file, reason);
    return o;
}

bool is_boundary(unsigned char c) {
    switch (c) {
    case ' ': case '\t': case '\r': case '\n': case '\f':
    case '(': case ')': case ';': case '"':
    case '#': case '|': case '\'': case '`': case ',': case '\\':
        return true;
    default:
        return false;
    }
}

// Refuses evaluation forms at their byte. String and comment bytes are opaque.
std::optional<SexpError> scan_syntax(const std::string& file, const std::string& data) {
    bool in_string = false;
    bool escaped = false;
    const auto n = data.size();
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (in_string && escaped) {
            escaped = false;
            continue;
        }
        if (in_string && c == '\\') {
            escaped = true;
            continue;
        }
        if (c == '"') {
            in_string = !in_string;
            continue;
        }
        if (in_string) continue;
        if (c == ';') {
            while (i < n && data[i] != '\n' && data[i] != '\r') ++i;
            continue;
        }
        if (c == '#') {
            return refuse(file, "dispatch macro at byte=" + std::to_string(i) +
                                    "; the file is data, never a program, so remove it");
        }
        if (c == '|') return refuse(file, "multiple escape at byte=" + std::to_string(i));
        if (c == '\'') return refuse(file, "quote at byte=" + std::to_string(i));
        if (c == '`') return refuse(file, "backquote at byte=" + std::to_string(i));
        if (c == ',') return refuse(file, "unquote at byte=" + std::to_string(i));
        if (c == '\\') return refuse(file, "single escape at byte=" + std::to_string(i));
    }
    return std::nullopt;
}

struct Reader {
    std::string file;
    const std::string* data = nullptr;
    std::size_t pos = 0;
    int depth = 0;
    int nodes = 0;
    Limits limits;

    void skip() {
        const std::string& d = *data;
        while (pos < d.size()) {
            const unsigned char c = static_cast<unsigned char>(d[pos]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') {
                ++pos;
                continue;
            }
            if (c == ';') {
                while (pos < d.size() && d[pos] != '\n' && d[pos] != '\r') ++pos;
                continue;
            }
            return;
        }
    }

    std::optional<SexpError> node(int off) {
        ++nodes;
        if (nodes > limits.max_nodes) {
            return refuse(file, "past max-nodes=" + std::to_string(limits.max_nodes) + " at byte=" +
                                    std::to_string(off) + "; refused whole, never truncated");
        }
        return std::nullopt;
    }

    ReadOut form();
    ReadOut list();
    ReadOut str();
    ReadOut keyword();
    ReadOut integer();
    ReadOut symbol();
};

ReadOut Reader::symbol() {
    const std::string& d = *data;
    const int start = static_cast<int>(pos);
    while (pos < d.size() && !is_boundary(static_cast<unsigned char>(d[pos]))) ++pos;
    if (static_cast<int>(pos) == start) return fail(file, "forbidden token at byte=" + std::to_string(start));
    if (auto e = node(start)) {
        ReadOut o;
        o.error = *e;
        return o;
    }
    Form f;
    f.kind = Kind::Symbol;
    f.offset = start;
    f.end = static_cast<int>(pos);
    f.value = d.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(f.end - start));
    return ReadOut{f, std::nullopt};
}

ReadOut Reader::list() {
    const std::string& d = *data;
    const int start = static_cast<int>(pos);
    ++pos;
    ++depth;
    struct DepthGuard {
        Reader* r;
        ~DepthGuard() { --r->depth; }
    } guard{this};
    if (depth > limits.max_depth) {
        return fail(file, "past max-depth=" + std::to_string(limits.max_depth) + " at byte=" +
                              std::to_string(start) + "; refused whole, never truncated");
    }
    Form out;
    out.kind = Kind::List;
    out.offset = start;
    for (;;) {
        skip();
        if (pos >= d.size()) {
            return fail(file, "unbalanced form; input ended at byte=" + std::to_string(pos));
        }
        if (d[pos] == ')') {
            ++pos;
            out.end = static_cast<int>(pos);
            return ReadOut{std::move(out), std::nullopt};
        }
        ReadOut item = form();
        if (item.error) return item;
        out.list.push_back(std::move(item.form));
    }
}

ReadOut Reader::str() {
    const std::string& d = *data;
    const int start = static_cast<int>(pos);
    ++pos;
    std::string b;
    while (pos < d.size()) {
        const unsigned char c = static_cast<unsigned char>(d[pos]);
        if (c == '"') {
            ++pos;
            if (auto e = node(start)) {
                ReadOut o;
                o.error = *e;
                return o;
            }
            Form f;
            f.kind = Kind::String;
            f.offset = start;
            f.end = static_cast<int>(pos);
            f.value = std::move(b);
            return ReadOut{std::move(f), std::nullopt};
        }
        if (c == '\\') {
            ++pos;
            if (pos >= d.size()) return fail(file, "unterminated string at byte=" + std::to_string(start));
            b.push_back(d[pos]);
            ++pos;
            continue;
        }
        b.push_back(static_cast<char>(c));
        ++pos;
    }
    return fail(file, "unterminated string at byte=" + std::to_string(start));
}

ReadOut Reader::keyword() {
    const std::string& d = *data;
    const int start = static_cast<int>(pos);
    ++pos;
    const std::size_t begin = pos;
    while (pos < d.size() && !is_boundary(static_cast<unsigned char>(d[pos]))) ++pos;
    const std::string name = d.substr(begin, pos - begin);
    if (name.empty() || name.find(':') != std::string::npos) {
        return fail(file, "forbidden token at byte=" + std::to_string(start));
    }
    if (auto e = node(start)) {
        ReadOut o;
        o.error = *e;
        return o;
    }
    Form f;
    f.kind = Kind::Keyword;
    f.offset = start;
    f.end = static_cast<int>(pos);
    f.value = name;
    return ReadOut{std::move(f), std::nullopt};
}

ReadOut Reader::integer() {
    const std::string& d = *data;
    const int start = static_cast<int>(pos);
    if (d[pos] == '+' || d[pos] == '-') ++pos;
    const std::size_t begin = pos;
    while (pos < d.size() && d[pos] >= '0' && d[pos] <= '9') ++pos;
    if (pos == begin || (pos < d.size() && !is_boundary(static_cast<unsigned char>(d[pos])))) {
        return fail(file, "forbidden token at byte=" + std::to_string(start));
    }
    std::int64_t n = 0;
    if (d[static_cast<std::size_t>(start)] == '-') {
        for (std::size_t k = begin; k < pos; ++k) {
            const std::int64_t dig = static_cast<unsigned char>(d[k]) - '0';
            if (n < (std::numeric_limits<std::int64_t>::min() + dig) / 10) {
                return fail(file, "forbidden token at byte=" + std::to_string(start));
            }
            n = n * 10 - dig;
        }
    } else {
        for (std::size_t k = begin; k < pos; ++k) {
            const std::int64_t dig = static_cast<unsigned char>(d[k]) - '0';
            if (n > (std::numeric_limits<std::int64_t>::max() - dig) / 10) {
                return fail(file, "forbidden token at byte=" + std::to_string(start));
            }
            n = n * 10 + dig;
        }
    }
    if (auto e = node(start)) {
        ReadOut o;
        o.error = *e;
        return o;
    }
    Form f;
    f.kind = Kind::Integer;
    f.offset = start;
    f.end = static_cast<int>(pos);
    f.i = n;
    return ReadOut{std::move(f), std::nullopt};
}

ReadOut Reader::form() {
    skip();
    const std::string& d = *data;
    if (pos >= d.size()) return fail(file, "unbalanced form; input ended at byte=" + std::to_string(pos));
    const unsigned char c = static_cast<unsigned char>(d[pos]);
    if (c == '(') return list();
    if (c == '"') return str();
    if (c == ':') return keyword();
    if (c == '+' || c == '-' || (c >= '0' && c <= '9')) return integer();
    return symbol();
}

}  // namespace

ReadOut sexp_read(const std::string& file, const std::string& data, Limits limits) {
    if (limits.max_bytes <= 0 || limits.max_depth <= 0 || limits.max_nodes <= 0) {
        return fail(file, "the reader's three bounds must all be positive; refusing to guess");
    }
    if (static_cast<int>(data.size()) > limits.max_bytes || data.size() > static_cast<std::size_t>(limits.max_bytes)) {
        return fail(file, "past max-bytes=" + std::to_string(limits.max_bytes) + " (file is " +
                              std::to_string(data.size()) + " bytes); refused whole, never truncated");
    }
    if (auto e = scan_syntax(file, data)) {
        ReadOut o;
        o.error = *e;
        return o;
    }
    Reader r;
    r.file = file;
    r.data = &data;
    r.limits = limits;
    ReadOut form = r.form();
    if (form.error) return form;
    r.skip();
    if (r.pos < data.size()) {
        return fail(file, "trailing bytes after one form, at byte=" + std::to_string(r.pos));
    }
    return form;
}
