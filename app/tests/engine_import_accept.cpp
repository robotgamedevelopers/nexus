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
//   app_engine_import_accept fixture <dir>            makes the tests' made-up v1 (engine_import_accept_test.cmake), and its window in <dir>-client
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
#include "app/migration/tests/importer_v1_fixture.h"
#include "app/store/schema.h"
#include "app/store/store.h"
#include "app/vault/include/nexus/vault/vault.h"
#include "app/vault/include/nexus/vault/wrap.h"
#include "app/vault/tests/v1_store_fixture.h"

#include <algorithm>
#include <cstdio>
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

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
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
        bool move_over = false;
        if (!drivers::SessionRecords(*st).load(r, s, move_over).is_ok()) return fail("a session does not decode");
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
    std::printf("entries person %zu bus %zu ai %zu other %zu\n", person, peer, ai, other);

    std::vector<std::string> lines, ended;
    for (const auto& r : st->list(mig::kV1GatedEndedWorkKind)) {
        store::SchemaVersion v;
        store::AdditiveRecordView f;
        if (!store::AdditiveRecordView::parse(store::ByteSpan(r.value), v, f).is_ok()) return fail("a notice does not read");
        ended.push_back(r.key + " " + mig::sha256_hex_str("[" + f.str(0).value_or("") + "]") + "\n");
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
                        " " + mig::sha256_hex_str(s(4)) + " " + mig::sha256_hex_str(s(5)) + " " + std::to_string(n(6)) + "\n");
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
    for (const auto& [id, d] : typed.drafts) lines.push_back(std::to_string(id) + " " + mig::sha256_hex_str(d.text) + "\n");
    std::printf("window order %s selected %s scale %s drafts %zu sha256 %s\n",
                mig::sha256_hex_str(slurp(dir + "/tab-order.txt")).c_str(),
                mig::sha256_hex_str(slurp(dir + "/l6-roster-selection.bin")).c_str(),
                mig::sha256_hex_str(slurp(dir + "/text-scale.txt")).c_str(), lines.size(), sorted_sha(lines).c_str());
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
    if (std::filesystem::exists(dir + "/vault", ec)) {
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
                                   "services.json", "tool-grants"}) {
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
                                  "{\"mail\":{\"box\":{\"secret\":\"MOX_BIRCH\"}},\"ais\":{\"birch\":{\"mail\":\"box\"}}}\n");
        mig::testing::fixture_put(slot + "owner.key", fx::key_file_text(fx::kClassicKeyHex, false));
        mig::testing::fixture_put(slot + "store/owner.yaml", fx::kClassicFile);
        mig::testing::fixture_put(v1 + "/accounts/acct-north/oauth-token", "made-up-claude-token-0009\n");
        return 0;
    }
    std::fprintf(stderr, "usage: app_engine_import_accept counts|resolve|fixture <directory>\n");
    return 2;
}
