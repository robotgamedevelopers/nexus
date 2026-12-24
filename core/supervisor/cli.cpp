// nexus core CLI: boot verbs (origin-guarded install) plus locked recovery subcommands (`status`, `logs`, `rollback`,
// `last-good`, `shun`) usable both inside the bare rescue PTY shell and over ssh.
#include "supervisor/control_timeout.h"
#include "supervisor/supervisor.h"

#include <algorithm>
#include <cerrno>
#include <array>
#include "crypto/crypto.h"
#include "crypto/pq_sign.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#endif

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "record/record.h"

namespace nexus::core::supervisor {

namespace {

enum class PathPresence { absent, regular_file, symlink_or_reparse, other_entry, stat_error };

#if defined(_WIN32)
bool widen_cli_utf8(const std::string& s, std::wstring& out) {
    out.clear();
    if (s.find('\0') != std::string::npos) return false;
    if (s.empty()) return true;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<std::size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), &out[0], n) == n;
}
#endif

PathPresence inspect_path_presence(const std::string& path, int* out_os_err = nullptr) {
    if (out_os_err) *out_os_err = 0;
    if (path.empty() || path.find('\0') != std::string::npos) return PathPresence::stat_error;
#if !defined(_WIN32)
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        const int e = errno;
        if (out_os_err) *out_os_err = e;
        return (e == ENOENT) ? PathPresence::absent : PathPresence::stat_error;
    }
    if (S_ISLNK(st.st_mode)) return PathPresence::symlink_or_reparse;
    if (S_ISREG(st.st_mode)) return PathPresence::regular_file;
    return PathPresence::other_entry;
#else
    std::wstring wpath;
    if (!widen_cli_utf8(path, wpath)) return PathPresence::stat_error;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &fad)) {
        const DWORD err = GetLastError();
        if (out_os_err) *out_os_err = static_cast<int>(err);
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return PathPresence::absent;
        return PathPresence::stat_error;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return PathPresence::symlink_or_reparse;
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return PathPresence::other_entry;
    return PathPresence::regular_file;
#endif
}

std::string read_link_id(const std::string& root, const char* name) { std::string text; if (!platform::read_file(root + "/" + name, 128, text).ok()) return "(none)";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text.empty() ? "(none)" : text; }

bool file_present(const std::string& path) { return inspect_path_presence(path) != PathPresence::absent; }

std::string boot_build_state(const std::string& root, const std::string& id) { if (id.empty() || id == "(none)") return "none";
    const std::string dir = root + "/cores/" + id;
    return file_present(dir + "/refused") ? "refused" : (file_present(dir + "/good") ? "good" : (file_present(dir + "/tried") ? "tried" : "unstarted")); }

int cli_err(std::FILE* err, const char* what, const Status& s) { std::fprintf(err, "%s (%s)\n", what, s.what.c_str()); return 1; }

// One update: record::update itself waits for a held record.lock until its own 500 ms steady-clock deadline, so that
// is the verb's whole wait. (The retries this once had predate that wait; on top of it they made 50 x 500 ms.)
Status update_record_locked(const std::string& root, const std::function<Status(record::CoreRecord&)>& fn) { platform::EmergencyFdReserve reserve; (void)reserve.reserve(8);
    record::WriteOptions wopts; wopts.fd_reserve = &reserve; return record::update(root, fn, wopts); }


Status ensure_parent_dirs(const std::string& path) { for (std::size_t i = 1; i < path.size(); ++i) { if (path[i] != '/' && path[i] != '\\') continue;
        if (i == 2 && path[1] == ':') continue;
        const std::string sub = path.substr(0, i);
        if (!platform::directory_exists(sub)) { if (Status s = platform::durable_make_directory(sub); !s.ok()) return s; } }
    return Status{}; }

// Send a request and print its answer. An unavailable endpoint (-1) says nothing about root ownership.
int via_daemon(const std::string& root, const std::string& request, std::FILE* out, std::FILE* err) {
    std::string reply;
    const Status s = control_request(root, request, reply);
    if (s.code == Code::not_found || s.code == Code::too_long) {
        return -1;
    }
    if (!s.ok()) {
        return cli_err(err, "nexus core: the running daemon did not answer", s);
    }
    const bool ok = reply.rfind("ok", 0) == 0;
    std::fprintf(ok ? out : err, "%s\n", reply.c_str());
    return ok ? 0 : 1;
}

int offline_lock_error(std::FILE* err, const char* command, const Status& s) {
    if (s.code == Code::busy) {
        std::fprintf(err, "%s: supervisor lock is held; control unavailable\n", command);
        return 1;
    }
    return cli_err(err, command, s);
}

// Acquire the same lock as core run, before opening any record write transaction.
int lock_offline(const std::string& root, platform::Lock& lock, const char* command, std::FILE* err) {
    const Status s = platform::Lock::try_acquire(root + "/supervisor.lock", lock);
    return s.ok() ? 0 : offline_lock_error(err, command, s);
}

// Queues a swap for the daemon's next start (<root>/swap.next): it goes through the check and probation then.
int queue_swap(const std::string& root, const std::string& id, std::FILE* out, std::FILE* err) {
    const std::string text = id + "\n";
    if (Status s = platform::durable_replace(root + "/swap.next", text.data(), text.size()); !s.ok()) {
        return cli_err(err, "nexus core swap: queue", s);
    }
    std::fprintf(out, "core is not running: the swap to %s starts when it does (check, then probation)\n", id.c_str());
    return 0;
}

// A live daemon owns both the reset and the subsequent reload. An offline reset keeps ownership through the write.
int cmd_reset_record(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) {
        std::fprintf(err, "usage: core reset-record ROOT\n");
        return 2;
    }
    const std::string& root = args[1];
    if (const int rc = via_daemon(root, "reset-record", out, err); rc >= 0) return rc;
    platform::Lock lock;
    if (const int rc = lock_offline(root, lock, "nexus core reset-record", err); rc != 0) return rc;
    std::vector<std::string> kept;
    if (Status s = record::reset_storage(root, kept); !s.ok()) {
        return cli_err(err, "nexus core reset-record", s);
    }
    for (const std::string& k : kept) {
        std::fprintf(out, "kept %s\n", k.c_str());
    }
    std::fprintf(out, "the record is reset: no last_good; place an application (core place-app)\n");
    return 0;
}

int cmd_swap(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 3) {
        std::fprintf(err, "usage: core swap ROOT BUILD_ID\n");
        return 2;
    }
    const std::string& root = args[1];
    const std::string& id = args[2];
    if (!valid_build_id(id) || !FileRecordStore(root).is_placed(id)) {
        std::fprintf(err, "nexus core swap: build '%s' is not placed under %s/apps/\n", id.c_str(), root.c_str());
        return 1;
    }
    if (const int rc = via_daemon(root, "swap " + id, out, err); rc >= 0) return rc;
    platform::Lock lock;
    if (const int rc = lock_offline(root, lock, "nexus core swap", err); rc != 0) return rc;
    return queue_swap(root, id, out, err);
}

bool parse_u64_cli(const std::string& s, std::uint64_t& out) { if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false; errno = 0; char* end = nullptr; unsigned long long v = std::strtoull(s.c_str(), &end, 10); if (errno == ERANGE || end == nullptr || *end != '\0') return false; out = static_cast<std::uint64_t>(v); return true; }
int cmd_status(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) { if (args.size() != 2) { std::fprintf(err, "usage: core status ROOT\n"); return 2; }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) { std::fprintf(err, "nexus core status: root '%s' not found\n", root.c_str()); return 1; }
    record::CoreRecord rec; record::LoadInfo linfo;
    record::StorageStatus st; (void)record::inspect_storage(root, st);
    std::string live;
    const bool control_up = control_request_timeout(root, "status", live, kControlStatusTimeoutMs).ok();
    bool daemon_up = control_up;
    if (!daemon_up) {
        // Fall back to supervisor.lock when the control channel is unreachable (e.g., Unix socket path
        // > sun_path limit or a Windows named pipe that could not be opened).
        const std::string lock_path = root + "/supervisor.lock";
        std::string probe_bytes;
        if (platform::read_file(lock_path, 0, probe_bytes).code != platform::Code::not_found) {
            platform::Lock probe_lock;
            if (platform::Lock::try_acquire(lock_path, probe_lock).code == platform::Code::busy) {
                daemon_up = true;
            }
        }
    }
    if (Status rs = record::load_snapshot(root, rec, &linfo, true); !rs.ok()) {
        std::fprintf(err, "nexus core status: record unreadable (%s): slot a %s, slot b %s; `core reset-record %s` moves it aside\n",
                     rs.what.c_str(), st.slot_kind[0].c_str(), st.slot_kind[1].c_str(), root.c_str());
        std::fprintf(out, "daemon=%s\n", control_up ? live.c_str() : (daemon_up ? "(running; control unavailable)" : "(not running)"));
        return 1;
    }
    const std::string cur = read_link_id(root, "current"), fb = read_link_id(root, "fallback");
    const std::string app_phase = resolve_status_phase(
        daemon_up, live, !rec.last_good.id.empty(), rec.probation.active, !rec.rescue_reason.empty());
    std::fprintf(out, "root=%s\nboot.current=%s (%s)\nboot.fallback=%s (%s)\nstorage.slots=%s active_slot=%d generation=%llu ballast_bytes=%llu\napp.phase=%s\napp.last_good=%s\n",
                 root.c_str(), cur.c_str(), boot_build_state(root, cur).c_str(), fb.c_str(), boot_build_state(root, fb).c_str(),
                 st.slots_present ? "ready" : "none", st.active_slot, static_cast<unsigned long long>(st.generation),
                 static_cast<unsigned long long>(st.ballast_size), app_phase.c_str(), rec.last_good.id.empty() ? "(none)" : rec.last_good.id.c_str());
    std::fprintf(out, "storage.slot_a=%s/%llu storage.slot_b=%s/%llu\n", st.slot_kind[0].c_str(), static_cast<unsigned long long>(st.slot_generation[0]),
                 st.slot_kind[1].c_str(), static_cast<unsigned long long>(st.slot_generation[1]));
    std::fprintf(out, "app.good_ring="); if (rec.good_ring.empty()) std::fprintf(out, "(empty)");
    for (std::size_t i = 0; i < rec.good_ring.size(); ++i) std::fprintf(out, "%s%s", i == 0 ? "" : ",", rec.good_ring[i].id.c_str());
    std::fprintf(out, "\napp.probation=%s\n", rec.probation.active ? rec.probation.candidate.id.c_str() : "(none)");
    if (!rec.rescue_reason.empty())
        std::fprintf(out, "app.rescue_build=%s\napp.rescue_reason=%s\n", rec.rescue_build.empty() ? "(none)" : rec.rescue_build.c_str(), rec.rescue_reason.c_str());
    std::fprintf(out, "app.shun_count=%zu\n", rec.shun.size());
    for (const auto& s : rec.shun) std::fprintf(out, "  shun %s: %s\n", s.id.c_str(), s.reason.c_str());
    std::fprintf(out, "app.held=%zu handover_bytes=%zu next_frame_seq=%llu\n", rec.held_processes.size(), rec.handover.size(), static_cast<unsigned long long>(rec.next_frame_seq));
    // What the running daemon says now (the lines above are the record on disk).
    std::fprintf(out, "daemon=%s\n", control_up ? live.c_str() : (daemon_up ? "(running; control unavailable)" : "(not running)"));
    return 0; }

int cmd_logs(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2 || args.size() > 3) { std::fprintf(err, "usage: core logs ROOT [LINES]\n"); return 2; }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) { std::fprintf(err, "nexus core logs: root '%s' not found\n", root.c_str()); return 1; }
    std::size_t want_lines = 100;
    if (args.size() == 3) { char* end = nullptr; long n = std::strtol(args[2].c_str(), &end, 10);
        if (end == args[2].c_str() || *end != '\0' || n <= 0 || n > 10000) { std::fprintf(err, "nexus core logs: invalid line count '%s'\n", args[2].c_str()); return 2; }
        want_lines = static_cast<std::size_t>(n); } std::string log_text;
    Status ls = platform::read_file_tail(root + "/boot.log", std::size_t(4) << 20, log_text);
    if (ls.ok() && !log_text.empty()) { std::vector<std::string> lines;
        for (std::size_t pos = 0; pos < log_text.size();) { std::size_t nl = log_text.find('\n', pos);
            lines.push_back(nl == std::string::npos ? log_text.substr(pos) : log_text.substr(pos, nl - pos));
            if (nl == std::string::npos) break;
            pos = nl + 1; } for (std::size_t i = lines.size() > want_lines ? lines.size() - want_lines : 0; i < lines.size(); ++i) std::fprintf(out, "%s\n", lines[i].c_str());
    } else std::fprintf(out, "(no boot.log yet)\n");
    record::CoreRecord rec;
    if (record::load_snapshot(root, rec, nullptr, true).ok()) {
        if (!rec.rescue_reason.empty()) std::fprintf(out, "rescue_reason: %s (%s)\n", rec.rescue_reason.c_str(), rec.rescue_build.empty() ? "-" : rec.rescue_build.c_str());
        for (const auto& s : rec.shun) std::fprintf(out, "shun: %s (%s)\n", s.id.c_str(), s.reason.c_str()); }
    std::vector<std::string> cores;
    if (platform::list_directory(root + "/cores", cores).ok()) { for (const auto& cid : cores) { std::string ref;
            if (platform::read_file(root + "/cores/" + cid + "/refused", 1024, ref).ok()) { while (!ref.empty() && ref.back() == '\n') ref.pop_back();
                std::fprintf(out, "core_refused %s: %s\n", cid.c_str(), ref.c_str()); } } } return 0; }

int cmd_rollback(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2 || args.size() > 3) { std::fprintf(err, "usage: core rollback ROOT [BUILD_ID]\n"); return 2; }
    const std::string& root = args[1];
    FileRecordStore fs_store(root);
    const std::string req_target = args.size() == 3 ? args[2] : std::string();
    if (const int rc = via_daemon(root, "rollback" + (req_target.empty() ? std::string() : " " + req_target), out, err); rc >= 0) {
        return rc;
    }
    platform::Lock lock;
    if (const int rc = lock_offline(root, lock, "nexus core rollback", err); rc != 0) return rc;
    ManifestInfo mf{};
    if (!req_target.empty()) { if (!valid_build_id(req_target) || !fs_store.is_placed(req_target)) {
            std::fprintf(err, "nexus core rollback: build '%s' not placed under %s/apps/\n", req_target.c_str(), root.c_str());
            return 1; } Status vs = fs_store.read_manifest_info(req_target, mf);
        if (!vs.ok() || !(vs = fs_store.verify_placed_package(req_target, default_verifier())).ok()) return cli_err(err, "nexus core rollback: verification failed", vs); }
    std::string chosen;
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) -> Status { chosen = req_target;
        Status st;
        if (chosen.empty()) { if (rec.probation.active && !rec.last_good.id.empty()) { st = record::rollback_probation(rec, "cli rollback", 0);
                if (st.ok()) chosen = rec.last_good.id;
            } else if (rec.good_ring.size() >= 2 && rec.good_ring[0].id == rec.last_good.id) { chosen = rec.good_ring[1].id;
                if (!fs_store.is_placed(chosen)) { chosen.clear(); return {Code::not_found, 0, "target build missing on disk"}; }
                st = record::step_back_good_ring(rec, "cli rollback", 0);
            } else if (!rec.good_ring.empty()) chosen = rec.good_ring[0].id;
            else chosen = rec.last_good.id;
        } else { if (rec.probation.active) (void)record::rollback_probation(rec, "cli rollback superseded", 0);
            (void)record::unshun_build(rec, chosen);
            st = record::set_last_good(rec, {chosen, root + "/apps/" + chosen, mf.schema.major, mf.schema.minor, 0, 0}); }
        if (!st.ok() || chosen.empty()) return !st.ok() ? st : Status{Code::not_found, 0, "empty good_ring"};
        rec.rescue_build.clear(); rec.rescue_reason.clear();
        return Status{};
    });
    if (s.ok() && !chosen.empty()) { std::fprintf(out, "rolled back to %s\n", chosen.c_str()); return 0; }
    if (req_target.empty()) { const std::string fb = read_link_id(root, "fallback");
        if (fb != "(none)" && boot_build_state(root, fb) == "good" && read_link_id(root, "current") != fb) {
            Status bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1);
            if (!bs.ok() && platform::is_no_space(bs)) { bool rel = false;
                if (record::release_ballast(root, &rel).ok() && rel) bs = platform::durable_replace(root + "/current", (fb + "\n").data(), fb.size() + 1); }
            if (bs.ok()) { std::fprintf(out, "rolled back boot current to fallback %s\n", fb.c_str()); return 0; } } }
    return cli_err(err, "nexus core rollback: no usable rollback target", s); }

int cmd_last_good(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) { std::fprintf(err, "usage: core last-good ROOT\n"); return 2; }
    const std::string& root = args[1];
    if (const int rc = via_daemon(root, "last-good", out, err); rc >= 0) {
        return rc;
    }
    platform::Lock lock;
    if (const int rc = lock_offline(root, lock, "nexus core last-good", err); rc != 0) return rc;
    FileRecordStore fs_store(root);
    std::string chosen;
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) -> Status { chosen.clear();
        auto usable = [&](const std::string& id) {
            return !id.empty() && !record::is_shunned(rec, id) && fs_store.is_placed(id) && fs_store.verify_placed_package(id, default_verifier()).ok(); };
        if (usable(rec.last_good.id)) chosen = rec.last_good.id;
        else for (const auto& g : rec.good_ring) if (usable(g.id)) { chosen = g.id; break; }
        if (chosen.empty()) return {Code::not_found, 0, "no verified usable build in good_ring"};
        if (rec.probation.active) (void)record::rollback_probation(rec, "cli last-good recovery", 0);
        rec.rescue_build.clear(); rec.rescue_reason.clear();
        if (rec.last_good.id != chosen) { ManifestInfo mf{}; (void)fs_store.read_manifest_info(chosen, mf);
            return record::set_last_good(rec, {chosen, root + "/apps/" + chosen, mf.schema.major, mf.schema.minor, 0, 0}); } return Status{};
    });
    if (!s.ok()) return cli_err(err, "nexus core last-good", s);
    std::fprintf(out, "last_good=%s\n", chosen.c_str());
    return 0; }

int cmd_shun(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() < 2) { std::fprintf(err, "usage: core shun ROOT [list | clear BUILD_ID | BUILD_ID [REASON]]\n"); return 2; }
    const std::string& root = args[1];
    if (args.size() == 2 || (args.size() == 3 && args[2] == "list")) { record::CoreRecord rec;
        Status s = record::load(root, rec, nullptr, true);
        if (!s.ok()) return cli_err(err, "nexus core shun: load failed", s);
        if (rec.shun.empty()) { std::fprintf(out, "(none)\n"); return 0; }
        for (const auto& e : rec.shun) std::fprintf(out, "%s %s\n", e.id.c_str(), e.reason.c_str());
        return 0; } if (args[2] == "clear") { if (args.size() != 4) { std::fprintf(err, "usage: core shun ROOT clear BUILD_ID\n"); return 2; }
        if (const int rc = via_daemon(root, "unshun " + args[3], out, err); rc >= 0) {
            return rc;
        }
        platform::Lock lock;
        if (const int rc = lock_offline(root, lock, "nexus core shun clear", err); rc != 0) return rc;
        Status s = update_record_locked(root, [&](record::CoreRecord& rec) { return record::unshun_build(rec, args[3]); });
        if (!s.ok()) return cli_err(err, "nexus core shun clear", s);
        std::fprintf(out, "unshunned %s\n", args[3].c_str());
        return 0; } const std::string& id = args[2];
    if (!valid_build_id(id)) { std::fprintf(err, "nexus core shun: invalid build id '%s'\n", id.c_str()); return 2; }
    std::string reason = args.size() >= 4 ? args[3] : "cli shun";
    for (std::size_t i = 4; i < args.size(); ++i) reason += " " + args[i];
    if (const int rc = via_daemon(root, "shun " + id + " " + reason, out, err); rc >= 0) {
        return rc;
    }
    if (Status s = platform::durable_make_directory(root); !s.ok()) return cli_err(err, "nexus core shun", s);
    platform::Lock lock;
    if (const int rc = lock_offline(root, lock, "nexus core shun", err); rc != 0) return rc;
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) {
        if (rec.probation.active && rec.probation.candidate.id == id) return record::rollback_probation(rec, reason, 0);
        if (rec.last_good.id == id) return record::step_back_good_ring(rec, reason, 0);
        return record::shun_build(rec, id, reason, 0);
    });
    if (!s.ok()) return cli_err(err, "nexus core shun", s);
    std::fprintf(out, "shunned %s\n", id.c_str());
    return 0; }

Status sign_with_seeds(const std::string& root, const std::string& spec, AppPackage& pkg) {
    (void)root;
    const std::size_t c1 = spec.find(':'), c2 = c1 == std::string::npos ? std::string::npos : spec.find(':', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos || c1 == 0) return {Code::invalid, 0, "sign-seeds expects KEY_ID:ED32_HEX:PQ32_HEX"};
    const std::string key_id = spec.substr(0, c1);
    if (!crypto::valid_key_id(key_id)) return {Code::invalid, 0, "sign-seeds: invalid key_id"};
    crypto::Bytes ed_b, pq_b, pq_pk, pq_sk;
    std::array<std::uint8_t, 32> ed_seed{}, pq_seed{};
    std::array<std::uint8_t, crypto::kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> ed_sk{};
    struct WipeGuard {
        crypto::Bytes &eb, &pb, &psk;
        std::array<std::uint8_t, 32> &es, &ps;
        std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> &esk;
        ~WipeGuard() {
            crypto::wipe_bytes(eb.data(), eb.size());
            crypto::wipe_bytes(pb.data(), pb.size());
            crypto::wipe_bytes(psk.data(), psk.size());
            crypto::wipe_bytes(es.data(), es.size());
            crypto::wipe_bytes(ps.data(), ps.size());
            crypto::wipe_bytes(esk.data(), esk.size());
        }
    } wipe{ed_b, pq_b, pq_sk, ed_seed, pq_seed, ed_sk};
    if (!crypto::hex_to_bytes(spec.substr(c1 + 1, c2 - c1 - 1), ed_b) || ed_b.size() != 32 ||
        !crypto::hex_to_bytes(spec.substr(c2 + 1), pq_b) || pq_b.size() != 32) {
        return {Code::invalid, 0, "sign-seeds requires 32-byte hex seeds"};
    }
    std::memcpy(ed_seed.data(), ed_b.data(), 32);
    std::memcpy(pq_seed.data(), pq_b.data(), 32);
    crypto::ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    if (Status s = crypto::mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk); !s.ok()) return s;
    // Never trust-on-first-use: root/trusted_keys must be explicitly pinned via `core trust-key` or `core install --trusted-keys`.
    const std::string hash = hash_package(pkg);
    const auto sh = crypto::sha256(pkg.server_bytes);
    const auto wh = crypto::sha256(pkg.window_bytes);
    const auto payload = crypto::build_app_signing_payload(hash, pkg.schema.major, pkg.schema.minor, pkg.min_readable_state_epoch, pkg.current_state_epoch, sh, wh);
    return crypto::sign_app_signature(key_id, payload, ed_sk, pq_sk, pkg.signature);
}

std::string trim_ascii_cli(std::string v) {
    while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
    std::size_t i = 0;
    while (i < v.size() && (v[i] == '\n' || v[i] == '\r' || v[i] == ' ' || v[i] == '\t')) ++i;
    return v.substr(i);
}

std::string sha256_hex_str(const std::string& data) {
    const auto h = crypto::sha256(std::string_view(data));
    return crypto::bytes_to_hex(h.data(), h.size());
}

bool is_symlink_path(const std::string& path) {
    return inspect_path_presence(path) == PathPresence::symlink_or_reparse;
}

Status require_trusted_keys_pinned(const std::string& root, const char* hint) {
    const std::string dst = root + "/trusted_keys";
    int os_err = 0;
    switch (inspect_path_presence(dst, &os_err)) {
        case PathPresence::absent:
            return {Code::not_found, 0, "trusted_keys missing at " + dst + "; " + hint};
        case PathPresence::symlink_or_reparse:
            return {Code::invalid, 0, "refusing symlinked trusted_keys at " + dst};
        case PathPresence::other_entry:
            return {Code::invalid, 0, "refusing non-regular trusted_keys at " + dst};
        case PathPresence::stat_error:
            return {Code::os, os_err, "cannot inspect trusted_keys at " + dst};
        case PathPresence::regular_file:
            return Status{};
    }
    return Status{};
}

Status append_audit_line_durable(const std::string& path, const std::string& line) {
#if !defined(_WIN32)
    int flags = O_WRONLY | O_CREAT | O_APPEND;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path.c_str(), flags, 0600);
    if (fd < 0) return {Code::os, errno, "open audit log " + path + ": " + std::strerror(errno)};
    struct stat fst{};
    if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
        const int e = errno;
        (void)::close(fd);
        return {Code::invalid, e, "refusing non-regular audit log " + path};
    }
    const char* p = line.data();
    std::size_t rem = line.size();
    while (rem > 0) {
        const ssize_t n = ::write(fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            (void)::close(fd);
            return {Code::os, e, "write audit log " + path + ": " + std::strerror(e)};
        }
        p += static_cast<std::size_t>(n);
        rem -= static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) {
        const int e = errno;
        (void)::close(fd);
        return {Code::os, e, "fsync audit log " + path + ": " + std::strerror(e)};
    }
    if (::close(fd) != 0) return {Code::os, errno, "close audit log " + path + ": " + std::strerror(errno)};
    return Status{};
#else
    std::wstring wpath;
    if (!widen_cli_utf8(path, wpath)) return {Code::invalid, 0, "invalid audit log path " + path};
    HANDLE h = CreateFileW(wpath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {Code::os, static_cast<int>(GetLastError()), "open audit log " + path};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h) != FILE_TYPE_DISK || GetFileInformationByHandle(h, &info) == 0 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        CloseHandle(h);
        return {Code::invalid, 0, "refusing non-regular audit log " + path};
    }
    const char* p = line.data();
    std::size_t rem = line.size();
    while (rem > 0) {
        const DWORD chunk = static_cast<DWORD>(rem > 0x40000000u ? 0x40000000u : rem);
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written == 0) {
            const int e = static_cast<int>(GetLastError());
            CloseHandle(h);
            return {Code::os, e, "write audit log " + path};
        }
        p += written;
        rem -= written;
    }
    if (!FlushFileBuffers(h)) {
        const int e = static_cast<int>(GetLastError());
        CloseHandle(h);
        return {Code::os, e, "flush audit log " + path};
    }
    if (!CloseHandle(h)) {
        return {Code::os, static_cast<int>(GetLastError()), "close audit log " + path};
    }
    return Status{};
#endif
}

Status write_key_file_safe(const std::string& path, const std::string& data, bool force, unsigned mode) {
    if (is_symlink_path(path)) {
        return {Code::invalid, 0, "refusing symlinked key file " + path};
    }
    if (force) {
        if (Status s = platform::durable_replace(path, data.data(), data.size()); !s.ok()) return s;
#if !defined(_WIN32)
        if (::chmod(path.c_str(), static_cast<mode_t>(mode)) != 0) {
            return {Code::os, errno, "chmod " + path + ": " + std::strerror(errno)};
        }
#else
        (void)mode;
#endif
        return Status{};
    }
#if !defined(_WIN32)
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path.c_str(), flags, static_cast<mode_t>(mode));
    if (fd < 0) {
        if (errno == EEXIST || errno == ELOOP) {
            return {Code::exists, errno, "refusing to overwrite existing key file " + path + "; pass --force to overwrite"};
        }
        return {Code::os, errno, "create key file " + path + ": " + std::strerror(errno)};
    }
    const char* p = data.data();
    std::size_t rem = data.size();
    while (rem > 0) {
        const ssize_t n = ::write(fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            (void)::close(fd);
            return {Code::os, e, "write key file " + path + ": " + std::strerror(e)};
        }
        p += static_cast<std::size_t>(n);
        rem -= static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) {
        const int e = errno;
        (void)::close(fd);
        return {Code::os, e, "fsync key file " + path + ": " + std::strerror(e)};
    }
    if (::close(fd) != 0) return {Code::os, errno, "close key file " + path + ": " + std::strerror(errno)};
    return Status{};
#else
    (void)mode;
    if (file_present(path)) {
        return {Code::exists, 0, "refusing to overwrite existing key file " + path + "; pass --force to overwrite"};
    }
    return platform::durable_replace(path, data.data(), data.size());
#endif
}

Status check_trusted_keys_file(const std::string& root, const std::string& key_file, bool allow_replace,
                               std::string& out_text, std::string& out_old_text,
                               std::string& out_new_fp, std::string& out_old_fp,
                               bool& out_replacing, std::vector<crypto::TrustedKey>& out_parsed_new) {
    out_text.clear();
    out_old_text.clear();
    out_new_fp.clear();
    out_old_fp.clear();
    out_replacing = false;
    out_parsed_new.clear();
    if (root.empty() || key_file.empty()) return {Code::invalid, 0, "trusted_keys: root and key_file required"};
    if (Status s = platform::read_file(key_file, crypto::kMaxTrustedKeysBytes, out_text); !s.ok()) return s;
    if (Status s = crypto::parse_trusted_keys(out_text, key_file, out_parsed_new); !s.ok()) return s;
    out_new_fp = crypto::trusted_keys_fingerprint_hex(out_parsed_new);
    const std::string dst = root + "/trusted_keys";
    int os_err = 0;
    const PathPresence pres = inspect_path_presence(dst, &os_err);
    if (pres == PathPresence::symlink_or_reparse) {
        return {Code::invalid, 0, "refusing symlinked trusted_keys at " + dst};
    }
    if (pres == PathPresence::other_entry) {
        return {Code::invalid, 0, "refusing non-regular trusted_keys at " + dst};
    }
    if (pres == PathPresence::stat_error) {
        return {Code::os, os_err, "cannot inspect trusted_keys at " + dst};
    }
    if (pres == PathPresence::regular_file) {
        if (Status s = platform::read_file(dst, crypto::kMaxTrustedKeysBytes, out_old_text); !s.ok()) {
            if (!allow_replace) {
                return {Code::exists, s.os_error,
                        "trusted_keys already pinned at " + dst + " (unreadable: " + s.what +
                            "); pass --replace or restore permissions"};
            }
            return {s.code, s.os_error, "cannot read existing trusted_keys at " + dst + " for replace audit: " + s.what};
        }
        std::vector<crypto::TrustedKey> parsed_old;
        if (crypto::parse_trusted_keys(out_old_text, dst, parsed_old).ok()) {
            out_old_fp = crypto::trusted_keys_fingerprint_hex(parsed_old);
        } else {
            out_old_fp = sha256_hex_str(out_old_text);
        }
        if (out_old_text != out_text) {
            if (!allow_replace) {
                return {Code::exists, 0,
                        "trusted_keys already pinned at " + dst + " (old_sha256=" + out_old_fp +
                            "); pass --replace to overwrite existing trust root"};
            }
            const std::string log_path = root + "/trusted_keys.log";
            const PathPresence log_pres = inspect_path_presence(log_path);
            if (log_pres != PathPresence::absent && log_pres != PathPresence::regular_file) {
                return {Code::invalid, 0, "refusing --replace: non-regular audit log at " + log_path};
            }
            out_replacing = true;
        }
    }
    return Status{};
}

// Waits for a held trusted_keys.lock until a 100 ms steady-clock deadline, busy past it. Measured on the clock, not
// counted in sleeps: a 2 ms sleep lasts a whole timer tick on Windows (about 12 to 16 ms), so 50 counted sleeps
// waited about 0.8 s there.
constexpr int kTrustKeyLockWaitMs = 100;

Status acquire_trust_key_lock(const std::string& root, platform::Lock& out_lock) {
    const std::string lock_path = root + "/trusted_keys.lock";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kTrustKeyLockWaitMs);
    for (;;) {
        Status s = platform::Lock::try_acquire(lock_path, out_lock);
        if (s.code != Code::busy || std::chrono::steady_clock::now() >= deadline) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

Status install_trusted_keys_file(const std::string& root, const std::string& key_file, bool allow_replace,
                                 std::FILE* out, std::string* out_fp = nullptr) {
    std::string text, old_text, new_fp, old_fp;
    bool replacing = false;
    std::vector<crypto::TrustedKey> parsed_new;
    if (Status s = check_trusted_keys_file(root, key_file, allow_replace, text, old_text, new_fp, old_fp, replacing, parsed_new); !s.ok()) {
        return s;
    }
    if (Status s = ensure_parent_dirs(root + "/x"); !s.ok()) return s;
    if (Status s = platform::durable_make_directory(root); !s.ok()) return s;
    platform::Lock tk_lock;
    if (Status s = acquire_trust_key_lock(root, tk_lock); !s.ok()) return s;
    if (Status s = check_trusted_keys_file(root, key_file, allow_replace, text, old_text, new_fp, old_fp, replacing, parsed_new); !s.ok()) {
        return s;
    }
    if (out_fp) *out_fp = new_fp;
    const std::string dst = root + "/trusted_keys";
    const std::string log_path = root + "/trusted_keys.log";
    if (replacing) {
        const std::string intent_line =
            "replace-intent old_sha256=" + old_fp + " new_sha256=" + new_fp + "\n";
        if (Status s = append_audit_line_durable(log_path, intent_line); !s.ok()) {
            return {s.code, s.os_error, "refusing --replace: failed to append trusted_keys.log: " + s.what};
        }
        if (Status s = platform::durable_replace(dst, text.data(), text.size()); !s.ok()) {
            const std::string fail_line =
                "replace-failed old_sha256=" + old_fp + " new_sha256=" + new_fp + " (old keys remain pinned)\n";
            (void)append_audit_line_durable(log_path, fail_line);
            return {s.code, s.os_error,
                    "replace trusted_keys failed (old_sha256=" + old_fp + " remains pinned): " + s.what};
        }
        const std::string committed_line =
            "replace-committed old_sha256=" + old_fp + " new_sha256=" + new_fp + "\n";
        const Status commit_st = append_audit_line_durable(log_path, committed_line);
        if (out) {
            std::fprintf(out, "replaced trusted_keys: old_sha256=%s new_sha256=%s\n", old_fp.c_str(), new_fp.c_str());
            if (!commit_st.ok()) {
                std::fprintf(out,
                             "warning: new_sha256=%s IS pinned on disk (replace-intent recorded), "
                             "but replace-committed audit append failed: %s\n",
                             new_fp.c_str(), commit_st.what.c_str());
            }
            std::fprintf(out,
                         "warning: existing signed builds will stop verifying (and last-good recovery will fail) "
                         "until re-signed with the new key; if a build failed and was shunned, also run "
                         "`core shun <ROOT> clear <ID>`\n");
        }
        return Status{};
    }
    return platform::durable_replace(dst, text.data(), text.size());
}

std::string resolve_home_dir() {
    std::string home; (void)(platform::environment_value("HOME", home) || platform::environment_value("USERPROFILE", home)); return home;
}
std::string resolve_core_root(std::string root, const std::string& home) {
    if (root.empty() && (!platform::environment_value("NEXUS_CORE_HOME", root) || root.empty()) && !home.empty()) root = home + "/.nexus/core";
    return root;
}
std::string boot_binary_path(const std::string& root) {
#if defined(_WIN32)
    return root + "/boot.exe";
#else
    return root + "/boot";
#endif
}

// The unified application's package: the library at `app_lib` for both roles and, when `window_module` names one, the
// window role's own module (row 4.3) as its window payload, signed and placed with it (store.cpp place_application).
Status read_window_module(const std::string& window_module, AppPackage& pkg) {
    if (window_module.empty()) { pkg.window_bytes = pkg.server_bytes; return Status{}; }
    if (Status s = platform::read_file(window_module, std::size_t(256) << 20, pkg.window_bytes); !s.ok()) {
        return {s.code, s.os_error, "read window module: " + s.what};
    }
    if (pkg.window_bytes.empty() || pkg.window_bytes == pkg.server_bytes) {
        return {Code::invalid, 0, "place package: the window module is empty or is the application library itself"};
    }
    return Status{};
}

Status prepare_and_verify_app_pkg(const std::string& app_lib, const std::string& window_module, const std::string& app_sig, const std::string& sign_seeds,
                                  SchemaVersion schema, std::uint64_t min_epoch, std::uint64_t cur_epoch,
                                  const std::vector<crypto::TrustedKey>& trusted_keys,
                                  AppPackage& out_pkg, std::string& out_hash) {
    out_pkg = AppPackage{};
    out_hash.clear();
    if (min_epoch > cur_epoch) {
        return {Code::invalid, 0, "place package: min_readable_state_epoch exceeds current_state_epoch"};
    }
    out_pkg.schema = schema;
    out_pkg.min_readable_state_epoch = min_epoch;
    out_pkg.current_state_epoch = cur_epoch;
    out_pkg.signature = app_sig;
    if (Status s = platform::read_file(app_lib, std::size_t(256) << 20, out_pkg.server_bytes); !s.ok()) {
        return {s.code, s.os_error, "read app: " + s.what};
    }
    if (out_pkg.server_bytes.empty()) {
        return {Code::invalid, 0, "place package: empty app binary"};
    }
    if (Status s = read_window_module(window_module, out_pkg); !s.ok()) return s;
    if (!sign_seeds.empty()) {
        if (Status s = sign_with_seeds(std::string(), sign_seeds, out_pkg); !s.ok()) {
            return {s.code, s.os_error, "sign app: " + s.what};
        }
    }
    out_hash = hash_package(out_pkg);
    const auto sh = crypto::sha256(out_pkg.server_bytes);
    const auto wh = crypto::sha256(out_pkg.window_bytes);
    const auto payload = crypto::build_app_signing_payload(
        out_hash, schema.major, schema.minor, min_epoch, cur_epoch, sh, wh);
    return crypto::verify_app_signature(trusted_keys, payload, out_pkg.signature);
}

int place_app_impl(const std::string& root, const std::string& app_lib, const std::string& window_module, const std::string& app_sig, const std::string& sign_seeds,
                   SchemaVersion schema, std::uint64_t min_epoch, std::uint64_t cur_epoch, bool activate, std::string& out_id, std::FILE* err) {
    // Verify pinned trust root and package signature completely in memory BEFORE touching root, locks, or record slots.
    if (Status s = require_trusted_keys_pinned(root, "refusing unsigned/unpinned builds"); !s.ok()) {
        return cli_err(err, "nexus core place-app", s);
    }
    std::vector<crypto::TrustedKey> keys;
    if (Status s = crypto::load_trusted_keys(root, keys); !s.ok()) {
        return cli_err(err, "nexus core place-app", s);
    }
    AppPackage pkg;
    std::string pre_hash;
    if (Status s = prepare_and_verify_app_pkg(app_lib, window_module, app_sig, sign_seeds, schema, min_epoch, cur_epoch, keys, pkg, pre_hash); !s.ok()) {
        return cli_err(err, "nexus core place-app", s);
    }
    if (Status s = platform::durable_make_directory(root); !s.ok()) return cli_err(err, "nexus core place-app: mkdir", s);
    platform::Lock lock;
    const Status ownership = platform::Lock::try_acquire(root + "/supervisor.lock", lock);
    const bool offline = ownership.ok();
    if (!offline) {
        // Live package placement stays available, with any activation routed through control.
        if (ownership.code != Code::busy) return offline_lock_error(err, "nexus core place-app", ownership);
        std::string reply;
        if (!control_request(root, "status", reply).ok() || reply.rfind("ok ", 0) != 0) {
            return offline_lock_error(err, "nexus core place-app", ownership);
        }
    }
    FileRecordStore fs_store(root);
    if (offline) {
        if (Status s = fs_store.init_survival(); !s.ok()) return cli_err(err, "nexus core place-app: init_survival", s);
    }
    if (Status s = place_application(root, fs_store, default_verifier(), pkg, out_id);
    !s.ok()) return cli_err(err, "nexus core place-app", s);
    SupervisorRecord srec;
    if (Status s = fs_store.load(srec); !s.ok()) return cli_err(err, "nexus core place-app: load record", s);
    if (!offline) {
        if (!srec.last_good.empty() && (!activate || srec.last_good == out_id)) return 0;
        if (const int rc = via_daemon(root, "swap " + out_id, err, err); rc >= 0) return rc;
        return offline_lock_error(err, "nexus core place-app", ownership);
    }
    if (srec.last_good.empty()) {
        srec.last_good = out_id;
        srec.good_ring = {out_id};
        if (Status s = fs_store.save(srec); !s.ok()) return cli_err(err, "nexus core place-app: save record", s);
        return 0;
    }
    if (activate && srec.last_good != out_id) {
        return queue_swap(root, out_id, err, err);
    }
    return 0;
}
int service_config_impl(const std::string& root, const std::string& home, std::string svc_kind, std::string svc_path,
                        bool write_default, std::FILE* out, std::FILE* err, bool quiet) {
    if (svc_kind.empty()) {
#if defined(__APPLE__)
        svc_kind = "launchd";
#else
        svc_kind = "systemd";
#endif
    }
    if (svc_kind != "launchd" && svc_kind != "systemd") { std::fprintf(err, "nexus core service-config: kind must be launchd or systemd\n"); return 2; }
    if (write_default && svc_path.empty()) {
        if (home.empty()) { std::fprintf(err, "nexus core service-config: HOME required for --write\n"); return 1; }
        if (svc_kind == "launchd") svc_path = home + "/Library/LaunchAgents/" + boot::launchd_label + ".plist";
        else { std::string xdg; (void)platform::environment_value("XDG_CONFIG_HOME", xdg); svc_path = (xdg.empty() ? home + "/.config" : xdg) + "/systemd/user/" + boot::systemd_unit; }
    }
    std::string text;
    if (Status s = boot::service_text(svc_kind == "launchd" ? boot::Service::launchd : boot::Service::systemd, boot_binary_path(root), root, text);
    !s.ok()) return cli_err(err, "nexus core service-config", s);
    if (svc_path.empty()) { std::fwrite(text.data(), 1, text.size(), out); return 0; }
    if (Status s = ensure_parent_dirs(svc_path); !s.ok()) return cli_err(err, "nexus core service-config: mkdir", s);
    if (Status s = platform::durable_replace(svc_path, text.data(), text.size());
    !s.ok()) return cli_err(err, "nexus core service-config: write", s);
    if (!quiet) std::fprintf(out, "%s\n", svc_path.c_str());
    return 0;
}

int cmd_install(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() == 2 && args[1].rfind("--", 0) != 0) { std::fprintf(err, "usage: core install [ROOT EXECUTABLE | --root DIR ...]\n"); return 2; }
    if (args.size() == 3 && args[1].rfind("--", 0) != 0 && args[2].rfind("--", 0) != 0) {
        RecordHeldTable table(args[1]);
        if (Status s = held::check_live_install_origin(args[1], &table); !s.ok()) { std::fprintf(err, "nexus core install: %s\n", s.what.c_str()); return 1; }
        std::string probe;
        if (Status s = platform::read_file(args[2], 1, probe); !s.ok() && s.code != Code::too_long) return cli_err(err, "nexus core install", s);
        std::string id;
        if (Status s = ensure_parent_dirs(args[1]); !s.ok()) return cli_err(err, "nexus core install", s);
        if (Status s = held::install(args[1], args[2], id, &table); !s.ok()) return cli_err(err, "nexus core install", s);
        std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", id.c_str()); return 0;
    }
    std::string home = resolve_home_dir(), root, exe, app_lib, window_module, app_sig, app_sig_file, sign_seeds, trusted_keys_path, svc_kind, svc_path;
    bool force_boot = false, write_svc = false, replace_keys = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--executable" && next(exe)) {} else if (a == "--app" && next(app_lib)) {}
        else if (a == "--window-module" && next(window_module)) {}
        else if (a == "--signature" && next(app_sig)) {} else if (a == "--signature-file" && next(app_sig_file)) {}
        else if (a == "--sign-seeds" && next(sign_seeds)) {} else if (a == "--trusted-keys" && next(trusted_keys_path)) {}
        else if (a == "--replace") replace_keys = true;
        else if (a == "--install-boot") force_boot = true; else if (a == "--write-service") write_svc = true;
        else if (a == "--service" && i + 2 < args.size()) { svc_kind = args[++i]; svc_path = args[++i]; }
        else { std::fprintf(err, "usage: core install [--root DIR] [--executable EXE] [--install-boot] [--trusted-keys FILE [--replace]] [--app LIB [--window-module FILE]] [--signature SIG|--signature-file FILE|--sign-seeds ID:ED:PQ] [--service launchd|systemd PATH|--write-service]\n"); return 2; }
    }
    if (!svc_kind.empty() && svc_kind != "launchd" && svc_kind != "systemd") {
        std::fprintf(err, "nexus core service-config: kind must be launchd or systemd\n");
        return 2;
    }
    if (write_svc && svc_path.empty() && home.empty()) {
        std::fprintf(err, "nexus core service-config: HOME required for --write\n");
        return 1;
    }
    if (!window_module.empty() && app_lib.empty()) { std::fprintf(err, "nexus core install: --window-module goes with --app\n"); return 2; }
    root = resolve_core_root(root, home);
    if (root.empty()) { std::fprintf(err, "nexus core install: cannot resolve root (set NEXUS_CORE_HOME or --root)\n"); return 1; }
    if (exe.empty()) { if (Status s = platform::self_path(exe); !s.ok()) return cli_err(err, "nexus core install: self_path", s); }
    {
        std::string exe_probe;
        if (Status s = platform::read_file(exe, 1, exe_probe); !s.ok() && s.code != Code::too_long) {
            return cli_err(err, "nexus core install: read executable", s);
        }
    }
    RecordHeldTable table(root);
    if (Status s = held::check_live_install_origin(root, &table); !s.ok()) { std::fprintf(err, "nexus core install: %s\n", s.what.c_str()); return 1; }
    if (!app_sig_file.empty()) {
        std::string sig_text;
        if (Status s = platform::read_file(app_sig_file, 65536, sig_text); !s.ok()) return cli_err(err, "nexus core install: read signature-file", s);
        app_sig = trim_ascii_cli(std::move(sig_text));
    }
    // Pre-validate trusted_keys AND app package signature completely in memory BEFORE mutating root on disk.
    std::vector<crypto::TrustedKey> effective_keys;
    if (!trusted_keys_path.empty()) {
        std::string chk_new, chk_old, chk_nfp, chk_ofp;
        bool chk_rep = false;
        if (Status s = check_trusted_keys_file(root, trusted_keys_path, replace_keys, chk_new, chk_old, chk_nfp, chk_ofp, chk_rep, effective_keys); !s.ok()) {
            return cli_err(err, "nexus core install: trusted-keys", s);
        }
    } else if (!app_lib.empty()) {
        if (Status s = require_trusted_keys_pinned(root, "pass --trusted-keys FILE or run core trust-key first"); !s.ok()) {
            return cli_err(err, "nexus core install", s);
        }
        if (Status s = crypto::load_trusted_keys(root, effective_keys); !s.ok()) {
            return cli_err(err, "nexus core install", s);
        }
    }
    if (!app_lib.empty()) {
        AppPackage pre_pkg;
        std::string pre_hash;
        if (Status s = prepare_and_verify_app_pkg(app_lib, window_module, app_sig, sign_seeds, {1, 0}, 0, 1, effective_keys, pre_pkg, pre_hash); !s.ok()) {
            return cli_err(err, "nexus core install", s);
        }
    }
    if (Status s = ensure_parent_dirs(root + "/x"); !s.ok()) return cli_err(err, "nexus core install: mkdir", s);
    if (!trusted_keys_path.empty()) {
        if (Status s = install_trusted_keys_file(root, trusted_keys_path, replace_keys, out); !s.ok()) return cli_err(err, "nexus core install: trusted-keys", s);
    }
    if (force_boot || !file_present(boot_binary_path(root))) {
        if (Status s = boot::install_boot(root, exe); !s.ok()) return cli_err(err, "nexus core install: install_boot", s);
    }
    std::string core_id, app_id;
    if (Status s = boot::install(root, exe, core_id); !s.ok()) {
        if (s.code == Code::exists && (!app_lib.empty() || write_svc || !svc_path.empty())) core_id = read_link_id(root, "current");
        else return cli_err(err, "nexus core install", s);
    }
    if (!app_lib.empty()) { if (int rc = place_app_impl(root, app_lib, window_module, app_sig, sign_seeds, {1, 0}, 0, 1, false, app_id, err); rc != 0) return rc; }
    if (write_svc || !svc_path.empty()) { if (int rc = service_config_impl(root, home, svc_kind, svc_path, write_svc, out, err, true); rc != 0) return rc; }
    std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", core_id.c_str());
    return 0;
}

int cmd_place_app(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string home = resolve_home_dir(), root, app_lib, window_module, app_sig, app_sig_file, sign_seeds;
    SchemaVersion schema{1, 0}; std::uint64_t min_ep = 0, cur_ep = 1; bool activate = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--app" && next(app_lib)) {}
        else if (a == "--window-module" && next(window_module)) {}
        else if (a == "--signature" && next(app_sig)) {} else if (a == "--signature-file" && next(app_sig_file)) {}
        else if (a == "--sign-seeds" && next(sign_seeds)) {}
        else if (a == "--activate") activate = true;
        else if (a == "--state-epoch" && i + 2 < args.size()) {
            if (!parse_u64_cli(args[++i], min_ep) || !parse_u64_cli(args[++i], cur_ep)) { std::fprintf(err, "nexus core place-app: bad --state-epoch\n"); return 2; }
        } else { std::fprintf(err, "usage: core place-app [--root DIR] --app LIB [--window-module FILE] [--signature SIG|--signature-file FILE|--sign-seeds ID:ED:PQ] [--state-epoch MIN CUR] [--activate]\n"); return 2; }
    }
    if (!app_sig_file.empty()) {
        std::string sig_text;
        if (Status s = platform::read_file(app_sig_file, 65536, sig_text); !s.ok()) return cli_err(err, "nexus core place-app: read signature-file", s);
        app_sig = trim_ascii_cli(std::move(sig_text));
    }
    root = resolve_core_root(root, home);
    if (root.empty() || app_lib.empty()) { std::fprintf(err, "nexus core place-app: --app and root required\n"); return 2; }
    RecordHeldTable table(root);
    if (Status s = held::check_live_install_origin(root, &table); !s.ok()) { std::fprintf(err, "nexus core place-app: %s\n", s.what.c_str()); return 1; }
    std::string app_id;
    if (int rc = place_app_impl(root, app_lib, window_module, app_sig, sign_seeds, schema, min_ep, cur_ep, activate, app_id, err); rc != 0) return rc;
    std::fprintf(out, "%s\n", app_id.c_str());
    return 0;
}

int cmd_trust_key(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string home = resolve_home_dir(), root, key_file;
    bool allow_replace = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {}
        else if (a == "--key-file" && next(key_file)) {}
        else if (a == "--replace") allow_replace = true;
        else { std::fprintf(err, "usage: core trust-key [--root DIR] --key-file PATH [--replace]\n"); return 2; }
    }
    root = resolve_core_root(root, home);
    if (root.empty() || key_file.empty()) { std::fprintf(err, "nexus core trust-key: --key-file and root required\n"); return 2; }
    RecordHeldTable table(root);
    if (Status s = held::check_live_install_origin(root, &table); !s.ok()) { std::fprintf(err, "nexus core trust-key: %s\n", s.what.c_str()); return 1; }
    std::string fp;
    if (Status s = install_trusted_keys_file(root, key_file, allow_replace, out, &fp); !s.ok()) return cli_err(err, "nexus core trust-key", s);
    std::fprintf(out, "pinned trusted_keys at %s/trusted_keys (pub_sha256=%s)\n", root.c_str(), fp.c_str());
    return 0;
}

int cmd_keygen(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string key_id = "local-signer", out_key, out_pub;
    bool force = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--id" && next(key_id)) {}
        else if (a == "--out-key" && next(out_key)) {}
        else if (a == "--out-pub" && next(out_pub)) {}
        else if (a == "--force") force = true;
        else { std::fprintf(err, "usage: core keygen [--id KEY_ID] --out-key PRIV_PATH --out-pub PUB_PATH [--force]\n"); return 2; }
    }
    if (out_key.empty() || out_pub.empty()) {
        std::fprintf(err, "usage: core keygen [--id KEY_ID] --out-key PRIV_PATH --out-pub PUB_PATH [--force]\n");
        return 2;
    }
    if (!crypto::valid_key_id(key_id)) {
        std::fprintf(err, "nexus core keygen: invalid --id (must be 1..64 chars of [A-Za-z0-9._-], not '-')\n");
        return 2;
    }
    if (out_key == out_pub) {
        std::fprintf(err, "nexus core keygen: --out-key and --out-pub must be distinct paths\n");
        return 2;
    }
    if (is_symlink_path(out_key) || is_symlink_path(out_pub)) {
        return cli_err(err, "nexus core keygen", {Code::invalid, 0, "refusing symlinked key output path"});
    }
    if (!force) {
        if (file_present(out_key)) {
            return cli_err(err, "nexus core keygen", {Code::exists, 0, "refusing to overwrite existing key file " + out_key + "; pass --force to overwrite"});
        }
        if (file_present(out_pub)) {
            return cli_err(err, "nexus core keygen", {Code::exists, 0, "refusing to overwrite existing key file " + out_pub + "; pass --force to overwrite"});
        }
    }
    std::array<std::uint8_t, 64> rnd{};
    std::string spec, priv_text;
    struct WipeKeygen {
        std::array<std::uint8_t, 64>& r;
        std::string &sp, &pt;
        ~WipeKeygen() {
            crypto::wipe_bytes(r.data(), r.size());
            if (!sp.empty()) crypto::wipe_bytes(&sp[0], sp.size());
            if (!pt.empty()) crypto::wipe_bytes(&pt[0], pt.size());
        }
    } wipe{rnd, spec, priv_text};
    if (Status s = platform::random_bytes(rnd.data(), rnd.size()); !s.ok()) return cli_err(err, "nexus core keygen: random_bytes", s);
    spec = key_id + ":" + crypto::bytes_to_hex(rnd.data(), 32) + ":" + crypto::bytes_to_hex(rnd.data() + 32, 32);
    std::string pub_line;
    if (Status s = crypto::format_trusted_key_from_seeds(spec, pub_line); !s.ok()) return cli_err(err, "nexus core keygen", s);
    std::vector<crypto::TrustedKey> parsed_pub;
    if (Status s = crypto::parse_trusted_keys(pub_line, out_pub, parsed_pub); !s.ok()) return cli_err(err, "nexus core keygen", s);
    const std::string pub_fp = crypto::trusted_keys_fingerprint_hex(parsed_pub);
    priv_text = spec + "\n";
    if (Status s = ensure_parent_dirs(out_key); !s.ok()) return cli_err(err, "nexus core keygen: mkdir key", s);
    if (Status s = write_key_file_safe(out_key, priv_text, force, 0600); !s.ok()) return cli_err(err, "nexus core keygen: write key", s);
    if (Status s = ensure_parent_dirs(out_pub); !s.ok()) return cli_err(err, "nexus core keygen: mkdir pub", s);
    if (Status s = write_key_file_safe(out_pub, pub_line, force, 0644); !s.ok()) return cli_err(err, "nexus core keygen: write pub", s);
    std::fprintf(out, "generated signing key '%s' (pub_sha256=%s)\n", key_id.c_str(), pub_fp.c_str());
    return 0;
}

int cmd_sign_app(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string key_path, app_lib, window_module, out_sig;
    SchemaVersion schema{1, 0}; std::uint64_t min_ep = 0, cur_ep = 1;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--key" && next(key_path)) {}
        else if (a == "--app" && next(app_lib)) {}
        else if (a == "--window-module" && next(window_module)) {}
        else if (a == "--out" && next(out_sig)) {}
        else if (a == "--state-epoch" && i + 2 < args.size()) {
            if (!parse_u64_cli(args[++i], min_ep) || !parse_u64_cli(args[++i], cur_ep)) { std::fprintf(err, "nexus core sign-app: bad --state-epoch\n"); return 2; }
        } else { std::fprintf(err, "usage: core sign-app --key PRIV_PATH --app LIB [--window-module FILE] --out SIG_PATH [--state-epoch MIN CUR]\n"); return 2; }
    }
    if (key_path.empty() || app_lib.empty() || out_sig.empty()) {
        std::fprintf(err, "usage: core sign-app --key PRIV_PATH --app LIB [--window-module FILE] --out SIG_PATH [--state-epoch MIN CUR]\n");
        return 2;
    }
#if !defined(_WIN32)
    {
        struct stat st{};
        if (::lstat(key_path.c_str(), &st) != 0) {
            return cli_err(err, "nexus core sign-app: stat key", {Code::os, errno, std::strerror(errno)});
        }
        if (S_ISLNK(st.st_mode)) {
            return cli_err(err, "nexus core sign-app", {Code::invalid, 0, "refusing symlinked private key " + key_path});
        }
        if ((st.st_mode & 0077) != 0) {
            return cli_err(err, "nexus core sign-app",
                           {Code::invalid, 0, "refusing group/world-readable private key " + key_path + " (run chmod 0600)"});
        }
    }
#else
    if (is_symlink_path(key_path)) {
        return cli_err(err, "nexus core sign-app", {Code::invalid, 0, "refusing symlinked private key " + key_path});
    }
#endif
    std::string spec_raw, spec;
    struct WipeSign {
        std::string &sr, &sp;
        ~WipeSign() {
            if (!sr.empty()) crypto::wipe_bytes(&sr[0], sr.size());
            if (!sp.empty()) crypto::wipe_bytes(&sp[0], sp.size());
        }
    } wipe{spec_raw, spec};
    if (Status s = platform::read_file(key_path, 4096, spec_raw); !s.ok()) return cli_err(err, "nexus core sign-app: read key", s);
    spec = trim_ascii_cli(spec_raw);
    AppPackage pkg; pkg.schema = schema; pkg.min_readable_state_epoch = min_ep; pkg.current_state_epoch = cur_ep;
    if (Status s = platform::read_file(app_lib, std::size_t(256) << 20, pkg.server_bytes); !s.ok()) return cli_err(err, "nexus core sign-app: read app", s);
    if (Status s = read_window_module(window_module, pkg); !s.ok()) return cli_err(err, "nexus core sign-app", s);
    if (Status s = sign_with_seeds(std::string(), spec, pkg); !s.ok()) return cli_err(err, "nexus core sign-app: sign", s);
    const std::string sig_text = pkg.signature + "\n";
    if (Status s = ensure_parent_dirs(out_sig); !s.ok()) return cli_err(err, "nexus core sign-app: mkdir out", s);
    if (Status s = platform::durable_replace(out_sig, sig_text.data(), sig_text.size()); !s.ok()) return cli_err(err, "nexus core sign-app: write sig", s);
    std::fprintf(out, "signed %s -> %s\n", app_lib.c_str(), out_sig.c_str());
    return 0;
}

int cmd_service_config(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string home = resolve_home_dir(), root, kind, out_path; bool write_def = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--kind" && next(kind)) {}
        else if (a == "--output" && next(out_path)) {} else if (a == "--write") write_def = true;
        else { std::fprintf(err, "usage: core service-config [--root DIR] [--kind launchd|systemd] [--output PATH|--write]\n"); return 2; }
    }
    root = resolve_core_root(root, home);
    if (root.empty()) { std::fprintf(err, "nexus core service-config: cannot resolve root\n"); return 1; }
    return service_config_impl(root, home, kind, out_path, write_def, out, err, false);
}

}  // namespace

std::string resolve_status_phase(bool daemon_up, const std::string& live_reply,
                                 bool has_last_good, bool in_probation, bool has_rescue_reason) {
    if (daemon_up && live_reply.rfind("ok ", 0) == 0) {
        const std::string key = "phase=";
        std::size_t pos = live_reply.find(key, 3);
        while (pos != std::string::npos) {
            if (pos == 3 || live_reply[pos - 1] == ' ') {
                const std::size_t val_start = pos + key.size();
                const std::size_t val_end = live_reply.find(' ', val_start);
                const std::string val = live_reply.substr(
                    val_start, val_end == std::string::npos ? std::string::npos : val_end - val_start);
                if (!val.empty()) return val;
            }
            pos = live_reply.find(key, pos + 1);
        }
    }
    if (has_rescue_reason || !has_last_good) return "rescue";
    if (in_probation) return "probation";
    return daemon_up ? "running" : "stopped";
}

constexpr int kLinkAnswerMs = 5000;    // the server answers from its loop, which may be mid-step

// `core link ROOT --bind ADDRESS --client NAME`: what a window on another machine runs here over ssh, once
// (core/link/link.h bootstrap). It asks the application that runs for a session, on the socket the application's server
// holds beside ROOT, and prints the one line it answers: NEXUS CONNECT, a port and a key. The key is said there alone.
// It starts nothing: with no server running it says so and fails, and the window asks again.
int cmd_link(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string bind, client;
    bool ok = args.size() == 6;
    for (std::size_t i = 2; ok && i < args.size(); i += 2) {
        if (args[i] == "--bind") bind = args[i + 1];
        else if (args[i] == "--client") client = args[i + 1];
        else ok = false;
    }
    if (!ok || bind.empty() || client.empty() || (bind + client).find_first_of(" \n") != std::string::npos) {
        std::fprintf(err, "usage: core link ROOT --bind ADDRESS --client NAME\n");
        return 2;
    }
    platform::Handle connection;
    if (Status s = platform::connect_local(args[1] + "/../window.sock", connection); !s.ok()) {
        std::fprintf(err, "nexus core link: no nexus server answers here: %s\n", s.what.c_str());
        return 1;
    }
    const std::string ask = "LINK " + bind + " " + client + "\n";
    std::string said;
    const auto wipe = [&said] { crypto::secure_zero(said.data(), said.size()); };
    said.reserve(1024);     // never moved: no copy of the key is left behind
    Status s = platform::write_all_timeout(connection, ask.data(), ask.size(), kLinkAnswerMs);
    while (s.ok() && said.find('\n') == std::string::npos && said.size() < 512) {
        char buffer[256];
        std::size_t got = 0;
        s = platform::read_some_timeout(connection, buffer, sizeof buffer, kLinkAnswerMs, got);
        if (!s.ok() || got == 0) break;
        said.append(buffer, got);
        crypto::secure_zero(buffer, sizeof buffer);
    }
    const auto end = said.find('\n');
    int code = 1;
    if (end != std::string::npos && said.rfind("NEXUS CONNECT ", 0) == 0) {
        std::fwrite(said.data(), 1, end + 1, out);
        std::fflush(out);
        code = 0;
    } else if (end != std::string::npos && said.rfind("ERROR ", 0) == 0) {
        std::fprintf(err, "nexus core link: %s\n", said.substr(6, end - 6).c_str());
    } else {
        std::fprintf(err, "nexus core link: the server gave no answer\n");
    }
    wipe();
    return code;
}

int recovery_verb(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    const std::string word = args.empty() ? std::string() : args[0];
    if (word == "status") return cmd_status(args, out, err);
    if (word == "logs") return cmd_logs(args, out, err);
    if (word == "link") return cmd_link(args, out, err);
    if (word == "rollback") return cmd_rollback(args, out, err);
    if (word == "last-good") return cmd_last_good(args, out, err);
    if (word == "shun") return cmd_shun(args, out, err);
    if (word == "swap") return cmd_swap(args, out, err);
    if (word == "reset-record") return cmd_reset_record(args, out, err);
    if (word == "install") return cmd_install(args, out, err);
    if (word == "place-app") return cmd_place_app(args, out, err);
    if (word == "trust-key") return cmd_trust_key(args, out, err);
    if (word == "keygen") return cmd_keygen(args, out, err);
    if (word == "sign-app") return cmd_sign_app(args, out, err);
    if (word == "service-config") return cmd_service_config(args, out, err);
    if (word == "boot" || word == "install-boot" || word == "mark-good" || word == "service") return boot::verb(args);
    std::fprintf(err, "usage: core <status|logs|link|swap|reset-record|rollback|last-good|shun|boot|install|place-app|trust-key|keygen|sign-app|service-config|install-boot|mark-good|service> ...\n");
    return 2;
}

int cli_main(int argc, char** argv, std::FILE* out, std::FILE* err) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return recovery_verb(args, out, err);
}

}  // namespace nexus::core::supervisor
