#include "verify.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>

namespace cairn {

namespace {

struct Issue {
    std::string kind;
    std::string detail;
};

// Matches ^[ \t]{0,3}(`{3,}|~{3,}) and returns the fence run (`{3,} or ~{3,}), or "".
std::string match_fence(std::string_view ln) {
    size_t i = 0;
    while (i < ln.size() && i < 3 && (ln[i] == ' ' || ln[i] == '\t')) ++i;
    if (i >= ln.size() || (ln[i] != '`' && ln[i] != '~')) return "";
    char ch = ln[i];
    size_t start = i;
    while (i < ln.size() && ln[i] == ch) ++i;
    if (i - start < 3) return "";
    return std::string(ln.substr(start, i - start));
}

bool has_scheme(std::string_view t) {
    if (t.empty()) return false;
    auto is_alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (!is_alpha(t[0])) return false;
    size_t i = 1;
    while (i < t.size()) {
        char c = t[i];
        if (is_alpha(c) || (c >= '0' && c <= '9') || c == '+' || c == '.' || c == '-') {
            ++i;
        } else {
            break;
        }
    }
    return i < t.size() && t[i] == ':';
}

std::vector<std::string> find_md_links(std::string_view text) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t open = text.find("](", pos);
        if (open == std::string_view::npos) break;
        size_t start = open + 2;
        size_t cur = start;
        while (cur < text.size() && text[cur] != ')' && text[cur] != '\n') ++cur;
        if (cur < text.size() && text[cur] == ')' && cur > start) {
            out.emplace_back(text.substr(start, cur - start));
            pos = cur + 1;
        } else {
            pos = start;
        }
    }
    return out;
}

std::vector<std::string> find_wikilinks(std::string_view text) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t open = text.find("[[", pos);
        if (open == std::string_view::npos) break;
        size_t start = open + 2;
        size_t cur = start;
        while (cur < text.size() && text[cur] != '[' && text[cur] != ']') ++cur;
        if (cur > start && cur + 1 < text.size() && text[cur] == ']' && text[cur + 1] == ']') {
            out.emplace_back(text.substr(start, cur - start));
            pos = cur + 2;
        } else {
            pos = open + 1;
        }
    }
    return out;
}

}  // namespace

std::string mask_spans(std::string_view ln) {
    std::vector<std::pair<size_t, size_t>> runs;
    for (size_t i = 0; i < ln.size();) {
        if (ln[i] == '`') {
            size_t start = i;
            while (i < ln.size() && ln[i] == '`') ++i;
            runs.emplace_back(start, i);
        } else {
            ++i;
        }
    }
    std::string out;
    size_t at = 0;
    for (size_t k = 0; k < runs.size(); ++k) {
        for (size_t m = k + 1; m < runs.size(); ++m) {
            if (runs[m].second - runs[m].first == runs[k].second - runs[k].first) {
                out.append(ln.data() + at, runs[k].first - at);
                out.push_back(' ');
                at = runs[m].second;
                k = m;
                break;
            }
        }
    }
    out.append(ln.data() + at, ln.size() - at);
    return out;
}

std::string mask_code(std::string_view s) {
    auto lines = split_lines(s);
    std::string open;
    for (auto& ln : lines) {
        std::string m = match_fence(ln);
        if (!m.empty()) {
            if (open.empty()) {
                open = m;
            } else if (m[0] == open[0] && m.size() >= open.size()) {
                open.clear();
            }
            ln.clear();
        } else if (!open.empty()) {
            ln.clear();
        } else {
            ln = mask_spans(ln);
        }
    }
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

bool link_target(std::string_view dest, std::string& out) {
    std::string t = trim_space(dest);
    if (starts_with(t, "<")) {
        size_t end = t.find('>');
        if (end != std::string::npos) t = t.substr(1, end - 1);
    } else {
        size_t sp = t.find_first_of(" \t");
        if (sp != std::string::npos) t = t.substr(0, sp);
    }
    if (t.empty() || t[0] == '#' || t[0] == '/' || has_scheme(t)) {
        out.clear();
        return false;
    }
    size_t q = t.find_first_of("#?");
    if (q != std::string::npos) t = t.substr(0, q);
    out = t;
    return ends_with(out, ".md");
}

bool named_stem(std::string_view hay, std::string_view stem) {
    auto is_word = [](unsigned char b) {
        return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') ||
               b == '-' || b == '_' || b >= 0x80;
    };
    if (stem.empty()) return false;
    size_t i = 0;
    while (i < hay.size()) {
        size_t j = hay.find(stem, i);
        if (j == std::string_view::npos) return false;
        size_t e = j + stem.size();
        bool left_ok = (j == 0 || !is_word(static_cast<unsigned char>(hay[j - 1])));
        bool right_ok = (e == hay.size() || !is_word(static_cast<unsigned char>(hay[e])));
        if (left_ok && right_ok) return true;
        i = j + 1;
    }
    return false;
}

int run_verify(const Roots& r, const std::string& links,
               const std::vector<std::string>& coverage,
               const std::vector<std::string>& front,
               const std::vector<std::string>& exempt,
               int fail_max,
               const std::function<int(const std::string&)>& refuse_fn,
               const std::function<int(const MemoryError&)>& fail_fn,
               std::ostream& stdout_os, std::ostream& stderr_os) {
    if (links != "gate" && links != "info") {
        return refuse_fn("--links must be gate or info (got " + quote_go(links) + "); refusing to guess");
    }
    if (fail_max < 0) {
        return refuse_fn("--fail-max must be zero or more; 0 means print them all");
    }
    if (r.root.size() != 1) {
        return refuse_fn("--root names exactly one tree for verification, but " + std::to_string(r.root.size()) +
                         " were given; verify one tree per run");
    }
    if (coverage.empty() && front.empty() && links == "info") {
        return refuse_fn("no gating check requested (no --coverage, no --frontmatter, --links=info) — a run that cannot fail is not a verification; add --links gate, --coverage or --frontmatter");
    }
    if (!exempt.empty() && front.empty()) {
        return refuse_fn("--exempt only applies to --frontmatter, which was not given; add --frontmatter <glob> or drop --exempt");
    }

    std::vector<std::string> files;
    std::map<std::string, std::string> texts;
    int size = 0;
    MemoryError err = r.load(r.root[0], files, texts, size);
    if (!err.ok()) return fail_fn(err);

    std::set<std::string> file_set(files.begin(), files.end());

    auto glob = [&](const std::string& g) -> std::vector<std::string> {
        std::vector<std::string> out;
        bool has_slash = (g.find('/') != std::string::npos);
        for (const auto& f : files) {
            std::string name = has_slash ? f : path_base(f);
            bool bad = false;
            if (path_match(g, name, bad)) out.push_back(f);
        }
        return out;
    };

    std::vector<Issue> gating, info;
    std::ostringstream checked;
    int n_coverage = 0, n_front = 0;

    for (const auto& pair : coverage) {
        size_t colon = pair.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= pair.size()) {
            return refuse_fn("--coverage wants A:B (notes:indexes, two globs), got " + quote_go(pair));
        }
        std::string ga = pair.substr(0, colon);
        std::string gb = pair.substr(colon + 1);
        auto as = glob(ga);
        auto bs = glob(gb);
        if (as.empty() || bs.empty()) {
            return refuse_fn("coverage " + ga + ":" + gb + " matched " + std::to_string(as.size()) + " and " +
                             std::to_string(bs.size()) + " files — an empty side is a broken check, not a pass; fix the glob");
        }
        checked << "VERIFY CHECKED rule=coverage glob=" << dash(pair) << " files=" << as.size()
                << " indexes=" << bs.size() << "\n";
        std::string all;
        std::set<std::string> in_b, linked;
        for (const auto& b : bs) {
            all += texts[b];
            all.push_back('\n');
            in_b.insert(b);
            for (const auto& dest : find_md_links(mask_code(texts[b]))) {
                std::string target;
                if (link_target(dest, target)) {
                    linked.insert(path_join(path_dir(b), target));
                }
            }
        }
        for (const auto& a : as) {
            std::string base = path_base(a);
            std::string stem = ends_with(base, ".md") ? base.substr(0, base.size() - 3) : base;
            if (!in_b.count(a) && !linked.count(a) && !named_stem(all, stem)) {
                gating.push_back(Issue{"coverage", a + ": stem " + quote_go(stem) + " appears in no file matching " + gb});
                n_coverage++;
            }
        }
        for (const auto& b : bs) {
            for (const auto& dest : find_md_links(mask_code(texts[b]))) {
                std::string target;
                if (link_target(dest, target)) {
                    std::string resolved = path_join(path_dir(b), target);
                    if (!file_set.count(resolved)) {
                        gating.push_back(Issue{"backlink", b + " links " + trim_space(dest) +
                                                               " which does not exist (resolved " + resolved + ")"});
                        n_coverage++;
                    }
                }
            }
        }
    }

    for (const auto& g : front) {
        auto matched = glob(g);
        if (matched.empty()) {
            return refuse_fn("frontmatter glob " + g + " matched nothing — a broken check, not a pass; fix the glob");
        }
        int n = 0;
        for (const auto& f : matched) {
            std::string base = path_base(f);
            bool is_exempt = false;
            for (const auto& ex : exempt) {
                if (starts_with(base, ex)) {
                    is_exempt = true;
                    break;
                }
            }
            if (is_exempt) continue;
            n++;
            std::string fm_name, fm_type;
            size_t end = 0;
            parse_frontmatter(texts[f], fm_name, fm_type, end);
            if (fm_name.empty()) {
                gating.push_back(Issue{"frontmatter", f + ": no name: in frontmatter"});
                n_front++;
            }
        }
        checked << "VERIFY CHECKED rule=frontmatter glob=" << dash(g) << " files=" << n << "\n";
    }

    std::set<std::string> stems;
    for (const auto& f : files) {
        std::string base = path_base(f);
        if (ends_with(base, ".md")) stems.insert(base.substr(0, base.size() - 3));
        else stems.insert(base);
        std::string fm_name, fm_type;
        size_t end = 0;
        parse_frontmatter(texts[f], fm_name, fm_type, end);
        if (!fm_name.empty()) stems.insert(fm_name);
    }
    std::map<std::string, std::vector<std::string>> unresolved;
    for (const auto& f : files) {
        for (const auto& wl : find_wikilinks(mask_code(texts[f]))) {
            std::string stem = wl;
            size_t bar = stem.find('|');
            if (bar != std::string::npos) stem = stem.substr(0, bar);
            size_t hash = stem.find('#');
            if (hash != std::string::npos) stem = stem.substr(0, hash);
            stem = trim_space(stem);
            if (!stem.empty() && !stems.count(stem) && unresolved[stem].size() < 3) {
                unresolved[stem].push_back(f);
            }
        }
    }
    std::vector<Issue> wl_issues;
    for (const auto& kv : unresolved) {
        std::string joined;
        for (size_t i = 0; i < kv.second.size(); ++i) {
            if (i > 0) joined += ", ";
            joined += kv.second[i];
        }
        wl_issues.push_back(Issue{"wikilink", "[[" + kv.first + "]] resolves to no file (e.g. from " + joined + ")"});
    }
    if (links == "gate") {
        gating.insert(gating.end(), wl_issues.begin(), wl_issues.end());
    } else {
        info = std::move(wl_issues);
    }

    auto emit = [&](std::ostream& w, const std::vector<Issue>& fs, const std::string& label,
                    const std::string& sep, int& total, int& shown) {
        total = 0;
        shown = 0;
        std::map<std::string, int> per;
        std::vector<std::string> order;
        for (const auto& f : fs) {
            if (++per[f.kind] == 1) order.push_back(f.kind);
            total++;
            if (fail_max == 0 || per[f.kind] <= fail_max) {
                shown++;
                w << "VERIFY " << label << " " << f.kind << sep << " " << esc(truncate_utf8(f.detail, 500)) << "\n";
            }
        }
        for (const auto& k : order) {
            if (fail_max > 0 && per[k] > fail_max) {
                more_line(w, "VERIFY", k, fail_max, per[k], "--fail-max");
            }
        }
    };

    stdout_os << checked.str();
    int n_info = 0, shown_info = 0;
    int n_gating = 0, shown_gating = 0;
    emit(stdout_os, info, "INFO", ":", n_info, shown_info);
    emit(stderr_os, gating, "FAIL", "", n_gating, shown_gating);
    if (n_gating > 0) {
        stderr_os << "VERIFY FAIL gating=" << n_gating << " shown=" << shown_gating
                  << " info=" << n_info << " coverage=" << n_coverage
                  << " frontmatter=" << n_front << " links=" << links << "\n";
        return 1;
    }
    stdout_os << "VERIFY OK gating=0 info=" << n_info << " shown=" << shown_info
              << " coverage=" << n_coverage << " frontmatter=" << n_front << " links=" << links << "\n";
    return 0;
}

}  // namespace cairn
