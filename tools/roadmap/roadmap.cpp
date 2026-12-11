#include "roadmap.hpp"
#include "quote.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <utility>

namespace fs = std::filesystem;

namespace {

constexpr int kMaxNodes = 10000;
constexpr int kMaxDepth = 64;
constexpr Limits kReadLimits{5 << 20, 64, 5 << 20};
constexpr const char* kEvidenceDir = "roadmap-evidence";

std::string problem(const std::string& file, const std::string& msg) {
    return "roadmap: file=" + file + " " + msg;
}

struct Rd {
    Form form;
    std::string error;
};

Rd read_form(const std::string& file, const std::string& data) {
    ReadOut top = sexp_read(file, data, kReadLimits);
    if (top.error) return {{}, "roadmap: file=" + file + ": " + top.error->reason};
    return {std::move(top.form), ""};
}

bool is_unicode_space(unsigned int cp) {
    switch (cp) {
    case 0x0009: case 0x000A: case 0x000B: case 0x000C: case 0x000D:
    case 0x0020: case 0x0085: case 0x00A0: case 0x1680:
    case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
        return true;
    default:
        return cp >= 0x2000 && cp <= 0x200A;
    }
}

// One UTF-8 code point. Invalid bytes are one non-space unit.
bool next_cp(const std::string& s, std::size_t& i, unsigned int& cp, bool& space) {
    if (i >= s.size()) return false;
    const auto c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
        cp = c;
        space = is_unicode_space(cp);
        ++i;
        return true;
    }
    int need = c < 0xE0 ? 1 : c < 0xF0 ? 2 : c < 0xF8 ? 3 : 0;
    if (need == 0 || i + static_cast<std::size_t>(need) >= s.size()) {
        cp = 0xFFFD;
        space = false;
        ++i;
        return true;
    }
    unsigned int v = c & (need == 1 ? 0x1F : need == 2 ? 0x0F : 0x07);
    for (int k = 1; k <= need; ++k) {
        unsigned char cc = static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
        if ((cc & 0xC0) != 0x80) {
            cp = 0xFFFD;
            space = false;
            ++i;
            return true;
        }
        v = (v << 6) | (cc & 0x3F);
    }
    i += static_cast<std::size_t>(need) + 1;
    cp = v;
    space = is_unicode_space(cp);
    return true;
}

std::string trim_space(const std::string& s) {
    std::size_t i = 0;
    std::size_t start = 0;
    bool any = false;
    while (i < s.size()) {
        std::size_t at = i;
        unsigned int cp = 0;
        bool sp = false;
        next_cp(s, i, cp, sp);
        if (!sp) {
            start = at;
            any = true;
            break;
        }
    }
    if (!any) return "";
    std::size_t end = s.size();
    // Walk again, remember the end of the last non-space.
    i = start;
    while (i < s.size()) {
        std::size_t at = i;
        unsigned int cp = 0;
        bool sp = false;
        next_cp(s, i, cp, sp);
        if (!sp) end = i;
        (void)at;
    }
    return s.substr(start, end - start);
}

bool is_blank_rune(unsigned int cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f';
}

bool non_blank(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        unsigned int cp = 0;
        bool sp = false;
        // Blank test is on the decoded rune, but only the five ASCII blanks.
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (!is_blank_rune(c)) return true;
            ++i;
            continue;
        }
        next_cp(s, i, cp, sp);
        return true;
    }
    return false;
}

std::string flat_text(const std::string& s) {
    std::string out;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        if (!out.empty()) out.push_back(' ');
        out += cur;
        cur.clear();
    };
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80 && is_blank_rune(c)) {
            flush();
            ++i;
            continue;
        }
        if (c < 0x80) {
            cur.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        std::size_t at = i;
        unsigned int cp = 0;
        bool sp = false;
        next_cp(s, i, cp, sp);
        cur.append(s, at, i - at);
    }
    flush();
    return out;
}

bool equal_fold_nil(const std::string& s) {
    if (s.size() != 3) return false;
    auto low = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c); };
    return low(static_cast<unsigned char>(s[0])) == 'n' && low(static_cast<unsigned char>(s[1])) == 'i' &&
           low(static_cast<unsigned char>(s[2])) == 'l';
}

bool is_nil(const Form& f, bool ok) {
    return !ok || (f.kind == Kind::Symbol && equal_fold_nil(f.value)) || (f.kind == Kind::List && f.list.empty());
}

struct Plist {
    std::map<std::string, Form> m;
    std::string error;
};

Plist plist(const std::string& file, const std::string& at, const Form& f) {
    if (f.kind != Kind::List || f.list.size() % 2 != 0) {
        return {{}, problem(file, at + ": want a (:key value ...) property list")};
    }
    std::map<std::string, Form> out;
    for (std::size_t i = 0; i < f.list.size(); i += 2) {
        const Form& k = f.list[i];
        if (k.kind != Kind::Keyword) {
            return {{}, problem(file, at + ": want a :key at byte=" + std::to_string(k.offset))};
        }
        if (out.count(k.value)) return {{}, problem(file, at + ": key :" + k.value + " stands twice")};
        out.emplace(k.value, f.list[i + 1]);
    }
    return {std::move(out), ""};
}

std::pair<std::string, bool> str_val(const std::map<std::string, Form>& m, const std::string& k) {
    auto it = m.find(k);
    if (it == m.end() || it->second.kind != Kind::String) return {"", false};
    return {it->second.value, true};
}

struct StrList {
    bool nil = false;
    std::vector<std::string> values;
    std::string error;
};

StrList str_list(const std::string& file, const std::string& at, const std::map<std::string, Form>& m, const std::string& k) {
    auto it = m.find(k);
    const bool ok = it != m.end();
    const Form dummy;
    const Form& f = ok ? it->second : dummy;
    if (is_nil(f, ok)) return {true, {}, ""};
    if (f.kind != Kind::List) return {false, {}, problem(file, at + ": :" + k + " wants a list of strings")};
    std::vector<std::string> out;
    for (const auto& s : f.list) {
        if (s.kind != Kind::String) return {false, {}, problem(file, at + ": :" + k + " wants a list of strings")};
        out.push_back(s.value);
    }
    return {false, std::move(out), ""};
}

bool known_state(const std::string& s) {
    return s == "unknown" || s == "todo" || s == "doing" || s == "done";
}

std::string check_task(const std::string& file, const std::string& id, const std::string& state,
                       const std::vector<std::string>& evidence) {
    if (!known_state(state)) {
        return problem(file, "task " + go_quote(id) + " has state :" + state + "; want :unknown, :todo, :doing or :done");
    }
    if (state == "done") {
        for (const auto& e : evidence)
            if (non_blank(e)) return "";
        return problem(file, "done task " + go_quote(id) + " has no :evidence; name the test or commit that proves it");
    }
    return "";
}

struct Pair {
    std::string id;
    std::string title;
    std::vector<Form> rest;
    std::string error;
};

Pair pair(const std::string& file, const std::string& at, const Form& f) {
    if (f.kind != Kind::List || f.list.size() < 2 || f.list[0].kind != Kind::String || f.list[1].kind != Kind::String) {
        return {{}, {}, {}, problem(file, at + ": want (\"<id>\" \"<title>\")")};
    }
    const std::string& id = f.list[0].value;
    const std::string& title = f.list[1].value;
    if (title.find('|') != std::string::npos || title.find('\n') != std::string::npos || title.find('\r') != std::string::npos) {
        return {{}, {}, {}, problem(file, at + ": title " + go_quote(title) + " holds | or a newline, which would break the table")};
    }
    std::vector<Form> rest(f.list.begin() + 2, f.list.end());
    return {id, title, std::move(rest), ""};
}

std::string decode_area(const std::string& file, const std::string& at, const std::map<std::string, Form>& m, Node& n) {
    auto list = [&](const char* k) -> std::pair<const std::vector<Form>*, std::string> {
        auto it = m.find(k);
        if (it == m.end() || it->second.kind != Kind::List || it->second.list.empty()) {
            return {nullptr, problem(file, at + ": an area wants a non-empty :" + k)};
        }
        return {&it->second.list, ""};
    };
    auto rows = list("rows");
    if (!rows.second.empty()) return rows.second;
    auto cols = list("columns");
    if (!cols.second.empty()) return cols.second;
    auto cells = list("cells");
    if (!cells.second.empty()) return cells.second;
    std::set<std::string> row_ids, col_ids;
    for (const auto& f : *rows.first) {
        Pair p = pair(file, at + " row", f);
        if (!p.error.empty()) return p.error;
        if (!row_ids.insert(p.id).second) return problem(file, at + ": row " + go_quote(p.id) + " stands twice");
        Row r;
        r.id = p.id;
        r.title = p.title;
        if (!p.rest.empty()) {
            Form wrap;
            wrap.kind = Kind::List;
            wrap.list = std::move(p.rest);
            Plist opts = plist(file, at + " row " + r.id, wrap);
            if (!opts.error.empty()) return opts.error;
            for (const auto& kv : opts.m) {
                if (kv.first != "later") {
                    return problem(file, at + " row " + go_quote(r.id) + ": unknown key :" + kv.first +
                                             " (a row takes only :later t)");
                }
                r.later = !is_nil(kv.second, true);
            }
        }
        n.rows.push_back(std::move(r));
    }
    for (const auto& f : *cols.first) {
        Pair p = pair(file, at + " column", f);
        if (!p.error.empty()) return p.error;
        if (!col_ids.insert(p.id).second) return problem(file, at + ": column " + go_quote(p.id) + " stands twice");
        n.columns.push_back(Column{p.id, p.title});
    }
    std::set<std::pair<std::string, std::string>> seen;
    for (const auto& f : *cells.first) {
        if (f.kind != Kind::List || f.list.size() < 3 || f.list[0].kind != Kind::String || f.list[1].kind != Kind::String ||
            f.list[2].kind != Kind::String) {
            return problem(file, at + ": want a cell (\"<row>\" \"<column>\" \"<work node>\")");
        }
        std::array<std::string, 3> c{f.list[0].value, f.list[1].value, f.list[2].value};
        if (!row_ids.count(c[0]) || !col_ids.count(c[1])) {
            return problem(file, at + ": cell (" + go_quote(c[0]) + ", " + go_quote(c[1]) + ") names an unknown row or column");
        }
        if (!seen.insert({c[0], c[1]}).second) {
            return problem(file, at + ": cell (" + go_quote(c[0]) + ", " + go_quote(c[1]) + ") stands twice");
        }
        n.cells.push_back(std::move(c));
    }
    for (const auto& r : n.rows) {
        for (const auto& c : n.columns) {
            if (!seen.count({r.id, c.id})) {
                return problem(file, at + ": no cell for row " + go_quote(r.id) + " and column " + go_quote(c.id));
            }
        }
    }
    return "";
}

struct NodeOut {
    Node node;
    std::string error;
};

NodeOut decode_node(const std::string& file, std::string at, const Form& nf) {
    Plist pl = plist(file, at, nf);
    if (!pl.error.empty()) return {{}, pl.error};
    Node n;
    auto id = str_val(pl.m, "id");
    n.id = id.first;
    if (trim_space(n.id).empty()) return {{}, problem(file, at + ": want a non-empty string :id")};
    at = "node " + go_quote(n.id);
    auto tit = pl.m.find("type");
    if (tit != pl.m.end() && tit->second.kind == Kind::Keyword) n.type = tit->second.value;
    auto title = str_val(pl.m, "title");
    n.title = title.first;
    auto impl = pl.m.find("implementation");
    const bool impl_ok = impl != pl.m.end();
    const Form dummy;
    if (!is_nil(impl_ok ? impl->second : dummy, impl_ok)) {
        StrList ev = str_list(file, at, pl.m, "implementation-evidence");
        const std::string& iv = impl->second.value;
        bool valid = ev.error.empty() && impl->second.kind == Kind::Keyword &&
                     (iv == "implemented" || iv == "partial" || iv == "unsupported") && !ev.values.empty();
        for (const auto& e : ev.values) valid = valid && non_blank(e);
        if (!valid) {
            return {{}, problem(file, at + ": :implementation wants :implemented, :partial or :unsupported with non-blank :implementation-evidence")};
        }
    }
    if (n.type == "task") {
        auto st = pl.m.find("state");
        if (st != pl.m.end() && st->second.kind == Kind::Keyword) n.state = st->second.value;
        StrList ev = str_list(file, at, pl.m, "evidence");
        if (!ev.error.empty()) return {{}, ev.error};
        if (!ev.nil) n.evidence = std::move(ev.values);
        if (auto err = check_task(file, n.id, n.state, n.evidence); !err.empty()) return {{}, err};
    } else if (n.type == "work-set") {
        StrList ch = str_list(file, at, pl.m, "children");
        if (!ch.error.empty()) return {{}, ch.error};
        if (!ch.nil) n.children = std::move(ch.values);
        if (n.children.empty()) return {{}, problem(file, at + ": a work-set wants a non-empty :children")};
    } else if (n.type == "roadmap") {
        auto tx = pl.m.find("text");
        n.has_text = !is_nil(tx != pl.m.end() ? tx->second : dummy, tx != pl.m.end());
        if (auto err = decode_area(file, at, pl.m, n); !err.empty()) return {{}, err};
    } else {
        return {{}, problem(file, at + ": :type wants :task, :work-set or :roadmap")};
    }
    return {std::move(n), ""};
}

std::string read_whole(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "open " + path + ": no such file or directory";
    in.seekg(0, std::ios::end);
    const auto n = in.tellg();
    if (n < 0) return "open " + path + ": cannot read";
    in.seekg(0);
    out.assign(static_cast<std::size_t>(n), '\0');
    if (n > 0) in.read(out.data(), n);
    if (!in) return "open " + path + ": cannot read";
    return "";
}

std::string trim_cut(const std::string& s, const char* cut) {
    std::size_t a = 0;
    std::size_t b = s.size();
    auto in = [&](char c) {
        for (const char* p = cut; *p; ++p)
            if (*p == c) return true;
        return false;
    };
    while (a < b && in(s[a])) ++a;
    while (b > a && in(s[b - 1])) --b;
    return s.substr(a, b - a);
}

bool has_suffix(const std::string& s, const char* suf) {
    const std::size_t n = std::char_traits<char>::length(suf);
    return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

const std::string kMarkerPrefix = "<!-- nova-work:";

bool is_marker_line(const std::string& line) {
    return line.size() > kMarkerPrefix.size() + 4 && line.compare(0, kMarkerPrefix.size(), kMarkerPrefix) == 0 &&
           has_suffix(line, " -->");
}

struct Found {
    int pos = 0;
    std::string error;
};

Found find_marker_line(const std::string& text, const std::string& marker) {
    int found = -1;
    std::size_t from = 0;
    while (from <= text.size()) {
        const auto i = text.find(marker, from);
        if (i == std::string::npos) break;
        std::size_t start_i = 0;
        if (i > 0) {
            const auto nl = text.rfind('\n', i - 1);
            start_i = nl == std::string::npos ? 0 : nl + 1;
        }
        std::size_t end = text.size();
        const auto nl2 = text.find('\n', i);
        if (nl2 != std::string::npos) end = nl2;
        if (start_i != i || end != i + marker.size()) {
            return {0, go_quote(marker) + " shares its line with other text"};
        }
        if (found >= 0) return {0, go_quote(marker) + " appears more than once"};
        found = static_cast<int>(start_i);
        from = i + marker.size();
        if (from > text.size()) break;
    }
    if (found < 0) return {0, go_quote(marker) + " is missing from the page"};
    return {found, ""};
}

void for_lines(const std::string& text, const std::function<void(const std::string& with_nl, const std::string& line)>& fn) {
    std::size_t i = 0;
    while (i < text.size()) {
        auto nl = text.find('\n', i);
        if (nl == std::string::npos) {
            fn(text.substr(i), text.substr(i));
            break;
        }
        fn(text.substr(i, nl - i + 1), text.substr(i, nl - i));
        i = nl + 1;
        if (i == text.size()) break;
    }
}

}  // namespace

std::string start_marker(const std::string& id) { return kMarkerPrefix + id + ":start -->"; }
std::string end_marker(const std::string& id) { return kMarkerPrefix + id + ":end -->"; }

std::string hand_written(const std::string& text) {
    std::string b;
    bool inside = false;
    for_lines(text, [&](const std::string& with_nl, const std::string& line) {
        if (is_marker_line(line)) {
            b += with_nl;
            inside = has_suffix(line, ":start -->");
        } else if (!inside) {
            b += with_nl;
        }
    });
    return b;
}

std::vector<std::string> blocks(const std::string& text) {
    std::vector<std::string> ids;
    const std::string suf = ":start -->";
    for_lines(text, [&](const std::string&, const std::string& line) {
        if (is_marker_line(line) && has_suffix(line, ":start -->")) {
            ids.push_back(line.substr(kMarkerPrefix.size(), line.size() - suf.size() - kMarkerPrefix.size()));
        }
    });
    return ids;
}

namespace {

std::pair<std::vector<std::string>, std::string> leaves_of(
    const Roadmap& rm, const std::string& file, const std::string& id,
    std::map<std::string, std::vector<std::string>>& memo, const std::vector<std::string>& path) {
    if (static_cast<int>(path.size()) > kMaxDepth) {
        return {{}, problem(file, "the walk from " + go_quote(path[0]) + " is past the depth bound of " + std::to_string(kMaxDepth))};
    }
    for (const auto& p : path) {
        if (p == id) {
            std::string joined;
            for (std::size_t i = 0; i < path.size(); ++i) {
                if (i) joined += " -> ";
                joined += path[i];
            }
            return {{}, problem(file, "cycle: " + joined + " -> " + id)};
        }
    }
    auto mit = memo.find(id);
    if (mit != memo.end()) return {mit->second, ""};
    auto nit = rm.nodes.find(id);
    if (nit == rm.nodes.end()) return {{}, problem(file, "node " + go_quote(id) + " names no node")};
    const Node& n = nit->second;
    if (n.type == "task") {
        memo[id] = {id};
        return {memo[id], ""};
    }
    std::vector<std::string> refs = n.type == "work-set" ? n.children : std::vector<std::string>{};
    if (n.type != "work-set") {
        for (const auto& c : n.cells) refs.push_back(c[2]);
    }
    std::set<std::string> set;
    std::vector<std::string> below = path;
    below.push_back(id);
    for (const auto& r : refs) {
        auto sub = leaves_of(rm, file, r, memo, below);
        if (!sub.second.empty()) return {{}, sub.second};
        for (const auto& t : sub.first) set.insert(t);
    }
    std::vector<std::string> out(set.begin(), set.end());
    memo[id] = out;
    return {out, ""};
}

std::map<std::string, bool> reachable(const Roadmap& rm) {
    std::map<std::string, bool> seen;
    std::vector<std::string> stack{rm.root};
    while (!stack.empty()) {
        std::string id = std::move(stack.back());
        stack.pop_back();
        if (seen[id]) continue;
        auto it = rm.nodes.find(id);
        if (it == rm.nodes.end()) continue;
        seen[id] = true;
        for (const auto& c : it->second.children) stack.push_back(c);
        for (const auto& c : it->second.cells) stack.push_back(c[2]);
    }
    return seen;
}

std::string decode_page(const std::string& file, const std::map<std::string, Form>& root, Roadmap& rm) {
    auto pit = root.find("page");
    if (pit == root.end()) {
        return problem(file, "top: want :page (:roadmaps (\"<area id>\" ...)), the areas in page order");
    }
    Plist page = plist(file, ":page", pit->second);
    if (!page.error.empty()) return page.error;
    for (const auto& kv : page.m) {
        if (kv.first != "roadmaps") {
            return problem(file, ":page: carries :" + kv.first +
                                     "; it holds :roadmaps only (headings and prose live in ROADMAP.md, written by hand)");
        }
    }
    StrList areas = str_list(file, ":page", page.m, "roadmaps");
    if (!areas.error.empty() || areas.nil || areas.values.empty()) {
        return problem(file, ":page: :roadmaps wants a non-empty list of area ids");
    }
    rm.areas = std::move(areas.values);
    auto reach = reachable(rm);
    std::set<std::string> seen;
    for (const auto& id : rm.areas) {
        if (!seen.insert(id).second) return problem(file, ":page: :roadmaps names " + go_quote(id) + " twice");
        auto it = rm.nodes.find(id);
        if (it == rm.nodes.end() || it->second.type != "roadmap" || !reach[id]) {
            return problem(file, ":page: :roadmaps names " + go_quote(id) + ", which is no area reachable from :root " + go_quote(rm.root));
        }
        if (it->second.has_text) {
            return problem(file, "area " + go_quote(id) + " carries :text; prose lives in ROADMAP.md, written by hand, never in the data");
        }
    }
    return "";
}

std::string splice_block(const std::string& text, const std::string& id, const std::string& table) {
    Found start = find_marker_line(text, start_marker(id));
    if (!start.error.empty()) return start.error;
    const int inner = start.pos + static_cast<int>(start_marker(id).size());
    Found end = find_marker_line(text, end_marker(id));
    if (!end.error.empty()) return end.error;
    if (start.pos >= end.pos) return "block " + go_quote(id) + " opens after it closes";
    if (text.find(kMarkerPrefix, static_cast<std::size_t>(inner)) != std::string::npos &&
        text.find(kMarkerPrefix, static_cast<std::size_t>(inner)) < static_cast<std::size_t>(end.pos)) {
        return "block " + go_quote(id) + " holds another marker";
    }
    // The error is returned via a sentinel prefix? Callers need the string OR an error.
    // Encoded by the caller comparing. This function cannot distinguish a page that starts
    // with "block ". Use a pair at the call site instead. See splice_block_out.
    return std::string("\x01", 1) + text.substr(0, static_cast<std::size_t>(inner)) + "\n\n" +
           trim_cut(table, "\n \t") + "\n\n" + text.substr(static_cast<std::size_t>(end.pos));
}

std::string block_text(const std::string& text, const std::string& id) {
    const std::string a = start_marker(id);
    const std::string b = end_marker(id);
    const auto start = text.find(a);
    const auto end = text.find(b);
    if (start == std::string::npos || end == std::string::npos || end < start) return "";
    return text.substr(start + a.size(), end - (start + a.size()));
}

}  // namespace

int Roadmap::rows() const {
    int n = 0;
    for (const auto& id : areas) {
        auto it = nodes.find(id);
        if (it == nodes.end()) continue;
        n += static_cast<int>(it->second.rows.size());
    }
    return n;
}

bool Roadmap::cell(const std::string& id) const {
    std::map<std::string, std::vector<std::string>> memo;
    auto got = leaves_of(*this, "", id, memo, {});
    if (!got.second.empty()) return false;
    for (const auto& t : got.first) {
        auto it = nodes.find(t);
        if (it == nodes.end() || it->second.state != "done") return false;
    }
    return true;
}

std::pair<int, std::string> Roadmap::apply_evidence(const std::string& file, const std::string& data) {
    const std::string wrapped = "(\n" + data + "\n)";
    Rd top = read_form(file, wrapped);
    if (!top.error.empty()) return {0, top.error};
    struct Move {
        std::string id;
        std::string state;
        std::vector<std::string> evidence;
    };
    std::vector<Move> moves;
    int i = 0;
    for (const auto& f : top.form.list) {
        ++i;
        const std::string at = "entry " + std::to_string(i);
        Plist m = plist(file, at, f);
        if (!m.error.empty()) return {0, m.error};
        auto id = str_val(m.m, "id");
        if (!non_blank(id.first)) return {0, problem(file, at + ": want a non-empty string :id")};
        auto nit = nodes.find(id.first);
        if (nit == nodes.end()) return {0, problem(file, at + ": id " + go_quote(id.first) + " is no node of the roadmap")};
        if (nit->second.type != "task") {
            return {0, problem(file, at + ": id " + go_quote(id.first) + " is a " + nit->second.type + ", not a task")};
        }
        auto st = m.m.find("state");
        const Form dummy;
        const bool st_ok = st != m.m.end();
        if (is_nil(st_ok ? st->second : dummy, st_ok) || !st_ok || st->second.kind != Kind::Keyword) {
            return {0, problem(file, at + ": id " + go_quote(id.first) + " carries no :state")};
        }
        StrList ev = str_list(file, at, m.m, "evidence");
        if (!ev.error.empty()) return {0, ev.error};
        std::vector<std::string> use = ev.nil ? nit->second.evidence : ev.values;
        if (auto err = check_task(file, id.first, st->second.value, use); !err.empty()) return {0, err};
        moves.push_back(Move{id.first, st->second.value, std::move(use)});
    }
    for (const auto& mv : moves) {
        Node& n = nodes[mv.id];
        n.state = mv.state;
        n.evidence = mv.evidence;
    }
    return {static_cast<int>(moves.size()), ""};
}

std::pair<std::pair<int, int>, std::string> Roadmap::apply_evidence_dir(const std::string& dir) {
    std::vector<std::string> paths;
    std::error_code ec;
    for (fs::directory_iterator it(fs::path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.size() >= 5 && name.compare(name.size() - 5, 5, ".sexp") == 0 && name[0] != '.') paths.push_back(it->path().string());
    }
    if (ec) return {{0, 0}, ec.message()};
    std::sort(paths.begin(), paths.end());
    int files = 0;
    int entries = 0;
    for (const auto& p : paths) {
        std::string data;
        if (auto err = read_whole(p, data); !err.empty()) return {{files, entries}, err};
        auto got = apply_evidence(p, data);
        if (!got.second.empty()) return {{files, entries}, got.second};
        ++files;
        entries += got.first;
    }
    return {{files, entries}, ""};
}

std::string Roadmap::table(const std::string& id, const std::string& source) const {
    const Node& n = nodes.at(id);
    std::map<std::pair<std::string, std::string>, bool> green;
    for (const auto& c : n.cells) green[{c[0], c[1]}] = cell(c[2]);
    std::string b = "| feature";
    for (const auto& c : n.columns) b += " | " + c.title;
    b += " |\n|---";
    for (std::size_t i = 0; i < n.columns.size(); ++i) b += "|:---:";
    b += "|\n";
    for (const auto& r : n.rows) {
        std::string title = r.title;
        if (r.later) title += " (later)";
        b += "| " + title;
        for (const auto& c : n.columns) {
            const bool g = green[{r.id, c.id}];
            b += std::string(" | ") + (g ? "\xE2\x9C\x85" : "\xE2\x9D\x8C");
        }
        b += " |\n";
    }
    b += "| complete";
    const int nrows = static_cast<int>(n.rows.size());
    for (const auto& c : n.columns) {
        int g = 0;
        for (const auto& r : n.rows)
            if (green[{r.id, c.id}]) ++g;
        const int pct = nrows == 0 ? 0 : (100 * g) / nrows;
        b += " | " + std::to_string(pct) + "%";
    }
    b += " |\n\n[Source data](" + source + ")\n";
    return b;
}

std::pair<std::string, std::string> Roadmap::splice(const std::string& page, const std::string& source) const {
    const auto have = blocks(page);
    if (have != areas) {
        std::string want;
        for (const auto& id : areas) want += "\n  " + start_marker(id) + "\n  " + end_marker(id);
        return {"", "the page carries marker pairs for " + go_quote_list(have) + "; the data's :page :roadmaps are " +
                          go_quote_list(areas) +
                          ". Each area needs its own pair of marker lines, each on a line of its own, in this order, wherever its table belongs on the page:" +
                          want};
    }
    std::string text = page;
    for (const auto& id : areas) {
        const std::string mixed = splice_block(text, id, table(id, source));
        if (mixed.empty() || mixed[0] != '\x01') return {"", mixed};
        text = mixed.substr(1);
    }
    if (hand_written(text) != hand_written(page)) return {"", "splicing changed the page outside the nova-work markers"};
    return {text, ""};
}

std::vector<std::string> Roadmap::changed(const std::string& before, const std::string& after) const {
    std::vector<std::string> out;
    for (const auto& id : areas)
        if (block_text(before, id) != block_text(after, id)) out.push_back(id);
    return out;
}

std::pair<std::string, std::string> Roadmap::starter(const std::string& source) const {
    std::string b = "# Roadmap\n\n";
    b += "<!-- The tables between the nova-work markers are generated from " + source +
         " by nova-roadmap: edit the data and run `nova-roadmap render`. Everything else on this page is written by hand. -->\n";
    for (const auto& id : areas) {
        auto it = nodes.find(id);
        std::string heading = it == nodes.end() ? "" : flat_text(it->second.title);
        if (heading.empty()) heading = id;
        b += "\n## " + heading + "\n\n" + start_marker(id) + "\n" + end_marker(id) + "\n";
    }
    return splice(b, source);
}

RoadmapOut roadmap_decode(const std::string& file, const std::string& data) {
    Rd top = read_form(file, data);
    if (!top.error.empty()) return {{}, top.error};
    Plist root = plist(file, "top", top.form);
    if (!root.error.empty()) return {{}, root.error};
    auto sch = root.m.find("schema");
    if (sch == root.m.end() || sch->second.kind != Kind::Integer || sch->second.i != 1) {
        return {{}, problem(file, "top: want :schema 1")};
    }
    Roadmap rm;
    auto rv = str_val(root.m, "root");
    rm.root = rv.first;
    if (trim_space(rm.root).empty()) return {{}, problem(file, "top: want a non-empty string :root")};
    auto nodes = root.m.find("nodes");
    if (nodes == root.m.end() || nodes->second.kind != Kind::List || nodes->second.list.empty()) {
        return {{}, problem(file, "top: :nodes must be a non-empty list")};
    }
    if (static_cast<int>(nodes->second.list.size()) > kMaxNodes) {
        return {{}, problem(file, "top: " + std::to_string(nodes->second.list.size()) + " nodes is past the bound of " +
                                      std::to_string(kMaxNodes))};
    }
    for (std::size_t i = 0; i < nodes->second.list.size(); ++i) {
        NodeOut n = decode_node(file, ":nodes[" + std::to_string(i) + "]", nodes->second.list[i]);
        if (!n.error.empty()) return {{}, n.error};
        if (rm.nodes.count(n.node.id)) return {{}, problem(file, "node " + go_quote(n.node.id) + ": the id stands twice")};
        rm.nodes.emplace(n.node.id, std::move(n.node));
    }
    if (!rm.nodes.count(rm.root)) return {{}, problem(file, "top: :root " + go_quote(rm.root) + " names no node")};
    std::vector<std::string> ids;
    ids.reserve(rm.nodes.size());
    for (const auto& kv : rm.nodes) ids.push_back(kv.first);
    for (const auto& id : ids) {
        const Node& n = rm.nodes.at(id);
        for (const auto& c : n.children) {
            if (!rm.nodes.count(c)) return {{}, problem(file, "work-set " + go_quote(id) + ": child " + go_quote(c) + " names no node")};
        }
        for (const auto& c : n.cells) {
            if (!rm.nodes.count(c[2])) {
                return {{}, problem(file, "area " + go_quote(id) + ": cell (" + go_quote(c[0]) + ", " + go_quote(c[1]) +
                                            ") names no node " + go_quote(c[2]))};
            }
        }
    }
    std::map<std::string, std::vector<std::string>> memo;
    for (const auto& id : ids) {
        auto got = leaves_of(rm, file, id, memo, {});
        if (!got.second.empty()) return {{}, got.second};
    }
    if (auto err = decode_page(file, root.m, rm); !err.empty()) return {{}, err};
    return {std::move(rm), ""};
}

LoadOut roadmap_load(const std::string& file, const std::string& evidence) {
    std::string raw;
    if (auto err = read_whole(file, raw); !err.empty()) return {{}, 0, 0, "reading " + file + ": " + err};
    RoadmapOut dec = roadmap_decode(file, raw);
    if (!dec.error.empty()) return {{}, 0, 0, dec.error};
    std::string dir = evidence;
    if (dir.empty()) {
        const auto slash = file.find_last_of('/');
        const std::string parent = slash == std::string::npos ? "." : file.substr(0, slash);
        dir = (parent == "." ? std::string(kEvidenceDir) : parent + "/" + kEvidenceDir);
    }
    std::error_code ec;
    const fs::file_status st = fs::status(fs::path(dir), ec);
    if (!ec && fs::is_directory(st)) {
        auto got = dec.roadmap->apply_evidence_dir(dir);
        if (!got.second.empty()) return {{}, 0, 0, got.second};
        return {std::move(dec.roadmap), got.first.first, got.first.second, ""};
    }
    if (!evidence.empty()) return {{}, 0, 0, "--evidence " + evidence + " is not a directory"};
    return {std::move(dec.roadmap), 0, 0, ""};
}
