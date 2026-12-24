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
//   app_engine_import_accept fixture <dir>            makes the tests' made-up v1 (engine_import_accept_test.cmake);
//                                                     fixture-homes the one with conversations in vendor homes
//
// Counts and checksums only: no name, text or address is printed.
#include "app/broker/board_bus_host.h"
#include "app/bus/bus.h"
#include "app/bus/traits.h"
#include "app/drivers/sessions.h"
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/importer_v1_state.h"
#include "app/migration/v1_parsers.h"
#include "app/migration/tests/importer_homes_fixture.h"
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/store/schema.h"
#include "app/store/store.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Every plain file under `dir`, by its path there.
std::vector<std::string> files_under(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file()) out.push_back(it->path().lexically_relative(dir).generic_string());
    }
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
void count_homes(const std::string& dir, const std::map<std::uint64_t, drivers::SessionSnapshot>& sessions) {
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
        const fs::path root(dir + "/harness/" + kind + "/" + s.config.ai_name + "/" + held_in.at(kind));
        std::vector<std::string> lines;
        for (const std::string& rel : files_under(root)) {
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
    for (const std::string& file : files_under(dir + "/harness")) {
        const std::size_t ai_at = file.find('/') + 1, rel_at = file.find('/', ai_at) + 1;
        const std::string ai = file.substr(ai_at, rel_at - ai_at - 1), rel = file.substr(rel_at);
        if (mig::sign_in_file(rel.substr(rel.rfind('/') + 1), false) && kLogins.count(rel) == 0) ++sign_ins;
        const bool named = std::any_of(kNamed.begin(), kNamed.end(), [&](const auto& p) { return rel.rfind(p, 0) == 0; });
        if (named && std::none_of(sessions.begin(), sessions.end(), [&](const auto& s) {
                return s.second.config.ai_name == ai && !s.second.vendor_session_id.empty() &&
                       !from_name(rel, s.second.vendor_session_id).empty();
            })) {
            ++strangers;
        }
    }
    std::printf("strangers %zu sign-ins %zu\n", strangers, sign_ins);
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

int counts(const std::string& dir) {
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
        if (!drivers::decode_session_record(store::ByteSpan(r.value), s).is_ok()) return fail("a session does not decode");
        sessions[std::stoull(r.key)] = std::move(s);
    }
    std::printf("sessions %zu next %llu\n", sessions.size(), ull(meta.next_session_id));
    std::size_t person = 0, peer = 0, ai = 0, other = 0;
    for (const auto& [id, s] : sessions) {
        std::string all;
        std::size_t timed = 0;
        for (const auto& it : s.transcript) {
            using Kind = drivers::SessionSnapshot::TranscriptItem::Kind;
            char k = 'N';
            if (it.kind == Kind::UserPrompt) k = it.peer ? 'B' : 'P';
            if (it.kind == Kind::AiText) k = 'A';
            ++(k == 'P' ? person : k == 'B' ? peer : k == 'A' ? ai : other);
            if (it.at_ms != 0) ++timed;
            all += std::string(1, k) + " " + std::to_string(it.at_ms) + " " + std::to_string(it.text.size()) + "\n" + it.text;
        }
        std::printf("session %llu entries %zu timed %zu sha256 %s\n", ull(id), s.transcript.size(), timed,
                    mig::sha256_hex_str(all).c_str());
    }
    print_tabs(dir, meta);
    std::printf("entries person %zu bus %zu ai %zu other %zu\n", person, peer, ai, other);

    std::vector<std::string> lines;
    std::size_t delivered = 0, returned = 0, held = 0;
    for (const char* kind : {"bus.msg", mig::kV1GatedMailKind}) {
        for (const auto& r : st->list(kind)) {
            bus::BusMessage m;
            if (!bus::decode_message(text_of(r.value), m).ok) return fail("a message does not decode");
            const bool gated = kind == std::string(mig::kV1GatedMailKind);
            ++(gated ? held : m.stage == bus::MessageStage::Returned ? returned : delivered);
            // Another tab's copy has an id of its own: the message's is in its prompt.
            const std::string id = !m.upstream_id.empty() ? m.upstream_id : mig::v1_native_id(m.prompt);
            lines.push_back(id + " " + std::to_string(m.to_session) + (gated ? " held\n" : "\n"));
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
        lines.push_back(n.id + (n.taken_by.empty() ? " 0 " : " 1 ") + mig::sha256_hex_str(n.text) + "\n");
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
    for (const auto& r : st->list(mig::kV1GatedWakeKind)) {
        bus::ScheduledWake w;
        if (!bus::decode_wake(text_of(r.value), w).ok) return fail("a wake does not decode");
        if (w.every_ms != 0) ++repeating;
        lines.push_back(w.id + " " + std::to_string(w.due_at_ms) + " " + std::to_string(w.every_ms) + "\n");
    }
    std::printf("wakes %zu repeating %zu sha256 %s\n", lines.size(), repeating, sorted_sha(lines).c_str());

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
        working += view.u64(4 + static_cast<std::size_t>(n + q)).value_or(0);
    }
    std::printf("owed sessions %llu open %llu waiting %llu queued %llu working %llu\n", ull(owing), ull(open),
                ull(waiting), ull(queued), ull(working));
    std::printf("stopped %zu\n", meta.stopped.size());
    count_homes(dir, sessions);
    std::printf("roster %s\n", mig::sha256_hex_str(slurp(dir + "/nexus-config/accounts.json") + "\n" +
                                                   slurp(dir + "/nexus-config/ais.json")).c_str());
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
    const std::string mode = argc == 3 ? argv[1] : "";
    if (mode == "counts") return counts(argv[2]);
    if (mode == "resolve") return resolve(argv[2]);
    if (mode == "fixture") {
        mig::testing::make_v1_for_gate(argv[2]);
        return 0;
    }
    if (mode == "fixture-live") {
        const std::string v1 = std::filesystem::absolute(argv[2]).string();
        mig::testing::put_v1_store(v1, mig::testing::make_v1_live_shape(v1, v1 + "-homes", this_host()));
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
    std::fprintf(stderr, "usage: app_engine_import_accept counts|resolve|fixture|fixture-homes|fixture-live <directory>\n");
    return 2;
}
