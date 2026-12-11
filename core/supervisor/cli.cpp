// nexus core CLI: boot verbs (origin-guarded install) plus locked recovery subcommands (`status`, `logs`, `rollback`,
// `last-good`, `shun`) usable both inside the bare rescue PTY shell and over ssh.
#include "supervisor/supervisor.h"

#include <algorithm>
#include <cerrno>
#include <array>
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
#include <io.h>
#endif

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "record/record.h"

namespace nexus::core::supervisor {

namespace {

std::string read_link_id(const std::string& root, const char* name) { std::string text; if (!platform::read_file(root + "/" + name, 128, text).ok()) return "(none)";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text.empty() ? "(none)" : text; }

bool file_present(const std::string& path) { std::string tmp; Status s = platform::read_file(path, 0, tmp); return s.ok() || s.code == Code::too_long; }

std::string boot_build_state(const std::string& root, const std::string& id) { if (id.empty() || id == "(none)") return "none";
    const std::string dir = root + "/cores/" + id;
    return file_present(dir + "/refused") ? "refused" : (file_present(dir + "/good") ? "good" : (file_present(dir + "/tried") ? "tried" : "unstarted")); }

int cli_err(std::FILE* err, const char* what, const Status& s) { std::fprintf(err, "%s (%s)\n", what, s.what.c_str()); return 1; }

Status update_record_locked(const std::string& root, const std::function<Status(record::CoreRecord&)>& fn) { platform::EmergencyFdReserve reserve; (void)reserve.reserve(8);
    record::WriteOptions wopts; wopts.fd_reserve = &reserve; Status s; for (int tries = 0; tries < 50; ++tries) { s = record::update(root, fn, wopts);
        if (s.code != Code::busy) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(2)); } return s; }


Status ensure_parent_dirs(const std::string& path) { for (std::size_t i = 1; i < path.size(); ++i) { if (path[i] != '/' && path[i] != '\\') continue;
        if (i == 2 && path[1] == ':') continue;
        const std::string sub = path.substr(0, i);
        if (!platform::directory_exists(sub)) { if (Status s = platform::durable_make_directory(sub); !s.ok()) return s; } }
    return Status{}; }

// Sends `request` to the daemon running on `root` and prints its answer: 0 for "ok ...", 1 for an error. -1 when no
// daemon listens there (none runs, or its channel could not be made): the caller works on the record itself.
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

// Queues a swap for the daemon's next start (<root>/swap.next): it goes through the check and probation then.
int queue_swap(const std::string& root, const std::string& id, std::FILE* out, std::FILE* err) {
    const std::string text = id + "\n";
    if (Status s = platform::durable_replace(root + "/swap.next", text.data(), text.size()); !s.ok()) {
        return cli_err(err, "nexus core swap: queue", s);
    }
    std::fprintf(out, "core is not running: the swap to %s starts when it does (check, then probation)\n", id.c_str());
    return 0;
}

// `core reset-record ROOT`: an unreadable record moved aside (its bytes kept beside it), the root starting with no
// record; a running daemon reads it again. Refused for a record that can be read.
int cmd_reset_record(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    if (args.size() != 2) {
        std::fprintf(err, "usage: core reset-record ROOT\n");
        return 2;
    }
    const std::string& root = args[1];
    std::vector<std::string> kept;
    if (Status s = record::reset_storage(root, kept); !s.ok()) {
        return cli_err(err, "nexus core reset-record", s);
    }
    for (const std::string& k : kept) {
        std::fprintf(out, "kept %s\n", k.c_str());
    }
    std::fprintf(out, "the record is reset: no last_good; place an application (core place-app)\n");
    (void)via_daemon(root, "reload", out, err);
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
    const int rc = via_daemon(root, "swap " + id, out, err);
    return rc >= 0 ? rc : queue_swap(root, id, out, err);
}

bool parse_u64_cli(const std::string& s, std::uint64_t& out) { if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false; errno = 0; char* end = nullptr; unsigned long long v = std::strtoull(s.c_str(), &end, 10); if (errno == ERANGE || end == nullptr || *end != '\0') return false; out = static_cast<std::uint64_t>(v); return true; }
int cmd_status(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) { if (args.size() != 2) { std::fprintf(err, "usage: core status ROOT\n"); return 2; }
    const std::string& root = args[1];
    if (!platform::directory_exists(root)) { std::fprintf(err, "nexus core status: root '%s' not found\n", root.c_str()); return 1; }
    record::CoreRecord rec; record::LoadInfo linfo;
    record::StorageStatus st; (void)record::inspect_storage(root, st);
    std::string live;
    const bool daemon_up = control_request(root, "status", live).ok();
    if (Status rs = record::load_snapshot(root, rec, &linfo, true); !rs.ok()) {
        std::fprintf(err, "nexus core status: record unreadable (%s): slot a %s, slot b %s; `core reset-record %s` moves it aside\n",
                     rs.what.c_str(), st.slot_kind[0].c_str(), st.slot_kind[1].c_str(), root.c_str());
        std::fprintf(out, "daemon=%s\n", daemon_up ? live.c_str() : "(not running)");
        return 1;
    }
    const std::string cur = read_link_id(root, "current"), fb = read_link_id(root, "fallback");
    const char* app_phase = !rec.rescue_reason.empty() || rec.last_good.id.empty() ? "rescue" : (rec.probation.active ? "probation" : "running");
    std::fprintf(out, "root=%s\nboot.current=%s (%s)\nboot.fallback=%s (%s)\nstorage.slots=%s active_slot=%d generation=%llu ballast_bytes=%llu\napp.phase=%s\napp.last_good=%s\n",
                 root.c_str(), cur.c_str(), boot_build_state(root, cur).c_str(), fb.c_str(), boot_build_state(root, fb).c_str(),
                 st.slots_present ? "ready" : "none", st.active_slot, static_cast<unsigned long long>(st.generation),
                 static_cast<unsigned long long>(st.ballast_size), app_phase, rec.last_good.id.empty() ? "(none)" : rec.last_good.id.c_str());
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
    std::fprintf(out, "daemon=%s\n", daemon_up ? live.c_str() : "(not running)");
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
    Status s = update_record_locked(root, [&](record::CoreRecord& rec) {
        if (rec.probation.active && rec.probation.candidate.id == id) return record::rollback_probation(rec, reason, 0);
        if (rec.last_good.id == id) return record::step_back_good_ring(rec, reason, 0);
        return record::shun_build(rec, id, reason, 0);
    });
    if (!s.ok()) return cli_err(err, "nexus core shun", s);
    std::fprintf(out, "shunned %s\n", id.c_str());
    return 0; }

Status sign_with_seeds(const std::string& root, const std::string& spec, AppPackage& pkg) {
    const std::size_t c1 = spec.find(':'), c2 = c1 == std::string::npos ? std::string::npos : spec.find(':', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos || c1 == 0) return {Code::invalid, 0, "sign-seeds expects KEY_ID:ED32_HEX:PQ32_HEX"};
    crypto::Bytes ed_b, pq_b;
    if (!crypto::hex_to_bytes(spec.substr(c1 + 1, c2 - c1 - 1), ed_b) || ed_b.size() != 32 ||
        !crypto::hex_to_bytes(spec.substr(c2 + 1), pq_b) || pq_b.size() != 32) return {Code::invalid, 0, "sign-seeds requires 32-byte hex seeds"};
    std::array<std::uint8_t, 32> ed_seed{}, pq_seed{};
    std::memcpy(ed_seed.data(), ed_b.data(), 32); std::memcpy(pq_seed.data(), pq_b.data(), 32);
    std::array<std::uint8_t, crypto::kEd25519PublicKeyBytes> ed_pk{}; std::array<std::uint8_t, crypto::kEd25519SecretKeyBytes> ed_sk{};
    crypto::Bytes pq_pk, pq_sk;
    crypto::ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    if (Status s = crypto::mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk); !s.ok()) return s;
    (void)root;
    const std::string key_id = spec.substr(0, c1);
    // Never trust-on-first-use: root/trusted_keys must be explicitly pinned via `core trust-key` or `core install --trusted-keys`.
    const std::string hash = hash_package(pkg);
    const auto sh = crypto::sha256(pkg.server_bytes);
    const auto payload = crypto::build_app_signing_payload(hash, pkg.schema.major, pkg.schema.minor, pkg.min_readable_state_epoch, pkg.current_state_epoch, sh, sh);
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
#if !defined(_WIN32)
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
#else
    (void)path;
    return false;
#endif
}

Status require_trusted_keys_pinned(const std::string& root, const char* hint) {
    const std::string dst = root + "/trusted_keys";
    if (is_symlink_path(dst)) {
        return {Code::invalid, 0, "refusing symlinked trusted_keys at " + dst};
    }
    if (!file_present(dst)) {
        return {Code::not_found, 0, "trusted_keys missing at " + dst + "; " + hint};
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
    std::FILE* f = std::fopen(path.c_str(), "ab");
    if (!f) return {Code::os, errno, "open audit log " + path};
    if (std::fwrite(line.data(), 1, line.size(), f) != line.size() || std::fflush(f) != 0 || _commit(_fileno(f)) != 0) {
        const int e = errno;
        std::fclose(f);
        return {Code::os, e, "write audit log " + path};
    }
    std::fclose(f);
    return Status{};
#endif
}

Status write_key_file_safe(const std::string& path, const std::string& data, bool force, unsigned mode) {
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

bool valid_key_id(const std::string& id) {
    if (id.empty()) return false;
    for (unsigned char c : id) {
        if (c <= 0x20 || c >= 0x7f || c == ':') return false;
    }
    return true;
}

Status check_trusted_keys_file(const std::string& root, const std::string& key_file, bool allow_replace,
                               std::string& out_text, std::string& out_old_text, bool& out_replacing) {
    out_text.clear();
    out_old_text.clear();
    out_replacing = false;
    if (root.empty() || key_file.empty()) return {Code::invalid, 0, "trusted_keys: root and key_file required"};
    if (Status s = platform::read_file(key_file, crypto::kMaxTrustedKeysBytes, out_text); !s.ok()) return s;
    std::vector<crypto::TrustedKey> parsed;
    if (Status s = crypto::parse_trusted_keys(out_text, key_file, parsed); !s.ok()) return s;
    const std::string dst = root + "/trusted_keys";
    if (is_symlink_path(dst)) {
        return {Code::invalid, 0, "refusing symlinked trusted_keys at " + dst};
    }
    if (file_present(dst)) {
        if (Status s = platform::read_file(dst, crypto::kMaxTrustedKeysBytes, out_old_text); !s.ok()) return s;
        if (out_old_text != out_text) {
            if (!allow_replace) {
                return {Code::exists, 0,
                        "trusted_keys already pinned at " + dst + " (old_sha256=" + sha256_hex_str(out_old_text) +
                            "); pass --replace to overwrite existing trust root"};
            }
            out_replacing = true;
        }
    }
    return Status{};
}

Status install_trusted_keys_file(const std::string& root, const std::string& key_file, bool allow_replace,
                                 std::FILE* out) {
    std::string text, old_text;
    bool replacing = false;
    if (Status s = check_trusted_keys_file(root, key_file, allow_replace, text, old_text, replacing); !s.ok()) return s;
    if (Status s = ensure_parent_dirs(root + "/x"); !s.ok()) return s;
    if (Status s = platform::durable_make_directory(root); !s.ok()) return s;
    if (replacing) {
        const std::string old_fp = sha256_hex_str(old_text);
        const std::string new_fp = sha256_hex_str(text);
        const std::string log_line = "replace old_sha256=" + old_fp + " new_sha256=" + new_fp + "\n";
        // Append & fsync audit log BEFORE replacing the trust root; fail closed if audit write fails.
        if (Status s = append_audit_line_durable(root + "/trusted_keys.log", log_line); !s.ok()) {
            return {s.code, s.os_error, "refusing --replace: failed to append trusted_keys.log: " + s.what};
        }
        if (Status s = platform::durable_replace(root + "/trusted_keys", text.data(), text.size()); !s.ok()) return s;
        if (out) {
            std::fprintf(out, "replaced trusted_keys: old_sha256=%s new_sha256=%s\n", old_fp.c_str(), new_fp.c_str());
            std::fprintf(out, "warning: existing signed builds will stop verifying (and last-good recovery will fail) until re-signed with the new key\n");
        }
        return Status{};
    }
    return platform::durable_replace(root + "/trusted_keys", text.data(), text.size());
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
int place_app_impl(const std::string& root, const std::string& app_lib, const std::string& app_sig, const std::string& sign_seeds,
                   SchemaVersion schema, std::uint64_t min_epoch, std::uint64_t cur_epoch, bool activate, std::string& out_id, std::FILE* err) {
    AppPackage pkg; pkg.schema = schema; pkg.min_readable_state_epoch = min_epoch; pkg.current_state_epoch = cur_epoch; pkg.signature = app_sig;
    if (Status s = platform::read_file(app_lib, std::size_t(256) << 20, pkg.server_bytes);
    !s.ok()) return cli_err(err, "nexus core place-app: read app", s);
    pkg.window_bytes = pkg.server_bytes;
    if (!sign_seeds.empty()) { if (Status s = sign_with_seeds(root, sign_seeds, pkg); !s.ok()) return cli_err(err, "nexus core place-app: sign app", s); }
    if (Status s = require_trusted_keys_pinned(root, "refusing unsigned/unpinned builds"); !s.ok()) {
        return cli_err(err, "nexus core place-app", s);
    }
    FileRecordStore fs_store(root);
    if (Status s = fs_store.init_survival(); !s.ok()) return cli_err(err, "nexus core place-app: init_survival", s);
    if (Status s = place_application(root, fs_store, default_verifier(), pkg, out_id);
    !s.ok()) return cli_err(err, "nexus core place-app", s);
    SupervisorRecord srec;
    if (Status s = fs_store.load(srec); !s.ok()) return cli_err(err, "nexus core place-app: load record", s);
    if (srec.last_good.empty()) {
        // The first application of a root. A running daemon (in rescue, with nothing to run) swaps it in, through
        // the check and probation; with none running there is nothing to check it against, so it is last_good.
        if (const int rc = via_daemon(root, "swap " + out_id, err, err); rc >= 0) {
            return rc;
        }
        srec.last_good = out_id;
        srec.good_ring = {out_id};
        if (Status s = fs_store.save(srec); !s.ok()) return cli_err(err, "nexus core place-app: save record", s);
        return 0;
    }
    if (activate && srec.last_good != out_id) {
        // Never straight to last_good: a swap, through the check and probation, now or at the daemon's next start.
        std::FILE* quiet = err;
        const int rc = via_daemon(root, "swap " + out_id, quiet, err);
        return rc >= 0 ? rc : queue_swap(root, out_id, quiet, err);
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
        RecordHeldTable table(args[1]); std::string id;
        if (Status s = ensure_parent_dirs(args[1]); !s.ok()) return cli_err(err, "nexus core install", s);
        if (Status s = held::install(args[1], args[2], id, &table); !s.ok()) return cli_err(err, "nexus core install", s);
        std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", id.c_str()); return 0;
    }
    std::string home = resolve_home_dir(), root, exe, app_lib, app_sig, app_sig_file, sign_seeds, trusted_keys_path, svc_kind, svc_path;
    bool force_boot = false, write_svc = false, replace_keys = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--executable" && next(exe)) {} else if (a == "--app" && next(app_lib)) {}
        else if (a == "--signature" && next(app_sig)) {} else if (a == "--signature-file" && next(app_sig_file)) {}
        else if (a == "--sign-seeds" && next(sign_seeds)) {} else if (a == "--trusted-keys" && next(trusted_keys_path)) {}
        else if (a == "--replace") replace_keys = true;
        else if (a == "--install-boot") force_boot = true; else if (a == "--write-service") write_svc = true;
        else if (a == "--service" && i + 2 < args.size()) { svc_kind = args[++i]; svc_path = args[++i]; }
        else { std::fprintf(err, "usage: core install [--root DIR] [--executable EXE] [--install-boot] [--trusted-keys FILE [--replace]] [--app LIB] [--signature SIG|--signature-file FILE|--sign-seeds ID:ED:PQ] [--service launchd|systemd PATH|--write-service]\n"); return 2; }
    }
    root = resolve_core_root(root, home);
    if (root.empty()) { std::fprintf(err, "nexus core install: cannot resolve root (set NEXUS_CORE_HOME or --root)\n"); return 1; }
    if (exe.empty()) { if (Status s = platform::self_path(exe); !s.ok()) return cli_err(err, "nexus core install: self_path", s); }
    RecordHeldTable table(root);
    if (Status s = held::check_live_install_origin(root, &table); !s.ok()) { std::fprintf(err, "nexus core install: %s\n", s.what.c_str()); return 1; }
    if (!app_sig_file.empty()) {
        std::string sig_text;
        if (Status s = platform::read_file(app_sig_file, 65536, sig_text); !s.ok()) return cli_err(err, "nexus core install: read signature-file", s);
        app_sig = trim_ascii_cli(std::move(sig_text));
    }
    // Pre-validate trusted_keys and check --replace BEFORE mutating root so a failed install leaves no half-written root.
    if (!trusted_keys_path.empty()) {
        std::string chk_new, chk_old;
        bool chk_rep = false;
        if (Status s = check_trusted_keys_file(root, trusted_keys_path, replace_keys, chk_new, chk_old, chk_rep); !s.ok()) {
            return cli_err(err, "nexus core install: trusted-keys", s);
        }
    } else if (!app_lib.empty()) {
        if (Status s = require_trusted_keys_pinned(root, "pass --trusted-keys FILE or run core trust-key first"); !s.ok()) {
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
    if (!app_lib.empty()) { if (int rc = place_app_impl(root, app_lib, app_sig, sign_seeds, {1, 0}, 0, 1, false, app_id, err); rc != 0) return rc; }
    if (write_svc || !svc_path.empty()) { if (int rc = service_config_impl(root, home, svc_kind, svc_path, write_svc, out, err, true); rc != 0) return rc; }
    std::fprintf(out, "installed %s as current; it starts at the launcher's next start\n", core_id.c_str());
    return 0;
}

int cmd_place_app(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string home = resolve_home_dir(), root, app_lib, app_sig, app_sig_file, sign_seeds;
    SchemaVersion schema{1, 0}; std::uint64_t min_ep = 0, cur_ep = 1; bool activate = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i]; auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--root" && next(root)) {} else if (a == "--app" && next(app_lib)) {}
        else if (a == "--signature" && next(app_sig)) {} else if (a == "--signature-file" && next(app_sig_file)) {}
        else if (a == "--sign-seeds" && next(sign_seeds)) {}
        else if (a == "--activate") activate = true;
        else if (a == "--state-epoch" && i + 2 < args.size()) {
            if (!parse_u64_cli(args[++i], min_ep) || !parse_u64_cli(args[++i], cur_ep)) { std::fprintf(err, "nexus core place-app: bad --state-epoch\n"); return 2; }
        } else { std::fprintf(err, "usage: core place-app [--root DIR] --app LIB [--signature SIG|--signature-file FILE|--sign-seeds ID:ED:PQ] [--state-epoch MIN CUR] [--activate]\n"); return 2; }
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
    if (int rc = place_app_impl(root, app_lib, app_sig, sign_seeds, schema, min_ep, cur_ep, activate, app_id, err); rc != 0) return rc;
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
    if (Status s = install_trusted_keys_file(root, key_file, allow_replace, out); !s.ok()) return cli_err(err, "nexus core trust-key", s);
    std::fprintf(out, "pinned trusted_keys at %s/trusted_keys\n", root.c_str());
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
    if (!valid_key_id(key_id)) {
        std::fprintf(err, "nexus core keygen: invalid --id (must be non-empty printable ASCII without whitespace or ':')\n");
        return 2;
    }
    if (out_key == out_pub) {
        std::fprintf(err, "nexus core keygen: --out-key and --out-pub must be distinct paths\n");
        return 2;
    }
    if (!force) {
        if (file_present(out_key) || is_symlink_path(out_key)) {
            return cli_err(err, "nexus core keygen", {Code::exists, 0, "refusing to overwrite existing key file " + out_key + "; pass --force to overwrite"});
        }
        if (file_present(out_pub) || is_symlink_path(out_pub)) {
            return cli_err(err, "nexus core keygen", {Code::exists, 0, "refusing to overwrite existing key file " + out_pub + "; pass --force to overwrite"});
        }
    }
    std::array<std::uint8_t, 64> rnd{};
    if (Status s = platform::random_bytes(rnd.data(), rnd.size()); !s.ok()) return cli_err(err, "nexus core keygen: random_bytes", s);
    const std::string spec = key_id + ":" + crypto::bytes_to_hex(rnd.data(), 32) + ":" + crypto::bytes_to_hex(rnd.data() + 32, 32);
    std::string pub_line;
    if (Status s = crypto::format_trusted_key_from_seeds(spec, pub_line); !s.ok()) return cli_err(err, "nexus core keygen", s);
    const std::string priv_text = spec + "\n";
    if (Status s = ensure_parent_dirs(out_key); !s.ok()) return cli_err(err, "nexus core keygen: mkdir key", s);
    if (Status s = write_key_file_safe(out_key, priv_text, force, 0600); !s.ok()) return cli_err(err, "nexus core keygen: write key", s);
    if (Status s = ensure_parent_dirs(out_pub); !s.ok()) return cli_err(err, "nexus core keygen: mkdir pub", s);
    if (Status s = write_key_file_safe(out_pub, pub_line, force, 0644); !s.ok()) return cli_err(err, "nexus core keygen: write pub", s);
    std::fprintf(out, "generated signing key '%s' (pub_sha256=%s)\n", key_id.c_str(), sha256_hex_str(pub_line).c_str());
    return 0;
}

int cmd_sign_app(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    std::string key_path, app_lib, out_sig;
    SchemaVersion schema{1, 0}; std::uint64_t min_ep = 0, cur_ep = 1;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&](std::string& dst) { if (i + 1 >= args.size()) return false; dst = args[++i]; return true; };
        if (a == "--key" && next(key_path)) {}
        else if (a == "--app" && next(app_lib)) {}
        else if (a == "--out" && next(out_sig)) {}
        else if (a == "--state-epoch" && i + 2 < args.size()) {
            if (!parse_u64_cli(args[++i], min_ep) || !parse_u64_cli(args[++i], cur_ep)) { std::fprintf(err, "nexus core sign-app: bad --state-epoch\n"); return 2; }
        } else { std::fprintf(err, "usage: core sign-app --key PRIV_PATH --app LIB --out SIG_PATH [--state-epoch MIN CUR]\n"); return 2; }
    }
    if (key_path.empty() || app_lib.empty() || out_sig.empty()) {
        std::fprintf(err, "usage: core sign-app --key PRIV_PATH --app LIB --out SIG_PATH [--state-epoch MIN CUR]\n");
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
#endif
    std::string spec_raw;
    if (Status s = platform::read_file(key_path, 4096, spec_raw); !s.ok()) return cli_err(err, "nexus core sign-app: read key", s);
    const std::string spec = trim_ascii_cli(std::move(spec_raw));
    AppPackage pkg; pkg.schema = schema; pkg.min_readable_state_epoch = min_ep; pkg.current_state_epoch = cur_ep;
    if (Status s = platform::read_file(app_lib, std::size_t(256) << 20, pkg.server_bytes); !s.ok()) return cli_err(err, "nexus core sign-app: read app", s);
    pkg.window_bytes = pkg.server_bytes;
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

int recovery_verb(const std::vector<std::string>& args, std::FILE* out, std::FILE* err) {
    const std::string word = args.empty() ? std::string() : args[0];
    if (word == "status") return cmd_status(args, out, err);
    if (word == "logs") return cmd_logs(args, out, err);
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
    std::fprintf(err, "usage: core <status|logs|swap|reset-record|rollback|last-good|shun|boot|install|place-app|trust-key|keygen|sign-app|service-config|install-boot|mark-good|service> ...\n");
    return 2;
}

int cli_main(int argc, char** argv, std::FILE* out, std::FILE* err) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return recovery_verb(args, out, err);
}

}  // namespace nexus::core::supervisor
