#include "memory.hpp"
#include "verify.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <limits.h>
#include <set>
#include <sstream>
#include <sys/stat.h>

namespace cairn {

namespace {

constexpr const char* kSchema = "nova-memory/2";
constexpr int kMinTerms = 3;
constexpr size_t kMaxFile = 8U << 20;
constexpr const char* kProbe =
    "the quarterly marketing budget for the regional office needs revised headcount projections before the fiscal deadline";
constexpr const char* kNoteLex =
    "lexical only — a paraphrase sharing almost no vocabulary with the corpus will not surface in any lexical top-k, and no channel here is semantic";

const std::set<std::string>& stopwords() {
    static const std::set<std::string> sw = {
        "the", "a", "an", "and", "or", "of", "to", "in", "on", "for", "with", "as", "at", "by", "from",
        "is", "are", "was", "were", "be", "been", "it", "its", "this", "that", "these", "those",
        "before", "after", "into", "over", "under", "per", "via",
    };
    return sw;
}

bool is_yaml_line(std::string_view l) {
    // ^(\s*|\s*#.*|[A-Za-z_][A-Za-z0-9_.-]*\s*:.*|[ \t].*|-( .*)?)$
    if (l.empty()) return true;
    if (l[0] == ' ' || l[0] == '\t') return true;
    if (l[0] == '-' && (l.size() == 1 || l[1] == ' ')) return true;
    size_t i = 0;
    while (i < l.size() && (l[i] == ' ' || l[i] == '\t' || l[i] == '\r' || l[i] == '\n' || l[i] == '\v' || l[i] == '\f')) {
        ++i;
    }
    if (i == l.size() || l[i] == '#') return true;
    if ((l[0] >= 'A' && l[0] <= 'Z') || (l[0] >= 'a' && l[0] <= 'z') || l[0] == '_') {
        size_t j = 1;
        while (j < l.size()) {
            char c = l[j];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '_' || c == '.' || c == '-') {
                ++j;
            } else {
                break;
            }
        }
        while (j < l.size() && (l[j] == ' ' || l[j] == '\t' || l[j] == '\r' || l[j] == '\v' || l[j] == '\f')) {
            ++j;
        }
        if (j < l.size() && l[j] == ':') return true;
    }
    return false;
}

bool entry_rel(std::string_view rel, std::string& prefix, std::string& session, std::string& id) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        size_t sl = rel.find('/', start);
        if (sl == std::string_view::npos) {
            parts.push_back(rel.substr(start));
            break;
        }
        parts.push_back(rel.substr(start, sl - start));
        start = sl + 1;
    }
    size_t n = parts.size();
    if (n < 3 || parts[n - 3] != "entries") return false;
    std::string_view fname = parts[n - 1];
    if (!ends_with(fname, ".json")) return false;
    std::string_view eid = fname.substr(0, fname.size() - 5);
    std::string_view sess = parts[n - 2];
    if (!valid_id(eid) || !valid_id(sess)) return false;
    prefix.clear();
    for (size_t i = 0; i + 3 < n; ++i) {
        if (i > 0) prefix.push_back('/');
        prefix.append(parts[i]);
    }
    session = std::string(sess);
    id = std::string(eid);
    return true;
}

bool store_record(const std::string& root, std::string_view rel) {
    size_t sl = rel.rfind('/');
    if (sl == std::string_view::npos) return false;
    std::string_view dir = rel.substr(0, sl + 1);
    if (!ends_with(dir, "sessions/")) return false;
    std::string_view prefix = dir.substr(0, dir.size() - 9);
    std::string entries_dir = prefix.empty() ? path_join(root, "entries")
                                             : path_join3(root, prefix, "entries");
    return is_directory(entries_dir);
}

bool read_memory_file(const std::string& root, const std::string& rel, std::string& out, std::string& err) {
    bool over = false;
    if (!read_file_all(path_join(root, rel), out, err, kMaxFile, &over)) {
        if (over) {
            err = rel + " is over the " + std::to_string(kMaxFile) + "-byte file cap; exclude it";
        }
        return false;
    }
    return true;
}

std::vector<std::string> split_paragraphs(std::string_view text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t pos = text.find("\n\n", start);
        if (pos == std::string_view::npos) {
            out.emplace_back(text.substr(start));
            break;
        }
        out.emplace_back(text.substr(start, pos - start));
        start = pos + 2;
    }
    return out;
}

std::string fmt_double(double v, int prec) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return std::string(buf);
}

std::string fmt_duration_ns(int64_t ns) {
    if (ns < 1000) return std::to_string(ns) + "ns";
    if (ns < 1000000) return fmt_double(static_cast<double>(ns) / 1e3, 1) + "µs";
    if (ns < 1000000000) return fmt_double(static_cast<double>(ns) / 1e6, 2) + "ms";
    return fmt_double(static_cast<double>(ns) / 1e9, 3) + "s";
}

}  // namespace

std::string normalize_text(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    bool space = false;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(s, i, cp, n);
        i += n;
        if (cp == '*' || cp == '_' || cp == '`' || cp == '>' || cp == '#' ||
            cp == '|' || cp == '[' || cp == ']' || cp == '(' || cp == ')') {
            continue;
        }
        if (is_unicode_space(cp)) {
            if (!space) out.push_back(' ');
            space = true;
        } else {
            encode_utf8(to_lower_unicode(cp), out);
            space = false;
        }
    }
    return trim_space(out);
}

std::vector<std::string> tokenize_text(std::string_view s) {
    std::string norm = normalize_text(s);
    std::vector<std::string> out;
    size_t i = 0;
    while (i < norm.size()) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(norm, i, cp, n);
        if (!is_unicode_letter(cp) && !is_unicode_digit(cp) && cp != '\'') {
            i += n;
            continue;
        }
        size_t start = i;
        while (i < norm.size()) {
            decode_utf8(norm, i, cp, n);
            if (!is_unicode_letter(cp) && !is_unicode_digit(cp) && cp != '\'') break;
            i += n;
        }
        out.emplace_back(norm.substr(start, i - start));
    }
    return out;
}

std::vector<std::string> extract_terms(std::string_view s) {
    std::vector<std::string> out;
    for (auto& tok : tokenize_text(s)) {
        std::string t = trim_char(tok, '\'');
        if (t.size() >= 2) out.push_back(std::move(t));
    }
    return out;
}

void parse_frontmatter(std::string_view src, std::string& name, std::string& typ, size_t& end) {
    name.clear();
    typ.clear();
    end = 0;
    if (!starts_with(src, "---\n")) return;
    std::string_view body = src.substr(4);
    size_t close = std::string_view::npos;
    for (size_t i = 0;;) {
        size_t j = body.find("\n---", i);
        if (j == std::string_view::npos) return;
        if (j + 4 == body.size() || body[j + 4] == '\n') {
            close = j;
            break;
        }
        i = j + 1;
    }
    bool yaml = true;
    for (const auto& l : split_lines(body.substr(0, close))) {
        yaml = yaml && is_yaml_line(l);
        std::string tl = trim_space(l);
        if (starts_with(tl, "name:") && name.empty()) {
            name = trim_space(std::string_view(tl).substr(5));
        }
        if (starts_with(tl, "type:") && typ.empty()) {
            typ = trim_space(std::string_view(tl).substr(5));
        }
    }
    if (!yaml) {
        end = 0;
        return;
    }
    end = 4 + close + 4;
    size_t nl = src.find('\n', end);
    if (nl != std::string_view::npos) end = nl;
    else end = src.size();
}

bool Roots::excluded(std::string_view p) const {
    for (const auto& e : exclude) {
        bool bad = false;
        if (path_match(e, p, bad) || p == e || starts_with(p, e + "/")) return true;
    }
    return false;
}

MemoryError Roots::walk(const std::string& r, std::vector<std::string>& notes,
                        std::vector<std::string>& entries) const {
    notes.clear();
    entries.clear();
    char resolved[PATH_MAX];
    if (!::realpath(r.c_str(), resolved)) {
        return MemoryError{false, false, r, "", std::strerror(errno), Refusal{}};
    }
    std::string dir(resolved);

    std::function<MemoryError(const std::string&, const std::string&)> recurse =
        [&](const std::string& abs_dir, const std::string& rel_prefix) -> MemoryError {
        DIR* d = ::opendir(abs_dir.c_str());
        if (!d) {
            if (rel_prefix.empty()) {
                return MemoryError{false, false, r, "", std::strerror(errno), Refusal{}};
            }
            return MemoryError{true, false, r, rel_prefix, std::strerror(errno), Refusal{}};
        }
        std::vector<std::string> names;
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            std::string nm(ent->d_name);
            if (nm == "." || nm == "..") continue;
            names.push_back(std::move(nm));
        }
        ::closedir(d);
        std::sort(names.begin(), names.end());

        for (const auto& nm : names) {
            std::string rel = rel_prefix.empty() ? nm : (rel_prefix + "/" + nm);
            std::string abs_p = path_join(abs_dir, nm);
            struct stat lst {};
            if (::lstat(abs_p.c_str(), &lst) != 0) {
                return MemoryError{true, false, r, rel, std::strerror(errno), Refusal{}};
            }
            bool is_dir = S_ISDIR(lst.st_mode);
            bool is_reg = S_ISREG(lst.st_mode);
            bool is_lnk = S_ISLNK(lst.st_mode);
            if ((is_dir && nm == ".git") || excluded(rel)) {
                continue;
            }
            if (is_dir) {
                MemoryError sub = recurse(abs_p, rel);
                if (!sub.ok()) return sub;
                continue;
            }
            if (!is_reg && !is_lnk) continue;
            if (ends_with(rel, ".md")) {
                if (!store_record(r, rel)) {
                    notes.push_back(rel);
                }
            } else {
                std::string pfx, sess, eid;
                if (entry_rel(rel, pfx, sess, eid)) {
                    entries.push_back(rel);
                }
            }
        }
        return MemoryError{};
    };

    MemoryError err = recurse(dir, "");
    if (!err.ok()) return err;
    std::sort(notes.begin(), notes.end());
    std::sort(entries.begin(), entries.end());
    if (notes.empty() && entries.empty()) {
        return MemoryError{false, false, r, "",
                           "no markdown notes and no store entries found — wrong root, or everything excluded",
                           Refusal{}};
    }
    return MemoryError{};
}

MemoryError Roots::load(const std::string& r, std::vector<std::string>& files,
                        std::map<std::string, std::string>& texts, int& size) const {
    files.clear();
    texts.clear();
    size = 0;
    std::vector<std::string> entries;
    MemoryError err = walk(r, files, entries);
    if (!err.ok()) return err;
    if (files.empty()) {
        return MemoryError{false, false, r, "",
                           "no markdown notes found — wrong root, or everything excluded", Refusal{}};
    }
    for (const auto& f : files) {
        std::string raw, rerr;
        if (!read_memory_file(r, f, raw, rerr)) {
            return MemoryError{true, false, r, f, rerr, Refusal{}};
        }
        size += static_cast<int>(raw.size());
        texts[f] = lf(raw);
    }
    return MemoryError{};
}

void Corpus::add(Chunk ch, const std::string& text, int min_terms) {
    int line = 1;
    for (const auto& p : split_paragraphs(text)) {
        std::string trimmed_left = trim_left(p, '\n');
        int start = line + static_cast<int>(p.size() - trimmed_left.size());
        int nl_count = static_cast<int>(std::count(p.begin(), p.end(), '\n'));
        line += nl_count + 2;
        auto ts = extract_terms(p);
        if (static_cast<int>(ts.size()) < min_terms) continue;
        std::map<std::string, int> tf;
        for (const auto& t : ts) tf[t]++;
        int id = static_cast<int>(chunks.size());
        Chunk c = ch;
        c.text = trim_char(p, '\n');
        c.line = start;
        c.n = static_cast<int>(ts.size());
        c.terms = std::move(tf);
        for (const auto& kv : c.terms) {
            df[kv.first]++;
            post[kv.first].push_back(id);
        }
        by_class[c.cls]++;
        total += static_cast<int>(ts.size());
        chunks.push_back(std::move(c));
    }
}

MemoryError Roots::build(Corpus& out) const {
    out = Corpus{};
    for (const auto& r : root) {
        std::vector<std::string> notes, entries;
        MemoryError err = walk(r, notes, entries);
        if (!err.ok()) {
            err.msg = "building the index over " + r + ": " + err.msg;
            return err;
        }
        std::vector<std::string> all_files = notes;
        all_files.insert(all_files.end(), entries.begin(), entries.end());
        for (const auto& f : all_files) {
            std::string raw, rerr;
            if (!read_memory_file(r, f, raw, rerr)) {
                return MemoryError{true, false, r, f, "building the index over " + r + ": " + rerr, Refusal{}};
            }
            Chunk ch;
            ch.file = f;
            ch.cls = ".";
            ch.root = r;
            size_t sl = f.find('/');
            if (sl != std::string::npos) ch.cls = f.substr(0, sl);

            std::string pfx, sess, eid;
            if (entry_rel(f, pfx, sess, eid)) {
                std::string store = pfx.empty() ? r : path_join(r, pfx);
                JsonValue v;
                std::string jerr;
                bool decoded = json_parse(raw, v, jerr) && v.type == JsonValue::Object;
                EntryFile ef;
                if (decoded) {
                    auto get_s = [&](const std::string& k, std::string& dst) -> bool {
                        auto it = v.obj.find(k);
                        if (it == v.obj.end()) return true;
                        if (it->second.type != JsonValue::String) return false;
                        dst = it->second.sval;
                        return true;
                    };
                    decoded = get_s("session", ef.session) && get_s("id", ef.id) &&
                              get_s("stamp", ef.stamp) && get_s("source", ef.source) &&
                              get_s("publish", ef.publish) && get_s("text", ef.text);
                }
                if (!decoded && is_regular_file(session_file(store, sess))) {
                    EntryFile dummy_ef;
                    TimePoint dummy_t;
                    Refusal rf = store_read_entry(store, sess, eid, dummy_ef, dummy_t);
                    if (!rf.ok()) {
                        return MemoryError{false, true, r, f, rf.msg, rf};
                    }
                }
                if (!decoded || ef.session != sess || ef.id != eid) {
                    out.skipped.push_back(path_join(r, f));
                    continue;
                }
                out.bytes += static_cast<int>(raw.size());
                ch.store = store;
                ch.entry = std::make_shared<EntryFile>(ef);
                out.entries++;
                out.add(std::move(ch), lf(ef.text), 1);
                continue;
            }
            out.bytes += static_cast<int>(raw.size());
            out.files.push_back(f);
            std::string text = lf(raw);
            size_t end = 0;
            parse_frontmatter(text, ch.fm_name, ch.fm_type, end);
            size_t nl_before = static_cast<size_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(end), '\n'));
            std::string body(nl_before, '\n');
            body += text.substr(end);
            out.add(std::move(ch), body, kMinTerms);
        }
    }
    if (out.chunks.empty()) {
        return MemoryError{
            false, false, "", "",
            "the corpus holds no indexable paragraph (a note's needs at least " + std::to_string(kMinTerms) +
                " terms); point --root at notes or a store with words in it",
            Refusal{}};
    }
    out.avg = static_cast<double>(out.total) / static_cast<double>(out.chunks.size());
    return MemoryError{};
}

std::vector<Hit> Corpus::query(const std::string& text) const {
    std::map<int, double> scores;
    std::set<std::string> seen;
    auto q = extract_terms(text);
    const auto& sw = stopwords();
    bool weighted = false;
    for (const auto& t : q) {
        if (!sw.count(t)) {
            weighted = true;
            break;
        }
    }
    const double N = static_cast<double>(chunks.size());
    for (const auto& t : q) {
        if (seen.count(t) || (weighted && sw.count(t))) continue;
        seen.insert(t);
        auto dit = df.find(t);
        auto pit = post.find(t);
        if (dit == df.end() || pit == post.end()) continue;
        double n = static_cast<double>(dit->second);
        double idf = std::log(1.0 + (N - n + 0.5) / (n + 0.5));
        for (int id : pit->second) {
            auto tit = chunks[static_cast<size_t>(id)].terms.find(t);
            if (tit == chunks[static_cast<size_t>(id)].terms.end()) continue;
            double tf = static_cast<double>(tit->second);
            double dl = static_cast<double>(chunks[static_cast<size_t>(id)].n);
            scores[id] += idf * tf * 2.2 / (tf + 1.2 * (0.25 + 0.75 * dl / avg));
        }
    }
    std::vector<Hit> hits;
    hits.reserve(scores.size());
    for (const auto& kv : scores) {
        hits.push_back(Hit{kv.first, 0, kv.second});
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.chunk < b.chunk;
    });
    for (size_t i = 0; i < hits.size(); ++i) hits[i].rank = static_cast<int>(i);
    return hits;
}

std::vector<Hit> Corpus::retrieve(const std::string& text, int k) const {
    std::vector<Hit> out;
    std::set<std::string> seen;
    for (const auto& h : query(text)) {
        const auto& ch = chunks[static_cast<size_t>(h.chunk)];
        std::string key = ch.root;
        key.push_back('\0');
        key += ch.file;
        if (!seen.count(key) && static_cast<int>(out.size()) < k) {
            seen.insert(std::move(key));
            out.push_back(h);
        }
    }
    for (size_t last = out.size(); last > 0; --last) {
        if (std::round(out[last - 1].score * 100.0) > 0.0) {
            out.resize(last);
            return out;
        }
    }
    return out;
}

void Corpus::print_hits(std::ostream& w, const std::string& head, const std::string& prefix,
                        const std::vector<Hit>& hits) const {
    if (hits.empty()) {
        w << head << " MISS " << prefix << "every query term is out of vocabulary for this corpus\n";
    }
    for (size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        const auto& ch = chunks[static_cast<size_t>(h.chunk)];
        std::string where;
        if (ch.entry) {
            where = " store=" + dash(ch.store) + " session=" + dash(ch.entry->session) +
                    " entry=" + dash(ch.entry->id) + " stamp=" + dash(ch.entry->stamp);
        }
        w << head << " HIT " << prefix << "rank=" << (i + 1) << " score=" << fmt_double(h.score, 2)
          << " score-channel=bm25 class=" << dash(ch.cls) << " name=" << dash(ch.fm_name)
          << " type=" << dash(ch.fm_type) << " root=" << dash(ch.root) << where
          << ": " << esc(ch.file) << ":" << ch.line << " " << quote_go(truncate_utf8(ch.text, 120)) << "\n";
    }
}

int run_memory(const std::vector<std::string>& args, const std::string& stdin_data,
               std::ostream& stdout_os, std::ostream& stderr_os,
               const std::function<void(std::ostream&, const std::string&)>& help_fn) {
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        if (args.empty()) {
            return refused(stderr_os, "memory", "no verb given; the verbs are search, check, stats, verify",
                           "nova-cairn help memory");
        }
        help_fn(stdout_os, "memory");
        return 0;
    }
    const std::string verb = args[0];
    if (verb != "stats" && verb != "search" && verb != "check" && verb != "verify") {
        return refused(stderr_os, "memory",
                       "unknown verb " + quote_go(verb) + "; the verbs are search, check, stats, verify",
                       "nova-cairn help memory");
    }
    const std::string vpath = "memory " + verb;
    FlagParser fs;
    Roots r;
    std::vector<std::string> coverage, front, exempt;
    std::string channels = "bm25", links;
    int k = 5, fail_max = 20;
    fs.add_multi("root", &r.root, "a directory to read, repeatable");
    fs.add_multi("exclude", &r.exclude, "a path or glob to skip, repeatable");
    if (verb == "search" || verb == "check") {
        fs.add_string("channels", &channels, "bm25", "bm25");
        fs.add_int("k", &k, 5, "a positive number of receipts per query");
    } else if (verb == "verify") {
        fs.add_string("links", &links, "", "gate or info");
        fs.add_multi("coverage", &coverage, "an A:B glob pair");
        fs.add_multi("frontmatter", &front, "a glob");
        fs.add_multi("exempt", &exempt, "a basename prefix");
        fs.add_int("fail-max", &fail_max, 20, "a number of lines per kind: 0 prints all");
    }
    std::vector<std::string> rest(args.begin() + 1, args.end());
    int pcode = fs.parse(vpath, rest, stdout_os, stderr_os, help_fn);
    if (pcode >= 0) return pcode;

    const auto& pos = fs.positionals();
    auto refuse_fn = [&](const std::string& why) -> int { return refused(stderr_os, vpath, why, ""); };
    auto fail_fn = [&](const MemoryError& err) -> int {
        if (err.is_file_error) {
            std::vector<std::string> cmd = {"nova-cairn", "memory", verb, "--exclude", err.rel};
            cmd.insert(cmd.end(), rest.begin(), rest.end());
            return refused(stderr_os, vpath, err.msg, shell_join(cmd));
        }
        if (err.is_refusal) {
            return refused(stderr_os, vpath, err.refusal.msg, err.refusal.remedy);
        }
        std::vector<std::string> cmd = {"ls", "-la"};
        cmd.insert(cmd.end(), r.root.begin(), r.root.end());
        return refused(stderr_os, vpath, err.msg, shell_join(cmd));
    };

    if ((verb == "stats" || verb == "verify") && !pos.empty()) {
        return refuse_fn(vpath + " takes no argument outside a flag, got " + quote_go(pos[0]));
    }
    for (const auto& e : r.exclude) {
        if (bad_glob(e)) {
            return refuse_fn("--exclude " + quote_go(e) + " is not a valid glob; write a literal [ as \\[");
        }
    }
    if (r.root.empty()) {
        return refuse_fn("--root is required: name the directory of notes; there is no environment variable and no discovery from the working directory");
    }
    bool retrieval = (verb == "search" || verb == "check");
    if (retrieval && channels != "bm25") {
        return refuse_fn("--channels bm25 is required: bm25 is the one channel this build has; add --channels bm25");
    }
    if (retrieval && k <= 0) {
        return refuse_fn("--k must be positive: k is the budget of receipts, and zero is not unlimited; add --k 5, say");
    }
    if (verb == "verify") {
        return run_verify(r, links, coverage, front, exempt, fail_max, refuse_fn, fail_fn, stdout_os, stderr_os);
    }
    for (const auto& rt : r.root) {
        if (!is_directory(rt)) {
            return refused(stderr_os, vpath, "--root " + rt + " is not a readable directory; name a directory of notes",
                           shell_join({"ls", "-ld", rt}));
        }
    }

    std::vector<std::string> candidates;
    std::string source = "-";
    if (verb == "search" && pos.empty()) {
        return refuse_fn("no query words given; put the words to search for after the flags");
    }
    if (verb == "check" && pos.size() != 1) {
        return refuse_fn("name exactly one candidate file, or - for stdin; refusing to guess");
    }
    if (verb == "check") {
        std::string raw;
        if (pos[0] == "-") {
            raw = stdin_data;
        } else {
            source = pos[0];
            std::string rerr;
            if (!read_file_all(pos[0], raw, rerr)) {
                return refused(stderr_os, vpath, "reading " + source + ": " + rerr, shell_join({"ls", "-l", pos[0]}));
            }
        }
        for (const auto& p : split_paragraphs(lf(raw))) {
            if (static_cast<int>(extract_terms(p).size()) >= kMinTerms) {
                candidates.push_back(p);
            }
        }
        if (candidates.empty()) {
            return refuse_fn(source + " holds no candidate paragraph of at least " + std::to_string(kMinTerms) +
                             " terms; nothing to check, so name a draft with prose in it");
        }
    }

    auto t0 = std::chrono::steady_clock::now();
    Corpus c;
    MemoryError berr = r.build(c);
    if (!berr.ok()) return fail_fn(berr);
    auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();

    std::string head = (verb == "stats") ? "STATS" : (verb == "search" ? "SEARCH" : "MEMORY");
    if (!c.skipped.empty()) {
        stderr_os << head << " WARN skipped=" << c.skipped.size() << " first=" << field(c.skipped[0])
                  << ": a .json under entries/ that is not a store entry (no session and id of its own) is left out; "
                  << "--exclude <glob> leaves such files out quietly\n";
    }
    if (verb == "stats") {
        stdout_os << "STATS OK schema=" << kSchema << " files=" << c.files.size()
                  << " entries=" << c.entries << " skipped=" << c.skipped.size()
                  << " chunks=" << c.chunks.size() << " bytes=" << c.bytes
                  << " vocab=" << c.df.size() << " avg-terms=" << fmt_double(c.avg, 1)
                  << " build=" << fmt_duration_ns(elapsed_ns) << "\n";
        for (const auto& kv : c.by_class) {
            stdout_os << "STATS OK class=" << field(kv.first) << " chunks=" << kv.second << "\n";
        }
        return 0;
    }

    std::string cal = "score=- score-channel=-";
    auto probe_hits = c.retrieve(kProbe, 1);
    if (!probe_hits.empty()) {
        cal = "score=" + fmt_double(probe_hits[0].score, 2) + " score-channel=bm25";
    }
    if (verb == "search") {
        std::string q;
        for (size_t i = 0; i < pos.size(); ++i) {
            if (i > 0) q.push_back(' ');
            q += pos[i];
        }
        auto hits = c.retrieve(q, k);
        stdout_os << "SEARCH OK hits=" << hits.size() << " k=" << k << " channels=bm25 files=" << c.files.size()
                  << " entries=" << c.entries << " skipped=" << c.skipped.size() << " chunks=" << c.chunks.size()
                  << ": query=" << quote_go(q) << "\n";
        stdout_os << "SEARCH CAL " << cal << " probe=unrelated-control\n";
        c.print_hits(stdout_os, "SEARCH", "", hits);
        if (hits.empty()) {
            stdout_os << "SEARCH NOTE " << kNoteLex << "\n";
        }
        return 0;
    }

    stdout_os << "MEMORY OK candidates=" << candidates.size() << " source=" << field(source) << " k=" << k
              << " channels=bm25 files=" << c.files.size() << " entries=" << c.entries
              << " skipped=" << c.skipped.size() << " chunks=" << c.chunks.size() << "\n";
    stdout_os << "MEMORY CAL " << cal << " probe=unrelated-control\n";
    bool dated = false, missed = false;
    for (size_t i = 0; i < candidates.size(); ++i) {
        stdout_os << "MEMORY CAND n=" << (i + 1) << ": "
                  << quote_go(truncate_utf8(trim_space(candidates[i]), 100)) << "\n";
        auto hits = c.retrieve(candidates[i], k);
        if (hits.empty()) missed = true;
        for (const auto& h : hits) {
            if (c.chunks[static_cast<size_t>(h.chunk)].cls == "log") dated = true;
        }
        c.print_hits(stdout_os, "MEMORY", "cand=" + std::to_string(i + 1) + " ", hits);
    }
    if (missed) {
        stdout_os << "MEMORY NOTE " << kNoteLex << "\n";
    }
    if (dated) {
        stdout_os << "MEMORY NOTE a hit in a dated log class is evidence the event was recorded, not that the lesson was banked — the class on each receipt is the distinction\n";
    }
    return 0;
}

}  // namespace cairn
