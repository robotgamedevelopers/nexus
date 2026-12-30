// The import's acceptance (roadmap row 5.8): what an import holds, counted from the v2 state directory with v2's own
// readers, and whether a reply and a timer resolve in it. A tool of the tests, never shipped.
//
//   app_engine_import_accept counts <v2 state dir>    prints the lines engine_import_accept.py prints for the v1 directory
//                                                     the import was made from (it shares no code with the importer):
//                                                     the two outputs are compared with diff. Reads only; run it on the
//                                                     import before any engine opened it and before the release.
//   app_engine_import_accept resolve <v2 state dir>   on a SCRATCH COPY of a released import, which it writes to: every
//                                                     message an AI of the roster gave an open session is answered by that
//                                                     session with reply_to, and must reach the sender; then the clock (an
//                                                     argument of the bus, never the machine's) goes to the last wake's
//                                                     time, and every wake due by then must have been sent. No driver
//                                                     starts, and nothing is given to one.
//   app_engine_import_accept fixture <dir>            makes the tests' made-up v1 (engine_import_accept_test.cmake), and its
//                                                     window in <dir>-client; fixture-homes the one with conversations in
//                                                     vendor homes; fixture-live the shape of one in daily use
//
// Counts and checksums only: no name, text or address is printed.
#include "app/broker/board_bus_host.h"
#include "app/bus/bus.h"
#include "app/bus/traits.h"
#include "app/drivers/credits.h"
#include "app/drivers/sessions.h"
#include "app/engine/composer_checkpoint.h"
#include "app/engine/engine.h"
#include "app/engine/jobs_store.h"
#include "app/engine/server_dashboards.h"
#include "app/engine/ui_layer_store.h"
#include "app/migration/importer.h"
#include "app/migration/importer_v1_state.h"
#include "app/migration/v1_json.h"
#include "app/migration/v1_parsers.h"
#include "app/migration/tests/importer_homes_fixture.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/store/schema.h"
#include "app/store/store.h"
#include "app/vault/include/nexus/vault/vault.h"
#include "app/vault/include/nexus/vault/wrap.h"
#include "app/vault/tests/v1_store_fixture.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iomanip>
#include <sstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

namespace mig = nexus::app::migration;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace store = nexus::app::store;
namespace vault = nexus::app::vault;

unsigned long long ull(std::uint64_t v) { return static_cast<unsigned long long>(v); }

int fail(const std::string& why) {
    std::fprintf(stderr, "app_engine_import_accept: %s\n", why.c_str());
    return 1;
}

std::string text_of(const store::Bytes& b) { return std::string(b.begin(), b.end()); }

std::string sorted_sha(std::vector<std::string> lines) {
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const auto& l : lines) all += l;
    return mig::sha256_hex_str(all);
}

// What could not be looked at is no answer: nothing is counted then.
[[noreturn]] void not_looked(const std::string& path, const std::string& why) {
    (void)fail(path + " could not be looked at: " + why);
    std::exit(1);
}

bool absent(const std::error_code& ec) { return ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory; }

bool is_there(const std::string& path) {
    std::error_code ec;
    const auto type = std::filesystem::status(path, ec).type();
    if (type == std::filesystem::file_type::none) not_looked(path, ec.message());
    return type != std::filesystem::file_type::not_found;
}

// Empty when there is none.
std::string slurp(const std::string& path) {
    if (!is_there(path)) return {};
    std::ifstream in(path, std::ios::binary);
    if (!in) not_looked(path, "it does not open");
    std::ostringstream all;
    all << in.rdbuf();
    if (in.bad()) not_looked(path, "it does not read");
    return all.str();
}

// Every plain file under `dir`, by its path there.
std::vector<std::string> files_under(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file()) out.push_back(it->path().lexically_relative(dir).generic_string());
    }
    if (ec && !absent(ec)) not_looked(dir.string(), ec.message());
    return out;
}

// The path of a conversation's file from the part that names the conversation; empty when none does.
std::string from_name(const std::string& rel, const std::string& sid) {
    const auto wordy = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t at = 0; at < rel.size();) {
        const std::size_t end = std::min(rel.find('/', at), rel.size());
        const std::string part = rel.substr(at, end - at);
        for (std::size_t p = part.find(sid); p != std::string::npos; p = part.find(sid, p + 1)) {
            const std::size_t after = p + sid.size();
            if ((p == 0 || !wordy(part[p - 1])) && (after == part.size() || !wordy(part[after]))) {
                return end == rel.size() ? part + "/" : rel.substr(at);
            }
        }
        at = end + 1;
    }
    return {};
}

// The conversations the sessions go on in, by the files each one's harness finds in its AI's own home, and the memories.
// `quick`: of a directory of a conversation what is directly in it, and no file's bytes.
void units_of(const std::filesystem::path& root, const std::string& under, const std::string& sid, int depth, std::vector<std::string>& lines) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto size = [](const fs::directory_entry& e) {
        return e.is_regular_file() && !e.is_symlink() ? std::to_string(e.file_size()) : std::string("-1");
    };
    for (fs::directory_iterator it(root / under, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        const bool dir = it->is_directory() && !it->is_symlink();
        if (!from_name(name, sid).empty()) {
            if (!dir) {
                lines.push_back(name + "/ " + size(*it) + "\n");
                continue;
            }
            for (fs::directory_iterator in(it->path(), ec), last; !ec && in != last; in.increment(ec)) {
                lines.push_back(name + "/" + in->path().filename().string() + " " + size(*in) + "\n");
            }
            if (ec) not_looked(it->path().string(), ec.message());
        } else if (dir && depth < 6 && !(name.size() == 36 && std::count(name.begin(), name.end(), '-') == 4)) {  // another conversation
            units_of(root, under.empty() ? name : under + "/" + name, sid, depth + 1, lines);
        }
    }
    if (ec && !absent(ec)) not_looked((root / under).string(), ec.message());
}

void count_homes(const std::string& dir, const std::map<std::uint64_t, drivers::SessionSnapshot>& sessions, bool quick) {
    namespace fs = std::filesystem;
    const std::map<std::string, std::string> held_in = {{"claude", ".claude/projects"},
                                                        {"codex", ".codex/sessions"},
                                                        {"grok", ".grok/sessions"},
                                                        {"antigravity", ".gemini/antigravity-cli"},
                                                        {"muse", ".local/share/muse/sessions"}};
    std::size_t going = 0, files = 0, owed = 0;
    std::string all;
    for (const auto& [id, s] : sessions) {
        if (s.summary_owed) ++owed;
        if (s.vendor_session_id.empty()) continue;
        ++going;
        const std::string kind(drivers::harness_name(s.config.harness));
        // A further account's home is there when its conversation or its login came (app/drivers/rooms.h harness_home).
        const std::string further = dir + "/harness-accounts/" + kind + "/" + s.config.ai_name + "/" + s.config.account;
        const fs::path root((fs::is_directory(further) ? further : dir + "/harness/" + kind + "/" + s.config.ai_name) + "/" + held_in.at(kind));
        std::vector<std::string> lines;
        if (quick) units_of(root, "", s.vendor_session_id, 0, lines);
        for (const std::string& rel : quick ? std::vector<std::string>{} : files_under(root)) {
            const std::string from = from_name(rel, s.vendor_session_id);
            if (from.empty()) continue;
            const std::string bytes = slurp(root.string() + "/" + rel);
            lines.push_back(from + " " + std::to_string(bytes.size()) + " " + mig::sha256_hex_str(bytes) + "\n");
        }
        files += lines.size();
        std::sort(lines.begin(), lines.end());
        for (const std::string& l : lines) all += std::to_string(id) + " " + s.vendor_session_id + " " + l;
    }
    std::printf("conversations %zu files %zu summaries %zu sha256 %s\n", going, files, owed, mig::sha256_hex_str(all).c_str());
    // In each AI's homes: a conversation's file that names none of that AI's own, and a sign-in anywhere but the one file each
    // vendor's login is (the roster kind's to seed).
    static const std::set<std::string> kLogins = {".codex/auth.json", ".grok/auth.json", ".config/muse/auth.json",
                                                  ".gemini/antigravity-cli/antigravity-oauth-token"};
    static const std::vector<std::string> kNamed = {".claude/projects/", ".claude/file-history/", ".claude/todos/",
        ".claude/tasks/", ".codex/sessions/", ".codex/archived_sessions/", ".codex/generated_images/", ".grok/sessions/",
        ".nexus-grok-batches/", ".gemini/antigravity-cli/brain/", ".gemini/antigravity-cli/conversations/",
        ".local/share/muse/sessions/"};
    std::size_t strangers = 0, sign_ins = 0;
    std::vector<std::string> homes;
    for (const std::string& file : quick ? std::vector<std::string>{} : files_under(dir + "/harness")) homes.push_back(file);
    for (const std::string& file : quick ? std::vector<std::string>{} : files_under(dir + "/harness-accounts")) {
        const std::size_t account = file.find('/', file.find('/') + 1);
        homes.push_back(file.substr(0, account) + file.substr(file.find('/', account + 1)));  // <harness>/<AI>/<its file>
    }
    for (const std::string& file : homes) {
        const std::size_t ai_at = file.find('/') + 1, rel_at = file.find('/', ai_at) + 1;
        const std::string ai = file.substr(ai_at, rel_at - ai_at - 1), rel = file.substr(rel_at);
        // A conversation's own files are taken as they are, whatever they are named.
        const bool named = std::any_of(kNamed.begin(), kNamed.end(), [&](const auto& p) { return rel.rfind(p, 0) == 0; });
        if (!named && mig::sign_in_file(rel.substr(rel.rfind('/') + 1), false) && kLogins.count(rel) == 0) ++sign_ins;
        if (named && std::none_of(sessions.begin(), sessions.end(), [&](const auto& s) {
                return s.second.config.ai_name == ai && !s.second.vendor_session_id.empty() &&
                       !from_name(rel, s.second.vendor_session_id).empty();
            })) {
            ++strangers;
        }
    }
    if (quick) std::printf("strangers - sign-ins -\n");
    else std::printf("strangers %zu sign-ins %zu\n", strangers, sign_ins);
    std::size_t brought = 0;
    std::uint64_t size = 0;
    files = 0;
    std::vector<std::string> lines;
    std::error_code ec;
    for (fs::directory_iterator it(dir + "/ais", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string at = it->path().string();
        if (!fs::exists(at + "/memory-from-v1")) continue;
        ++brought;
        for (const std::string& rel : files_under(at + "/memory")) {
            const std::string bytes = slurp(at + "/memory/" + rel);
            ++files;
            size += bytes.size();
            lines.push_back(it->path().filename().string() + "/" + rel + " " + std::to_string(bytes.size()) + " " +
                            mig::sha256_hex_str(bytes) + "\n");
        }
    }
    if (ec && !absent(ec)) not_looked(dir + "/ais", ec.message());
    std::printf("memories %zu files %zu bytes %llu sha256 %s\n", brought, files, ull(size), sorted_sha(lines).c_str());
}

// Each AI's open tabs, in the roster's order, and its main one: the session its mail goes to.
void print_tabs(const std::string& dir, const bus::BusState& meta) {
    mig::V1Registry roster;
    if (!mig::parse_v1_accounts_json(slurp(dir + "/nexus-config/accounts.json"), roster).ok() ||
        !mig::parse_v1_ais_json(slurp(dir + "/nexus-config/ais.json"), roster).ok()) {
        std::printf("tabs none\n");
        return;
    }
    std::string counts, mains, names;
    for (const auto& ai : roster.ais) {
        std::size_t open = 0;
        std::uint64_t main = 0;
        for (const auto& s : meta.sessions) {
            if (s.ai_name != ai.name || s.archived || s.instance != "local") continue;
            ++open;
            const auto on = meta.continuing_sessions.find(s.ai_uid);
            if (on != meta.continuing_sessions.end() && on->second == s.id) main = s.id;
        }
        counts += " " + std::to_string(open);
        mains += " " + std::to_string(main);
        names += ai.name + "\n";
    }
    std::printf("tabs%s main%s names %s\n", counts.c_str(), mains.c_str(), mig::sha256_hex_str(names).c_str());
}

std::string this_host() {
    char name[256] = {};
#if !defined(_WIN32)
    if (::gethostname(name, sizeof name - 1) != 0) name[0] = '\0';
#endif
    const std::string host = name;
    return host.substr(0, host.find('.'));
}

int counts(const std::string& dir, bool quick = false) {
    const auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.read_only = true;
    if (const auto s = store::Store::open(*os, dir + "/store", opts, st); !s.is_ok()) {
        return fail("the v2 store does not open: " + s.message());
    }
    bus::BusState meta;
    store::Record rec;
    if (!st->get_into("bus.meta", "state", rec) || !bus::decode_meta(text_of(rec.value), meta).ok) {
        return fail("the bus registry does not read");
    }

    std::map<std::uint64_t, drivers::SessionSnapshot> sessions;
    for (const auto& r : st->list(std::string(drivers::DriverSessionManager::kSessionKind))) {
        drivers::SessionSnapshot s;
        bool move_over = false;
        if (!drivers::SessionRecords(*st).load(r, s, move_over).is_ok()) return fail("a session does not decode");
        sessions[std::stoull(r.key)] = std::move(s);
    }
    std::printf("sessions %zu next %llu\n", sessions.size(), ull(meta.next_session_id));
    std::size_t kinds[5] = {};
    for (const auto& [id, s] : sessions) {
        std::string all;
        std::size_t timed = 0;
        for (const auto& it : s.transcript) {
            // Each entry whole: what it is, its marks, its time and its words, as the counter has v1's.
            const std::size_t k = static_cast<std::size_t>(it.kind);
            if (k >= std::size(kinds)) return fail("an entry of a kind this does not know");
            ++kinds[k];
            if (it.at_ms != 0) ++timed;
            all += std::string(1, "PANTB"[k]) + " " + std::to_string(it.turn) + " " + std::to_string(it.at_ms) + " " + (it.peer ? "1" : "0") + (it.answer ? "1" : "0") +
                   (it.continues ? "1" : "0") + (it.compaction ? "1" : "0") + " " + std::to_string(it.detail_start) + " " +
                   std::to_string(it.account_email_end) + " " + std::to_string(it.text.size()) + "\n" + it.text;
        }
        std::printf("session %llu entries %zu timed %zu sha256 %s\n", ull(id), s.transcript.size(), timed,
                    mig::sha256_hex_str(all).c_str());
    }
    print_tabs(dir, meta);
    std::printf("entries person %zu ai %zu notice %zu tool %zu bus %zu\n", kinds[0], kinds[1], kinds[2], kinds[3], kinds[4]);

    std::vector<std::string> lines, ended;
    const auto sha = [](const std::string& text) { return mig::sha256_hex_str(text); };
    std::map<std::uint64_t, const bus::SessionEndpoint*> endpoint;
    for (const auto& s : meta.sessions) endpoint[s.id] = &s;
    for (const auto& [id, s] : sessions) {
        const auto at = endpoint.find(id);
        if (at == endpoint.end()) return fail("a session the bus does not know");
        lines.push_back(std::to_string(id) + " " + s.config.ai_name + " " + (at->second->archived ? "1" : "0") + " " +
                        std::string(drivers::harness_name(s.config.harness)) + " " + sha(s.config.account) + " " + sha(s.config.model) + " " +
                        sha(s.config.effort) + " " + sha(at->second->slug) + " " + (s.account_pinned ? "1" : "0") + " " +
                        (s.stopped_by_person ? "1" : "0") + "\n");
    }
    std::printf("settings %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    lines.clear();
    for (const auto& r : st->list(mig::kV1GatedEndedWorkKind)) {
        drivers::EndedWorkNotice n;
        if (!mig::decode_ended_work(store::ByteSpan(r.value), n)) return fail("a notice does not read");
        const std::string block = n.block();
        ended.push_back(r.key + " " + mig::sha256_hex_str(block.substr(0, block.size() - 2)) + "\n");  // less its empty line
    }
    std::size_t delivered = 0, returned = 0, held = 0;
    for (const char* kind : {"bus.msg", mig::kV1GatedMailKind}) {
        for (const auto& r : st->list(kind)) {
            bus::BusMessage m;
            if (!bus::decode_message(text_of(r.value), m).ok) return fail("a message does not decode");
            const bool gated = kind == std::string(mig::kV1GatedMailKind);
            ++(gated ? held : m.stage == bus::MessageStage::Returned ? returned : delivered);
            // Another tab's copy has an id of its own: the message's is in its prompt.
            const std::string id = !m.upstream_id.empty() ? m.upstream_id : mig::v1_native_id(m.prompt);
            const std::string shown = m.subject.empty() ? m.body : m.subject + "\n\n" + m.body;
            lines.push_back(id + " " + std::to_string(m.to_session) + (gated ? " held " : m.stage == bus::MessageStage::Returned ? " returned " : " delivered ") +
                            sha(m.from_ai) + " " + std::to_string(m.delivered_at_ms) + " " + sha(shown) + " " + sha(m.prompt) + "\n");
        }
    }
    std::printf("messages %zu delivered %zu returned %zu held %zu sha256 %s\n", lines.size(), delivered, returned, held,
                sorted_sha(lines).c_str());

    lines.clear();
    std::size_t notes = 0, taken = 0, files = 0;
    std::uint64_t size = 0;
    for (const auto& r : st->list("bus.board")) {
        bus::BoardNote n;
        if (!bus::decode_board_note(text_of(r.value), n).ok) return fail("a note does not decode");
        ++notes;
        if (!n.taken_by.empty()) ++taken;
        std::string named;
        for (const auto& f : n.files) named += f.name + "\n";
        lines.push_back(n.id + " " + sha(n.author_ai) + " " + sha(n.to_ai) + " " + std::to_string(n.posted_at_ms) + " " + sha(n.taken_by) + " " +
                        std::to_string(n.taken_at_ms) + " " + sha(n.text) + " " + sha(named) + "\n");
    }
    for (const auto& r : st->list("bus.board_attachment")) {
        store::SchemaVersion v;
        store::AdditiveRecordView view;
        if (!store::AdditiveRecordView::parse(store::ByteSpan(r.value), v, view).is_ok()) return fail("a file does not read");
        const auto bytes = view.bytes(4);
        if (!bytes) return fail("a file has no bytes");
        ++files;
        size += bytes->size();
        lines.push_back(r.key + " " + std::to_string(bytes->size()) + " " +
                        mig::sha256_hex_str(std::string(bytes->begin(), bytes->end())) + "\n");
    }
    std::printf("notes %zu taken %zu files %zu bytes %llu sha256 %s\n", notes, taken, files, ull(size),
                sorted_sha(lines).c_str());

    lines.clear();
    std::size_t repeating = 0;
    for (const char* kind : {mig::kV1GatedWakeKind, "bus.wake"}) {  // held back, or the bus's once released
        for (const auto& r : st->list(kind)) {
            bus::ScheduledWake w;
            if (!bus::decode_wake(text_of(r.value), w).ok) return fail("a wake does not decode");
            if (w.every_ms != 0) ++repeating;
            lines.push_back(w.id + " " + std::to_string(w.due_at_ms) + " " + std::to_string(w.every_ms) + " " + std::to_string(w.start_at_ms) + " " +
                            std::to_string(w.author_session) + " " + std::to_string(w.posted_at_ms) + " " + sha(w.author_ai) + " " +
                            sha(w.to_raw) + " " + sha(w.subject) + " " + sha(w.body) + " " + sha(w.key) + "\n");
        }
    }
    std::printf("wakes %zu repeating %zu sha256 %s\n", lines.size(), repeating, sorted_sha(lines).c_str());

    lines.clear();
    std::uint64_t owing = 0, open = 0, waiting = 0, queued = 0, working = 0;
    for (const auto& r : st->list(mig::kV1PendingKind)) {
        store::SchemaVersion v;
        store::AdditiveRecordView view;
        if (!store::AdditiveRecordView::parse(store::ByteSpan(r.value), v, view).is_ok()) return fail("what v1 owed does not read");
        const std::uint64_t n = view.u64(2).value_or(0);
        ++owing;
        if (view.u64(0).value_or(0) != 0) ++open;
        waiting += n;
        const std::uint64_t q = view.u64(3 + static_cast<std::size_t>(n)).value_or(0);
        queued += q;
        const std::uint64_t at_work = view.u64(4 + static_cast<std::size_t>(n + q)).value_or(0);
        working += at_work;
        std::string line = r.key + " " + std::to_string(view.u64(0).value_or(0)) + " " + std::to_string(at_work) + " " +
                           std::to_string(view.u64(5 + static_cast<std::size_t>(n + q)).value_or(0)) + " " + sha(view.str(1).value_or("")) + " waiting";
        for (std::uint64_t i = 0; i < n; ++i) line += " " + sha(view.str(3 + static_cast<std::size_t>(i)).value_or(""));
        line += " queued";
        for (std::uint64_t i = 0; i < q; ++i) line += " " + sha(view.str(4 + static_cast<std::size_t>(n + i)).value_or(""));
        // Which of them are goal commands, by their places: of the waiting ones, then of the queued.
        std::size_t at = 6 + static_cast<std::size_t>(n + q);
        for (const char* of : {" goals", " queued goals"}) {
            line += of;
            const std::uint64_t goals = view.u64(at++).value_or(0);
            for (std::uint64_t i = 0; i < goals; ++i) line += " " + std::to_string(view.u64(at++).value_or(0));
        }
        line += " limit " + std::to_string(view.u64(at++).value_or(0));
        const std::uint64_t refused = view.u64(at++).value_or(0);
        for (std::uint64_t i = 0; i < refused; ++i) line += " " + sha(view.str(at++).value_or(""));
        lines.push_back(line + "\n");
    }
    std::printf("owed sessions %llu open %llu waiting %llu queued %llu working %llu sha256 %s\n", ull(owing), ull(open),
                ull(waiting), ull(queued), ull(working), sorted_sha(lines).c_str());
    lines.clear();
    for (const auto& [name, since] : meta.stopped) lines.push_back(name + "\n");
    std::printf("stopped %zu sha256 %s\n", meta.stopped.size(), sorted_sha(lines).c_str());

    lines.clear();
    std::size_t off = 0;
    for (const auto& [ai, p] : meta.presences) {
        if (p.duty == bus::Duty::Off) ++off;
        lines.push_back(ai + " " + std::to_string(static_cast<int>(p.duty)) + " " + std::to_string(p.since_ms) + " " +
                        std::to_string(p.until_ms) + " " + mig::sha256_hex_str(p.note) + "\n");
    }
    std::printf("duty %zu off %zu sha256 %s\n", lines.size(), off, sorted_sha(lines).c_str());
    std::printf("ended_work %zu sha256 %s\n", ended.size(), sorted_sha(ended).c_str());
    lines.clear();
    std::uint64_t next_own = 1;
    std::vector<nexus::app::jobs::OwnedEntry> owned;
    if (!nexus::app::engine::A2OwnedStore(*st).load(next_own, owned).ok()) return fail("the ledger does not load");
    for (const auto& o : owned) {
        lines.push_back(o.owner + "/" + o.id + " " + std::to_string(o.declared_unix) + " " + std::to_string(o.until_unix) +
                        " " + mig::sha256_hex_str(o.what) + " " + mig::sha256_hex_str(o.how_to_stop) + "\n");
    }
    std::printf("own_work %zu next %llu sha256 %s\n", owned.size(), ull(next_own), sorted_sha(lines).c_str());
    lines.clear();
    for (const auto& c : drivers::CreditsBook::entries(*st, 0)) {
        lines.push_back(c.account + " " + std::to_string(c.reset_at_s) + "\n");
    }
    std::printf("credits %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    lines.clear();
    std::size_t goals = 0, names = 0, archived = 0, automatic = 0, clean = 0;
    for (const auto& r : st->list(mig::kV1SessionFactsKind)) {
        store::SchemaVersion v;
        store::AdditiveRecordView f;
        if (!store::AdditiveRecordView::parse(store::ByteSpan(r.value), v, f).is_ok()) return fail("a session's facts do not read");
        const auto s = [&](std::size_t i) { return f.str(i).value_or(""); };
        const auto n = [&](std::size_t i) { return f.u64(i).value_or(0); };
        goals += !s(0).empty() || n(2) != 0 ? 1 : 0;
        names += !s(4).empty() || !s(5).empty() ? 1 : 0;
        archived += n(6) != 0 ? 1 : 0;
        automatic += static_cast<std::size_t>(n(7));
        clean += static_cast<std::size_t>(n(8));
        lines.push_back(r.key + " " + mig::sha256_hex_str(s(0)) + " " + std::to_string(n(1)) + " " + mig::sha256_hex_str(s(3)) +
                        " " + mig::sha256_hex_str(s(4)) + " " + mig::sha256_hex_str(s(5)) + " " + std::to_string(n(6)) + " " +
                        std::to_string(n(7)) + " " + std::to_string(n(8)) + "\n");
    }
    std::printf("session_facts goals %zu names %zu archived %zu automatic %zu clean %zu sha256 %s\n", goals, names, archived,
                automatic, clean, sorted_sha(lines).c_str());
    lines.clear();
    std::size_t ais_off = 0;
    for (const auto& r : st->list(mig::kV1NotesOffKind)) {
        store::SchemaVersion v;
        store::AdditiveRecordView f;
        if (!store::AdditiveRecordView::parse(store::ByteSpan(r.value), v, f).is_ok()) return fail("an AI's notes do not read");
        ++ais_off;
        for (std::size_t i = 1; i <= f.u64(0).value_or(0); ++i) lines.push_back(r.key + ":" + f.str(i).value_or("") + "\n");
    }
    std::printf("notes_off ais %zu kinds %zu sha256 %s\n", ais_off, lines.size(), sorted_sha(lines).c_str());

    std::string layer, log, why;
    bool has_layer = false, has_log = false;
    if (!nexus::app::engine::ui_layer_store::load(*st, layer, has_layer, log, has_log, why)) return fail(why);
    std::printf("ui_layer %d sha256 %s changes %lld sha256 %s\n", has_layer ? 1 : 0, mig::sha256_hex_str(layer).c_str(),
                static_cast<long long>(std::count(log.begin(), log.end(), '\n')), mig::sha256_hex_str(log).c_str());
    nexus::app::engine::ComposerCheckpoint::Snapshot typed;
    if (!nexus::app::engine::ComposerCheckpoint(dir + "/l6-composers.bin").load(typed).ok()) return fail("the drafts do not load");
    lines.clear();
    for (const auto& [id, d] : typed.drafts) lines.push_back(std::to_string(id) + " " + mig::sha256_hex_str(d.held_text) + " " + mig::sha256_hex_str(d.text) + "\n");
    std::printf("window order %s selected %s scale %s drafts %zu sha256 %s\n",
                mig::sha256_hex_str(slurp(dir + "/tab-order.txt")).c_str(),
                mig::sha256_hex_str(slurp(dir + "/l6-roster-selection.bin")).c_str(),
                mig::sha256_hex_str(slurp(dir + "/text-scale.txt")).c_str(), lines.size(), sorted_sha(lines).c_str());
    // What was left out on purpose, as the import told the person of it: the counter of v1 has it by its own rules.
    std::size_t cleared = 0, tabs = 0, mail = 0, settings = 0, unset = 0, unsent = 0, cut = 0;
    std::istringstream told(slurp(dir + "/" + mig::kImportReceiptName));
    for (std::string line; std::getline(told, line);) {
        const auto has = [&](const char* what) { return line.find(what) != std::string::npos; };
        if (line.rfind("notice\t", 0) != 0 || !has(mig::kCameWithout)) continue;
        if (const auto at = line.find(mig::kLeftCleared); at != std::string::npos) {
            cleared += std::strtoull(line.c_str() + line.find(mig::kCameWithout) + std::string(mig::kCameWithout).size(), nullptr, 10);
            tabs += std::strtoull(line.c_str() + at + std::string(mig::kLeftCleared).size(), nullptr, 10);
        }
        mail += has(mig::kLeftClearedMail), settings += has(mig::kLeftSettings), unset += has(mig::kLeftGoal);
        unsent += has(mig::kLeftUnsent), cut += has(mig::kLeftCut);
    }
    std::printf("left_out cleared %zu tabs %zu mail %zu settings %zu goals %zu unsent %zu cut %zu\n", cleared, tabs, mail, settings, unset, unsent, cut);
    // "<server> <session> <AI> <account>" and 0 or 1: without the server's id, drawn anew at each import, and the account.
    lines.clear();
    std::istringstream rows(slurp(dir + "/session-quiet.txt"));
    std::string row;
    bool quiet = false;
    while (rows >> std::quoted(row) >> quiet) {
        std::istringstream words(row);
        std::string server, id, ai;
        words >> server >> id >> ai;
        lines.push_back(id + " " + ai + (quiet ? " 1\n" : " 0\n"));
    }
    std::printf("quiet %d conversations %zu sha256 %s\n", slurp(dir + "/quiet.txt") == "on\n" ? 1 : 0, lines.size(),
                sorted_sha(lines).c_str());
    // The vault's names, seat by seat, each value decrypted (never printed): the receipt's own checksum for the kind.
    std::map<std::string, std::vector<std::string>> kept;
    std::error_code ec;
    if (is_there(dir + "/vault")) {
        std::shared_ptr<vault::WrapKeyStore> wrap;
        if (const auto ws = vault::make_file_server_wrap_key_store(dir, wrap); !ws.ok()) return fail(ws.message);
        vault::VaultStore seats(dir + "/vault", wrap);
        if (const auto ls = seats.load(); !ls.ok()) return fail("the vault does not open: " + ls.message);
        for (const auto& seat : seats.list_seats()) {
            vault::PqIdentity key;
            vault::VaultPayload payload;
            if (!seats.load_local_identity(seat.seat, key).ok() ||
                !seats.load_seat_payload({}, seat.seat, key, payload, true).ok()) {
                return fail("a seat does not open");
            }
            for (const auto& [name, value] : payload.secrets) kept[seat.seat].push_back(name);
        }
    }
    std::size_t secrets = 0;
    std::string all_names;
    for (const auto& [seat, list] : kept) {
        for (const auto& name : list) all_names += seat + "\n" + name + "\n";
        secrets += list.size();
    }
    std::printf("secrets %zu sha256 %s\n", secrets, mig::sha256_hex_str(all_names).c_str());
    for (const auto& [seat, list] : kept) {
        std::string names;
        for (const auto& name : list) names += name + "\n";
        if (!list.empty()) std::printf("secrets_of %s %zu sha256 %s\n", seat.c_str(), list.size(), mig::sha256_hex_str(names).c_str());
    }
    mig::JsonValue launch;
    std::string programs;
    if (const std::string text = slurp(dir + "/nexus-config/driver-launch.json"); !text.empty()) {
        if (!mig::parse_json(text, launch).ok() || launch.find("binaries") == nullptr) return fail("driver-launch.json does not read");
        std::map<std::string, std::string> sorted;
        for (const auto& [harness, program] : launch.find("binaries")->obj) sorted[harness] = program.s;
        for (const auto& [harness, program] : sorted) programs += harness + " " + program + "\n";
    }
    std::printf("driver_launch %lld sha256 %s machine %s\n", static_cast<long long>(std::count(programs.begin(), programs.end(), '\n')),
                mig::sha256_hex_str(programs).c_str(),
                mig::sha256_hex_str(nexus::app::engine::configured_machine(dir)).c_str());
    int capacity = 1;
    std::vector<nexus::app::jobs::ReserveLease> leases;
    if (!nexus::app::engine::A2ReserveStore(*st).load(capacity, leases).ok()) return fail("the pool does not load");
    std::printf("reserve capacity %d leases %zu\n", capacity, leases.size());
    for (const std::string kind : {"cairn", "fleet-config", "nexus-config/credentials.json", "nova-registry.json",
                                   "services.json", "ssh-identities.json", "tool-grants"}) {
        lines.clear();
        const std::string at = dir + (kind == "nova-registry.json" ? "/nexus-config/" : "/");  // v2 keeps that one there
        std::vector<std::filesystem::path> all{at + kind};
        if (std::filesystem::is_directory(all[0])) {
            all.assign(std::filesystem::recursive_directory_iterator(all[0]), {});
        }
        for (const auto& p : all) {
            if (!std::filesystem::is_regular_file(p)) continue;
            lines.push_back(p.string().substr(at.size()) + " " + mig::sha256_hex_str(slurp(p.string())) + "\n");
        }
        std::printf("files %s %zu sha256 %s\n", kind.c_str(), lines.size(), sorted_sha(lines).c_str());
    }
    // What was left behind, but for a changed policy bundle, which the counter of v1's side does not judge.
    lines.clear();
    std::ifstream receipt(dir + "/" + mig::kImportReceiptName);
    for (std::string line; std::getline(receipt, line);) {
        if (line.rfind("note\tleft\t", 0) == 0 && line.rfind("note\tleft\tpolicy\t", 0) != 0) lines.push_back(line.substr(10) + "\n");
    }
    std::printf("left_behind %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    std::string asked = "none";
    std::ifstream config(dir + "/config");
    for (std::string line; std::getline(config, line);) {
        if (line.rfind("asked-every ", 0) == 0) asked = line.substr(12);
    }
    std::printf("asked_every %s\n", asked.c_str());
    std::ifstream noted(dir + "/" + mig::kImportReceiptName);
    std::size_t undefined = 0;
    for (std::string line; std::getline(noted, line);) undefined += line.rfind("note\tno_definition\t", 0) == 0 ? 1 : 0;
    const std::string identities = slurp(dir + "/nexus-config/identities.json");
    mig::JsonValue ais;
    const std::string ais_text = slurp(dir + "/nexus-config/ais.json");
    if (!ais_text.empty() && !mig::parse_json(ais_text, ais).ok()) return fail("ais.json does not read");
    const mig::JsonValue* list = ais.find("ais") != nullptr ? ais.find("ais") : ais.find("friends");
    std::printf("identities %d sha256 %s ais %zu without_definition %zu\n", identities.empty() ? 0 : 1,
                mig::sha256_hex_str(identities).c_str(), list == nullptr ? std::size_t{0} : list->arr.size(), undefined);
    count_homes(dir, sessions, quick);
    {
        // Without what the import wrote into accounts.json that v1's has not, as its receipt has it.
        std::string accounts = slurp(dir + "/nexus-config/accounts.json"), line;
        std::ifstream receipt(dir + "/import-receipt", std::ios::binary);
        while (std::getline(receipt, line)) {
            const std::string head = "note\troster_added\t";
            const auto at = line.compare(0, head.size(), head) == 0 ? accounts.find(line.substr(head.size())) : std::string::npos;
            if (at != std::string::npos) accounts.erase(at, line.size() - head.size());
        }
        std::printf("roster %s\n", mig::sha256_hex_str(accounts + "\n" + slurp(dir + "/nexus-config/ais.json")).c_str());
    }
    return 0;
}

// The largest record a session is, its transcript's entries apart, and the room left under what the store holds in one.
int sizes(const std::string& dir) {
    const auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    opts.read_only = true;
    if (const auto s = store::Store::open(*os, dir + "/store", opts, st); !s.is_ok()) return fail("the v2 store does not open: " + s.message());
    std::size_t most = 0, entry = 0;
    for (const auto& r : st->list(std::string(drivers::DriverSessionManager::kSessionKind))) most = std::max(most, r.value.size());
    for (const auto& r : st->list(drivers::kTranscriptEntryKind)) entry = std::max(entry, r.value.size());
    std::printf("largest_session %zu room %lld largest_entry %zu\n", most,
                static_cast<long long>(store::kMaxValueBytes) - static_cast<long long>(most), entry);
    return 0;
}

int resolve(const std::string& dir) {
    const auto os = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions opts;
    opts.create_if_missing = false;
    if (const auto s = store::Store::open(*os, dir + "/store", opts, st); !s.is_ok()) {
        return fail("the v2 store does not open: " + s.message());
    }
    if (!st->list(mig::kV1GatedWakeKind).empty()) return fail("the import is not released (import --release-v1)");
    nexus::app::engine::A2StoreBusBackend backend(*st);
    bus::ManualClock clock(1);
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    bus::BusEngine engine(backend, clock, scanner, sink);
    bus::BusState before;
    if (const auto s = engine.snapshot_checked(before); !s.ok) return fail("the bus does not load: " + s.message);
    std::uint64_t last = 1;
    for (const auto& m : before.messages) last = std::max({last, m.sent_at_ms, m.delivered_at_ms});
    clock.set(last + 1);  // the bus's time: just after the last thing v1 did

    std::set<std::string> roster;
    for (const auto& a : before.ais) {
        if (!a.removed) roster.insert(bus::ascii_lower(a.name));
    }
    std::map<std::uint64_t, const bus::SessionEndpoint*> open;
    for (const auto& s : before.sessions) {
        if (!s.archived) open[s.id] = &s;
    }
    std::size_t asked = 0, reached = 0;
    std::set<std::string> pairs;  // one reply for each pair of AIs is enough
    for (auto it = before.messages.rbegin(); it != before.messages.rend(); ++it) {
        const bus::BusMessage& m = *it;
        const std::string from = bus::ascii_lower(m.from_ai);
        if (!m.upstream_id.empty() || m.from_session == 0 || m.stage != bus::MessageStage::Delivered ||
            open.count(m.to_session) == 0 || roster.count(from) == 0 ||
            !pairs.insert(from + "\n" + bus::ascii_lower(m.to_ai)).second) {
            continue;
        }
        bus::SendRequest reply;
        reply.from_session = m.to_session;
        reply.to = m.from_ai;
        reply.reply_to = m.id;
        reply.subject = "Acceptance";
        reply.body = "A reply to an imported message.";
        const auto got = engine.send(reply);
        ++asked;
        const bus::BusState now = engine.snapshot();
        const auto target = std::find_if(now.sessions.begin(), now.sessions.end(),
                                         [&](const bus::SessionEndpoint& s) { return s.id == got.target_session; });
        if (got.status.ok && target != now.sessions.end() && bus::ascii_lower(target->ai_name) == from) {
            ++reached;
        } else {
            std::fprintf(stderr, "a reply to an imported message did not reach its sender: %s\n", got.status.message.c_str());
        }
    }
    std::printf("replies %zu reached %zu\n", asked, reached);

    std::uint64_t until = 0;
    std::set<std::string> due;
    std::size_t gone = 0;
    for (const auto& w : before.wakes) {
        if (roster.count(bus::ascii_lower(w.target_ai)) == 0) {
            ++gone;  // to an AI no longer in the roster: the bus drops it when it is due, as v1 does
            continue;
        }
        until = std::max(until, w.due_at_ms);
        due.insert(w.id);
    }
    std::set<std::string> known;
    for (const auto& m : engine.snapshot().messages) known.insert(m.id);
    if (until != 0) clock.set(std::max(until, last + 1));
    (void)engine.tick();
    const bus::BusState after = engine.snapshot();
    std::size_t timers = 0;
    for (const std::string& wake : due) {
        // The occurrence sent is a message named by its wake's id (a timer's with its time after it).
        if (std::any_of(after.messages.begin(), after.messages.end(), [&](const bus::BusMessage& m) {
                return known.count(m.id) == 0 && (m.id == wake || m.id.rfind(wake + "@", 0) == 0);
            })) {
            ++timers;
        }
    }
    std::printf("wakes %zu sent %zu to_no_ai %zu\n", due.size(), timers, gone);
    if (asked == 0) return fail("no imported message could be answered: nothing was checked");
    return reached == asked && timers == due.size() ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc >= 3 ? argv[1] : "";
    if (mode == "counts") return counts(argv[2], argc == 4 && std::string(argv[3]) == "--quick");
    if (mode == "resolve") return resolve(argv[2]);
    if (mode == "sizes") return sizes(argv[2]);
    if (mode == "fixture") {
        const std::string v1 = argv[2];
        // As make_v1_whole, with a past of alder's that a /clear put behind it: neither side may count a thing of it.
        mig::V1StoreState st = mig::testing::fixture_store_whole();
        auto& alder = st.sessions[1].transcript;
        const std::string held = "nx-2-99999999999999999999999999999999";
        mig::V1Entry mail = mig::testing::fixture_entry(5, "nexus/birch\nOld seeds\n\nForget these.", mig::testing::kT0 + 100);
        mail.bus_prompt = "Nexus message from birch (id " + held + ")\nSent: 2026-09-21T13:40:00Z\n\nOld seeds";
        alder.insert(alder.begin(), {mig::testing::fixture_entry(0, "Forget the fence.", mig::testing::kT0 + 50), mail,
                                     mig::testing::fixture_entry(4, "Context cleared.", mig::testing::kT0 + 200)});
        st.raw_applied["nexus:held:1:" + held] = 1;
        // birch's goals among what waits, behind the cut turn's mail that is put first: by their places, for the words are said twice.
        mig::V1DriverState& birch = st.sessions[2].driver;
        birch.waiting.insert(birch.waiting.end(), 2, "/goal Then the roof.");
        birch.waiting_goals = {birch.waiting.size() - 1};
        st.sessions[2].queue.push_back("/goal Last, the gate.");
        birch.queued_goals = {st.sessions[2].queue.size() - 1};
        birch.exhausted_accounts = {"acct-south", "acct-west"};     // what its request reached the limits of
        birch.model_limit_pending = true;
        mig::testing::add_every_entry(st, 4);
        // What is left out on purpose: a goal held by a conversation that is not there, settings of another harness, and a session
        // closed for good with a prompt that never went.
        st.sessions[2].info.goal = "Mend the fence.";
        mig::V1Session& turned = st.sessions[5];
        turned.id = 5;
        turned.info = st.sessions[1].info;
        turned.info.goal.clear();
        turned.info.name = "turned";
        turned.info.harness = "codex";
        mig::V1Session& shut = st.sessions[6] = st.sessions[3];
        shut.id = 6;
        shut.info.archived = false;
        shut.info.archived_ms = 0;
        shut.transcript.clear();
        shut.queue = {"Count them again."};
        st.next_session = 7;
        mig::testing::make_v1_whole(v1, st);
        mig::testing::make_v1_given(v1);
        const std::string given = slurp(v1 + "/drivers");
        mig::testing::make_v1_profile(v1);
        mig::testing::fixture_put(v1 + "/drivers", given + slurp(v1 + "/drivers"));
        mig::testing::make_v1_window(v1 + "-client");
        // A login's store beside it, a vault of birch's and a Claude sign-in of alder's: v1's own tools' files, made up.
        namespace fx = vault::testing;
        const std::string login = v1 + "-home/.config/nova-secrets/", slot = v1 + "/vault/birch/acct-north/.config/nova-secrets/";
        mig::testing::fixture_put(login + fx::kStoreSeat + ".key", fx::key_file_text(fx::kStoreSeatKeyHex, true));
        mig::testing::fixture_put(login + "store/" + fx::kStoreSeat + ".yaml", fx::kStoreFile);
        mig::testing::fixture_put(login + "nexus-server.key", fx::key_file_text(fx::kOtherKeyHex, false));
        mig::testing::fixture_put(login + "store/nexus-server.yaml", fx::kOtherFile);
        mig::testing::fixture_put(v1 + "/nexus-config/credentials.json",
                                  "{\"default\":{\"repos\":{\"mas-bandwidth/*\":\"read\"}},\"mail\":{\"box\":{\"secret\":\"MOX_BIRCH\"}},\"ais\":{\"birch\":{\"mail\":\"box\"}}}\n");
        mig::testing::fixture_put(slot + "owner.key", fx::key_file_text(fx::kClassicKeyHex, false));
        mig::testing::fixture_put(slot + "store/owner.yaml", fx::kClassicFile);
        mig::testing::fixture_put(v1 + "/accounts/acct-north/oauth-token", "made-up-claude-token-0009\n");
        return 0;
    }
    if (mode == "fixture-live") {
        const std::string v1 = std::filesystem::absolute(argv[2]).string();
        auto st = mig::testing::make_v1_live_shape(v1, v1 + "-homes", this_host());
        // Every kind of entry, and a message v1 holds for the AI: what a window is to show of them is looked at in a rehearsal too.
        mig::testing::add_every_entry(st, st.sessions.rbegin()->first + 1);
        st.sessions[1].transcript.push_back(mig::testing::fixture_held_entry());
        st.raw_applied[std::string("nexus:held:1:") + mig::testing::kHeldMessageId] = 1;
        mig::testing::put_v1_store(v1, st);
        return 0;
    }
    if (mode == "fixture-busy") {
        // The measure of one used for months: fixture-live with 200 conversations more, 24,000 messages, a board of 735 notes with
        // 330 MB of files, and 1,000 cairns. For the time a switch takes, not for what it carries.
        const std::string v1 = std::filesystem::absolute(argv[2]).string();
        auto st = mig::testing::make_v1_live_shape(v1, v1 + "-homes", this_host());
        const mig::V1Session like = st.sessions[9];
        char id[64];
        std::uint64_t n = 0;
        for (std::uint64_t s = 14; s < 214; ++s) {
            mig::V1Session& v = st.sessions[s];
            v.id = s;
            v.info = like.info;
            v.info.closed = v.info.archived = s % 8 != 0;
            v.info.archived_ms = v.info.closed ? mig::testing::kT0 : 0;
            v.driver.next_turn = 2;
            for (int i = 0; i < 220; ++i) {
                v.transcript.push_back(mig::testing::fixture_entry(i % 3 == 0 ? 0 : i % 3 == 1 ? 1 : 2, std::string(600, 'a' + i % 26), mig::testing::kT0 + ++n));
                if (i >= 120) continue;
                std::snprintf(id, sizeof id, "nx-%d-%032llx", 1 + i % 5, static_cast<unsigned long long>(n));
                mig::V1Entry e = mig::testing::fixture_entry(5, "nexus/ash\nSeeds\n\n" + std::string(900, 'b'), mig::testing::kT0 + n);
                e.bus_prompt = mig::testing::fixture_bus_prompt("ash", id, "2026-09-21T13:40:00Z", "Seeds", std::string(900, 'b'));
                v.transcript.push_back(e);
                for (const char* head : {"nexus:held:", "nexus:mail:"}) st.raw_applied[head + std::to_string(s) + ":" + id] = 1;
            }
        }
        st.next_session = 214;
        mig::testing::put_v1_store(v1, st);
        mig::V1NotesState notes = mig::testing::fixture_notes();
        const mig::V1BoardNote shared = notes.board[0];
        notes.board.clear();
        for (std::uint64_t b = 1; b <= 735; ++b) {
            mig::V1BoardNote note = shared;
            note.id = "nb-" + notes.epoch + "-" + std::to_string(b);
            note.taken_by = b % 4 == 0 ? "ash" : "";
            note.taken_at_ms = b % 4 == 0 ? mig::testing::kT0 : 0;
            note.files.clear();
            for (int f = 0; f < 2; ++f) {
                mig::V1NoteFile file;
                file.name = "part-" + std::to_string(f);
                file.size = 300000;
                note.files.push_back(file);
                if (b % 4 != 0) mig::testing::fixture_put(v1 + "/notes/files/" + note.id + "/" + file.name, std::string(300000, 'c' + f));
            }
            notes.board.push_back(note);
        }
        notes.next_id = 736;
        mig::testing::fixture_put(v1 + "/notes/notes", mig::encode_v1_notes(notes));
        for (int c = 0; c < 1000; ++c) mig::testing::fixture_put(v1 + "/cairn/alder/note-" + std::to_string(c) + ".md", std::string(4000, 'd'));
        return 0;
    }
    if (mode == "fixture-homes") {
        const std::string v1 = std::filesystem::absolute(argv[2]).string(), homes = v1 + "-homes";
        auto st = mig::testing::make_v1_with_homes(v1, homes, this_host());
        // maple has two instances and four tabs, as v1 writes them: the oldest on the second instance, then two on the
        // default one, and an archived one on it (src/store/store.cpp:329,418: an archived session is a closed one).
        const std::string ais = v1 + "/nexus-config/ais.json", dir = homes + "/maple\"}";
        std::string text = slurp(ais);
        const std::size_t at = text.find(dir);
        if (at == std::string::npos) return fail("the fixture's roster has no maple");
        mig::testing::fixture_put(ais, text.insert(at + dir.size(), ",{\"name\":\"attic\",\"machine\":\"" + this_host() +
                                                       "\",\"dir\":\"" + homes + "/maple-attic\"}"));
        std::filesystem::create_directories(homes + "/maple-attic");
        st.sessions[6].info.instance = "attic";
        st.sessions[6].driver.session_dir = homes + "/maple-attic";
        for (const std::uint64_t id : {7u, 8u, 9u}) {
            mig::V1Session& tab = st.sessions[id] = st.sessions[6];
            tab.id = id;
            tab.info.instance = "main";
            tab.driver = {};
            tab.transcript.clear();
        }
        st.sessions[7].info.closed = st.sessions[7].info.archived = true;
        st.sessions[7].info.archived_ms = mig::testing::kT0;
        st.next_session = 10;
        // One held elsewhere, one of another account, and one filed under two directories.
        st.sessions[3].driver.session_dir = homes + "/elsewhere";
        st.sessions[4].driver.session_account = "acct-other";
        const auto& ash = mig::testing::kHomeSeats[0];
        const std::string account = v1 + "/harness/claude/" + mig::testing::home_account(ash) + "/";
        mig::testing::fixture_put(account + mig::testing::home_conversation(ash, "/before"), "an older copy\n");
        mig::testing::fixture_put(account + "projects/" + mig::claude_folder(mig::testing::home_of(homes, ash)) + "/" +
                                      ash.id + "/tool-results/a.txt", "beans\n");
        mig::testing::put_v1_store(v1, st);
        return 0;
    }
    std::fprintf(stderr, "usage: app_engine_import_accept counts|resolve|sizes|fixture|fixture-homes|fixture-live|fixture-busy <directory>\n");
    return 2;
}
