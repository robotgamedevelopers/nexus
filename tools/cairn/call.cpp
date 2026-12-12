#include "call.hpp"
#include "cli.hpp"
#include "memory.hpp"
#include "store.hpp"
#include "util.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace cairn {

namespace {

constexpr const char* kLegacySession = "notes";
constexpr size_t kMaxRequest = 1U << 20;

struct NoteRequest {
    std::map<std::string, std::string> files;
    std::string links;
    std::vector<std::string> coverage;
    std::vector<std::string> frontmatter;
    std::vector<std::string> exclude;
    std::vector<std::string> exempt;
    std::string action;
    std::string entry;
    std::string text;
    std::string query;
    bool has_limit = false;
    int limit = 20;
};

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return out;
}

bool decode_string_array(const JsonValue& v, std::vector<std::string>& dst, std::string& err) {
    if (v.type == JsonValue::Null) return true;
    if (v.type != JsonValue::Array) {
        err = "expected array of strings";
        return false;
    }
    dst.clear();
    for (const auto& el : v.arr) {
        if (el.type != JsonValue::String) {
            err = "expected string element in array";
            return false;
        }
        dst.push_back(el.sval);
    }
    return true;
}

bool decode_note_request(const JsonValue& root, NoteRequest& req, std::string& err) {
    if (root.type != JsonValue::Object) {
        err = "expected JSON object";
        return false;
    }
    for (const auto& kv : root.obj) {
        std::string k = to_lower_ascii(kv.first);
        const JsonValue& v = kv.second;
        if (k == "files") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::Object) {
                err = "files must be an object";
                return false;
            }
            for (const auto& fkv : v.obj) {
                if (fkv.second.type != JsonValue::String) {
                    err = "file content must be a string";
                    return false;
                }
                req.files[fkv.first] = fkv.second.sval;
            }
        } else if (k == "links") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::String) { err = "links must be a string"; return false; }
            req.links = v.sval;
        } else if (k == "coverage") {
            if (!decode_string_array(v, req.coverage, err)) return false;
        } else if (k == "frontmatter") {
            if (!decode_string_array(v, req.frontmatter, err)) return false;
        } else if (k == "exclude") {
            if (!decode_string_array(v, req.exclude, err)) return false;
        } else if (k == "exempt") {
            if (!decode_string_array(v, req.exempt, err)) return false;
        } else if (k == "action") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::String) { err = "action must be a string"; return false; }
            req.action = v.sval;
        } else if (k == "entry") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::String) { err = "entry must be a string"; return false; }
            req.entry = v.sval;
        } else if (k == "text") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::String) { err = "text must be a string"; return false; }
            req.text = v.sval;
        } else if (k == "query") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::String) { err = "query must be a string"; return false; }
            req.query = v.sval;
        } else if (k == "limit") {
            if (v.type == JsonValue::Null) continue;
            if (v.type != JsonValue::Int) { err = "limit must be an integer"; return false; }
            req.has_limit = true;
            req.limit = static_cast<int>(v.ival);
        } else {
            err = "json: unknown field " + quote_go(kv.first);
            return false;
        }
    }
    return true;
}

struct ScopedLock {
    int fd = -1;
    ~ScopedLock() {
        if (fd >= 0) ::close(fd);
    }
};

bool lock_store(const std::string& store, bool own, ScopedLock& out, std::string& err) {
    int fd = -1;
    if (own) {
        fd = ::open(store.c_str(), O_RDONLY);
    } else {
        std::string p = path_join(store, ".nexus.lock");
        fd = ::open(p.c_str(), O_CREAT | O_RDWR, 0600);
    }
    if (fd < 0) {
        err = "cannot open session lock";
        return false;
    }
    if (::flock(fd, LOCK_EX) != 0) {
        ::close(fd);
        err = "cannot lock session store";
        return false;
    }
    out.fd = fd;
    return true;
}

bool mkdir_all_mode(const std::string& dir, mode_t mode) {
    if (is_directory(dir)) return true;
    std::string parent = path_dir(dir);
    if (parent != dir) {
        if (!mkdir_all_mode(parent, mode)) return false;
    }
    return ::mkdir(dir.c_str(), mode) == 0 || errno == EEXIST;
}

void remove_tree(const std::string& p) {
    struct stat st {};
    if (::lstat(p.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR* d = ::opendir(p.c_str());
        if (d) {
            struct dirent* ent = nullptr;
            while ((ent = ::readdir(d)) != nullptr) {
                std::string nm(ent->d_name);
                if (nm == "." || nm == "..") continue;
                remove_tree(path_join(p, nm));
            }
            ::closedir(d);
        }
        ::rmdir(p.c_str());
    } else {
        ::unlink(p.c_str());
    }
}

struct TempDirGuard {
    std::string path;
    ~TempDirGuard() {
        if (!path.empty()) remove_tree(path);
    }
};

std::string replace_all(std::string_view s, std::string_view from, std::string_view to) {
    if (from.empty()) return std::string(s);
    std::string out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t f = s.find(from, pos);
        if (f == std::string_view::npos) {
            out.append(s.data() + pos, s.size() - pos);
            break;
        }
        out.append(s.data() + pos, f - pos);
        out.append(to);
        pos = f + from.size();
    }
    return out;
}

bool inspect_notes(const std::string& store, const NoteRequest& req, int limit, std::ostream& out, std::string& err) {
    std::string root = store;
    if (req.files.size() > 256) {
        err = "at most 256 Markdown documents per call";
        return false;
    }
    TempDirGuard tmp_guard;
    if (!req.files.empty() && req.action != "version" && req.action != "self-talk") {
        if (!path_is_abs(store)) {
            err = "missing session store";
            return false;
        }
        std::string tmpl = path_join(path_dir(store), "." + path_base(store) + "-docs-XXXXXX");
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        if (!made) {
            err = "cannot prepare documents";
            return false;
        }
        tmp_guard.path = made;
        root = made;
        if (!write_corpus(root, req.files, err)) return false;
    }

    std::vector<std::string> args;
    if (req.action == "version") {
        args = {"version"};
    } else if (req.action == "self-talk") {
        args = {"self-talk", "--max", std::to_string(limit), "--", "-"};
    } else {
        std::string verb = (req.action == "document-search") ? "search" : req.action;
        args = {"memory", verb, "--root", root};
        for (const auto& g : req.exclude) {
            args.push_back("--exclude");
            args.push_back(g);
        }
        if (verb == "search" || verb == "check") {
            args.push_back("--channels");
            args.push_back("bm25");
            args.push_back("--k");
            args.push_back(std::to_string(limit));
            args.push_back("--");
            if (verb == "check") {
                args.push_back("-");
            } else {
                if (req.query.empty()) {
                    err = "provide search terms";
                    return false;
                }
                args.push_back(req.query);
            }
        } else if (verb == "verify") {
            std::string links = req.links.empty() ? "gate" : req.links;
            args.push_back("--links");
            args.push_back(links);
            args.push_back("--fail-max");
            args.push_back(std::to_string(limit));
            for (const auto& g : req.coverage) {
                args.push_back("--coverage");
                args.push_back(g);
            }
            for (const auto& g : req.frontmatter) {
                args.push_back("--frontmatter");
                args.push_back(g);
            }
            for (const auto& g : req.exempt) {
                args.push_back("--exempt");
                args.push_back(g);
            }
        }
    }

    std::ostringstream combined;
    int code = cairn_run(args, req.text, combined, combined);
    std::string raw = combined.str();
    if (raw.size() > kMaxRequest) {
        err = "inspection exceeds 1 MiB; use fewer documents or a smaller limit";
        return false;
    }
    std::string text = replace_all(raw, root, "<corpus>");
    if (code != 0) {
        err = trim_space(text);
        return false;
    }
    out << text;
    return true;
}

bool import_notes(const std::string& store, const std::string& session, const std::string& previous,
                  const TimePoint& now, std::ostream& out, std::string& err) {
    if (previous.empty()) {
        out << "Nothing to import: this session's notes were never kept elsewhere.";
        return true;
    }
    std::vector<Row> rows;
    std::vector<std::string> names;
    Refusal rf = store_index(previous, kLegacySession, rows, names);
    if (!rf.ok()) {
        out << "Nothing to import: nexus's store for this session holds no notes.";
        return true;
    }
    OpenRec rec;
    bool reopened = false;
    rf = store_open(store, session, "Nexus", now, "never", rec, reopened);
    if (!rf.ok()) {
        err = "cannot open note record";
        return false;
    }
    int copied = 0, there = 0;
    std::vector<std::string> clashes;
    for (const auto& r : rows) {
        Row rr;
        std::string text;
        rf = store_receipt(previous, kLegacySession, r.id, rr, text);
        if (!rf.ok()) {
            err = "cannot read note " + r.id + " in nexus's store";
            return false;
        }
        Row ar;
        bool dup = false, created = false, first = false;
        rf = store_append(store, session, r.id, text, "Nexus", now, "never", ar, dup, created, first);
        if (!rf.ok()) {
            if (rf.code == 1) {
                clashes.push_back(r.id);
                continue;
            }
            err = "cannot save note " + r.id;
            return false;
        }
        if (dup) there++;
        else copied++;
    }
    out << "Copied " << copied << " notes into " << store << " (session " << session << "); " << there << " already there";
    if (!clashes.empty()) {
        out << "; left in nexus's store, their IDs already hold other text here: ";
        for (size_t i = 0; i < clashes.size(); ++i) {
            if (i > 0) out << " ";
            out << clashes[i];
        }
    }
    return true;
}

std::string snippet_240_runes(std::string_view text) {
    auto words = split_fields_ws(text);
    std::string joined;
    for (size_t i = 0; i < words.size(); ++i) {
        if (i > 0) joined.push_back(' ');
        joined += words[i];
    }
    size_t rune_count = 0;
    size_t cut_pos = joined.size();
    for (size_t i = 0; i < joined.size();) {
        if (rune_count == 240) {
            cut_pos = i;
            break;
        }
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(joined, i, cp, n);
        i += n;
        rune_count++;
    }
    if (cut_pos < joined.size()) {
        return joined.substr(0, cut_pos) + "\xe2\x80\xa6";
    }
    return joined;
}

}  // namespace

bool write_corpus(const std::string& root, const std::map<std::string, std::string>& files, std::string& err) {
    for (const auto& kv : files) {
        const std::string& name = kv.first;
        const std::string& text = kv.second;
        if (!fs_valid_path(name) || name.find('\\') != std::string::npos ||
            !ends_with(name, ".md") || name.size() > 512) {
            err = "supply relative Markdown filenames";
            return false;
        }
        std::vector<std::string> parts;
        size_t start = 0;
        while (true) {
            size_t sl = name.find('/', start);
            if (sl == std::string::npos) {
                parts.push_back(name.substr(start));
                break;
            }
            parts.push_back(name.substr(start, sl - start));
            start = sl + 1;
        }
        std::string dir = root;
        for (size_t i = 0; i + 1 < parts.size(); ++i) {
            dir = path_join(dir, parts[i]);
            if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
                err = "invalid document tree";
                return false;
            }
            struct stat lst {};
            if (::lstat(dir.c_str(), &lst) != 0 || !S_ISDIR(lst.st_mode)) {
                err = "invalid document tree";
                return false;
            }
        }
        std::string final_p = path_join(dir, parts.back());
        int fd = ::open(final_p.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd < 0) {
            err = "duplicate or invalid document name";
            return false;
        }
        size_t off = 0;
        bool write_ok = true;
        while (off < text.size()) {
            ssize_t n = ::write(fd, text.data() + off, text.size() - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                write_ok = false;
                break;
            }
            off += static_cast<size_t>(n);
        }
        bool close_ok = (::close(fd) == 0);
        if (!write_ok || !close_ok) {
            err = "cannot prepare document";
            return false;
        }
    }
    return true;
}

bool handle_note(const std::string& store, const std::string& in_data, std::ostream& out, std::string& err) {
    return handle_note_in(store, "", "", in_data, out, err);
}

bool handle_note_in(const std::string& store, const std::string& session_in, const std::string& previous,
                    const std::string& in_data, std::ostream& out, std::string& err) {
    if (in_data.size() > kMaxRequest || !valid_utf8(in_data)) {
        err = "invalid note request";
        return false;
    }
    JsonValue jv;
    std::string jerr;
    if (!json_parse(in_data, jv, jerr)) {
        err = "invalid note request";
        return false;
    }
    NoteRequest req;
    std::string derr;
    if (!decode_note_request(jv, req, derr)) {
        err = "invalid note arguments (" + derr +
              "): nexus_cairn takes action, entry, text, query, limit, files, links, coverage, frontmatter, exclude and exempt";
        return false;
    }
    int limit = req.has_limit ? req.limit : 20;
    if (limit < 1 || limit > 100) {
        err = "limit must be between 1 and 100";
        return false;
    }
    if (req.action == "append" || req.action == "receipt") {
        if (!valid_id(req.entry)) {
            err = "provide a valid note ID";
            return false;
        }
        if (req.action == "append" && (req.text.empty() || req.text.size() > 64 * 1024)) {
            err = "note text must be between 1 and 65536 bytes";
            return false;
        }
    } else if (req.action == "search") {
        if (trim_space(req.query).empty()) {
            err = "provide search terms";
            return false;
        }
    } else if (req.action == "self-talk" || req.action == "version") {
        return inspect_notes(store, req, limit, out, err);
    } else if (req.action == "open" || req.action == "stats" || req.action == "check" ||
               req.action == "verify" || req.action == "document-search" ||
               req.action == "index" || req.action == "import") {
        // valid
    } else {
        err = "unknown note action " + quote_go(req.action) +
              ": the actions are append and receipt (with entry), index (recent IDs), search (with query), open, stats, check, verify, document-search, self-talk and version";
        return false;
    }

    if (!path_is_abs(store)) {
        err = "missing session store";
        return false;
    }
    bool own = !session_in.empty();
    if (own && !valid_id(session_in)) {
        err = "invalid session name";
        return false;
    }
    if (!previous.empty() && (!own || !path_is_abs(previous))) {
        err = "invalid previous session store";
        return false;
    }
    std::string session = own ? session_in : kLegacySession;
    if (own && req.action == "import" && previous.empty()) {
        return import_notes(store, session, "", current_utc_now(), out, err);
    }
    if (req.action == "import" && !own) {
        out << "Nothing to import: this AI keeps its notes in nexus's store (ais.json names no \"cairns\").";
        return true;
    }
    if (!mkdir_all_mode(store, 0700)) {
        err = "cannot open session store";
        return false;
    }
    ScopedLock lock;
    if (!lock_store(store, own, lock, err)) return false;

    TimePoint now = current_utc_now();
    if (req.action == "import") {
        return import_notes(store, session, previous, now, out, err);
    }
    if (req.action == "open") {
        OpenRec rec;
        bool reopened = false;
        Refusal rf = store_open(store, session, "Nexus", now, "never", rec, reopened);
        if (!rf.ok()) {
            err = "cannot open note record";
            return false;
        }
        out << "Session notes open";
        return true;
    }
    if (req.action == "stats" || req.action == "check" || req.action == "verify" || req.action == "document-search") {
        return inspect_notes(store, req, limit, out, err);
    }
    if (req.action == "append") {
        OpenRec rec;
        bool reopened = false;
        Refusal rf = store_open(store, session, "Nexus", now, "never", rec, reopened);
        if (!rf.ok()) {
            err = "cannot open note record";
            return false;
        }
        Row ar;
        bool dup = false, created = false, first = false;
        rf = store_append(store, session, req.entry, req.text, "Nexus", now, "never", ar, dup, created, first);
        if (!rf.ok()) {
            if (rf.code == 1) {
                err = "note ID already has a different record";
                return false;
            }
            err = "cannot save note";
            return false;
        }
        out << (dup ? "Already saved " : "Saved ") << req.entry;
        return true;
    }
    if (req.action == "receipt") {
        Row rr;
        std::string text;
        Refusal rf = store_receipt(store, session, req.entry, rr, text);
        if (!rf.ok() && !previous.empty()) {
            rf = store_receipt(previous, kLegacySession, req.entry, rr, text);
        }
        if (!rf.ok()) {
            err = "cannot read this note ID";
            return false;
        }
        out << text;
        return true;
    }

    // index or search
    std::string listed = own ? session : "";
    std::vector<Row> rows;
    std::vector<std::string> names;
    Refusal rf = store_index(store, listed, rows, names);
    if (!rf.ok() && own) {
        rows.clear();
        rf = Refusal{};
    }
    if (!rf.ok()) {
        err = "cannot list notes";
        return false;
    }
    if (!previous.empty()) {
        std::vector<Row> old_rows;
        std::vector<std::string> old_names;
        if (store_index(previous, kLegacySession, old_rows, old_names).ok()) {
            std::set<std::string> seen;
            for (const auto& r : rows) seen.insert(r.id);
            for (const auto& r : old_rows) {
                if (!seen.count(r.id)) {
                    rows.insert(rows.begin(), r);
                }
            }
        }
    }
    if (req.action == "index") {
        if (rows.empty()) {
            out << "No notes yet.";
            return true;
        }
        size_t start = (rows.size() > static_cast<size_t>(limit)) ? (rows.size() - static_cast<size_t>(limit)) : 0;
        for (size_t i = start; i < rows.size(); ++i) {
            out << rows[i].id << "\n";
        }
        return true;
    }

    // search
    Roots search_roots;
    {
        std::vector<Row> all;
        std::vector<std::string> anames;
        if (store_index(store, "", all, anames).ok() && !all.empty()) {
            search_roots.root.push_back(store);
        }
    }
    if (!previous.empty()) {
        std::vector<Row> old_rows;
        std::vector<std::string> old_names;
        if (store_index(previous, kLegacySession, old_rows, old_names).ok() && !old_rows.empty()) {
            search_roots.root.push_back(previous);
        }
    }
    if (!search_roots.root.empty()) {
        Corpus c;
        MemoryError berr = search_roots.build(c);
        if (!berr.ok()) {
            err = "cannot search notes";
            return false;
        }
        auto hits = c.retrieve(req.query, limit);
        for (const auto& h : hits) {
            const auto& ch = c.chunks[static_cast<size_t>(h.chunk)];
            if (!ch.entry) continue;
            out << ch.entry->id << "\t" << snippet_240_runes(ch.text) << "\n";
        }
        if (!hits.empty()) return true;
    }
    out << "No matching notes.";
    return true;
}

}  // namespace cairn
