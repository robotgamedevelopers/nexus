#include "store.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <map>
#include <set>
#include <sstream>

namespace cairn {

namespace {

const char* const kIdRule =
    "an id names exactly one file or directory inside the store on every platform: nonempty, at most 128 bytes, "
    "no whitespace or control characters, none of / \\ : * ? \" < > |, not only dots, no `..`, no trailing dot, "
    "and not a Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9)";

Refusal make_refusal(const std::string& remedy, const std::string& msg) {
    return Refusal{msg, remedy, 2};
}

Refusal make_conflict(const std::string& remedy, const std::string& msg) {
    return Refusal{msg, remedy, 1};
}

Refusal make_fs_refusal(const std::string& store, const std::string& msg) {
    std::string look = store;
    if (!path_exists(look)) look = path_dir(look);
    return Refusal{msg, shell_join({"ls", "-ld", look}), 2};
}

std::string index_cmd(const std::string& store, const std::string& session) {
    if (session.empty()) return command_remedy("index", {"--store", store});
    return command_remedy("index", {"--store", store, "--session", session});
}

bool is_windows_device(std::string_view base) {
    std::string low;
    low.reserve(base.size());
    for (unsigned char c : base) {
        if (c >= 'A' && c <= 'Z') low.push_back(static_cast<char>(c + 32));
        else low.push_back(static_cast<char>(c));
    }
    if (low == "con" || low == "prn" || low == "aux" || low == "nul") return true;
    if (low.size() == 4 && (starts_with(low, "com") || starts_with(low, "lpt")) && low[3] >= '1' && low[3] <= '9') {
        return true;
    }
    return false;
}

bool read_dir_entries(const std::string& dir, std::vector<std::pair<std::string, bool>>& out, int& err_no) {
    out.clear();
    err_no = 0;
    DIR* d = ::opendir(dir.c_str());
    if (!d) {
        err_no = errno;
        return false;
    }
    struct dirent* ent = nullptr;
    while ((ent = ::readdir(d)) != nullptr) {
        std::string name(ent->d_name);
        if (name == "." || name == "..") continue;
        bool is_dir = false;
        if (ent->d_type == DT_DIR) {
            is_dir = true;
        } else if (ent->d_type == DT_UNKNOWN || ent->d_type == DT_LNK) {
            is_dir = is_directory(path_join(dir, name));
        }
        out.emplace_back(std::move(name), is_dir);
    }
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return true;
}

bool append_log(const std::string& store, const std::string& event, const std::string& session,
                const std::string& id, const std::string& at, const std::string& policy,
                const std::string& source, std::string& err) {
    // Alphabetical key order matches Go's json.Marshal(map[string]string{...}).
    std::string line = json_object({
        {"entry", id},
        {"event", event},
        {"publish", policy},
        {"session", session},
        {"source", source},
        {"stamp", at},
    });
    return append_line_synced(log_file(store), line, err);
}

void header_policy(const std::string& store, const std::string& session, std::string& source, std::string& publish) {
    source.clear();
    publish.clear();
    std::string raw, err;
    if (!read_file_all(session_file(store, session), raw, err)) return;
    for (const auto& l : split_lines(raw)) {
        if (starts_with(l, "Source:") && source.empty()) {
            source = trim_space(std::string_view(l).substr(7));
        } else if (starts_with(l, "Publish:") && publish.empty()) {
            publish = trim_space(std::string_view(l).substr(8));
        }
    }
}

std::string heal_policy(const std::string& store, const std::string& session) {
    std::string s, p;
    header_policy(store, session, s, p);
    return is_policy(p) ? p : "manual";
}

// Parse `^## ([0-9]{4}-[0-9]{2}-[0-9]{2}T[^ ]+) — (\S+)$`
bool match_flat_heading(std::string_view line, std::string& stamp_str, std::string& entry_id) {
    if (!starts_with(line, "## ")) return false;
    std::string_view rest = line.substr(3);
    if (rest.size() < 12) return false;
    for (int idx : {0, 1, 2, 3, 5, 6, 8, 9}) {
        if (rest[static_cast<size_t>(idx)] < '0' || rest[static_cast<size_t>(idx)] > '9') return false;
    }
    if (rest[4] != '-' || rest[7] != '-' || rest[10] != 'T') return false;
    const std::string_view sep = " \xe2\x80\x94 ";  // " — "
    size_t pos = rest.find(sep);
    if (pos == std::string_view::npos || pos <= 11) return false;
    std::string_view st = rest.substr(0, pos);
    if (st.find(' ') != std::string_view::npos) return false;
    std::string_view id = rest.substr(pos + sep.size());
    if (id.empty()) return false;
    for (size_t i = 0; i < id.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        if (decode_utf8(id, i, cp, n) && is_unicode_space(cp)) return false;
        i += n;
    }
    stamp_str = std::string(st);
    entry_id = std::string(id);
    return true;
}

Refusal flat_rows(const std::string& path, const std::string& session,
                  std::vector<Row>& rows, std::vector<std::string>& bodies) {
    rows.clear();
    bodies.clear();
    std::string raw, err;
    if (!read_file_all(path, raw, err)) {
        return make_refusal(shell_join({"ls", "-ld", path_dir(path)}), err);
    }
    std::set<std::string> seen;
    auto lines = split_lines(raw);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string st, id;
        if (!match_flat_heading(lines[i], st, id)) continue;
        size_t end = i + 1;
        while (end < lines.size()) {
            std::string dummy1, dummy2;
            if (match_flat_heading(lines[end], dummy1, dummy2)) break;
            ++end;
        }
        TimePoint t;
        if (!parse_rfc3339_nano(st, t) || !valid_id(id)) {
            return make_refusal(
                line_cmd(path, static_cast<int>(i + 1)),
                "invalid entry heading in session " + quote_go(session) + " at line " +
                    std::to_string(i + 1) + "; a heading is `## <rfc3339> — <entry id>`");
        }
        if (seen.count(id)) {
            return make_refusal(
                shell_join({"grep", "-n", " \xe2\x80\x94 " + id + "$", path}),
                "duplicate entry " + quote_go(id) + " in session " + quote_go(session) +
                    "; rename one of the two headings");
        }
        seen.insert(id);
        std::string joined;
        for (size_t k = i + 1; k < end; ++k) {
            if (k > i + 1) joined.push_back('\n');
            joined += lines[k];
        }
        std::string body = trim_space(joined);
        rows.push_back(Row{session, id, "", "unknown", t, static_cast<int>(body.size())});
        bodies.push_back(std::move(body));
        i = end - 1;
    }
    return Refusal{};
}

Refusal read_record(const std::string& store, const std::string& session, std::string& path, bool& flat) {
    if (store_locate(store, session, path, flat)) return Refusal{};
    return make_refusal(index_cmd(store, ""),
                        "no such session " + quote_go(session) + " under store " + quote_go(store));
}

bool ensure_pointer(const std::string& store, const std::string& session, const std::string& id,
                    const TimePoint& t, std::string& err) {
    std::string name = session_file(store, session);
    std::string raw;
    if (!read_file_all(name, raw, err)) return false;
    std::string prefix = "ENTRY " + id + " ";
    for (const auto& l : split_lines(raw)) {
        if (starts_with(l, prefix)) return true;
    }
    return append_line_synced(name, prefix + format_rfc3339_nano(t), err);
}

bool ensure_logged(const std::string& store, const std::string& session, const std::string& id,
                   const EntryFile& ef, std::string& err) {
    std::string raw;
    if (!read_file_all(log_file(store), raw, err)) {
        if (path_exists(log_file(store))) return false;
        raw.clear();
        err.clear();
    }
    for (const auto& l : split_lines(raw)) {
        JsonValue v;
        std::string jerr;
        if (json_parse(l, v, jerr) && v.type == JsonValue::Object) {
            auto get_s = [&](const std::string& k) -> std::string {
                auto it = v.obj.find(k);
                return (it != v.obj.end() && it->second.type == JsonValue::String) ? it->second.sval : "";
            };
            if (get_s("event") == "append" && get_s("session") == session && get_s("entry") == id) {
                return true;
            }
        }
    }
    return append_log(store, "append", session, id, ef.stamp, ef.publish, ef.source, err);
}

struct LineKV {
    std::string key;
    std::string val;
    bool raw_val = false;
};

void print_line(std::ostream& w, const std::string& head, const std::vector<LineKV>& kvs) {
    w << head;
    for (const auto& kv : kvs) {
        w << " " << kv.key << "=" << (kv.raw_val ? kv.val : dash(kv.val));
    }
    w << "\n";
}

}  // namespace

bool is_policy(std::string_view p) {
    return p == "never" || p == "manual" || p == "deferred" || p == "immediate";
}

bool valid_id(std::string_view s) {
    if (s.empty() || s.size() > 128 || !valid_utf8(s)) return false;
    if (s.find("..") != std::string_view::npos) return false;
    if (trim_char(s, '.').empty()) return false;
    if (s.back() == '.') return false;
    for (char c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(s, i, cp, n);
        if (is_unicode_space(cp) || is_unicode_control(cp)) return false;
        i += n;
    }
    size_t dot = s.find('.');
    std::string_view base = (dot == std::string_view::npos) ? s : s.substr(0, dot);
    return !is_windows_device(base);
}

std::string session_file(const std::string& store, const std::string& session) {
    return path_join3(store, "sessions", session + ".md");
}

std::string flat_file(const std::string& store, const std::string& session) {
    return path_join(store, session + ".md");
}

std::string entry_path(const std::string& store, const std::string& session, const std::string& id) {
    return path_join(path_join3(store, "entries", session), id + ".json");
}

std::string log_file(const std::string& store) {
    return path_join(store, "log.jsonl");
}

bool store_locate(const std::string& store, const std::string& session, std::string& path, bool& flat) {
    std::string p = session_file(store, session);
    if (is_regular_file(p)) {
        path = p;
        flat = false;
        return true;
    }
    p = flat_file(store, session);
    if (is_regular_file(p)) {
        path = p;
        flat = true;
        return true;
    }
    path.clear();
    flat = false;
    return false;
}

Refusal store_read_open(const std::string& store, const std::string& session, OpenRec& out) {
    out = OpenRec{};
    std::string name = log_file(store);
    std::string raw, err;
    if (!read_file_all(name, raw, err)) {
        if (!path_exists(name)) return Refusal{};
        return make_refusal(shell_join({"ls", "-l", name}),
                            "cannot read the session's open record from " + name + ": " + err +
                                "; make the log readable");
    }
    std::string quoted = json_escape(session);
    auto lines = split_lines(raw);
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& l = lines[i];
        if (trim_space(l).empty()) continue;
        JsonValue v;
        std::string jerr;
        if (!json_parse(l, v, jerr) || v.type != JsonValue::Object) {
            if (l.find(quoted) != std::string::npos && l.find("\"open\"") != std::string::npos) {
                return make_refusal(line_cmd(name, static_cast<int>(i + 1)),
                                    name + ":" + std::to_string(i + 1) + " may be the open record of session " +
                                        quote_go(session) + " and does not decode as one; repair that line");
            }
            continue;
        }
        bool all_strings = true;
        for (const auto& kv : v.obj) {
            if (kv.second.type != JsonValue::String) {
                all_strings = false;
                break;
            }
        }
        if (!all_strings) {
            if (l.find(quoted) != std::string::npos && l.find("\"open\"") != std::string::npos) {
                return make_refusal(line_cmd(name, static_cast<int>(i + 1)),
                                    name + ":" + std::to_string(i + 1) + " may be the open record of session " +
                                        quote_go(session) + " and does not decode as one; repair that line");
            }
            continue;
        }
        auto get_s = [&](const std::string& k) -> std::string {
            auto it = v.obj.find(k);
            return it != v.obj.end() ? it->second.sval : "";
        };
        if (get_s("event") == "open" && get_s("session") == session) {
            TimePoint opened;
            std::string st = get_s("stamp");
            if (!st.empty()) {
                if (!parse_rfc3339_nano(st, opened)) {
                    return make_refusal(line_cmd(name, static_cast<int>(i + 1)),
                                        name + ":" + std::to_string(i + 1) + " open record of session " +
                                            quote_go(session) + " has an invalid stamp " + quote_go(st) +
                                            "; repair that line");
                }
            }
            out = OpenRec{get_s("source"), get_s("publish"), opened, true};
            return Refusal{};
        }
    }
    return Refusal{};
}

Refusal store_read_entry(const std::string& store, const std::string& session, const std::string& id,
                         EntryFile& ef, TimePoint& t) {
    ef = EntryFile{};
    t = TimePoint{};
    std::string name = entry_path(store, session, id);
    std::string raw, err;
    if (!read_file_all(name, raw, err)) {
        if (!path_exists(name)) {
            return make_refusal(index_cmd(store, session),
                                "no such entry " + quote_go(id) + " in session " + quote_go(session));
        }
        return make_refusal(shell_join({"cat", name}),
                            "stored entry " + quote_go(id) + " is corrupt: " + err + "; repair or move " + name);
    }
    JsonValue v;
    std::string jerr;
    if (!json_parse(raw, v, jerr) || v.type != JsonValue::Object) {
        return make_refusal(shell_join({"cat", name}),
                            "stored entry " + quote_go(id) + " is corrupt: " +
                                (jerr.empty() ? "expected JSON object" : jerr) + "; repair or move " + name);
    }
    auto get_str = [&](const std::string& k, std::string& dst) -> bool {
        auto it = v.obj.find(k);
        if (it == v.obj.end()) return true;
        if (it->second.type != JsonValue::String) return false;
        dst = it->second.sval;
        return true;
    };
    if (!get_str("session", ef.session) || !get_str("id", ef.id) || !get_str("stamp", ef.stamp) ||
        !get_str("source", ef.source) || !get_str("publish", ef.publish) || !get_str("text", ef.text)) {
        return make_refusal(shell_join({"cat", name}),
                            "stored entry " + quote_go(id) + " is corrupt: invalid field type; repair or move " + name);
    }
    if (!parse_rfc3339_nano(ef.stamp, t)) {
        return make_refusal(shell_join({"cat", name}),
                            "stored entry " + quote_go(id) + " is corrupt: invalid stamp " + quote_go(ef.stamp) +
                                "; repair or move " + name);
    }
    return Refusal{};
}

Refusal store_open(const std::string& store, const std::string& session, const std::string& source,
                   const TimePoint& now, const std::string& publish, OpenRec& out, bool& reopened) {
    reopened = false;
    Refusal rf = store_read_open(store, session, out);
    if (!rf.ok()) return rf;
    bool before = out.found;
    reopened = before;
    std::string loc_path;
    bool flat = false;
    bool ok = store_locate(store, session, loc_path, flat);
    if (flat) {
        return Refusal{};
    }
    if (!ok || !out.found) {
        std::string log_source = source;
        std::string log_publish = publish.empty() ? "never" : publish;
        TimePoint opened = now;
        if (out.found) {
            log_source = out.source;
            log_publish = out.publish;
            opened = out.opened;
        }
        if (!ok) {
            std::string header = "# cairn " + session + "\n\nOpened: " + format_rfc3339_nano(opened) +
                                 "\nSource: " + log_source + "\nPublish: " + log_publish + "\n";
            bool existed = false;
            std::string werr;
            if (!write_new_file(session_file(store, session), header, existed, werr) && !existed) {
                return make_fs_refusal(store, werr);
            }
        } else {
            std::string hs, hp;
            header_policy(store, session, hs, hp);
            if (is_policy(hp)) {
                log_source = hs;
                log_publish = hp;
            }
        }
        if (!out.found) {
            std::string lerr;
            if (!append_log(store, "open", session, "", format_rfc3339_nano(now), log_publish, log_source, lerr)) {
                return make_fs_refusal(store, lerr);
            }
            rf = store_read_open(store, session, out);
            if (!rf.ok()) return rf;
        }
    }
    if ((!publish.empty() && out.publish != publish) || (!source.empty() && source != out.source)) {
        std::vector<std::string> again = {"--store", store, "--session", session};
        if (!out.source.empty()) {
            again.push_back("--source");
            again.push_back(out.source);
        }
        again.push_back("--publish");
        again.push_back(out.publish);
        std::string why = "a re-open names the same, and another policy or source is a new session id";
        if (out.publish != publish) {
            why = "--publish " + publish + " names another, and a re-open names the same";
        }
        return make_conflict(command_remedy("open", again),
                             "session " + quote_go(session) + " is already open with publish=" + out.publish +
                                 " source=" + (out.source.empty() ? "-" : out.source) + "; " + why);
    }
    return Refusal{};
}

Refusal store_append(const std::string& store, const std::string& session, const std::string& id,
                     const std::string& text, const std::string& source_in, const TimePoint& now,
                     const std::string& publish_in, Row& out_row, bool& dup, bool& created, bool& first) {
    out_row = Row{};
    dup = false;
    created = false;
    first = false;
    if (text.empty()) {
        return make_refusal("", "empty words store nothing; give the words to keep with --text or --file");
    }
    std::string loc_path;
    bool flat = false;
    bool ok = store_locate(store, session, loc_path, flat);
    std::string publish = publish_in;
    if (!ok) {
        if (!is_directory(store)) {
            return make_refusal(
                command_remedy("open", {"--store", store, "--session", session, "--publish",
                                        publish.empty() ? "manual" : publish}),
                "store " + quote_go(store) + " does not exist; open it first, or fix --store");
        }
        if (!is_regular_file(log_file(store)) && !is_directory(path_join(store, "sessions"))) {
            return make_refusal(
                command_remedy("open", {"--store", store, "--session", session, "--publish",
                                        publish.empty() ? "manual" : publish}),
                "directory " + quote_go(store) + " holds no store; open it first, or fix --store");
        }
        if (!is_policy(publish)) publish = "manual";
        OpenRec dummy;
        bool dummy_re = false;
        Refusal rf = store_open(store, session, source_in, now, publish, dummy, dummy_re);
        if (!rf.ok()) return rf;
        created = true;
    } else if (flat) {
        return make_refusal("",
                            "session " + quote_go(session) +
                                " is a flat record, which this tool reads but does not append to; append to it by hand, or open another session id");
    }
    OpenRec opened;
    Refusal rf = store_read_open(store, session, opened);
    if (!rf.ok()) return rf;
    std::string named = source_in;
    std::string source = source_in.empty() ? opened.source : source_in;
    if (publish.empty()) {
        if (!opened.found) {
            publish = heal_policy(store, session);
            bool dummy_re = false;
            rf = store_open(store, session, source, now, publish, opened, dummy_re);
            if (!rf.ok()) return rf;
            source = named.empty() ? opened.source : named;
        }
        if (!is_policy(opened.publish)) {
            return make_refusal(
                command_remedy("open", {"--store", store, "--session", session, "--publish",
                                        heal_policy(store, session)}),
                "--publish is required: session " + quote_go(session) +
                    " has no open record naming a policy in " + log_file(store) + "; open it to log one");
        }
        publish = opened.publish;
    } else if (opened.found && is_policy(opened.publish) && publish != opened.publish) {
        return make_conflict(
            command_remedy("append", {"--store", store, "--session", session, "--entry", id, "--publish", opened.publish}),
            "session " + quote_go(session) + " holds publish=" + opened.publish + "; --publish " + publish + " names another");
    }
    std::vector<std::pair<std::string, bool>> existing_entries;
    int rerr = 0;
    if (!read_dir_entries(path_join3(store, "entries", session), existing_entries, rerr) && rerr != ENOENT) {
        return make_fs_refusal(store, std::strerror(rerr));
    }
    first = existing_entries.empty();
    std::string final_path = entry_path(store, session, id);
    auto kept_err = [&](const std::string& lerr) -> Refusal {
        return make_refusal(shell_join({"ls", "-l", log_file(store)}),
                            "entry " + quote_go(id) + " is kept, but its log line is not written: " + lerr +
                                "; make the log writable, then append the same words again to write it");
    };
    for (int attempt = 0;; ++attempt) {
        if (path_exists(final_path)) {
            EntryFile prev;
            TimePoint t;
            rf = store_read_entry(store, session, id, prev, t);
            if (!rf.ok()) return rf;
            if (prev.text != text) {
                return make_conflict(
                    command_remedy("receipt", {"--store", store, "--session", session, "--entry", id, "--text"}),
                    "entry " + quote_go(id) +
                        " already holds different words; append these under a new --entry id, or read what it holds");
            }
            if (!named.empty() && named != prev.source) {
                return make_conflict(
                    command_remedy("receipt", {"--store", store, "--session", session, "--entry", id}),
                    "entry " + quote_go(id) + " already holds these words with source=" +
                        (prev.source.empty() ? "-" : prev.source) + "; --source " + named + " names another");
            }
            std::string perr;
            if (!ensure_pointer(store, session, id, t, perr)) {
                return make_fs_refusal(store, perr);
            }
            out_row = Row{prev.session, prev.id, prev.source, prev.publish, t, static_cast<int>(prev.text.size())};
            dup = true;
            first = false;
            std::string lerr;
            if (!ensure_logged(store, session, id, prev, lerr)) {
                return kept_err(lerr);
            }
            return Refusal{};
        }
        std::string rec = json_object({
            {"session", session},
            {"id", id},
            {"stamp", format_rfc3339_nano(now)},
            {"source", source},
            {"publish", publish},
            {"text", text},
        });
        bool existed = false;
        std::string werr;
        if (!write_new_file(final_path, rec, existed, werr)) {
            if (existed && attempt == 0) continue;
            return make_fs_refusal(store, werr);
        }
        break;
    }
    std::string perr;
    if (!ensure_pointer(store, session, id, now, perr)) {
        return make_fs_refusal(store, perr);
    }
    out_row = Row{session, id, source, publish, now, static_cast<int>(text.size())};
    std::string lerr;
    if (!append_log(store, "append", session, id, format_rfc3339_nano(now), publish, source, lerr)) {
        return kept_err(lerr);
    }
    return Refusal{};
}

Refusal store_receipt(const std::string& store, const std::string& session, const std::string& id,
                      Row& out_row, std::string& out_text) {
    out_row = Row{};
    out_text.clear();
    std::string path;
    bool flat = false;
    Refusal rf = read_record(store, session, path, flat);
    if (!rf.ok()) return rf;
    if (!flat) {
        EntryFile ef;
        TimePoint t;
        rf = store_read_entry(store, session, id, ef, t);
        if (!rf.ok()) return rf;
        out_row = Row{session, id, ef.source, ef.publish, t, static_cast<int>(ef.text.size())};
        out_text = ef.text;
        return Refusal{};
    }
    std::vector<Row> rows;
    std::vector<std::string> bodies;
    rf = flat_rows(path, session, rows, bodies);
    if (!rf.ok()) return rf;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].id == id) {
            out_row = rows[i];
            out_text = bodies[i];
            return Refusal{};
        }
    }
    return make_refusal(index_cmd(store, session),
                        "no such entry " + quote_go(id) + " in session " + quote_go(session));
}

Refusal store_index(const std::string& store, const std::string& session,
                    std::vector<Row>& out_rows, std::vector<std::string>& out_names) {
    out_rows.clear();
    out_names.clear();
    if (!session.empty()) {
        std::string p;
        bool f = false;
        Refusal rf = read_record(store, session, p, f);
        if (!rf.ok()) return rf;
    }
    std::set<std::string> names, flat;
    for (const std::string& dir : {path_join(store, "sessions"), store}) {
        std::vector<std::pair<std::string, bool>> files;
        int err_no = 0;
        if (!read_dir_entries(dir, files, err_no)) {
            if (err_no == ENOENT) continue;
            return make_refusal(shell_join({"ls", "-ld", dir}),
                                "cannot read " + dir + ": " + std::strerror(err_no) + "; make it readable");
        }
        for (const auto& f : files) {
            if (f.second || !ends_with(f.first, ".md")) continue;
            std::string id = f.first.substr(0, f.first.size() - 3);
            if (!valid_id(id) || (!session.empty() && id != session)) continue;
            names.insert(id);
            if (dir == store && !is_regular_file(session_file(store, id))) {
                std::vector<Row> fr;
                std::vector<std::string> bodies;
                Refusal rf = flat_rows(flat_file(store, id), id, fr, bodies);
                if (!rf.ok()) return rf;
                flat.insert(id);
                out_rows.insert(out_rows.end(), fr.begin(), fr.end());
            }
        }
    }
    std::string root = path_join(store, "entries");
    std::vector<std::pair<std::string, bool>> dirs;
    int err_no = 0;
    if (!read_dir_entries(root, dirs, err_no)) {
        if (err_no != ENOENT) return make_fs_refusal(store, std::strerror(err_no));
    } else {
        for (const auto& d : dirs) {
            if (!d.second || flat.count(d.first) || (!session.empty() && d.first != session)) continue;
            std::vector<std::pair<std::string, bool>> files;
            int ferr = 0;
            if (!read_dir_entries(path_join(root, d.first), files, ferr)) {
                return make_fs_refusal(store, std::strerror(ferr));
            }
            for (const auto& f : files) {
                if (f.second || !ends_with(f.first, ".json")) continue;
                std::string id = f.first.substr(0, f.first.size() - 5);
                EntryFile ef;
                TimePoint t;
                Refusal rf = store_read_entry(store, d.first, id, ef, t);
                if (!rf.ok()) return rf;
                out_rows.push_back(Row{d.first, id, ef.source, ef.publish, t, static_cast<int>(ef.text.size())});
            }
        }
    }
    std::sort(out_rows.begin(), out_rows.end(), [](const Row& a, const Row& b) {
        int c = a.stamp.compare(b.stamp);
        if (c != 0) return c < 0;
        if (a.session != b.session) return a.session < b.session;
        return a.id < b.id;
    });
    out_names.assign(names.begin(), names.end());
    return Refusal{};
}

int run_store(const std::string& verb, const std::vector<std::string>& args,
              const std::string& stdin_data, std::ostream& stdout_os, std::ostream& stderr_os,
              const std::function<void(std::ostream&, const std::string&)>& help_fn) {
    FlagParser fs;
    std::string store, session, entry, text, file, source, publish;
    bool want_text = false;
    int max_n = 20;
    fs.add_string("store", &store, "", "the store directory");
    fs.add_string("session", &session, "", "the stable session id");
    if (verb == "append" || verb == "receipt") {
        fs.add_string("entry", &entry, "", "the stable entry id");
    }
    if (verb == "open" || verb == "append") {
        fs.add_string("source", &source, "", "a pointer to where the words came from");
        fs.add_string("publish", &publish, "", "the publication policy: never, manual, deferred, immediate");
    }
    if (verb == "append") {
        fs.add_string("text", &text, "", "the exact words");
        fs.add_string("file", &file, "", "a file holding the exact words; - reads stdin");
    } else if (verb == "receipt") {
        fs.add_bool("text", &want_text, false, "true or false");
    } else if (verb == "index") {
        fs.add_int("max", &max_n, 20, "a number of lines per kind: 0 lists all");
    }
    int pcode = fs.parse(verb, args, stdout_os, stderr_os, help_fn);
    if (pcode >= 0) return pcode;

    std::vector<std::string> problems;
    if (store.empty()) problems.push_back("--store is required");
    if (verb != "index" && session.empty()) problems.push_back("--session is required");
    if ((verb == "append" || verb == "receipt") && entry.empty()) problems.push_back("--entry is required");
    const std::pair<const char*, const std::string*> id_checks[2] = {{"session", &session}, {"entry", &entry}};
    for (const auto& item : id_checks) {
        const std::pair<std::string, std::string> pair{item.first, *item.second};
        int at = bad_utf8(pair.second);
        if (at >= 0) {
            problems.push_back("--" + pair.first + " " + quote_go(pair.second) + " is not valid UTF-8 at byte " +
                               std::to_string(at) + ": an id must be valid UTF-8");
        } else if (!pair.second.empty() && !valid_id(pair.second)) {
            problems.push_back("--" + pair.first + " " + quote_go(pair.second) + " is not an id: " + kIdRule);
        }
    }
    if (int at = bad_utf8(source); at >= 0) {
        problems.push_back("--source is not valid UTF-8 at byte " + std::to_string(at));
    }
    if ((!publish.empty() || fs.given("publish")) && !is_policy(publish)) {
        problems.push_back("--publish " + quote_go(publish) +
                           " is not a policy; it is one of never, manual, deferred, immediate");
    }
    if (verb == "append" && fs.given("text") == fs.given("file")) {
        problems.push_back("the words come from exactly one of --text or --file");
    }
    if (max_n < 0 || !fs.positionals().empty()) {
        problems.push_back("--max must be zero or more, and no argument stands outside a flag");
    }

    auto fail = [&](const Refusal& rf) -> int {
        if (rf.code == 2) {
            return refused(stderr_os, verb, rf.msg, rf.remedy);
        }
        std::string head;
        for (char c : verb) head.push_back(static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c));
        head += " FAILED";
        if (verb == "append") {
            head += " session=" + field(session) + " entry=" + field(entry);
        }
        say(stderr_os, head, rf.msg, rf.remedy);
        return 1;
    };

    if (!problems.empty()) {
        std::string joined;
        for (size_t i = 0; i < problems.size(); ++i) {
            if (i > 0) joined += "; ";
            joined += problems[i];
        }
        return fail(make_refusal("", joined));
    }
    if ((verb == "index" || verb == "receipt") && !is_directory(store)) {
        return fail(make_refusal(
            command_remedy("open", {"--store", store, "--session", session.empty() ? "first" : session, "--publish", "manual"}),
            "--store " + quote_go(store) + " is not a directory I can open; name the directory open wrote"));
    }

    TimePoint now = current_utc_now();
    if (verb == "open") {
        OpenRec rec;
        bool reopened = false;
        Refusal rf = store_open(store, session, source, now, publish, rec, reopened);
        if (!rf.ok()) return fail(rf);
        std::vector<LineKV> kv = {
            {"session", session, false},
            {"store", store, false},
            {"source", rec.source, false},
            {"publish", rec.publish, false},
        };
        if (reopened) {
            kv.push_back({"reopened", "true", true});
            if (!rec.opened.is_zero()) now = rec.opened;
        }
        kv.push_back({"stamp", format_rfc3339_nano(now), false});
        print_line(stdout_os, "OPEN OK", kv);
        stdout_os << "next: "
                  << command_remedy("append", {"--store", store, "--session", session, "--entry", "first",
                                               "--text", "the words to keep"})
                  << "\n";
        return 0;
    }
    if (verb == "append") {
        std::string words = text;
        if (fs.given("file")) {
            if (file == "-") {
                words = stdin_data;
            } else {
                std::string rerr;
                if (!read_file_all(file, words, rerr)) {
                    return fail(make_refusal(shell_join({"ls", "-l", file}),
                                             "cannot read --file " + file + ": " + rerr));
                }
            }
        }
        if (int at = bad_utf8(words); at >= 0) {
            std::string next = (!fs.given("file") || file == "-") ? "nova-cairn append -h" : shell_join({"file", file});
            return fail(make_refusal(next, "text is not valid UTF-8 at byte " + std::to_string(at) +
                                               "; convert it first (iconv -f <its encoding> -t UTF-8)"));
        }
        Row r;
        bool dup = false, created = false, first = false;
        Refusal rf = store_append(store, session, entry, words, source, now, publish, r, dup, created, first);
        if (!rf.ok()) return fail(rf);
        print_line(stdout_os, "APPEND OK", {
            {"session", session, false},
            {"entry", entry, false},
            {"source", r.source, false},
            {"persisted", "true", true},
            {"published", "false", true},
            {"publish", r.policy, false},
            {"duplicate", dup ? "true" : "false", true},
            {"stamp", format_rfc3339_nano(r.stamp), false},
            {"opened", created ? "true" : "false", true},
        });
        if (first) {
            stdout_os << "next: " << command_remedy("index", {"--store", store}) << "\n";
        }
        return 0;
    }
    if (verb == "receipt") {
        Row r;
        std::string words;
        Refusal rf = store_receipt(store, session, entry, r, words);
        if (!rf.ok()) return fail(rf);
        std::vector<LineKV> kv = {
            {"session", r.session, false},
            {"entry", r.id, false},
            {"stamp", format_rfc3339_nano(r.stamp), false},
            {"bytes", std::to_string(r.bytes), true},
            {"source", r.source, false},
            {"persisted", "true", true},
            {"published", "false", true},
            {"publish", r.policy, false},
        };
        if (want_text) kv.push_back({"text", quote_go(words), true});
        print_line(stdout_os, "RECEIPT OK", kv);
        return 0;
    }
    if (verb == "index") {
        std::vector<Row> rows;
        std::vector<std::string> names;
        Refusal rf = store_index(store, session, rows, names);
        if (!rf.ok()) return fail(rf);
        std::map<std::string, int> per;
        for (const auto& r : rows) per[r.session]++;
        size_t lim = (max_n == 0) ? names.size() : std::min(names.size(), static_cast<size_t>(max_n));
        std::vector<OpenRec> opens(names.size());
        for (size_t i = 0; i < lim; ++i) {
            rf = store_read_open(store, names[i], opens[i]);
            if (!rf.ok()) return fail(rf);
        }
        print_line(stdout_os, "INDEX OK", {
            {"sessions", std::to_string(names.size()), true},
            {"entries", std::to_string(rows.size()), true},
        });
        for (size_t i = 0; i < names.size(); ++i) {
            if (max_n > 0 && static_cast<int>(i) >= max_n) {
                more_line(stdout_os, "INDEX", "session", max_n, static_cast<int>(names.size()), "--max");
                break;
            }
            const auto& o = opens[i];
            std::string policy = "unknown";
            std::string opened = "-";
            if (o.found && is_policy(o.publish)) {
                policy = o.publish;
                if (!o.opened.is_zero()) opened = format_rfc3339_nano(o.opened);
            }
            print_line(stdout_os, "INDEX SESSION", {
                {"session", names[i], false},
                {"publish", policy, false},
                {"opened", opened, false},
                {"entries", std::to_string(per[names[i]]), true},
            });
        }
        for (size_t i = 0; i < rows.size(); ++i) {
            if (max_n > 0 && static_cast<int>(i) >= max_n) {
                more_line(stdout_os, "INDEX", "entry", max_n, static_cast<int>(rows.size()), "--max");
                break;
            }
            const auto& r = rows[i];
            print_line(stdout_os, "INDEX ENTRY", {
                {"session", r.session, false},
                {"entry", r.id, false},
                {"stamp", format_rfc3339_nano(r.stamp), false},
                {"bytes", std::to_string(r.bytes), true},
                {"source", r.source, false},
            });
        }
        return 0;
    }
    return 2;
}

}  // namespace cairn
