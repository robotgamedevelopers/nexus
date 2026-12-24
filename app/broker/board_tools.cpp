// nexus application, layer A7: the board's MCP verbs, ported from v1 (main) to v2's bus, store and confined I/O.
//
// v1 sources: src/server/drivers.cpp Drivers::notesQuery (the verbs and their answers), src/server/note_store.cpp
// (where files may come from; never over a file in the work directory), src/sync/notes.cpp (boardText, readText,
// noteFor, postNote's refusals). The words an AI reads are v1's.
//
// Two decided differences from v1, both to do with files on a take:
//  - v1 copied a note's files into the work directory and then took it, and took the copies back when the take lost.
//    Here the take comes first (one step in the bus: exactly one taker wins) after every name has been checked free,
//    and only the winner copies, so a loser never has anything written, and the server never deletes in a work
//    directory.
//  - If a copy fails after a won take (a file appeared under the same name in between, a full disk), the files are
//    kept and the taker may still board save them; they are dropped once all are copied.
//
// As in v1 (startFileJob), no file is copied on the loop: a verb with files is a BoardFileJob.
#include "app/broker/board_tools.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <set>

#include "app/broker/confined_io.h"

namespace nexus::app::broker {
namespace {

BrokerInfraResult board_ok(const CallerContext& caller, const std::string& action, std::string text) {
    return BrokerInfraResult{true, false, std::move(text), "board." + action, "", action, caller.access_domain(), {}};
}

BrokerInfraResult board_no(const CallerContext& caller, const std::string& action, std::string text) {
    return BrokerInfraResult{false, true, std::move(text), "board." + action, "", action, caller.access_domain(), {}};
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool same_ai(const std::string& a, const std::string& b) { return lower(a) == lower(b); }

std::size_t utf8_characters(const std::string& s) {
    std::size_t n = 0;
    for (const unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

bool utf8_valid(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

// v1 firstLine: the text's first line, at most 100 characters (97 and "...").
std::string first_line(const std::string& text) {
    std::string line = text.substr(0, text.find('\n'));
    if (utf8_characters(line) > 100) {
        std::size_t count = 0, i = 0;
        for (; i < line.size(); ++i)
            if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80 && ++count > 97) break;
        line = line.substr(0, i) + "...";
    }
    return line;
}

// Days since 1970-01-01 to a civil date (H. Hinnant's algorithm, as v1's civilFromDays).
void civil_from_days(std::int64_t z, std::int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<std::int64_t>(yoe) + era * 400 + (m <= 2 ? 1 : 0);
}

bool plain_name(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.size() > 255) return false;
    for (const unsigned char c : name)
        if (c < 32 || c == 127 || c == '/' || c == '\\') return false;
    return true;
}

std::string without_nexus_prefix(const std::string& to) {
    return to.size() > 6 && lower(to.substr(0, 6)) == "nexus/" ? to.substr(6) : to;
}

std::string last_part(const std::string& rel) {
    const std::size_t sep = rel.find_last_of('/');
    return sep == std::string::npos ? rel : rel.substr(sep + 1);
}

// The roots the caller's files may come from: its work directory (first, so a relative path lands there), the shared
// read-only roots, and its own temporary directory.
std::vector<SshCopyRoot> source_roots(const BrokerDirectory& dir, const CallerContext& caller, BoardHost& host) {
    std::vector<SshCopyRoot> roots = ssh_copy_roots_for(dir, caller);
    const std::string temp = host.own_temp(caller);
    if (!temp.empty()) roots.emplace_back(temp, true, false);
    return roots;
}

// v1 noteFor: the note `ai` sees by `id`, open; why as v1 words it. `taker_may`: a note the caller took is found too
// (its kept files, after a copy failed on the take).
bool note_for(BoardHost& host, const std::string& ai, const std::string& id, BoardNoteInfo& out, std::string& why,
              bool taker_may = false) {
    std::vector<BoardNoteInfo> notes;
    if (!host.visible(ai, notes, why)) return false;
    for (const BoardNoteInfo& n : notes) {
        if (n.id != id) continue;
        if (!n.taken_by.empty() && !(taker_may && same_ai(n.taken_by, ai))) {
            why = id + " was already taken by " + n.taken_by + " at " + board_utc_time(n.taken_ms) + ".";
            return false;
        }
        out = n;
        return true;
    }
    why = "No note " + id + " on your board (nexus_bus_status board lists it).";
    return false;
}

// Where a note's file named `name` lands in the caller's work directory: the root and the path below it.
struct Landing {
    std::string root, rel, work;
};

bool work_landing(const BrokerDirectory& dir, const CallerContext& caller, const std::string& name, Landing& out,
                  std::string& why) {
    const std::vector<SshCopyRoot> roots = ssh_copy_roots_for(dir, caller);
    if (roots.empty() || !roots.front().write) {
        why = "Your work directory is not known, so no file can be copied into it.";
        return false;
    }
    SshCopyLocalTarget t;
    std::string vwhy;
    if (!validate_ssh_copy_local_path(roots.front().path + "/" + name, false, roots, t, vwhy,
                                      ssh_copy_fence_for(dir, caller))) {
        why = "Your work directory could not be opened as itself; nothing was copied.";
        return false;
    }
    out = Landing{t.root, t.rel, roots.front().path};
    return true;
}

struct CopyOut {
    BoardFileInfo file;
    Landing to;
};

// Where each file lands in the work directory, every name checked free first.
bool plan_copy_out(const BrokerDirectory& dir, const CallerContext& caller, const BoardNoteInfo& n,
                   const std::vector<BoardFileInfo>& files, std::vector<CopyOut>& out, std::string& why) {
    for (const BoardFileInfo& f : files) {
        if (f.in_store) {
            why = f.name + " cannot be copied yet: the server could not move it out of its store when it started. The "
                  "note stays as it is; ask the person to free disk space and start the server again.";
            return false;
        }
        Landing l;
        if (!work_landing(dir, caller, f.name, l, why)) return false;
        if (confined_exists(l.root, l.rel)) {
            why = f.name + " is already in your work directory; nothing was copied. Move it aside, or save the others "
                  "one by one with board save " + n.id + " <name>.";
            return false;
        }
        out.push_back(CopyOut{f, l});
    }
    return true;
}

// Copies them (a worker thread). copied: the names written.
bool copy_out(const BoardFiles* store, const std::vector<CopyOut>& files, const std::atomic<bool>& cancel,
              std::vector<std::string>& copied, std::string& why) {
    for (const CopyOut& f : files) {
        ConfinedCopy got;
        got.why = "this board keeps no files";
        if (store == nullptr || !store->copy_out(f.file.place, f.file.sha256, f.to.root, f.to.rel, cancel, got)) {
            why = f.file.name + " could not be copied: " + got.why + ".";
            if (!copied.empty()) {
                why += " Copied before it:";
                for (const std::string& c : copied) why += " " + c;
                why += ".";
            }
            return false;
        }
        copied.push_back(f.file.name);
    }
    // Their names are durable before the board lets go of its own.
    for (const CopyOut& f : files)
        if (!confined_sync_parent(f.to.root, f.to.rel)) return why = f.file.name + " could not be made durable.", false;
    return true;
}

std::string copied_text(const std::vector<std::string>& copied, const std::string& work) {
    return copied.empty() ? std::string() :
        " (" + std::to_string(copied.size()) + " file(s) copied into " + work + ")";
}

// v1's argument rules and words (drivers/claude/src/bus-sender.ts notesArgs; drivers/rpc/nexus_rpc/bus_tool.py).
bool notes_id(const std::string& id) {
    // ^n[wb]-(?:[0-9a-f]{16}-)?[1-9]\d{0,18}$
    if (id.size() < 4 || id[0] != 'n' || (id[1] != 'w' && id[1] != 'b') || id[2] != '-') return false;
    std::size_t at = 3;
    if (id.size() > at + 17 && id[at + 16] == '-') {
        for (std::size_t i = at; i < at + 16; ++i)
            if (!std::isdigit(static_cast<unsigned char>(id[i])) && !(id[i] >= 'a' && id[i] <= 'f')) return false;
        at += 17;
    }
    const std::string n = id.substr(at);
    if (n.empty() || n.size() > 19 || n[0] == '0') return false;
    for (const char c : n)
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

bool args_fit(const std::string& action, const JsonValue& args, std::string& why) {
    const auto given = [&](const char* k) { return args.find(k) != nullptr; };
    if (given("taking") || given("on") || given("off")) return why = action + " takes no taking, on or off.", false;
    const bool needs_id = action == "board read" || action == "board save" || action == "board take";
    if (needs_id != given("id")) return why = needs_id ? "Give the id with " + action + "." : action + " takes no id.", false;
    std::string id;
    if (needs_id && (!args.get_string("id", id) || !notes_id(id)))
        return why = "Give an id as scheduled or board lists it (nw-\xE2\x80\xA6 or nb-\xE2\x80\xA6).", false;
    if ((action == "board post") != given("text"))
        return why = action == "board post" ? "Give the note's text." : action + " takes no text.", false;
    if (action != "board post" && (given("to") || given("attach"))) return why = "Only board post takes to and attach.", false;
    if (action != "board save" && given("name")) return why = "Only board save takes name.", false;
    for (const auto& kv : args.object_val) {
        static const std::set<std::string> known = {"action", "id", "text", "to", "attach", "name"};
        if (!known.count(kv.first)) return why = action + " takes no " + kv.first + ".", false;
        if (kv.first == "attach") {
            bool ok = kv.second.is_array();
            for (const JsonValue& v : kv.second.array_val) ok = ok && v.is_string();
            if (!ok) return why = "attach is a list of file paths.", false;
        } else if (kv.first != "action" && !kv.second.is_string()) {
            return why = kv.first + " is text.", false;
        }
    }
    return true;
}

// v1 plainPath: the path as written made absolute (relative ones under base), with no '.', '..' or empty part and no
// control character; empty if not.
std::string plain_path(const std::string& given, const std::string& base) {
    if (given.empty() || given.size() > 4096) return {};
    const std::string p = given[0] == '/' ? given : base.empty() ? std::string() : base + "/" + given;
    if (p.empty() || p[0] != '/') return {};
    for (const unsigned char c : p)
        if (c < 32 || c == 127) return {};
    for (std::size_t at = 1; at <= p.size();) {
        const std::size_t end = std::min(p.find('/', at), p.size());
        const std::string part = p.substr(at, end - at);
        if (part == "." || part == ".." || part.empty()) return {};
        at = end + 1;
    }
    return p;
}

std::string trimmed(std::string dir) {
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    return dir;
}

}  // namespace

std::string board_utc_time(std::uint64_t unix_ms) {
    if (unix_ms == 0) return {};
    const std::int64_t secs = static_cast<std::int64_t>(unix_ms / 1000);
    std::int64_t y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(secs / 86400, y, m, d);
    const std::int64_t rem = secs % 86400;
    char text[40];
    std::snprintf(text, sizeof text, "%04lld-%02u-%02uT%02lld:%02lld:%02lldZ", static_cast<long long>(y), m, d,
                  static_cast<long long>(rem / 3600), static_cast<long long>(rem / 60 % 60),
                  static_cast<long long>(rem % 60));
    return text;
}

bool is_board_action(const std::string& action) {
    return action == "board" || action == "board all" || action == "board post" || action == "board read" ||
           action == "board save" || action == "board take";
}

// v1 boardText: the newest 20 open notes (all of them, taken too, with `all`), newest first, in Shared, For you and
// Private, and the ones the caller posted for others; then how many more are open.
std::string board_list_text(const std::vector<BoardNoteInfo>& notes, const std::string& ai, bool all) {
    std::string shared, for_you, priv, posted;
    std::size_t shown = 0, more = 0;
    for (auto it = notes.rbegin(); it != notes.rend(); ++it) {
        const BoardNoteInfo& n = *it;
        if (!all && !n.taken_by.empty()) continue;
        if (!all && shown == kBoardShownNotes) {
            ++more;
            continue;
        }
        ++shown;
        const std::string line = "\n" + n.id + "  " + board_utc_time(n.posted_ms) + "  from " + n.author +
            (n.to.empty() || same_ai(n.to, ai) ? std::string() : " to " + n.to) +
            (n.files.empty() ? std::string() : "  [" + std::to_string(n.files.size()) + " file" +
             (n.files.size() == 1 ? "" : "s") + "]") +
            (n.taken_by.empty() ? std::string() : "  taken by " + n.taken_by + " at " + board_utc_time(n.taken_ms)) +
            "  " + first_line(n.text);
        if (n.to.empty()) shared += line;
        else if (same_ai(n.author, ai) && same_ai(n.to, ai)) priv += line;
        else if (same_ai(n.to, ai)) for_you += line;
        else posted += line;
    }
    const auto section = [](const char* title, const std::string& lines) {
        return std::string(title) + (lines.empty() ? "\n(none)" : lines);
    };
    std::string out = section("Shared", shared) + "\n\n" + section("For you", for_you) + "\n\n" + section("Private", priv);
    if (!posted.empty()) out += "\n\n" + section("Posted by you for others", posted);
    if (more != 0)
        out += "\n\n" + std::to_string(more) + " more open note" + (more == 1 ? "" : "s") + " not shown; board all " +
               "lists every note, the taken ones too.";
    return out;
}

// v1 readText.
std::string board_read_text(const BoardNoteInfo& n) {
    std::string out = n.id + " from " + n.author + " " +
        (n.to.empty() ? std::string("on the shared board") : same_ai(n.to, n.author) ? "(private)" : "to " + n.to) +
        ", posted " + board_utc_time(n.posted_ms) + "\n\n" + n.text;
    if (!n.files.empty()) {
        out += "\n\nFiles (board save " + n.id + " [<name>] copies them into your work directory):";
        for (const BoardFileInfo& f : n.files) out += "\n  " + f.name + "  " + std::to_string(f.size) + " bytes";
    }
    return out;
}

BrokerInfraResult handle_board(const CallerContext& caller, const std::string& action, const JsonValue& args,
                               const BrokerDirectory& dir, BoardHost* host) {
    BoardFileJob job;
    if (std::optional<BrokerInfraResult> done = begin_board(caller, action, args, dir, host, job)) return *done;
    const std::atomic<bool> never{false};
    job.work(never);
    BrokerInfraResult done = job.finish();
    job = {};
    if (const auto files = host->files()) files->remove_doomed();
    return done;
}

namespace {

// One file to attach: what the caller wrote, and where that is.
struct Source {
    std::string given, root, rel, name;
};

// v1 note_store check, for one path the caller gave: by its text, then under the fence.
bool find_source(const std::string& given, const std::vector<SshCopyRoot>& roots, const SshCopyFence& fence, Source& out,
                 std::string& why) {
    const std::string outside = given + " is outside your work directory and your own temporary directory; attach only "
                                        "files from those (nexus's file rule).";
    // First by the text alone (v1 note_store check): nothing outside is ever opened.
    const std::string p = plain_path(given, trimmed(roots.front().path));
    out = Source{given, {}, {}, {}};
    for (const SshCopyRoot& r : roots) {
        if (!r.read || p.empty()) continue;
        const std::string rt = trimmed(r.path);
        if (p.size() > rt.size() + 1 && p.compare(0, rt.size(), rt) == 0 && p[rt.size()] == '/') {
            out.root = rt;
            out.rel = p.substr(rt.size() + 1);
            break;
        }
    }
    if (out.root.empty()) return why = outside, false;
    // Apply the copy fence before opening, then retain the original path for the no-follow open.
    SshCopyLocalTarget target;
    std::string refusal;
    if (!validate_ssh_copy_local_path(p, true, roots, target, refusal, fence)) {
        why = refusal == "SEC REFUSED: copy_to source path does not exist or cannot be canonicalized" ?
                  given + ": no such file." : outside;
        return false;
    }
    out.name = last_part(out.rel);
    if (!plain_name(out.name)) return why = given + " cannot be read.", false;
    return true;
}

// v1's words for a file that cannot be attached.
std::string attach_refusal(const Source& s, const ConfinedCopy& got) {
    if (!got.from_source)
        return got.exists ? "Two files are named " + s.name + "; a note's files have one name each." :
                            "Nothing was posted: " + s.given + " could not be copied to the board (" + got.why + ").";
    if (got.too_large)
        return got.size > kBoardMaxFileBytes ? s.given + " is over 10 MB, the most one attached file may be." :
                                               "The files come to over 50 MB, the most one note may carry.";
    if (got.why == "no such file") return s.given + ": no such file.";
    if (got.why == "goes through a symbolic link")
        return s.given + " goes through a symbolic link; attach the file by its own path.";
    if (got.why == "is not a regular file") return s.given + " is not a regular file.";
    if (got.why == "has other hard links")
        return s.given + " has other hard links, which may be outside your work directory; attach a copy.";
    return s.given + " cannot be read.";
}

// What the worker leaves for finish.
struct FileWork {
    std::unique_ptr<BoardFiles::Stage> stage;
    std::vector<BoardFileInfo> files;
    std::vector<std::string> copied;
    std::string why;  // empty: all went well
};

BrokerInfraResult posted_text(const CallerContext& caller, const std::string& action, const std::string& note,
                              const std::string& to, std::size_t files) {
    return board_ok(caller, action,
                    "Posted " + note + (to.empty() ? " on the shared board" : to == caller.ai_name ?
                                        " on your private board" : " on " + to + "'s part of the board") +
                        (files == 0 ? std::string() : ", with " + std::to_string(files) + " file(s)") + ".");
}

}  // namespace

std::optional<BrokerInfraResult> begin_board(const CallerContext& caller, const std::string& action,
                                             const JsonValue& args, const BrokerDirectory& dir, BoardHost* host,
                                             BoardFileJob& job) {
    if (host == nullptr) return board_no(caller, action, "This nexus server keeps no board.");
    std::string why;
    if (!args_fit(action, args, why)) return board_no(caller, action, why);
    const std::string& ai = caller.ai_name;
    std::string id;
    args.get_string("id", id);
    job.not_run = [caller, action](const std::string& reason) { return board_no(caller, action, reason); };

    if (action == "board" || action == "board all") {
        std::vector<BoardNoteInfo> notes;
        if (!host->visible(ai, notes, why)) return board_no(caller, action, why);
        return board_ok(caller, action, board_list_text(notes, ai, action == "board all"));
    }

    if (action == "board read") {
        BoardNoteInfo n;
        if (!note_for(*host, ai, id, n, why)) return board_no(caller, action, why);
        return board_ok(caller, action, board_read_text(n));
    }

    if (action == "board post") {
        std::string text, to;
        args.get_string("text", text);
        if (args.get_string("to", to)) {
            to = without_nexus_prefix(to);
            std::string canonical;
            if (same_ai(to, ai)) to = ai;
            else if (!to.empty() && host->is_ai(to, canonical)) to = canonical;
            else
                return board_no(caller, action, "Post to an AI of this nexus, to yourself, or (no `to`) to the shared "
                                                "board; " + to + " is not one.");
        }
        if (text.find_first_not_of(" \t\r\n") == std::string::npos)
            return board_no(caller, action, "A note needs text.");
        if (!utf8_valid(text)) return board_no(caller, action, "A note's text is UTF-8.");
        std::vector<std::string> paths;
        if (const JsonValue* av = args.find("attach"))
            for (const JsonValue& v : av->array_val) paths.push_back(v.string_val);
        if (paths.empty()) {
            std::string note;
            if (!host->post(ai, to, text, {}, nullptr, note, why)) return board_no(caller, action, why);
            return posted_text(caller, action, note, to, 0);
        }
        if (paths.size() > kBoardMaxFilesPerNote)
            return board_no(caller, action, "A note carries at most " + std::to_string(kBoardMaxFilesPerNote) +
                                            " files.");
        const std::vector<SshCopyRoot> roots = source_roots(dir, caller, *host);
        if (roots.empty() || !roots.front().write)
            return board_no(caller, action, "Your work directory is not known, so no file is attached.");
        const std::shared_ptr<BoardFiles> store = host->files();
        if (store == nullptr) return board_no(caller, action, "Nothing was posted: this board cannot keep files.");
        // Refused now, before any copying, if the note could not be posted.
        if (!host->may_post(ai, to, text, why)) return board_no(caller, action, why);
        auto done = std::make_shared<FileWork>();
        job.work = [store, done, paths, roots, fence = ssh_copy_fence_for(dir, caller)](const std::atomic<bool>& cancel) {
            std::vector<Source> sources;
            std::set<std::string> names;
            for (const std::string& given : paths) {
                Source s;
                if (!find_source(given, roots, fence, s, done->why)) return;
                if (!names.insert(lower(s.name)).second) {  // as the bus counts names, whatever the disk does
                    done->why = "Two files are named " + s.name + "; a note's files have one name each.";
                    return;
                }
                sources.push_back(std::move(s));
            }
            std::unique_ptr<BoardFiles::Stage> stage = store->stage(done->why);
            if (stage == nullptr) {
                done->why = "Nothing was posted: " + done->why + ".";
                return;
            }
            std::uint64_t left = kBoardMaxNoteBytes;
            for (const Source& s : sources) {
                ConfinedCopy got;
                if (!stage->add(s.root, s.rel, s.name, std::min(left, kBoardMaxFileBytes), cancel, got)) {
                    done->why = attach_refusal(s, got);
                    return;
                }
                left -= got.size;
                done->files.push_back(BoardFileInfo{s.name, got.size, got.sha256, stage->place(s.name)});
            }
            if (!stage->sync()) {
                done->why = "Nothing was posted: the files could not be kept.";
                return;
            }
            done->stage = std::move(stage);
        };
        job.finish = [caller, action, host, done, ai, to, text]() {
            if (!done->why.empty()) return board_no(caller, action, done->why);
            std::string note, refused;
            if (!host->post(ai, to, text, done->files, done->stage.get(), note, refused))
                return board_no(caller, action, refused);
            return posted_text(caller, action, note, to, done->files.size());
        };
        return std::nullopt;
    }

    if (action == "board save") {
        std::string name;
        const bool named = args.get_string("name", name);
        if (named && !plain_name(name))
            return board_no(caller, action, "name is one of the note's file names, with no directory.");
        BoardNoteInfo n;
        if (!note_for(*host, ai, id, n, why, /*taker_may=*/true)) return board_no(caller, action, why);
        std::vector<BoardFileInfo> files;
        for (const BoardFileInfo& f : n.files)
            if (!named || f.name == name) files.push_back(f);
        if (files.empty())
            return board_no(caller, action, !named ? n.id + " carries no files." :
                                                     n.id + " carries no file named " + name + ".");
        std::vector<CopyOut> plan;
        if (!plan_copy_out(dir, caller, n, files, plan, why)) return board_no(caller, action, why);
        auto done = std::make_shared<FileWork>();
        // The files a take could not copy, now in the taker's work directory: dropped once every one is.
        const bool last = !n.taken_by.empty() && files.size() == n.files.size();
        job.work = [store = host->files(), done, plan, last](const std::atomic<bool>& cancel) {
            if (copy_out(store.get(), plan, cancel, done->copied, done->why) && last) store->drop(plan.front().file.place);
        };
        job.finish = [caller, action, done, work = plan.front().to.work]() {
            if (!done->why.empty()) return board_no(caller, action, done->why);
            return board_ok(caller, action, "Saved" + copied_text(done->copied, work) + ".");
        };
        return std::nullopt;
    }

    // board take: every name checked free, then the take (one winner), then the winner's copies.
    BoardNoteInfo n;
    if (!note_for(*host, ai, id, n, why)) return board_no(caller, action, why);
    std::vector<CopyOut> plan;
    if (!n.files.empty() && !plan_copy_out(dir, caller, n, n.files, plan, why)) return board_no(caller, action, why);
    if (!host->take(ai, id, why)) return board_no(caller, action, why);
    if (plan.empty()) return board_ok(caller, action, "Took " + id + " off the board.");
    auto done = std::make_shared<FileWork>();
    job.work = [store = host->files(), done, plan](const std::atomic<bool>& cancel) {
        if (copy_out(store.get(), plan, cancel, done->copied, done->why)) store->drop(plan.front().file.place);
    };
    const auto kept = [caller, action, id](const std::string& reason) {
        return board_ok(caller, action, "Took " + id + " off the board, but " + reason + " Its files are kept: board "
                                        "save " + id + " copies them into your work directory.");
    };
    job.finish = [caller, action, id, done, kept, work = plan.front().to.work]() {
        if (!done->why.empty()) return kept(done->why);
        return board_ok(caller, action, "Took " + id + " off the board" + copied_text(done->copied, work) + ".");
    };
    job.not_run = [caller, action, id](const std::string& reason) {
        return board_ok(caller, action, "Took " + id + " off the board, but the copying of its files was cut short (" +
                                        reason + "). Look in your work directory: what is not there the board still "
                                        "holds, and board save " + id + " copies it.");
    };
    return std::nullopt;
}

}  // namespace nexus::app::broker
