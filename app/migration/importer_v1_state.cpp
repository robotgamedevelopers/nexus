// Shared reading of v1 for the import kinds (importer_v1_state.h).
#include "importer_v1_state.h"

#include "v1_json.h"
#include "v1_parsers.h"

#include <cerrno>
#include <cstring>
#include <algorithm>
#include <cstdint>
#include <random>
#include <set>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

// v1.0.80 src/store/journal.h kSnapshotHeader.
constexpr std::uint64_t kV1SnapshotHeaderBytes = 24;

std::vector<std::uint8_t> bytes_of(const std::string& s) {
    return std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()),
                                     reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

Status refused(std::string_view kind, const std::string& what, const Status& st) {
    return Status::Refused("import: " + std::string(kind) + ": " + what + ": " + st.message, st.fix);
}

V1OfNoAi all_of(const V1StoreState& store, std::uint64_t id, const V1Session& s) {
    V1OfNoAi all;
    all.entries = s.transcript.size();
    all.prompts = s.driver.waiting.size() + s.queue.size() + (s.driver.continuation_prompt.empty() ? 0 : 1);
    std::set<std::string> waits;
    for (const auto& [mail, prompt] : v1_cut_mail(store, id, s)) waits.insert(mail);
    for (std::size_t i = v1_context_start(s.transcript); i < s.transcript.size(); ++i) {
        const std::string mail = s.transcript[i].kind == 5u ? v1_native_id(s.transcript[i].bus_prompt) : std::string();
        const std::string at = std::to_string(id) + ":" + mail, returned = "nexus:mail-returned:" + mail + ":" + std::to_string(id) + ":";
        const auto back = store.raw_applied.lower_bound(returned);
        if (!mail.empty() && v1_applied(store, "nexus:held:" + at) != 0 && v1_applied(store, "nexus:mail:" + at) == 0 &&
            v1_applied(store, "nexus:merge-moved:" + at) % 2 == 0 && v1_applied(store, "nexus:merge-mail-back:" + at) == 0 &&
            (back == store.raw_applied.end() || back->first.compare(0, returned.size(), returned) != 0)) {
            waits.insert(mail);
        }
    }
    all.messages = waits.size();
    all.open_turn = s.driver.open_turn != 0;
    all.goal = !s.info.goal.empty();
    all.ended_work = !v1_ended_work(s.driver).empty();
    return all;
}

}  // namespace

Status read_v1_session_store(V1Source& v1, std::string_view kind, V1StoreState& out) {
    if (const auto had = v1.session_store()) {
        out = *had;
        return Status::Ok();
    }
    out = V1StoreState{};
    std::string snap, log;
    bool has_snap = false, has_log = false;
    // v1's snapshot is its 24-byte header and a body whose length the header holds in 32 bits (v1.0.80
    // src/store/journal.cpp): a longer one is not v1's. Its log and its notes file have no bound in v1.
    V1ReadBounds snap_bounds;
    snap_bounds.max_bytes = kV1SnapshotHeaderBytes + std::uint64_t{0xffffffffu};
    if (const Status st = v1.read_file("store/snapshot", snap, has_snap, V1Growth::Replaced, snap_bounds); !st.ok()) return st;
    if (const Status st = v1.read_file("store/log", log, has_log, V1Growth::Appends); !st.ok()) return st;
    // v1 makes the log before its first snapshot and never removes it; without it, it does not start (v1.0.80
    // src/store/journal.cpp:168). What was written since the snapshot is in it: this is half a copy.
    if (has_snap && !has_log) {
        return Status::Refused("import: " + std::string(kind) + ": v1's store/snapshot is there and its store/log is not: v1 "
                               "itself does not open such a store",
                               "restore v1's store directory whole, from v1's own or a backup");
    }
    if (const Status st = parse_v1_store_bytes(bytes_of(snap), has_snap, bytes_of(log), has_log, out); !st.ok()) {
        return refused(kind, "v1's session store", st);
    }
    for (auto it = out.sessions.begin(); it != out.sessions.end();) {
        if (it->first != 0 && !it->second.info.ai_name.empty()) {
            ++it;
            continue;
        }
        out.of_no_ai[it->first] = all_of(out, it->first, it->second);
        it = out.sessions.erase(it);
    }
    v1.keep_session_store(std::make_shared<const V1StoreState>(out));
    return Status::Ok();
}

Status read_v1_notes(V1Source& v1, std::string_view kind, V1NotesState& out) {
    out = V1NotesState{};
    std::string text;
    bool exists = false;
    if (const Status st = v1.read_file("notes/notes", text, exists); !st.ok()) return st;
    if (!exists) return Status::Ok();
    if (const Status st = parse_v1_notes_text(text, out); !st.ok()) return refused(kind, "v1's notes/notes", st);
    out.present = true;
    return Status::Ok();
}

Status read_v1_roster(V1Source& v1, std::string_view kind, V1Registry& out, bool& present) {
    out = V1Registry{};
    present = false;
    std::string accounts, ais;
    bool has_accounts = false, has_ais = false;
    if (const Status st = v1.read_file("nexus-config/accounts.json", accounts, has_accounts); !st.ok()) return st;
    if (const Status st = v1.read_file("nexus-config/ais.json", ais, has_ais); !st.ok()) return st;
    if (!has_ais) {
        // Its name before the rename, as the roster kind takes it (importer_roster.cpp kOldAisRel).
        if (const Status st = v1.read_file("nexus-config/friends.json", ais, has_ais); !st.ok()) return st;
    }
    if (!has_accounts && !has_ais) return Status::Ok();
    if (!has_accounts || !has_ais) {
        return Status::Refused("import: " + std::string(kind) + ": v1 has one roster file without the other");
    }
    if (const Status st = parse_v1_accounts_json(accounts, out); !st.ok()) return refused(kind, "accounts.json", st);
    if (const Status st = parse_v1_ais_json(ais, out); !st.ok()) return refused(kind, "ais.json", st);
    present = true;
    return Status::Ok();
}

std::string v1_server_id(std::string_view epoch) {
    std::string hex = sha256_hex_str("nexus v1 server\n" + std::string(epoch)).substr(0, 32);
    hex[12] = '8';
    const char* digits = "0123456789abcdef";
    const auto nibble = [&](char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); };
    hex[16] = digits[(nibble(hex[16]) & 0x3u) | 0x8u];
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" +
           hex.substr(20, 12);
}

Status v2_server_of(const store::Store& st, std::string& out) {
    out.clear();
    const auto rec = st.get("bus.meta", "state");
    if (!rec) return Status::Ok();
    bus::BusState meta;
    if (const auto ds = bus::decode_meta(std::string(rec->value.begin(), rec->value.end()), meta); !ds.ok) {
        return Status::Corrupt("the v2 store's bus registry does not decode: " + ds.message);
    }
    out = meta.server_guid;
    return Status::Ok();
}

Status open_v2_store(ImportSink& v2, std::string_view kind, std::shared_ptr<store::Store>& out) {
    out = v2.kept_store();
    if (out) return Status::Ok();
    std::vector<std::string> names;
    if (const auto ls = v2.fs().list(v2.root(), names); !ls.is_ok()) {
        return Status::IoError("import: " + std::string(kind) + ": " + v2.root() + " did not list: " + ls.message());
    }
    store::OpenOptions opts;
    opts.create_if_missing = std::find(names.begin(), names.end(), "store") == names.end();
    opts.auto_compact_bytes = 0;  // run_import ends with one snapshot; one for every few MiB would write the store anew each time
    std::unique_ptr<store::Store> made;
    store::RecoveryReport found;
    if (const auto os = store::Store::open(v2.fs(), v2.root() + "/store", opts, made, &found); !os.is_ok()) {
        return Status::IoError("import: " + std::string(kind) + ": the v2 store did not open: " + os.message());
    }
    if (!found.notice.empty()) {
        return Status::IoError("import: " + std::string(kind) + ": the v2 store lost saved changes (" + found.notice + ")");
    }
    out = std::move(made);
    v2.keep_store(out);
    return Status::Ok();
}

std::string mint_v1_server_id() {
    std::random_device random;
    std::uniform_int_distribution<std::uint32_t> word;
    std::string hex;
    for (int i = 0; i < 4; ++i) {
        const std::uint32_t bits = word(random);
        for (int shift = 28; shift >= 0; shift -= 4) hex += "0123456789abcdef"[(bits >> shift) & 15u];
    }
    hex[12] = '4';
    const char* digits = "0123456789abcdef";
    const auto nibble = [](char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); };
    hex[16] = digits[(nibble(hex[16]) & 0x3u) | 0x8u];
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" +
           hex.substr(20, 12);
}

std::string v1_native_id(std::string_view prompt) {
    const std::string_view line = prompt.substr(0, prompt.find('\n'));
    const auto open = line.rfind(" (id nx-");
    if (line.substr(0, 19) != "Nexus message from " || open == line.npos || open < 19 || line.back() != ')') return {};
    return std::string(line.substr(open + 5, line.size() - open - 6));
}

bool v1_off_duty(const V1StoreState& store, const std::string& ai) {
    const auto it = store.latest_presence.find(ai);
    return it != store.latest_presence.end() && it->second.duty == 2;
}

std::uint64_t v1_applied(const V1StoreState& store, const std::string& key) {
    const auto it = store.raw_applied.find(key);
    return it == store.raw_applied.end() ? 0 : it->second;
}

Status v1_others_can_write(const V1Source& v1, const std::string& rel, std::string& why) {
    why.clear();
#if !defined(_WIN32)
    struct stat st {};
    if (::fstatat(v1.root_fd(), rel.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        return errno == ENOENT || errno == ENOTDIR ? Status::Ok() : Status::IoError("import: lstat " + rel + ": " + std::strerror(errno));
    }
    if (!S_ISLNK(st.st_mode) && ((st.st_mode & 0022) != 0 || st.st_uid != ::geteuid())) {
        why = "another login could write it, so v1 does not read it";
    }
#else
    (void)v1, (void)rel;
#endif
    return Status::Ok();
}

std::string v2_instance(std::string_view v1_instance) {
    return v1_instance.empty() ? std::string("local") : std::string(v1_instance);
}

std::size_t v1_context_start(const std::vector<V1Entry>& entries) noexcept {
    for (std::size_t i = entries.size(); i > 0; --i) {
        if (entries[i - 1].kind == kV1ContextBoundary) return i;
    }
    return 0;
}

std::string v1_tab(std::uint64_t id, const V1SessionInfo& info) {
    std::string name = info.name.empty() ? info.harness_name : info.name;
    for (char& c : name) c = static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    return "session " + std::to_string(id) + " of " + info.ai_name + (name.empty() ? "" : " (\"" + name + "\")");
}

}  // namespace nexus::app::migration
