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
//                                                     vendor homes; fixture-live the shape of one in daily use;
//                                                     fixture-rich two of everything, and with a number one pair of them exchanged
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
#include "app/sync/prompt_outbox.h"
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
#include <functional>
#include <iterator>
#include <tuple>
#include <utility>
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

std::string provider_of(const std::string& dir, const std::string& account) {
    mig::V1Registry roster;
    if (mig::parse_v1_accounts_json(slurp(dir + "/nexus-config/accounts.json"), roster).ok()) {
        for (const auto& a : roster.accounts) {
            if (a.name == account) return a.provider;
        }
    }
    return {};
}

// How many of `what` a notice says: "3 unsent prompts".
std::uint64_t said_of(const std::string& line, const char* what) {
    const auto at = line.find(what);
    if (at == std::string::npos) return 0;
    std::size_t from = at;
    while (from > 0 && std::isdigit(static_cast<unsigned char>(line[from - 1])) != 0) --from;
    return std::strtoull(line.c_str() + from, nullptr, 10);
}

// `released`: of an import after its release, what waits is in the drivers' own queues and on the bus.
int counts(const std::string& dir, bool quick = false, bool released = false) {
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
        // One that names another server is set aside by v2's first open, and is in no window then.
        if (s.global_id != meta.server_guid + "." + r.key) return fail("session " + r.key + " does not name v2's server as its own");
        sessions[std::stoull(r.key)] = std::move(s);
    }
    if (!sessions.empty() && meta.predecessors.empty()) return fail("v1's server is not known to v2 as the one before it: nobody could answer a message of its time");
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
            all += std::string(1, "PANTB"[k]) + (it.block_known ? "+" : "") + " " + std::to_string(it.turn) + " " + std::to_string(it.at_ms) + " " + (it.peer ? "1" : "0") + (it.answer ? "1" : "0") +
                   (it.continues ? "1" : "0") + (it.compaction ? "1" : "0") + " " + std::to_string(it.detail_start) + " " +
                   std::to_string(it.account_email_end) + " " + std::to_string(it.text.size()) + " " + (it.kind == drivers::SessionSnapshot::TranscriptItem::Kind::Bus ? it.source : "") + "\n" + it.text;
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
    // Field by field, so that what differs is named and nothing beside it is passed over.
    std::map<std::string, std::vector<std::string>> of;
    for (const auto& [id, s] : sessions) {
        const auto at = endpoint.find(id);
        if (at == endpoint.end()) return fail("a session the bus does not know");
        store::Record named;
        const bool has_name = st->get_into(std::string(nexus::app::sync::kKindSessionName), std::to_string(id), named);
        const auto put = [&, id = id](const char* field, const std::string& value) { of[field].push_back(std::to_string(id) + " " + sha(value) + "\n"); };
        put("ai", s.config.ai_name + "\n" + at->second->ai_name);
        put("archived", at->second->archived ? "1" : "0");
        put("instance", s.config.instance);
        put("harness", std::string(drivers::harness_name(s.config.harness)));
        put("account", s.config.account);
        put("model", s.config.model);
        put("effort", s.config.effort);
        put("title", at->second->slug + "\n" + (has_name ? text_of(named.value) : ""));
        put("pinned", s.account_pinned ? "1" : "0");
        put("stopped", s.stopped_by_person ? "1" : "0");
        put("replied", at->second->has_replied ? "1" : "0");
        put("turns", std::to_string(s.next_turn));
        put("declared", std::to_string(s.declared_before));
        // Where a conversation that goes on was held: its harness finds it there only. The others work in a room of their home.
        if (!s.vendor_session_id.empty() && (s.config.harness == drivers::Harness::Claude || s.config.harness == drivers::Harness::Codex)) put("dir", s.vendor_session_dir);
        // The goal the AI is on and when it is told of it again, as the window shows them (app/engine/session_facts.cpp).
        if (!s.goal.empty() || s.goal_next_ms != 0) put("goal", s.goal + "\n" + std::to_string(s.goal_next_ms));
    }
    std::printf("settings %zu\n", sessions.size());
    for (const auto& ai : meta.ais) lines.push_back(ai.name + (ai.removed ? " 1\n" : " 0\n"));
    std::printf("ais %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    lines.clear();
    for (const char* field : {"ai", "archived", "instance", "harness", "account", "model", "effort", "title", "pinned", "stopped", "replied", "turns", "declared", "goal", "dir"}) {
        std::printf("setting_%s %zu sha256 %s\n", field, of[field].size(), sorted_sha(of[field]).c_str());
    }
    lines.clear();
    for (const auto& r : st->list(mig::kV1GatedEndedWorkKind)) {
        drivers::EndedWorkNotice n;
        if (!mig::decode_ended_work(store::ByteSpan(r.value), n)) return fail("a notice does not read");
        const std::string block = n.block();
        ended.push_back(r.key + " " + mig::sha256_hex_str(block.substr(0, block.size() - 2)) + "\n");  // less its empty line
    }
    if (released) {
        for (const auto& [id, s] : sessions) {
            if (const std::string block = s.ended.block(); !block.empty()) {
                ended.push_back(std::to_string(id) + " " + mig::sha256_hex_str(block.substr(0, block.size() - 2)) + "\n");
            }
        }
    }
    std::size_t delivered = 0, returned = 0, held = 0;
    std::map<std::uint64_t, std::vector<std::pair<std::uint64_t, std::string>>> in_order;  // of each session's held mail
    for (const char* kind : {"bus.msg", mig::kV1GatedMailKind}) {
        if (released && kind != std::string("bus.msg")) continue;  // what the release left behind is no mail yet: still_gated
        for (const auto& r : st->list(kind)) {
            bus::BusMessage m;
            if (!bus::decode_message(text_of(r.value), m).ok) return fail("a message does not decode");
            const bool gated = kind == std::string(mig::kV1GatedMailKind) || m.stage == bus::MessageStage::Queued || m.stage == bus::MessageStage::Held;
            ++(gated ? held : m.stage == bus::MessageStage::Returned ? returned : delivered);
            // Another tab's copy has an id of its own: the message's is in its prompt.
            const std::string id = !m.upstream_id.empty() ? m.upstream_id : mig::v1_native_id(m.prompt);
            const std::string shown = m.subject.empty() ? m.body : m.subject + "\n\n" + m.body;
            lines.push_back(id + " " + std::to_string(m.to_session) + (m.stage == bus::MessageStage::Held ? " kept " : gated ? " held " : m.stage == bus::MessageStage::Returned ? " returned " : " delivered ") +
                            sha(m.from_ai) + " " + sha(m.to_ai) + " " + std::to_string(m.sent_at_ms) + " " + std::to_string(m.delivered_at_ms) + " " + sha(m.reply_to) + " " +
                            sha(shown) + " " + sha(m.prompt) + (m.origin_session == m.to_session && m.from_address == m.from_ai && m.given_at_ms == m.delivered_at_ms &&
                            m.to_address.substr(m.to_address.rfind('.') + 1) == std::to_string(m.to_session) ? " 1\n" : " 0\n"));
            if (gated) in_order[m.to_session].emplace_back(m.seq, id);
        }
    }
    std::printf("messages %zu delivered %zu returned %zu held %zu sha256 %s\n", lines.size(), delivered, returned, held,
                sorted_sha(lines).c_str());
    lines.clear();
    for (auto& [session, mail] : in_order) {
        std::sort(mail.begin(), mail.end());
        std::string line = std::to_string(session);
        for (const auto& [seq, id] : mail) line += " " + id;
        lines.push_back(line + "\n");
    }
    std::vector<std::string> outside;
    for (const auto& id : meta.seen_upstream_ids) outside.push_back(id + "\n");
    std::printf("from_outside %zu sha256 %s\n", outside.size(), sorted_sha(outside).c_str());
    std::printf("held_in_order %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());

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
        if (released && kind != std::string("bus.wake")) continue;
        for (const auto& r : st->list(kind)) {
            bus::ScheduledWake w;
            if (!bus::decode_wake(text_of(r.value), w).ok) return fail("a wake does not decode");
            if (w.every_ms != 0) ++repeating;
            lines.push_back(w.id + " " + std::to_string(w.due_at_ms) + " " + std::to_string(w.every_ms) + " " + std::to_string(w.start_at_ms) + " " +
                            std::to_string(w.author_session) + " " + std::to_string(w.posted_at_ms) + " " + sha(w.author_ai) + " " +
                            sha(w.to_raw) + " " + sha(w.target_ai) + " " + (w.target_is_bare_ai ? "0" : w.target_identity.substr(w.target_identity.rfind('.') + 1)) + " " + sha(w.subject) + " " + sha(w.body) + " " + sha(w.key) + "\n");
        }
    }
    std::printf("wakes %zu repeating %zu sha256 %s\n", lines.size(), repeating, sorted_sha(lines).c_str());
    std::printf("numbers note %llu epoch %s\n", ull(meta.next_note_id), sha(meta.epoch == bus::BusState{}.epoch ? std::string() : meta.epoch).c_str());  // v2 has one from the first, v1 with its first note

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
    if (!released) {
        std::printf("owed sessions %llu open %llu waiting %llu queued %llu working %llu sha256 %s\n", ull(owing), ull(open),
                    ull(waiting), ull(queued), ull(working), sorted_sha(lines).c_str());
    } else {
        // What is given once an AI may start, in order: each prompt's words, and whether it is another AI's, nexus's own, shown in the
        // conversation already, a command of the harness's, and to be gone on with; and what a limit holds back.
        lines.clear();
        std::size_t prompts = 0;
        for (const auto& [id, s] : sessions) {
            std::string line = std::to_string(id) + " " + std::to_string(s.return_owed) + (s.goal_clear_owed ? "1" : "0") + (s.open_turn != 0 ? "1" : "0") + " " +
                               std::to_string(static_cast<int>(s.limit.waits)) + (s.limit.of_model ? "1" : "0") + (s.limit.request ? "1" : "0");
            for (const auto& account : s.limit.tried) line += " " + sha(account);
            const std::string none = line.substr(line.find(' '));
            for (const auto& q : s.queue) {
                line += std::string("\n ") + (q.is_peer ? "1" : "0") + (q.is_wake ? "1" : "0") + (q.shown ? "1" : "0") + (q.command ? "1" : "0") + (q.unfinished ? "1" : "0") + " " + sha(q.text) + " " + q.source;
            }
            prompts += s.queue.size();
            if (!s.queue.empty() || none != " 000 000") lines.push_back(line + "\n");
        }
        std::printf("given sessions %zu prompts %zu sha256 %s\n", lines.size(), prompts, sorted_sha(lines).c_str());
    }
    if (released) {
        std::printf("still_gated %zu\n", st->list(mig::kV1GatedWakeKind).size() + st->list(mig::kV1PendingKind).size() + st->list(mig::kV1GatedMailKind).size() +
                                              st->list(mig::kV1GatedEndedWorkKind).size());
    }
    // The entry each prompt that waits is shown by: given, it is not shown a second time.
    lines.clear();
    for (const auto& [id, s] : sessions) {
        for (std::size_t i = 0; i < s.transcript.size(); ++i) {
            const auto& it = s.transcript[i];
            if (it.kind == drivers::SessionSnapshot::TranscriptItem::Kind::UserPrompt && !it.source.empty()) lines.push_back(std::to_string(id) + " " + std::to_string(i) + " " + it.source + "\n");
        }
    }
    std::printf("prompts_shown %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    lines.clear();
    for (const auto& [name, since] : meta.stopped) lines.push_back(name + "\n");
    std::printf("stopped %zu sha256 %s\n", meta.stopped.size(), sorted_sha(lines).c_str());

    lines.clear();
    std::size_t off = 0;
    for (const auto& [ai, p] : meta.presences) {
        if (p.duty == bus::Duty::Off) ++off;
        lines.push_back(ai + " " + std::to_string(static_cast<int>(p.duty)) + " " + std::to_string(p.since_ms) + " " +
                        std::to_string(p.until_ms) + " " + std::to_string(p.generation) + " " + mig::sha256_hex_str(p.note) + "\n");
    }
    std::printf("duty %zu off %zu sha256 %s\n", lines.size(), off, sorted_sha(lines).c_str());
    std::printf("ended_work %zu sha256 %s\n", ended.size(), sorted_sha(ended).c_str());
    lines.clear();
    std::uint64_t next_own = 1;
    std::vector<nexus::app::jobs::OwnedEntry> owned;
    if (!nexus::app::engine::A2OwnedStore(*st).load(next_own, owned).ok()) return fail("the ledger does not load");
    for (const auto& o : owned) {
        lines.push_back(o.owner + "/" + o.id + " " + std::to_string(o.session) + " " + std::to_string(o.declared_unix) + " " + std::to_string(o.until_unix) +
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
    std::vector<std::string> held_texts;
    for (const auto& [id, d] : typed.drafts) {
        if (!d.text.empty()) lines.push_back(std::to_string(id) + " " + mig::sha256_hex_str(d.text) + "\n");
        if (!d.held_text.empty()) held_texts.push_back(std::to_string(id) + " " + mig::sha256_hex_str(d.held_text) + "\n");
    }
    std::printf("window_order sha256 %s\n", mig::sha256_hex_str(slurp(dir + "/tab-order.txt")).c_str());
    std::printf("window_selected sha256 %s\n", mig::sha256_hex_str(slurp(dir + "/l6-roster-selection.bin")).c_str());
    std::printf("window_scale sha256 %s\n", mig::sha256_hex_str(slurp(dir + "/text-scale.txt")).c_str());
    std::printf("window_drafts %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    std::printf("window_held %zu sha256 %s\n", held_texts.size(), sorted_sha(held_texts).c_str());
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
    std::printf("quiet_default %d\n", slurp(dir + "/quiet.txt") == "on\n" ? 1 : 0);
    std::printf("quiet %zu sha256 %s\n", lines.size(), sorted_sha(lines).c_str());
    // What was left out on purpose, as the import told the person of it: the counter of v1 has it by its own rules.
    std::size_t cleared = 0, tabs = 0, mail = 0, settings = 0, unset = 0, unsent = 0, cut = 0;
    std::istringstream told(slurp(dir + "/" + mig::kImportReceiptName));
    std::vector<std::string> nobodys;  // the sessions of no AI, each with all it had, as its notice says
    std::uint64_t waited[7] = {};
    for (std::string line; std::getline(told, line);) {
        const auto has = [&](const char* what) { return line.find(what) != std::string::npos; };
        if (line.rfind("notice\t", 0) != 0 || !has(mig::kCameWithout)) continue;
        if (const auto at = line.find(mig::kOfNoAi); at != std::string::npos) {
            std::string all = std::to_string(said_of(line, mig::kOfNoAi));
            int n = 0;
            for (const char* what : {" entr", " unsent prompt", " message", " open turn", " goal", " notice"}) {
                const std::uint64_t many = said_of(line, what);
                waited[n++] += many;
                all += " " + std::to_string(many);
            }
            nobodys.push_back(all + "\n");
        }
        if (const auto at = line.find(mig::kLeftCleared); at != std::string::npos) {
            cleared += std::strtoull(line.c_str() + line.find(mig::kCameWithout) + std::string(mig::kCameWithout).size(), nullptr, 10);
            tabs += std::strtoull(line.c_str() + at + std::string(mig::kLeftCleared).size(), nullptr, 10);
        }
        mail += has(mig::kLeftClearedMail), settings += has(mig::kLeftSettings), unset += has(mig::kLeftGoal);
        unsent += has(mig::kLeftUnsent), cut += has(mig::kLeftCut);
    }
    std::printf("left_out cleared %zu tabs %zu mail %zu settings %zu goals %zu unsent %zu cut %zu\n", cleared, tabs, mail, settings, unset, unsent, cut);
    std::printf("no_ai %zu entries %llu prompts %llu messages %llu turns %llu goals %llu ended_work %llu sha256 %s\n", nobodys.size(), ull(waited[0]), ull(waited[1]),
                ull(waited[2]), ull(waited[3]), ull(waited[4]), ull(waited[5]), sorted_sha(nobodys).c_str());
    // The vault's names, seat by seat, each value decrypted (never printed): the receipt's own checksum for the kind.
    std::map<std::string, std::vector<std::string>> kept;
    std::vector<std::string> sign_ins;  // Claude's, each account's own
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
            for (const auto& [name, value] : payload.secrets) {
                kept[seat.seat].push_back(name);
                if (seat.seat == "server" && name.rfind("ACCT_", 0) == 0) sign_ins.push_back(name + " " + mig::sha256_hex_str(value.view_utf8()) + "\n");
            }
        }
    }
    std::printf("claude_logins %zu sha256 %s\n", sign_ins.size(), sorted_sha(sign_ins).c_str());
    // Every other vendor's: the account, the AI it went to, whether that is its first home or the account's own, and a checksum.
    std::vector<std::string> signed_in;
    for (const std::string& account : files_under(dir + "/migration/login-seeded")) {
        std::string whose = slurp(dir + "/migration/login-seeded/" + account);
        whose = whose.substr(0, whose.find('\n'));
        std::string line = account + " " + whose;
        for (const auto& [kind, rel] : std::map<std::string, std::string>{{"codex", ".codex/auth.json"}, {"grok", ".grok/auth.json"}, {"muse", ".config/muse/auth.json"},
                                                                          {"antigravity", ".gemini/antigravity-cli/antigravity-oauth-token"}}) {
            const std::string own = dir + "/harness-accounts/" + kind + "/" + whose + "/" + account + "/" + rel, first = dir + "/harness/" + kind + "/" + whose + "/" + rel;
            if (provider_of(dir, account) != kind) continue;
            const bool further = is_there(own);
            if (further || is_there(first)) line += (further ? " own " : " first ") + mig::sha256_hex_str(slurp(further ? own : first));
        }
        signed_in.push_back(line + "\n");
    }
    std::printf("logins %zu sha256 %s\n", signed_in.size(), sorted_sha(signed_in).c_str());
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
    for (const std::string kind : {"cairn", "fleet-config", "house", "nexus-config/credentials.json", "nova-registry.json",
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

// Two of everything v1 keeps of its AIs' work, no two alike: four AIs, one that is gone, sessions of no AI, two accounts of one vendor
// twice over, and what is odd. Every word is made up. `swap`: the number of one pair of values that change places (0: none); how many
// there are is returned.
int make_rich(const std::string& v1, int swap, std::string& what) {
    namespace t = mig::testing;
    using S = mig::V1Session;
    const std::uint64_t at = t::kT0 + 20'000'000;
    mig::V1StoreState st = t::fixture_store_whole();
    t::add_every_entry(st, 4);
    const auto tab = [&](std::uint64_t id, const char* ai, const char* harness, const char* account, const char* model, const char* effort, const char* name) -> S& {
        S& s = st.sessions[id];
        s.id = id;
        s.info.ai_name = ai;
        s.info.harness = harness;
        s.info.account = account;
        s.info.model = model;
        s.info.effort = effort;
        s.info.name = name;
        const std::string n = std::to_string(id);
        s.transcript = {t::fixture_entry(0, "What is " + n + "?", at + id * 1000), t::fixture_entry(1, "It is " + n + ".", at + id * 1000 + 10),
                        t::fixture_entry(3, "Read " + n + ".txt", at + id * 1000 + 20), t::fixture_entry(2, "Noted " + n, at + id * 1000 + 30)};
        s.driver.next_turn = 2 + id;
        return s;
    };
    const auto mail = [&](std::uint64_t to, char digit, const char* from, const char* subject, const char* reply, const char* receipt) {
        const std::string id = "nx-" + std::string(from[0] == 'b' ? "2" : "5") + "-" + std::string(32, digit);
        mig::V1Entry e = t::fixture_entry(5, std::string("nexus/") + from + "\n" + subject + "\n\nLook, " + digit + ".", at + to * 1000 + 100 + static_cast<unsigned char>(digit));
        e.bus_prompt = t::fixture_bus_prompt(from, id, std::string("2026-09-21T19:0") + (digit == '4' ? '3' : digit <= '9' ? digit : '0') + ":00Z", subject, std::string("Look, ") + digit + ".");
        if (*reply != '\0') e.bus_prompt.insert(e.bus_prompt.find("\nWhat "), std::string("\nIn reply to: ") + reply);
        e.peer = true;
        st.sessions[to].transcript.push_back(e);
        if (*receipt != '\0') st.raw_applied["nexus:" + std::string(receipt) + ":" + std::to_string(to) + ":" + id] = 1;
        return id;
    };
    S& cedar = tab(5, "cedar", "codex", "codex-b", "model-c", "high", "the pond");
    cedar.info.goal = "Keep the pond clean.";
    cedar.driver.session = "019b53cc-5555-7ccc-8ccc-000000000005";
    cedar.driver.session_account = "codex-b";
    cedar.driver.summary = true;
    (void)mail(5, '3', "birch", "Third", t::kBirchMessageId, "held");
    (void)mail(5, '4', "birch", "Fourth", "nx-5-00000000000000000000000000000009", "held");
    mig::V1Entry outside = t::fixture_entry(5, "a-friend\nFar\n\nHello from far.", at + 5900);
    outside.bus_prompt = "Message from a-friend on the message bus (id 77-1)\nSent: 2026-09-21T19:09:00Z\n\nFar\n\nHello from far.";
    cedar.transcript.push_back(outside);
    outside.text = "b-friend\nHello from near, and no subject.";
    outside.bus_prompt = "Message from b-friend on the message bus (id 77-2)\nSent: 2026-09-21T19:10:00Z\n\nNear\n\nHello from near.";
    cedar.transcript.push_back(outside);
    S& roof = tab(6, "birch", "claude", "acct-south", "model-d", "low", "the roof");
    roof.info.goal = "Mend the roof.";
    roof.info.goal_next_ms = t::kT0 + 3 * t::kHourMs;
    roof.info.auto_account = true;
    roof.driver.continuation_prompt = "Lay the slates.";
    roof.driver.exhausted_accounts = {"acct-south", "acct-north"};
    roof.driver.waiting = {"Then sweep.", "/goal Then the gutter.", "Then rest."};
    roof.driver.waiting_goals = {1};
    roof.queue = {"First of the queue.", "/goal The chimney."};
    roof.driver.queued_goals = {1};
    roof.info.harness_name = "roof work";
    roof.info.prompt_name = "What is 6?";
    (void)mail(6, '5', "cedar", "Fifth", "", "mail");
    S& wall = tab(7, "birch", "claude", "acct-north", "model-e", "medium", "the wall");
    wall.driver.continuation_prompt = "/goal Build the wall.";
    wall.driver.goal_turn = true;
    wall.driver.model_limit_pending = true;
    wall.info.harness_name = "wall work";
    S& busy = tab(8, "cedar", "codex", "codex-a", "model-f", "xhigh", "the shed");
    busy.driver.working = true;
    busy.driver.continuation_prompt = "Raise the door frame.";
    busy.driver.session = "019b53cc-8888-7ccc-8ccc-000000000008";
    busy.driver.session_account = "codex-a";
    busy.driver.ended_work = {"make (pid 80): finished on its own"};
    busy.driver.ended_work_id = 7;
    busy.driver.ended_work_repeat = 2;
    for (const std::uint64_t id : {9u, 10u}) {
        S& nobodys = tab(id, "", "claude", "acct-north", "", "", "");
        nobodys.driver.open_turn = 3;
        nobodys.driver.continuation_prompt = "Go on, " + std::to_string(id);
        nobodys.driver.waiting.assign(id - 8, "Wait.");
        nobodys.queue.assign(2, "Queued.");
        nobodys.info.goal = "Find an owner.";
        nobodys.driver.driver_live = id == 9;
        nobodys.driver.turn_mail.push_back(mail(id, id == 9 ? 'a' : 'b', "birch", "To nobody", "", "mail"));
        if (id == 9) (void)mail(id, 'c', "birch", "Held for nobody", "", "held");
    }
    for (const std::uint64_t id : {11u, 12u}) {
        S& away = tab(id, id == 11 ? "alder" : "birch", "claude", "acct-north", "", "", id == 11 ? "an old one" : "");
        away.info.closed = away.info.archived = true;
        away.info.archived_ms = t::kT0 - id * 1000;
        away.driver.waiting = {"Never sent " + std::to_string(id), "Nor this"};
        away.driver.continuation_prompt = id == 11 ? "" : "Go on with twelve.";
        away.queue = {"Nor that " + std::to_string(id)};
    }
    st.sessions[12].transcript.insert(st.sessions[12].transcript.begin() + 1, t::fixture_entry(4, "Context cleared.", at + 12'001));
    S& halted = tab(13, "dale", "grok", "grok-a", "", "", "");
    halted.driver.waiting = {"The session was interrupted. Please continue", "Water it."};
    halted.driver.open_turn = 2;
    S& moved = tab(14, "dale", "grok", "grok-a", "model-h", "", "moved on");
    moved.driver.waiting = {"Switched to another account. Please continue", "And feed it."};
    moved.driver.working = true;
    S& gone = tab(15, "elder", "claude", "acct-north", "", "", "");
    gone.driver.open_turn = 4;
    gone.driver.turn_mail.push_back(mail(15, '6', "birch", "Sixth", "", "mail"));
    gone.driver.waiting = {"For one who left."};
    (void)mail(15, '7', "birch", "Seventh", "", "held");
    S& other = tab(16, "alder", "codex", "acct-north", "model-j", "high", "turned");
    other.info.goal = "Turn it.";
    S& mixed = tab(17, "cedar", "codex", "codex-b", "model-k", "low", "");
    mixed.info.clean = false;
    const std::string back = mail(17, '8', "birch", "Eighth", "", "");
    st.raw_applied["nexus:mail-returned:" + back + ":17:1"] = 1;
    st.raw_applied["nexus:merge-moved:17:" + mail(17, '9', "birch", "Ninth", "", "held")] = 1;
    S& blank = tab(18, "dale", "grok", "grok-a", "", "", "blank");
    blank.transcript.clear();
    blank.info.clean = true;
    st.next_session = 19;
    st.raw_applied["nexus:stopped:dale"] = 1;
    st.raw_applied["nexus:stopped:elder"] = 3;
    st.raw_applied["nexus:stopped:cedar"] = 2;
    st.raw_applied["nexus:fresh:4:" + std::to_string(t::kT0 + 1600)] = 1;
    st.raw_applied["nexus:fresh:5:" + std::to_string(t::kT0 + 1700)] = 1;
    st.raw_applied["nexus:notify:cedar:goal"] = 1;
    st.raw_applied["nexus:notify:cedar:account"] = 5;
    st.raw_applied["nexus:notify-carried"] = 1;
    for (const auto& [ai, n, until] : {std::tuple{"cedar", 4, 9}, std::tuple{"dale", 7, 0}}) {
        mig::V1Presence p;
        p.duty = 1;
        p.since_ms = t::kT0 + static_cast<std::uint64_t>(n);
        p.until_ms = until == 0 ? 0 : t::kT0 + static_cast<std::uint64_t>(until) * t::kHourMs;
        p.note = std::string("away, says ") + ai;
        st.raw_applied[mig::encode_v1_duty_key(ai, static_cast<std::uint64_t>(n), p)] = 1;
    }
    for (const char* id : {"own-4", "own-6"}) {
        mig::V1Ownership own;
        own.id = id;
        own.what = std::string(id) == "own-6" ? "nexus_ssh job 0123456789abcdef on shed-1: a long soak" : "A pot on the stove";
        own.how_to_stop = std::string("stop ") + id;
        own.since_ms = t::kT0 + 1650;
        own.until_ms = t::kT0 + 7 * t::kHourMs;
        own.session = std::string(id) == "own-6" ? 8 : 5;
        st.raw_applied[mig::encode_v1_own_key("cedar", own)] = 1;
    }
    mig::V1NotesState notes = t::fixture_notes();
    notes.next_id = 12;
    mig::V1Wake timer = notes.wakes[0], wake = notes.wakes[1];
    timer.id = "nw-5eedc0ffee0a1b2c-7", timer.author = timer.to = "cedar", timer.session = 5, timer.key = "pond", timer.subject = "Look at the pond";
    timer.body = "Is it green?", timer.posted_ms += 7, timer.start_ms += 70'000, timer.every_ms = 2 * t::kHourMs, timer.due_ms = timer.start_ms + 2 * timer.every_ms;
    wake.id = "nw-5eedc0ffee0a1b2c-8", wake.author = "cedar", wake.to = "birch", wake.session = 6, wake.key = "slates", wake.subject = "Slates", wake.body = "Did they come?";
    wake.posted_ms += 8, wake.due_ms += 80'000;
    notes.wakes.push_back(timer);
    notes.wakes.push_back(wake);
    mig::V1Wake sent = wake;
    sent.id = "nw-5eedc0ffee0a1b2c-9";
    notes.wakes.push_back(sent);
    st.raw_applied["nexus:mail:1:nw-5eedc0ffee0a1b2c-9"] = 1;                                                     // sent, and not yet taken out
    st.raw_applied["nexus:mail:5:nw-5eedc0ffee0a1b2c-7@" + std::to_string(timer.due_ms)] = 1;  // so was this occurrence
    mig::V1BoardNote shared = notes.board[0], taken = notes.board[1];
    shared.id = "nb-5eedc0ffee0a1b2c-10", shared.author = "cedar", shared.text = "Reeds to cut.", shared.posted_ms += 9;
    shared.files.clear();
    for (const char* name : {"reeds.txt", "tools.txt"}) {
        mig::V1NoteFile f;
        f.name = name;
        f.size = std::string(name).size();
        shared.files.push_back(f);
    }
    taken.id = "nb-5eedc0ffee0a1b2c-11", taken.author = "cedar", taken.to = "birch", taken.text = "Bring the net.", taken.taken_by = "birch", taken.posted_ms += 11, taken.taken_at_ms += 12;
    notes.board.push_back(shared);
    notes.board.push_back(taken);

    // What changes places: the same field of two sessions, of two entries, two messages, two notes.
    // What waits and is shown already has its entry, as v1 writes it; the same words were said before too.
    for (const char* said : {"Lay the slates.", "Then sweep.", "Then sweep."}) roof.transcript.push_back(t::fixture_entry(0, said, at + 6500));
    roof.driver.waiting[2] = "Then sweep.";
    roof.driver.waiting.push_back("/goal Then the door.");
    roof.driver.waiting_goals = {1, 3};
    roof.queue.push_back("/goal The hearth.");
    roof.driver.queued_goals = {1, 2};
    S& birch = st.sessions[2];
    birch.info.goal = "Mend the fence, and keep it.";    // held by a conversation that is no more, where something is typed
    birch.driver.turn_mail.push_back(mail(2, 'd', "cedar", "In the cut turn", "", "mail"));
    halted.info.account = "grok-old";                    // one its AI has no more
    halted.info.goal = "Fill the trough.";
    moved.info.goal = "Feed them all.";
    moved.info.goal_next_ms = t::kT0 + 9 * t::kHourMs;
    moved.driver.waiting.push_back("[nexus: the person's stop ends the goal] Feed them all.");
    (void)mail(11, 'e', "birch", "Held where it was put away", "", "held");
    std::vector<std::pair<std::string, std::function<void()>>> pairs;
    const auto pair = [&](const std::string& name, auto& a, auto& b) { pairs.emplace_back(name, [&a, &b] { std::swap(a, b); }); };
    auto& all = st.sessions;
    const auto both = [&](const std::string& name, auto field, std::uint64_t a = 5, std::uint64_t b = 6) { pair(name, field(all[a]), field(all[b])); };
    both("the words of two sessions", [](S& s) -> auto& { return s.transcript; });
    both("the titles of two sessions", [](S& s) -> auto& { return s.info.name; });
    both("the models of two sessions", [](S& s) -> auto& { return s.info.model; });
    both("the efforts of two sessions", [](S& s) -> auto& { return s.info.effort; });
    both("the goals of two sessions", [](S& s) -> auto& { return s.info.goal; });
    both("when two goals are told of again", [](S& s) -> auto& { return s.info.goal_next_ms; }, 1, 6);
    both("the names two harnesses gave", [](S& s) -> auto& { return s.info.harness_name; }, 7, 6);
    both("when two sessions were archived", [](S& s) -> auto& { return s.info.archived_ms; }, 11, 12);
    both("the accounts of one AI's two sessions", [](S& s) -> auto& { return s.info.account; }, 6, 7);
    both("the accounts of one AI's two sessions, of a vendor with logins", [](S& s) -> auto& { return s.info.account; }, 5, 8);
    both("whose two sessions are", [](S& s) -> auto& { return s.info.ai_name; }, 1, 2);
    both("which of two sessions has its account picked for it", [](S& s) -> auto& { return s.info.auto_account; }, 6, 7);
    both("the prompts that wait for two sessions", [](S& s) -> auto& { return s.driver.waiting; }, 13, 15);
    both("the queued prompts of two sessions", [](S& s) -> auto& { return s.queue; }, 1, 2);
    both("what two sessions go on with", [](S& s) -> auto& { return s.driver.continuation_prompt; }, 6, 7);
    both("the unsent prompts of two archived sessions", [](S& s) -> auto& { return s.driver.waiting; }, 11, 12);
    both("the notices of ended work of two sessions", [](S& s) -> auto& { return s.driver.ended_work; }, 1, 8);
    both("the next turns of two sessions", [](S& s) -> auto& { return s.driver.next_turn; });
    both("the conversations of two sessions", [](S& s) -> auto& { return s.driver.session; }, 5, 8);
    pair("two entries of one session", all[5].transcript[0], all[5].transcript[3]);
    pair("the words of two entries of one kind", all[1].transcript[1].text, all[1].transcript[5].text);
    pair("the times of two entries", all[5].transcript[0].at_ms, all[5].transcript[1].at_ms);
    pair("the kinds of two entries", all[5].transcript[0].kind, all[5].transcript[1].kind);
    pair("two prompts that wait for one session", all[6].driver.waiting[0], all[6].driver.waiting[1]);
    pair("two queued prompts of one session", all[6].queue[0], all[6].queue[1]);
    pair("two held messages of one session", all[5].transcript[4], all[5].transcript[5]);
    pair("two notes to come's times", notes.wakes[1].due_ms, notes.wakes[3].due_ms);
    pair("whom two timers are for", notes.wakes[1].to, notes.wakes[3].to);
    pair("the sessions of two timers", notes.wakes[0].session, notes.wakes[2].session);
    pair("the words of two timers", notes.wakes[0].body, notes.wakes[2].body);
    pairs.emplace_back("how often two timers come, and when", [&] {
        std::swap(notes.wakes[0].every_ms, notes.wakes[2].every_ms), std::swap(notes.wakes[0].start_ms, notes.wakes[2].start_ms), std::swap(notes.wakes[0].due_ms, notes.wakes[2].due_ms);
    });
    pair("the words of two notes", notes.board[0].text, notes.board[2].text);
    pair("who wrote two notes", notes.board[0].author, notes.board[3].author);
    pair("who took two notes", notes.board[1].taken_by, notes.board[3].taken_by);
    pair("the files of two notes", notes.board[0].files, notes.board[2].files);
    if (swap > static_cast<int>(pairs.size())) return -1;
    if (swap > 0) {
        what = pairs[static_cast<std::size_t>(swap) - 1].first;
        pairs[static_cast<std::size_t>(swap) - 1].second();
    }

    t::make_v1_whole(v1, st);
    t::make_v1_given(v1);
    // Every kind of change the log can have, after the snapshot.
    mig::V1Change append, more, less, driver, info, made;
    append.entry = t::fixture_entry(1, "The fence is sound.", at + 30'000);
    more.kind = mig::V1Change::Kind::Enqueue;
    more.prompt = "Queued by the log.";
    less.kind = mig::V1Change::Kind::Dequeue;
    driver.kind = mig::V1Change::Kind::SetDriver;
    driver.driver = st.sessions[14].driver;
    driver.driver.waiting.push_back("Set by the log.");
    info.kind = made.kind = mig::V1Change::Kind::SetInfo;
    info.info = st.sessions[8].info;
    info.info.name = "the shed, renamed";
    info.info.model = "model-g";
    made.info = st.sessions[5].info;
    made.info.name = "made by the log";
    made.info.goal = "Begin.";
    mig::V1Change away = info, picked = info, resumed = driver, cleared = info;
    away.info = st.sessions[17].info;
    away.info.harness = "gone-cli";
    picked.info = st.sessions[7].info;
    picked.info.auto_account = true;
    resumed.driver = st.sessions[5].driver;
    resumed.driver.next_turn = 30;
    cleared.info = st.sessions[3].info;
    cleared.info.archived_ms += 3;
    std::string log;
    std::uint64_t n = 1;
    for (const auto& [id, changes] : std::vector<std::pair<std::uint64_t, std::vector<mig::V1Change>>>{
             {2, {append}}, {6, {more, less}}, {14, {driver, more}}, {8, {info, append}}, {17, {away}}, {7, {picked}}, {5, {resumed}}, {3, {cleared}}, {19, {made, append, more}}}) {
        const auto rec = mig::encode_v1_log_record(++n, mig::encode_v1_record_payload(id, changes));
        log += std::string(rec.begin(), rec.end());
    }
    t::fixture_put(v1 + "/store/log", log);
    t::fixture_put(v1 + "/notes/notes", mig::encode_v1_notes(notes));
    for (const auto& note : notes.board) {
        for (const auto& f : note.files) t::fixture_put(v1 + "/notes/files/" + note.id + "/" + f.name, f.name == "seeds.txt" ? std::string(t::kSeedsFile) : f.name);
    }
    t::fixture_put(v1 + "/nexus-config/accounts.json",
                   R"({"version":3,"owner":"casey","accounts":[{"name":"acct-north","provider":"claude","billing":"subscription"},{"name":"acct-south","provider":"claude","billing":"subscription"},)"
                   R"({"name":"codex-a","provider":"codex","billing":"subscription"},{"name":"codex-b","provider":"codex","billing":"subscription"},)"
                   R"({"name":"grok-a","provider":"grok","billing":"subscription"},{"name":"grok-b","provider":"grok","billing":"subscription"}]})" "\n");
    t::fixture_put(v1 + "/nexus-config/ais.json",
                   R"({"version":2,"ais":[{"name":"alder","accounts":["acct-north","acct-south"],"admin":true},{"name":"birch","accounts":["acct-south","acct-north"]},)"
                   R"({"name":"cedar","accounts":["codex-a","codex-b"]},{"name":"dale","accounts":["grok-b","grok-a"],"default":"grok-a"}]})" "\n");
    for (const char* account : {"acct-north", "acct-south"}) t::fixture_put(v1 + "/accounts/" + account + "/oauth-token", std::string("made-up-token-of-") + account + "\n");
    for (const char* account : {"codex-a", "codex-b"}) t::fixture_put(v1 + "/harness/codex/" + account + "/.codex/auth.json", std::string("made-up-login-of-") + account);
    t::fixture_put(v1 + "/harness/grok/grok-a/.grok/auth.json", "made-up-login-of-grok-a");
    for (const auto& [account, id, said] : {std::tuple{"codex-b", 5, "019b53cc-5555-7ccc-8ccc-000000000005"}, std::tuple{"codex-a", 8, "019b53cc-8888-7ccc-8ccc-000000000008"}}) {
        t::fixture_put(v1 + "/harness/codex/" + account + "/.codex/sessions/2026/12/01/rollout-2026-12-01T10-00-00-" + said + ".jsonl", std::string(static_cast<std::size_t>(id), 'x') + "\n");
    }
    t::fixture_put(v1 + "/credits", "acct-north\t1999999999\nacct-south\t1999999988\n");
    t::fixture_put(v1 + "/house/turns", "nexus-house-turns 1\nai=alder\tn=4\nai=birch\tn=5\ncut");
    t::fixture_put(v1 + "/house/asked/started", "2026-09-01\n");
    t::fixture_put(v1 + "/house/asked/2026-09-08", "nexus-house-asked 1\nai=alder\tyes\n");
    t::fixture_put(v1 + "/cairn/2/sessions/nexus-2.md", "# nexus-2\n");
    t::fixture_put(v1 + "/tool-grants", "# extra powers\nbirch registry.machine.set\ncedar reserve.set\n");
    t::fixture_put(v1 + "/ais/alder/memory/MEMORY.md", "- alder's\n");
    t::fixture_put(v1 + "/ais/birch/memory/MEMORY.md", "- birch's own\n");
    const std::string given = slurp(v1 + "/drivers");
    t::make_v1_profile(v1);
    t::fixture_put(v1 + "/drivers", given + slurp(v1 + "/drivers"));
    for (const auto& f : std::filesystem::recursive_directory_iterator(v1)) {
        using std::filesystem::perms;
        if (!f.is_symlink()) std::filesystem::permissions(f.path(), f.is_directory() ? perms::owner_all : perms::owner_read | perms::owner_write);
    }
    const std::string client = v1 + "-client";
    t::make_v1_window(client);
    t::fixture_put(client + "/tab-layout.json",
                   R"({"version":1,"selected":"ai:cedar","tabs":[["ai:dale","ais",""],["ai:birch","ais",""],["ai:cedar","ais",""],["ai:alder","ais",""]]})" "\n");
    t::fixture_put(client + "/quiet.txt", "on\n");
    t::fixture_put(client + "/session-quiet.txt", "\"localhost 1 alder acct-north\" 1\n\"localhost 5 cedar codex-b\" 0\n");
    const auto typed = [](const char* ai, const std::string& held, const std::string& draft) {
        return "composer localhost " + std::string(ai) + " " + std::to_string(held.size()) + " " + std::to_string(draft.size()) + "\n" + held + "\n" + draft + "\n";
    };
    t::fixture_put(client + "/composers.txt", "nexus composers 1\n" + typed("alder", "Held of alder", "Draft of alder") + typed("birch", "Held of birch", "") + typed("cedar", "", "Draft of cedar"));
    t::fixture_put(client + "/kept-drafts.txt", "nexus kept drafts 2\ndraft localhost alder 4\nKept\ndraft localhost dale 14\nKept for dale.\n");
    namespace fx = vault::testing;
    for (const std::string ai : {"alder/acct-north", "birch/acct-south"}) {
        const std::string slot = v1 + "/vault/" + ai + "/.config/nova-secrets/";
        t::fixture_put(slot + "owner.key", fx::key_file_text(fx::kClassicKeyHex, false));
        t::fixture_put(slot + "store/owner.yaml", fx::kClassicFile);
    }
    return static_cast<int>(pairs.size());
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc >= 3 ? argv[1] : "";
    if (mode == "counts") {
        const auto told = [&](const char* flag) { return std::any_of(argv + 3, argv + argc, [&](const char* a) { return std::string(a) == flag; }); };
        return counts(argv[2], told("--quick"), told("--released"));
    }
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
    if (mode == "fixture-rich") {  // and the number of the two values that change places, if any: what they are is printed, or how many there are
        std::string what;
        const int pairs = make_rich(argv[2], argc > 3 ? std::atoi(argv[3]) : 0, what);
        std::printf("%s\n", what.empty() ? std::to_string(pairs).c_str() : what.c_str());
        return pairs < 0 ? 2 : 0;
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
    std::fprintf(stderr, "usage: app_engine_import_accept counts|resolve|sizes|fixture|fixture-rich|fixture-homes|fixture-live|fixture-busy <directory>\n");
    return 2;
}
