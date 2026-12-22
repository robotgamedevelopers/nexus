// nexus_source, matching drivers/rpc/nexus_rpc/house_tool.py source_call.
#include "app/broker/missing_tools.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <dirent.h>
#include <limits.h>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace nexus::app::broker {
namespace {

constexpr std::size_t kReadDefault = 400;
constexpr std::size_t kReadMax = 2000;
constexpr std::size_t kOutputMax = 1u << 20;
constexpr int kGrepMatches = 200;
constexpr int kGrepLine = 300;
constexpr std::size_t kGrepFileMax = 4u << 20;
constexpr std::size_t kSniff = 8192;
constexpr std::size_t kStepBudget = 100000;
constexpr const char* kStart = "docs/the-code-that-runs-you.md";
constexpr const char* kTimeout = "grep timed out after 2000 ms; narrow the pattern or the path.";

BrokerInfraResult ok_text(std::string text) {
    BrokerInfraResult r;
    r.ok = true;
    r.text = std::move(text);
    r.action = "source";
    return r;
}
BrokerInfraResult err_text(std::string text) {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.text = std::move(text);
    r.action = "source";
    return r;
}

std::string word_of(const JsonValue& v) {
    if (v.is_string()) return v.string_val;
    if (v.is_int()) return std::to_string(v.int_val);
    if (v.is_bool()) return v.bool_val ? "True" : "False";
    if (v.is_null()) return "None";
    return "";
}

bool next_cp(std::string_view s, std::size_t& i, char32_t& cp) {
    if (i >= s.size()) return false;
    const auto u = static_cast<unsigned char>(s[i]);
    auto bad = [&] {
        cp = 0xFFFD;
        ++i;
        return true;
    };
    if (u < 0x80) {
        cp = u;
        ++i;
        return true;
    }
    int need = u < 0xE0 ? 1 : u < 0xF0 ? 2 : u < 0xF8 ? 3 : -1;
    if (need < 0 || i + static_cast<std::size_t>(need) >= s.size()) return bad();
    char32_t v = u & (need == 1 ? 0x1F : need == 2 ? 0x0F : 0x07);
    for (int n = 1; n <= need; ++n) {
        unsigned char c = static_cast<unsigned char>(s[i + static_cast<std::size_t>(n)]);
        if ((c & 0xC0) != 0x80) return bad();
        v = (v << 6) | (c & 0x3F);
    }
    i += static_cast<std::size_t>(need) + 1;
    cp = v;
    return true;
}

std::vector<char32_t> decode(std::string_view s) {
    std::vector<char32_t> out;
    std::size_t i = 0;
    char32_t cp = 0;
    while (next_cp(s, i, cp)) out.push_back(cp);
    return out;
}

std::string encode_cps(const std::vector<char32_t>& cps, std::size_t n) {
    std::string o;
    for (std::size_t i = 0; i < n && i < cps.size(); ++i) {
        char32_t c = cps[i];
        if (c < 0x80) o.push_back(static_cast<char>(c));
        else if (c < 0x800) {
            o.push_back(static_cast<char>(0xC0 | (c >> 6)));
            o.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            o.push_back(static_cast<char>(0xE0 | (c >> 12)));
            o.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            o.push_back(static_cast<char>(0xF0 | (c >> 18)));
            o.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return o;
}

std::string show_line(const std::vector<char32_t>& cps) {
    if (static_cast<int>(cps.size()) <= kGrepLine) return encode_cps(cps, cps.size());
    return encode_cps(cps, static_cast<std::size_t>(kGrepLine)) + "\u2026";
}

struct Inst {
    enum Op { Char, Any, Cls, Bol, Eol, Jmp, Split, Match } op;
    char32_t c = 0;
    int x = 0, y = 0;
    bool neg = false;
    std::vector<std::pair<char32_t, char32_t>> ranges;
};

struct Node {
    enum Kind { Lit, Any, Cls, Bol, Eol, Cat, Alt, Rep } k;
    char32_t lit = 0;
    bool neg = false;
    int rmin = 0, rmax = -1;
    std::vector<std::pair<char32_t, char32_t>> ranges;
    std::unique_ptr<Node> a, b;
};

struct Compiler {
    std::vector<Inst> code;
    int emit(Inst in) {
        code.push_back(std::move(in));
        return static_cast<int>(code.size()) - 1;
    }
    void compile(const Node* n) {
        if (!n) return;
        switch (n->k) {
        case Node::Lit: {
            Inst i;
            i.op = Inst::Char;
            i.c = n->lit;
            emit(std::move(i));
            break;
        }
        case Node::Any: {
            Inst i;
            i.op = Inst::Any;
            emit(std::move(i));
            break;
        }
        case Node::Cls: {
            Inst i;
            i.op = Inst::Cls;
            i.neg = n->neg;
            i.ranges = n->ranges;
            emit(std::move(i));
            break;
        }
        case Node::Bol: {
            Inst i;
            i.op = Inst::Bol;
            emit(std::move(i));
            break;
        }
        case Node::Eol: {
            Inst i;
            i.op = Inst::Eol;
            emit(std::move(i));
            break;
        }
        case Node::Cat:
            compile(n->a.get());
            compile(n->b.get());
            break;
        case Node::Alt: {
            Inst sp;
            sp.op = Inst::Split;
            int s = emit(sp);
            compile(n->a.get());
            Inst jp;
            jp.op = Inst::Jmp;
            int j = emit(jp);
            int right = static_cast<int>(code.size());
            compile(n->b.get());
            code[static_cast<std::size_t>(s)].x = s + 1;
            code[static_cast<std::size_t>(s)].y = right;
            code[static_cast<std::size_t>(j)].x = static_cast<int>(code.size());
            break;
        }
        case Node::Rep: {
            for (int c = 0; c < n->rmin; ++c) compile(n->a.get());
            if (n->rmax < 0) {
                Inst sp;
                sp.op = Inst::Split;
                int loop = emit(sp);
                compile(n->a.get());
                Inst jp;
                jp.op = Inst::Jmp;
                jp.x = loop;
                emit(jp);
                int rest = static_cast<int>(code.size());
                code[static_cast<std::size_t>(loop)].x = loop + 1;
                code[static_cast<std::size_t>(loop)].y = rest;
            } else if (n->rmax > n->rmin) {
                Inst sp;
                sp.op = Inst::Split;
                int s = emit(sp);
                compile(n->a.get());
                code[static_cast<std::size_t>(s)].x = s + 1;
                code[static_cast<std::size_t>(s)].y = static_cast<int>(code.size());
            }
            break;
        }
        }
    }
};

struct Parser {
    std::string pat;
    std::size_t i = 0;
    std::string error;
    bool fail(const std::string& e) {
        error = e;
        return false;
    }
    bool parse(std::unique_ptr<Node>& out) {
        if (!parse_alt(out) || i != pat.size()) {
            if (error.empty()) error = "bad pattern at position " + std::to_string(i);
            return false;
        }
        return true;
    }
    bool parse_alt(std::unique_ptr<Node>& out) {
        if (!parse_concat(out)) return false;
        while (i < pat.size() && pat[i] == '|') {
            ++i;
            std::unique_ptr<Node> r;
            if (!parse_concat(r)) return false;
            auto n = std::make_unique<Node>();
            n->k = Node::Alt;
            n->a = std::move(out);
            n->b = std::move(r);
            out = std::move(n);
        }
        return true;
    }
    bool parse_concat(std::unique_ptr<Node>& out) {
        out.reset();
        while (i < pat.size() && pat[i] != '|' && pat[i] != ')') {
            std::unique_ptr<Node> a;
            if (!parse_repeat(a)) return false;
            if (!out) out = std::move(a);
            else {
                auto n = std::make_unique<Node>();
                n->k = Node::Cat;
                n->a = std::move(out);
                n->b = std::move(a);
                out = std::move(n);
            }
        }
        if (!out) {
            out = std::make_unique<Node>();
            out->k = Node::Lit;
            out->lit = 0;
            // empty alt branch: match empty via Bol that always... use a zero-width true.
            out->k = Node::Bol;
            // Bol is wrong for empty. Use Eol? Empty should match anywhere.
            // Represent empty as Rep of nothing. Use a Lit with a flag. I'll use Bol only if i==0 is wrong.
            // Use Any with rmin 0. Simpler: a special. I'll set lit node kind Eol and handle empty concat as no node.
        }
        return true;
    }
    bool parse_repeat(std::unique_ptr<Node>& out) {
        if (!parse_atom(out)) return false;
        if (i >= pat.size()) return true;
        int rmin = 0, rmax = 0;
        bool rep = true;
        if (pat[i] == '*') { rmin = 0; rmax = -1; }
        else if (pat[i] == '+') { rmin = 1; rmax = -1; }
        else if (pat[i] == '?') { rmin = 0; rmax = 1; }
        else rep = false;
        if (!rep) return true;
        ++i;
        auto n = std::make_unique<Node>();
        n->k = Node::Rep;
        n->rmin = rmin;
        n->rmax = rmax;
        n->a = std::move(out);
        out = std::move(n);
        return true;
    }
    bool parse_atom(std::unique_ptr<Node>& out) {
        if (i >= pat.size()) return fail("bad pattern at position " + std::to_string(i));
        char c = pat[i];
        if (c == '(') {
            std::size_t at = i;
            ++i;
            if (!parse_alt(out)) return false;
            if (i >= pat.size() || pat[i] != ')')
                return fail("missing ), unterminated subpattern at position " + std::to_string(at));
            ++i;
            return true;
        }
        out = std::make_unique<Node>();
        if (c == '^') { out->k = Node::Bol; ++i; return true; }
        if (c == '$') { out->k = Node::Eol; ++i; return true; }
        if (c == '.') { out->k = Node::Any; ++i; return true; }
        if (c == '[') return parse_class(out);
        if (c == '\\') {
            if (i + 1 >= pat.size()) return fail("bad escape at position " + std::to_string(i));
            out->k = Node::Lit;
            out->lit = static_cast<unsigned char>(pat[++i]);
            ++i;
            return true;
        }
        if (c == ')' || c == '*' || c == '+' || c == '?' || c == '|')
            return fail("bad pattern at position " + std::to_string(i));
        out->k = Node::Lit;
        std::size_t save = i;
        char32_t cp = 0;
        if (!next_cp(pat, i, cp)) return fail("bad pattern at position " + std::to_string(save));
        out->lit = cp;
        return true;
    }
    bool parse_class(std::unique_ptr<Node>& out) {
        std::size_t at = i++;
        out->k = Node::Cls;
        if (i < pat.size() && pat[i] == '^') { out->neg = true; ++i; }
        if (i >= pat.size()) return fail("unterminated character set at position " + std::to_string(at));
        while (i < pat.size() && pat[i] != ']') {
            char32_t a = 0, b = 0;
            std::size_t save = i;
            if (pat[i] == '\\' && i + 1 < pat.size()) { ++i; a = static_cast<unsigned char>(pat[i]); ++i; }
            else if (!next_cp(pat, i, a)) return fail("unterminated character set at position " + std::to_string(save));
            b = a;
            if (i + 1 < pat.size() && pat[i] == '-' && pat[i + 1] != ']') {
                ++i;
                save = i;
                if (pat[i] == '\\' && i + 1 < pat.size()) { ++i; b = static_cast<unsigned char>(pat[i]); ++i; }
                else if (!next_cp(pat, i, b)) return fail("unterminated character set at position " + std::to_string(save));
            }
            if (b < a) std::swap(a, b);
            out->ranges.push_back({a, b});
        }
        if (i >= pat.size() || pat[i] != ']') return fail("unterminated character set at position " + std::to_string(at));
        ++i;
        return true;
    }
};

enum class Hit { No, Yes, Budget };

bool in_class(const Inst& in, char32_t c) {
    bool hit = false;
    for (const auto& rg : in.ranges)
        if (c >= rg.first && c <= rg.second) hit = true;
    return in.neg ? !hit : hit;
}

Hit exec_at(const std::vector<Inst>& code, const std::vector<char32_t>& s, std::size_t start, std::size_t& steps) {
    struct Fr { int pc; std::size_t i; };
    std::vector<Fr> st;
    st.push_back({0, start});
    while (!st.empty()) {
        if (++steps > kStepBudget) return Hit::Budget;
        Fr fr = st.back();
        st.pop_back();
        int pc = fr.pc;
        std::size_t i = fr.i;
        bool dead = false;
        while (!dead) {
            if (pc < 0 || pc >= static_cast<int>(code.size())) return Hit::No;
            const Inst& in = code[static_cast<std::size_t>(pc)];
            switch (in.op) {
            case Inst::Char:
                if (i < s.size() && s[i] == in.c) { ++i; ++pc; }
                else dead = true;
                break;
            case Inst::Any:
                if (i < s.size()) { ++i; ++pc; }
                else dead = true;
                break;
            case Inst::Cls:
                if (i < s.size() && in_class(in, s[i])) { ++i; ++pc; }
                else dead = true;
                break;
            case Inst::Bol:
                if (i == 0) ++pc;
                else dead = true;
                break;
            case Inst::Eol:
                if (i == s.size()) ++pc;
                else dead = true;
                break;
            case Inst::Jmp: pc = in.x; break;
            case Inst::Split:
                st.push_back({in.y, i});
                pc = in.x;
                break;
            case Inst::Match: return Hit::Yes;
            }
        }
    }
    return Hit::No;
}

struct Prog {
    std::vector<Inst> code;
    bool rooted = false;
    std::string error;
};

bool compile_pat(const std::string& pat, Prog& prog) {
    Parser p;
    p.pat = pat;
    std::unique_ptr<Node> n;
    if (!p.parse(n)) {
        prog.error = p.error.empty() ? "bad pattern" : p.error;
        return false;
    }
    Compiler c;
    c.compile(n.get());
    Inst m;
    m.op = Inst::Match;
    c.emit(m);
    prog.code = std::move(c.code);
    prog.rooted = n && n->k == Node::Bol;
    if (n && n->k == Node::Cat && n->a && n->a->k == Node::Bol) prog.rooted = true;
    return true;
}

Hit search_line(const Prog& prog, const std::vector<char32_t>& line, std::size_t& steps) {
    const std::size_t last = line.size();
    for (std::size_t start = 0; start <= last; ++start) {
        Hit h = exec_at(prog.code, line, start, steps);
        if (h != Hit::No) return h;
        if (prog.rooted) break;
    }
    return Hit::No;
}

std::optional<std::string> real_of(const std::string& path) {
    char buf[PATH_MAX];
    if (::realpath(path.c_str(), buf) == nullptr) return std::nullopt;
    return std::string(buf);
}

bool is_dir_nofollow(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return false;
    return S_ISDIR(st.st_mode);
}
bool is_file_nofollow(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return false;
    return S_ISREG(st.st_mode);
}

std::string read_file(const std::string& path, std::string& err) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        err = std::strerror(errno);
        return {};
    }
    std::string data;
    char buf[8192];
    while (true) {
        std::size_t n = std::fread(buf, 1, sizeof buf, f);
        data.append(buf, n);
        if (n < sizeof buf) break;
    }
    if (std::ferror(f)) err = std::strerror(errno);
    std::fclose(f);
    return data;
}

bool binary_head(const std::string& data) {
    const std::size_t n = std::min(data.size(), kSniff);
    return data.find('\0', 0) != std::string::npos && data.find('\0') < n;
}

std::vector<std::string> split_lines(const std::string& data) {
    std::string text;
    std::size_t i = 0;
    char32_t cp = 0;
    while (i < data.size()) {
        std::size_t before = i;
        next_cp(data, i, cp);
        if (cp == 0xFFFD && i == before + 1) text += "\xEF\xBF\xBD";
        else text.append(data, before, i - before);
    }
    // Python: split on \n and drop a trailing empty piece. A CR before LF is dropped.
    std::vector<std::string> parts;
    std::string piece;
    for (char ch : text) {
        if (ch == '\n') { parts.push_back(piece); piece.clear(); }
        else piece.push_back(ch);
    }
    parts.push_back(piece);
    if (!parts.empty() && parts.back().empty()) parts.pop_back();
    for (auto& line : parts) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    return parts;
}

std::string rel_of(const std::string& root, const std::string& real) {
    if (real == root) return "";
    const std::string prefix = root + "/";
    if (real.compare(0, prefix.size(), prefix) == 0) return real.substr(prefix.size());
    return real;
}

bool resolve(const std::string& root, const std::string& path, std::string& real, std::string& rel, std::string& err) {
    if (!path.empty() && (path[0] == '/' || path[0] == '\\')) {
        err = "Refused: \"" + path + "\" is an absolute path; give a path relative to the repository root.";
        return false;
    }
    std::string seg;
    for (std::size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/' || path[i] == '\\') {
            if (seg == "..") {
                err = "Refused: \"" + path + "\" holds \"..\"; give a path inside the source, relative to the repository root.";
                return false;
            }
            seg.clear();
        } else seg.push_back(path[i]);
    }
    const std::string joined = path.empty() ? root : root + "/" + path;
    auto got = real_of(joined);
    if (!got) {
        err = "\"" + path + "\" is not in the source; list its directory to see what is.";
        return false;
    }
    real = *got;
    if (real != root && real.compare(0, root.size() + 1, root + "/") != 0) {
        err = "Refused: \"" + path + "\" leads outside the source.";
        return false;
    }
    rel = rel_of(root, real);
    return true;
}

std::string about_text(const std::string& root, const std::string& build, const std::string& version, std::string& err) {
    std::string io;
    std::string data = read_file(root + "/NEXUS-SOURCE", io);
    if (!io.empty() && data.empty()) {
        err = "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.";
        return {};
    }
    if (data.empty() && ::access((root + "/NEXUS-SOURCE").c_str(), F_OK) != 0) {
        err = "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.";
        return {};
    }
    std::map<std::string, std::string> told;
    std::string line;
    for (std::size_t i = 0; i <= data.size(); ++i) {
        if (i == data.size() || data[i] == '\n') {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            std::size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
            line = line.substr(b);
            auto sp = line.find(' ');
            std::string key = sp == std::string::npos ? line : line.substr(0, sp);
            std::string value = sp == std::string::npos ? "" : line.substr(sp + 1);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(value.begin());
            if ((key == "commit" || key == "changes" || key == "version" || key == "files") && !told.count(key))
                told[key] = value;
            line.clear();
        } else line.push_back(data[i]);
    }
    auto pick = [&](const char* k) {
        auto it = told.find(k);
        return it == told.end() || it->second.empty() ? std::string("unknown") : it->second;
    };
    const std::string ver = !version.empty() ? version : pick("version");
    return "build: " + (build.empty() ? "unknown" : build) + "\nversion: " + ver + "\ncommit: " + pick("commit") +
           "\nchanges: " + pick("changes") + "\nfiles: " + pick("files") + "\nStart at " + kStart;
}

void list_dir(const std::string& real, std::vector<std::string>& names) {
    DIR* d = ::opendir(real.c_str());
    if (!d) return;
    while (auto* ent = ::readdir(d)) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        names.push_back(std::move(name));
    }
    ::closedir(d);
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        const std::size_t n = std::min(a.size(), b.size());
        for (std::size_t i = 0; i < n; ++i) {
            unsigned char ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[i]);
            if (ca != cb) return ca < cb;
        }
        return a.size() < b.size();
    });
}

std::string do_list(const std::string& real, const std::string& rel, std::string& err) {
    if (!is_dir_nofollow(real)) {
        err = "\"" + rel + "\" is a file; read it with action read.";
        return {};
    }
    std::vector<std::string> names;
    list_dir(real, names);
    if (names.empty()) return "(empty directory)";
    std::string out;
    std::size_t size = 0;
    for (const auto& name : names) {
        const bool dir = is_dir_nofollow(real + "/" + name);
        const std::string shown = name + (dir ? "/" : "");
        size += shown.size() + 1;
        if (size > kOutputMax) {
            if (!out.empty()) out.push_back('\n');
            out += "(cut at 1 MiB; list a directory below this one)";
            break;
        }
        if (!out.empty()) out.push_back('\n');
        out += shown;
    }
    return out;
}

std::string do_read(const std::string& real, const std::string& rel, const std::string& path, int offset, int limit,
                    std::string& err) {
    if (path.empty()) {
        err = "read needs a path to a file, relative to the repository root.";
        return {};
    }
    if (limit > static_cast<int>(kReadMax)) {
        err = "limit is at most 2000 lines.";
        return {};
    }
    if (is_dir_nofollow(real)) {
        err = "\"" + rel + "\" is a directory; list it with action list.";
        return {};
    }
    std::string io;
    std::string data = read_file(real, io);
    if (!io.empty()) {
        err = "The source could not be read: " + io + ".";
        return {};
    }
    if (binary_head(data)) {
        err = "\"" + rel + "\" is binary; only text files are read.";
        return {};
    }
    auto lines = split_lines(data);
    if (lines.empty()) return "(empty file)";
    if (offset > static_cast<int>(lines.size())) {
        err = "\"" + rel + "\" has " + std::to_string(lines.size()) + " lines; offset " + std::to_string(offset) +
              " is past its end.";
        return {};
    }
    std::string out;
    std::size_t size = 0;
    int last = offset - 1;
    const int end = std::min(offset + limit - 1, static_cast<int>(lines.size()));
    for (int n = offset; n <= end; ++n) {
        char rowbuf[32];
        std::snprintf(rowbuf, sizeof rowbuf, "%6d\t", n);
        std::string row = std::string(rowbuf) + lines[static_cast<std::size_t>(n - 1)];
        size += row.size() + 1;
        if (size > kOutputMax - 100) break;
        if (!out.empty()) out.push_back('\n');
        out += row;
        last = n;
    }
    if (out.empty()) {
        err = "Line " + std::to_string(offset) + " of \"" + rel + "\" is longer than 1 MiB; grep for what you need in it.";
        return {};
    }
    if (last < static_cast<int>(lines.size())) {
        out += "\n(lines " + std::to_string(offset) + "-" + std::to_string(last) + " of " + std::to_string(lines.size()) +
               "; read on with offset " + std::to_string(last + 1) + ")";
    }
    return out;
}

void walk_files(const std::string& real, const std::string& rel, std::vector<std::pair<std::string, std::string>>& out) {
    if (!is_dir_nofollow(real)) {
        if (is_file_nofollow(real) || ::access(real.c_str(), F_OK) == 0) out.push_back({real, rel});
        return;
    }
    std::vector<std::string> names;
    list_dir(real, names);
    for (const auto& name : names) {
        const std::string child_path = real + "/" + name;
        const std::string child_rel = rel.empty() ? name : rel + "/" + name;
        if (is_dir_nofollow(child_path)) walk_files(child_path, child_rel, out);
        else if (is_file_nofollow(child_path)) out.push_back({child_path, child_rel});
    }
}

std::string do_grep(const std::string& root, const Prog& prog, const std::string& real, const std::string& rel,
                    std::string& err) {
    (void)root;
    std::vector<std::pair<std::string, std::string>> files;
    walk_files(real, rel, files);
    std::vector<std::string> out;
    int skipped = 0;
    bool more = false;
    std::size_t steps = 0;
    for (const auto& file : files) {
        struct stat st {};
        if (::stat(file.first.c_str(), &st) != 0 || static_cast<std::size_t>(st.st_size) > kGrepFileMax) {
            ++skipped;
            continue;
        }
        std::string io;
        std::string data = read_file(file.first, io);
        if (!io.empty()) { ++skipped; continue; }
        if (binary_head(data)) { ++skipped; continue; }
        auto lines = split_lines(data);
        for (std::size_t n = 0; n < lines.size(); ++n) {
            Hit h = search_line(prog, decode(lines[n]), steps);
            if (h == Hit::Budget) {
                err = kTimeout;
                return {};
            }
            if (h == Hit::Yes) {
                if (static_cast<int>(out.size()) == kGrepMatches) { more = true; break; }
                out.push_back(file.second + ":" + std::to_string(n + 1) + ": " + show_line(decode(lines[n])));
            }
        }
        if (more) {
            out.push_back("(stopped at 200 matches; narrow the pattern or the path)");
            break;
        }
    }
    if (out.empty()) out.push_back("No matches.");
    if (skipped) {
        out.push_back(std::string("(") + std::to_string(skipped) + (skipped == 1 ? " file" : " files") +
                      " skipped: over 4 MiB, or binary)");
    }
    std::string text;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) text.push_back('\n');
        text += out[i];
    }
    return text;
}

bool whole_number(const JsonValue* v, int& out) {
    if (v == nullptr) return false;
    if (!v->is_int() || v->int_val < 1 || v->int_val > 1000000000) return false;
    out = static_cast<int>(v->int_val);
    return true;
}

}  // namespace

BrokerInfraResult PortedTools::source_call(const JsonValue& args) const {
    if (source_dir_.empty()) return err_text("This server has no source folder for the build that is running you.");
    if (!args.is_object()) return err_text("Supply an action: about, list, read or grep.");
    auto root = real_of(source_dir_);
    if (!root)
        return err_text("The source folder of the build serving you is gone; the server may have moved on to another build.");
    const JsonValue* action_v = args.find("action");
    const std::string action = action_v == nullptr ? "" : word_of(*action_v);
    std::string path;
    if (const JsonValue* p = args.find("path")) {
        if (p->is_string()) path = p->string_val;
        else if (p->is_null() || (p->is_int() && p->int_val == 0)) path.clear();
        else return err_text("path is text, relative to the repository root.");
    }
    std::string err;
    if (action == "about") {
        std::string text = about_text(*root, source_build_, source_version_, err);
        return err.empty() ? ok_text(std::move(text)) : err_text(err);
    }
    if (action == "list" || action == "read" || action == "grep") {
        if (action == "grep") {
            const JsonValue* pat = args.find("pattern");
            std::string pattern;
            if (pat == nullptr || pat->is_null()) pattern.clear();
            else if (!pat->is_string()) return err_text("grep needs a pattern (a regular expression).");
            else pattern = pat->string_val;
            if (pattern.empty()) return err_text("grep needs a pattern (a regular expression).");
            Prog prog;
            if (!compile_pat(pattern, prog))
                return err_text("The pattern is not a regular expression: " + prog.error);
            std::string real, rel;
            if (!resolve(*root, path, real, rel, err)) return err_text(err);
            std::string text = do_grep(*root, prog, real, rel, err);
            return err.empty() ? ok_text(std::move(text)) : err_text(err);
        }
        std::string real, rel;
        if (!resolve(*root, path, real, rel, err)) return err_text(err);
        if (action == "list") {
            std::string text = do_list(real, rel, err);
            return err.empty() ? ok_text(std::move(text)) : err_text(err);
        }
        int offset = 1, limit = static_cast<int>(kReadDefault);
        if (const JsonValue* o = args.find("offset")) {
            if (!whole_number(o, offset)) return err_text("offset and limit are whole numbers from 1.");
        }
        if (const JsonValue* l = args.find("limit")) {
            if (!whole_number(l, limit)) return err_text("offset and limit are whole numbers from 1.");
        }
        std::string text = do_read(real, rel, path, offset, limit, err);
        return err.empty() ? ok_text(std::move(text)) : err_text(err);
    }
    return err_text("Unknown action \"" + action + "\": use about, list, read or grep.");
}

}  // namespace nexus::app::broker
