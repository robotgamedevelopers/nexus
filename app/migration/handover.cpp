#include "handover.h"
#include "v1_json.h"

#include "../bus/bus.h"
#include "../store/fs.h"
#include "../store/schema.h"
#include "../store/store.h"
#include "../vault/include/nexus/vault/compat.h"
#include "../vault/include/nexus/vault/vault.h"
#include "../vault/include/nexus/vault/wrap.h"
#include "../../core/boot/boot.h"
#include "../../core/platform/platform.h"
#include "../../core/record/record.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM && defined(NEXUS_MIGRATION_SHIPPED)
#error "the shipped migration library is built with the test fault seam (NEXUS_MIGRATION_TEST_SEAM): refused"
#endif

namespace nexus::app::migration {

namespace fs = std::filesystem;

#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
// Present only in a build with the test fault seam: app_migration_no_test_seam_shipped looks for these bytes in the
// shipped library, and finds them in the test one (so the check is shown to see them).
extern "C" {
extern const char nexus_migration_test_seam_marker[];
const char nexus_migration_test_seam_marker[] = "NEXUS-MIGRATION-TEST-SEAM-COMPILED-IN";
}
#endif

const char* phase_tla_name(HandoverPhase p) noexcept {
    switch (p) {
        case HandoverPhase::V1Running: return "V1Running";
        case HandoverPhase::DryRunOk: return "DryRunOk";
        case HandoverPhase::Quiesced: return "Quiesced";
        case HandoverPhase::Snapshotted: return "Snapshotted";
        case HandoverPhase::Importing: return "Importing";
        case HandoverPhase::CutoverProbation: return "CutoverProbation";
        case HandoverPhase::V2Committed: return "V2Committed";
        case HandoverPhase::RolledBackToV1: return "RolledBackToV1";
        case HandoverPhase::L9Rescue: return "L9Rescue";
    }
    return "V1Running";
}

const char* engine_tla_name(ActiveEngine e) noexcept {
    switch (e) {
        case ActiveEngine::V1: return "v1";
        case ActiveEngine::Quiesced: return "quiesced";
        case ActiveEngine::V2Probation: return "v2_probation";
        case ActiveEngine::V2: return "v2";
        case ActiveEngine::Rescue: return "rescue";
    }
    return "v1";
}

const char* service_owner_tla_name(ServiceOwner s) noexcept {
    switch (s) {
        case ServiceOwner::V1: return "v1";
        case ServiceOwner::V2Staged: return "v2_staged";
        case ServiceOwner::V2: return "v2";
        case ServiceOwner::Rescue: return "rescue";
    }
    return "v1";
}

const char* marker_tla_name(CutoverMarker m) noexcept {
    switch (m) {
        case CutoverMarker::Absent: return "absent";
        case CutoverMarker::Staged: return "staged";
        case CutoverMarker::Probation: return "probation";
        case CutoverMarker::Committed: return "committed";
        case CutoverMarker::RolledBack: return "rolled_back";
    }
    return "absent";
}

namespace {

#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
const HandoverTestFaults& test_faults(const HandoverOptions& opts) { return opts.test_faults; }
bool dry_run_controller_allowed(const HandoverOptions& opts) { return opts.test_faults.allow_dry_run_controller; }
bool v1_found_bootable(const HandoverOptions& opts) { return !opts.test_faults.v1_unbootable; }
#else
// The shipped build: no fault switch. A DryRunServiceController is always refused for a live cutover or rollback,
// and nothing here can declare v1 unbootable.
bool dry_run_controller_allowed(const HandoverOptions&) { return false; }
bool v1_found_bootable(const HandoverOptions&) { return true; }
#endif

static constexpr const char* kAllDomains[6] = {
    "ais_accounts",
    "memory_cairns",
    "sessions_ledger",
    "bus_notes",
    "vault_secrets",
    "sprint_ui"
};

class A2BusStoreBackend final : public nexus::app::bus::StoreBackend {
public:
    explicit A2BusStoreBackend(nexus::app::store::Store& store) : store_(store) {}

    nexus::app::bus::Status load(nexus::app::bus::StoredState& out) override {
        nexus::app::store::Record rec;
        if (!store_.get_into("bus.engine", "state", rec)) {
            out = {};
            return nexus::app::bus::Status::Ok();
        }
        nexus::app::store::SchemaVersion sv;
        nexus::app::store::AdditiveRecordView view;
        auto pst = nexus::app::store::AdditiveRecordView::parse(
            nexus::app::store::ByteSpan(rec.value.data(), rec.value.size()), sv, view);
        if (!pst.is_ok()) {
            return nexus::app::bus::Status::Refused("corrupt_bus_record", pst.message());
        }
        const auto s = view.str(0);
        if (!s) {
            return nexus::app::bus::Status::Refused("corrupt_bus_record", "missing field 0");
        }
        out.version = rec.version;
        out.encoded_bytes = *s;
        return nexus::app::bus::Status::Ok();
    }

    nexus::app::bus::Status commit(std::uint64_t expected_version,
                                   const nexus::app::bus::StoredState& next) override {
        nexus::app::store::AdditiveRecordBuilder b({1, 0, 1});
        b.add_str(next.encoded_bytes);
        auto tx = store_.begin();
        auto st = tx->put_if_version("bus.engine", "state", b.finish(), expected_version, {1, 0, 1});
        if (!st.is_ok()) {
            // Staging only validates (JOBS-26): a version mismatch is found by commit, so this is no CAS conflict.
            return nexus::app::bus::Status::Refused("store_refused", st.message());
        }
        st = tx->commit();
        if (st.code() == nexus::app::store::Status::Code::Conflict) {
            return nexus::app::bus::Status::Refused("cas_conflict", st.message());
        }
        if (st.code() == nexus::app::store::Status::Code::Uncertain) {
            return nexus::app::bus::Status::Refused(nexus::app::bus::kStoreUncertain, st.message());
        }
        if (st.code() == nexus::app::store::Status::Code::Failed) {
            return nexus::app::bus::Status::Refused(nexus::app::bus::kStoreFailed, st.message());
        }
        if (!st.is_ok()) {
            return nexus::app::bus::Status::Refused("io_error", st.message());
        }
        return nexus::app::bus::Status::Ok();
    }

private:
    nexus::app::store::Store& store_;
};

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string render_v2_macos_client_plist(std::string_view v2_window_exec, std::string_view v2_root) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n"
           "<dict>\n"
           "    <key>Label</key>\n"
           "    <string>com.robotgamedevelopers.nexus-client</string>\n"
           "    <key>AssociatedBundleIdentifiers</key>\n"
           "    <string>com.robotgamedevelopers.nexus</string>\n"
           "    <key>LimitLoadToSessionType</key>\n"
           "    <string>Aqua</string>\n"
           "    <key>ProcessType</key>\n"
           "    <string>Interactive</string>\n"
           "    <key>Nice</key>\n"
           "    <integer>-20</integer>\n"
           "    <key>RunAtLoad</key>\n"
           "    <true/>\n"
           "    <key>ProgramArguments</key>\n"
           "    <array>\n"
           "        <string>" + xml_escape(v2_window_exec) + "</string>\n"
           "        <string>window</string>\n"
           "        <string>" + xml_escape(v2_root) + "</string>\n"
           "    </array>\n"
           "</dict>\n"
           "</plist>\n";
}

Status verify_v2_boot_target_installed(const std::string& boot_exe, const std::string& l3_dir) {
    std::error_code ec;
    if (!fs::is_regular_file(boot_exe, ec) || ec) {
        return Status::Refused(
            "v2_boot_executable does not exist as a regular file: " + boot_exe,
            "run `nexus-core install-boot` into <v2_root>/core before cutover");
    }
    std::ifstream cur_in(l3_dir + "/current", std::ios::binary);
    if (!cur_in) {
        return Status::Refused(
            "installed v2 core link missing: " + l3_dir + "/current",
            "run `nexus-core install` into <v2_root>/core before cutover");
    }
    std::string build_id;
    std::getline(cur_in, build_id);
    while (!build_id.empty() && (build_id.back() == '\r' || build_id.back() == '\n')) {
        build_id.pop_back();
    }
    const bool valid_hex16 =
        build_id.size() == 16u &&
        build_id.find_first_not_of("0123456789abcdef") == std::string::npos;
    if (!valid_hex16) {
        return Status::Refused(
            "installed v2 core link is invalid: " + l3_dir + "/current",
            "run `nexus-core install` into <v2_root>/core before cutover");
    }
#if defined(_WIN32)
    const std::string core_exe = l3_dir + "/cores/" + build_id + "/core.exe";
#else
    const std::string core_exe = l3_dir + "/cores/" + build_id + "/core";
#endif
    if (!fs::is_regular_file(core_exe, ec) || ec) {
        return Status::Refused(
            "installed v2 core binary missing: " + core_exe,
            "run `nexus-core install` into <v2_root>/core before cutover");
    }
    return Status::Ok();
}

Status ensure_dir_tree(const fs::path& dir) {
    if (dir.empty()) return Status::Ok();
    std::error_code ec;
    if (fs::exists(dir, ec)) return Status::Ok();
    if (dir.has_parent_path() && dir.parent_path() != dir) {
        Status pst = ensure_dir_tree(dir.parent_path());
        if (!pst.ok()) return pst;
    }
    auto mst = nexus::core::platform::durable_make_directory(dir.string());
    if (!mst.ok()) {
        return Status::IoError("mkdir failed for " + dir.string() + ": " + mst.what);
    }
    return Status::Ok();
}

Status write_durable_text(const std::string& path, std::string_view text) {
    const fs::path p(path);
    if (p.has_parent_path()) {
        Status mst = ensure_dir_tree(p.parent_path());
        if (!mst.ok()) return mst;
    }
    auto st = nexus::core::platform::durable_replace(path, text.data(), text.size());
    if (!st.ok()) {
        return Status::IoError("durable_replace failed for " + path + ": " + st.what);
    }
    return Status::Ok();
}

Status write_durable_bytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    const fs::path p(path);
    if (p.has_parent_path()) {
        Status mst = ensure_dir_tree(p.parent_path());
        if (!mst.ok()) return mst;
    }
    static const std::uint8_t kZero = 0;
    auto st = nexus::core::platform::durable_replace(
        path, bytes.empty() ? &kZero : bytes.data(), bytes.size());
    if (!st.ok()) {
        return Status::IoError("durable_replace failed for " + path + ": " + st.what);
    }
    return Status::Ok();
}

std::string to_unix_ai_slug(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
            out.push_back(static_cast<char>(c));
        else if (c == '.')
            out.push_back('-');
    }
    if (out.empty() || !(out.front() >= 'a' && out.front() <= 'z')) {
        out = "ai-" + out;
    }
    if (out.size() > 31) out.resize(31);
    return out;
}

nexus::app::bus::BusState build_v2_bus_state(const V1World& world) {
    using namespace nexus::app::bus;
    BusState bs;
    bs.server_guid = "v200000000000002";
    bs.epoch = world.notes.epoch.empty() ? "0000000000000001" : world.notes.epoch;
    bs.next_session_id = std::max<std::uint64_t>(1, world.store.next_session);
    bs.next_note_id = std::max<std::uint64_t>(1, world.notes.next_id);
    bs.predecessors.push_back(PredecessorServer{"v100000000000001", bs.next_session_id});

    std::map<std::string, std::uint64_t> ai_uids;
    for (const V1Ai& ai : world.registry.ais) {
        AiEndpoint ep;
        ep.ai_uid = bs.next_ai_uid++;
        ep.name = ai.name;
        ep.default_instance = ai.instances.empty() ? "local" : ai.instances.front().name;
        ep.outside_endpoints.push_back(ai.name + "-code");
        ai_uids[ascii_lower(ai.name)] = ep.ai_uid;
        bs.ais.push_back(std::move(ep));
    }

    for (const auto& [sid, vs] : world.store.sessions) {
        const std::string low_ai = ascii_lower(vs.info.ai_name);
        if (ai_uids.find(low_ai) == ai_uids.end()) {
            AiEndpoint ep;
            ep.ai_uid = bs.next_ai_uid++;
            ep.name = vs.info.ai_name;
            ai_uids[low_ai] = ep.ai_uid;
            bs.ais.push_back(std::move(ep));
        }
        SessionEndpoint sep;
        sep.id = sid;
        sep.ai_uid = ai_uids[low_ai];
        sep.ai_name = vs.info.ai_name;
        sep.instance = vs.info.instance.empty() ? "local" : vs.info.instance;
        sep.slug = vs.info.name;
        sep.archived = vs.info.closed || vs.info.archived;
        sep.authoritative_acceptance = true;
        sep.has_replied = std::any_of(vs.transcript.begin(), vs.transcript.end(),
                                      [](const V1Entry& e) { return e.kind == 1u; });
        if (!sep.archived && bs.continuing_sessions.find(sep.ai_uid) == bs.continuing_sessions.end()) {
            bs.continuing_sessions[sep.ai_uid] = sid;
        }
        bs.session_turns[sid] = vs.driver.next_turn;
        bs.sessions.push_back(std::move(sep));

        // Preserve any queued/held bus prompts in the session's transcript or waiting queue
        for (const V1Entry& e : vs.transcript) {
            if (e.kind == 5u) {
                BusMessage bm;
                bm.seq = bs.next_seq++;
                bm.id = "nx-v1-" + std::to_string(sid) + "-" + std::to_string(bm.seq);
                bm.sent_at_ms = world.now_ms;
                bm.delivered_at_ms = world.now_ms;
                bm.from_server = "v100000000000001";
                bm.from_ai = "peer";
                bm.to_ai = vs.info.ai_name;
                bm.to_session = sid;
                bm.origin_session = sid;
                bm.subject = "migrated-v1-bus-entry";
                bm.body = e.text;
                bm.prompt = e.bus_prompt.empty() ? e.text : e.bus_prompt;
                bm.stage = MessageStage::Delivered;
                bs.messages.push_back(std::move(bm));
            }
        }
    }

    for (const auto& [ai, vp] : world.store.latest_presence) {
        Presence p;
        p.duty = vp.duty == 1u ? Duty::Available : (vp.duty == 2u ? Duty::Off : Duty::On);
        p.since_ms = vp.since_ms;
        p.until_ms = vp.until_ms;
        p.note = vp.note;
        p.generation = vp.seq;
        bs.presences[ascii_lower(ai)] = std::move(p);
    }

    for (const V1Wake& vw : world.notes.wakes) {
        ScheduledWake sw;
        sw.id = vw.id;
        sw.author_ai = vw.author;
        sw.to_raw = vw.to;
        sw.target_ai = vw.to;
        sw.target_is_bare_ai = (vw.session == 0);
        if (vw.session != 0) {
            sw.target_identity = bs.server_guid + "." + std::to_string(vw.session);
        }
        sw.author_session = vw.session;
        sw.posted_at_ms = vw.posted_ms;
        sw.due_at_ms = vw.due_ms;
        sw.start_at_ms = vw.start_ms;
        sw.every_ms = vw.every_ms;
        sw.subject = vw.subject;
        sw.body = vw.body;
        sw.key = vw.key;
        bs.wakes.push_back(std::move(sw));
    }

    for (const V1BoardNote& vb : world.notes.board) {
        BoardNote bn;
        bn.id = vb.id;
        bn.author_ai = vb.author;
        bn.to_ai = vb.to;
        bn.posted_at_ms = vb.posted_ms;
        bn.text = vb.text;
        bn.taken_by = vb.taken_by;
        bn.taken_at_ms = vb.taken_at_ms;
        for (const V1NoteFile& nf : vb.files) {
            bn.files.push_back(NoteAttachment{
                nf.name, vb.id + "/" + nf.name, nf.size, nf.sha256_hex
            });
        }
        bs.board.push_back(std::move(bn));
    }

    return bs;
}

// `staged`, when given, is told each import domain (kAllDomains) as soon as this code has staged it, and may stop the
// staging by returning an error: the cutover's import_domain steps come from here, the real staging, never from a
// list of names.
Status stage_all_into_a2_store(const V1World& world,
                               nexus::app::store::Store& a2_store,
                               HandoverCounts& counts,
                               const std::string& blobs_dir,
                               bool write_disk_blobs,
                               const std::function<Status(std::string_view domain)>& staged = {}) {
    using nexus::app::store::AdditiveRecordBuilder;
    using nexus::app::store::ByteSpan;
    using nexus::app::store::SchemaVersion;
    const SchemaVersion v10{1, 0, 1};

    auto tx = a2_store.begin();
    std::size_t staged_records = 0;
    auto domain_staged = [&](std::string_view domain) -> Status {
        return staged ? staged(domain) : Status::Ok();
    };
    auto put_rec = [&](const std::string& kind, const std::string& key,
                       const AdditiveRecordBuilder& b) -> Status {
        auto st = tx->put(kind, key, b.finish(), v10);
        if (!st.is_ok()) return Status::IoError("A2 put(" + kind + "," + key + ") failed: " + st.message());
        ++staged_records;
        return Status::Ok();
    };

    // 1. Accounts & AIs + A4 Unix User seat allocation + credentials.json
    for (const V1Account& acc : world.registry.accounts) {
        AdditiveRecordBuilder b(v10);
        b.add_str(acc.name).add_str(acc.provider)
         .add_str(acc.billing == V1Billing::Api ? "api" : "subscription")
         .add_str(acc.label).add_u64(acc.sign_in_on_use ? 1u : 0u).add_str(acc.email);
        Status st = put_rec("account", acc.name, b);
        if (!st.ok()) return st;
        ++counts.accounts;
    }

    std::uint32_t next_hidden_uid = 451;
    for (std::size_t i = 0; i < world.registry.ais.size(); ++i) {
        const V1Ai& ai = world.registry.ais[i];
        const bool is_admin_seat = (i == 0 && ai.admin) || (i == 0 && world.registry.ais.size() == 1 && ai.admin);
        AdditiveRecordBuilder b(v10);
        b.add_str(ai.name).add_str(ai.preferred)
         .add_u64(ai.limit ? 1u : 0u).add_u64(ai.admin ? 1u : 0u).add_u64(ai.retire_at_idle ? 1u : 0u)
         .add_str(ai.memory_dir).add_u64(ai.memory_on.has_value() ? (*ai.memory_on ? 2u : 1u) : 0u)
         .add_str(ai.cairns_dir)
         .add_u64(ai.max_subagents.value_or(world.registry.max_subagents_default.value_or(32u)))
         .add_u64(static_cast<std::uint64_t>(ai.accounts.size()));
        for (const std::string& acc : ai.accounts) b.add_str(acc);
        b.add_u64(static_cast<std::uint64_t>(ai.instances.size()));
        for (const V1Instance& ins : ai.instances) {
            b.add_str(ins.name).add_str(ins.machine).add_str(ins.dir);
        }
        Status st = put_rec("ai", ai.name, b);
        if (!st.ok()) return st;

        // A4 seat assignment record
        AdditiveRecordBuilder ub(v10);
        const std::string unix_slug = is_admin_seat ? "owner-admin" : to_unix_ai_slug(ai.name);
        const std::uint64_t uid = is_admin_seat ? 0u : next_hidden_uid++;
        ub.add_str(ai.name).add_str(unix_slug).add_u64(is_admin_seat ? 1u : 0u).add_u64(uid).add_u64(450u);
        st = put_rec("ai.user_seat", ai.name, ub);
        if (!st.ok()) return st;
        ++counts.ais;
    }

    {
        AdditiveRecordBuilder mb(v10);
        mb.add_str(world.registry.home_root)
          .add_u64(world.registry.memory_default ? 1u : 0u)
          .add_u64(world.registry.max_subagents_default.value_or(32u))
          .add_u64(static_cast<std::uint64_t>(world.registry.limit_keeps_out.size()));
        for (const std::string& ko : world.registry.limit_keeps_out) mb.add_str(ko);
        Status st = put_rec("config", "ais_meta", mb);
        if (!st.ok()) return st;
    }

    if (world.registry.credentials_present) {
        AdditiveRecordBuilder cb(v10);
        cb.add_str(world.registry.credentials_canonical_json);
        Status st = put_rec("policy.credentials", "server", cb);
        if (!st.ok()) return st;
    }

    // 2. Server settings, drivers, credits, house
    {
        AdditiveRecordBuilder sb(v10);
        sb.add_str(world.server_settings.machine).add_str(world.server_settings.claude_path)
          .add_str(world.server_settings.bus_launcher)
          .add_u64(world.server_settings.prefixed_bus_names ? 1u : 0u)
          .add_u64(world.server_settings.asked_every_days)
          .add_u64(world.server_settings.mock_provider ? 1u : 0u)
          .add_u64(static_cast<std::uint64_t>(world.server_settings.dashboards.size()));
        for (const V1Dashboard& d : world.server_settings.dashboards) {
            sb.add_str(d.url).add_str(d.name);
        }
        Status st = put_rec("server.config", "settings", sb);
        if (!st.ok()) return st;
    }

    for (std::size_t i = 0; i < world.driver_table.entries.size(); ++i) {
        const V1DriverEntry& de = world.driver_table.entries[i];
        AdditiveRecordBuilder db(v10);
        db.add_str(de.kind).add_str(de.key).add_u64(static_cast<std::uint64_t>(de.words.size()));
        for (const std::string& w : de.words) db.add_str(w);
        Status st = put_rec("server.drivers", std::to_string(i), db);
        if (!st.ok()) return st;
    }

    for (const V1CreditEntry& ce : world.credits) {
        AdditiveRecordBuilder cb(v10);
        cb.add_str(ce.account).add_u64(ce.reset_at_unix_s);
        Status st = put_rec("account.credits", ce.account, cb);
        if (!st.ok()) return st;
    }

    for (std::size_t i = 0; i < world.house_records.size(); ++i) {
        AdditiveRecordBuilder hb(v10);
        hb.add_u64(static_cast<std::uint64_t>(world.house_records[i].fields.size()));
        for (const auto& [k, v] : world.house_records[i].fields) hb.add_str(k).add_str(v);
        Status st = put_rec("house.record", std::to_string(i + 1), hb);
        if (!st.ok()) return st;
    }

    if (Status st = domain_staged("ais_accounts"); !st.ok()) return st;

    // 3. Sessions, transcripts (0xA1..0xAE), prompt queues, ledger, receipts, sync counters
    {
        AdditiveRecordBuilder smb(v10);
        smb.add_u64(std::max<std::uint64_t>(1, world.store.next_session))
           .add_u64(world.store.snapshot_seq)
           .add_u64(world.store.replayed_records);
        Status st = put_rec("session.meta", "next_session", smb);
        if (!st.ok()) return st;
    }

    for (const auto& [sid, s] : world.store.sessions) {
        V1StoreState single;
        single.next_session = sid + 1;
        single.sessions.emplace(sid, s);
        const auto exact_v1_frame = encode_v1_snapshot_payload(single);

        AdditiveRecordBuilder sb(v10);
        sb.add_u64(sid).add_str(s.info.ai_name).add_str(s.info.harness).add_str(s.info.account)
          .add_str(s.info.model).add_str(s.info.effort).add_str(s.info.instance)
          .add_u64(s.info.closed ? 1u : 0u).add_u64(s.info.archived ? 1u : 0u).add_u64(s.info.archived_ms)
          .add_str(s.info.name).add_str(s.info.goal)
          .add_u64(static_cast<std::uint64_t>(s.transcript.size()))
          .add_u64(static_cast<std::uint64_t>(s.queue.size()))
          .add_bytes(ByteSpan(exact_v1_frame.data(), exact_v1_frame.size()));
        Status st = put_rec("session", std::to_string(sid), sb);
        if (!st.ok()) return st;

        ++counts.sessions_total;
        if (s.info.archived || s.info.closed) ++counts.sessions_archived;
        counts.transcript_entries += s.transcript.size();
        counts.queued_prompts += s.queue.size();
    }

    for (const V1Ownership& own : world.store.ownerships) {
        AdditiveRecordBuilder ob(v10);
        ob.add_str(own.ai_name).add_str(own.id).add_str(own.what).add_str(own.how_to_stop)
          .add_u64(own.since_ms).add_u64(own.until_ms).add_u64(own.session).add_u64(own.active ? 1u : 0u);
        Status st = put_rec("ledger.own", own.ai_name + "/" + own.id, ob);
        if (!st.ok()) return st;
        if (own.active) ++counts.active_ownerships;
        else ++counts.released_ownerships;
    }

    for (const auto& [ai, pres] : world.store.latest_presence) {
        AdditiveRecordBuilder pb(v10);
        pb.add_str(ai).add_u64(pres.seq).add_u64(pres.duty)
          .add_u64(pres.since_ms).add_u64(pres.until_ms).add_str(pres.note);
        Status st = put_rec("bus.duty", ai, pb);
        if (!st.ok()) return st;
        ++counts.presences;
    }

    for (std::size_t i = 0; i < world.store.bus_receipts.size(); ++i) {
        const V1BusReceipt& br = world.store.bus_receipts[i];
        AdditiveRecordBuilder rb(v10);
        rb.add_str(br.kind).add_str(br.raw_key).add_u64(br.counter);
        Status st = put_rec("bus.receipt", std::to_string(i), rb);
        if (!st.ok()) return st;
        ++counts.bus_receipts;
    }

    for (const auto& [client, cnt] : world.store.client_counters) {
        AdditiveRecordBuilder cb(v10);
        cb.add_str(client).add_u64(cnt);
        Status st = put_rec("sync.applied", client, cb);
        if (!st.ok()) return st;
        ++counts.client_counters;
    }

    if (Status st = domain_staged("sessions_ledger"); !st.ok()) return st;

    // 4. AI memory & cairn manifests
    for (const V1AiArtifactManifest& art : world.ai_artifacts) {
        AdditiveRecordBuilder mb(v10);
        mb.add_str(art.ai_name)
          .add_str(art.home_dir)
          .add_str(art.memory_dir)
          .add_u64(static_cast<std::uint64_t>(art.active_old_homes.size()));
        for (const std::string& oh : art.active_old_homes) mb.add_str(oh);
        mb.add_u64(static_cast<std::uint64_t>(art.memory_files.size()));
        for (const V1FileDigest& d : art.memory_files) {
            mb.add_str(d.rel_path).add_u64(d.size).add_str(d.sha256_hex);
            ++counts.memory_files;
        }
        Status st = put_rec("ai.memory", art.ai_name, mb);
        if (!st.ok()) return st;

        AdditiveRecordBuilder cb(v10);
        cb.add_str(art.ai_name)
          .add_str(art.cairns_dir)
          .add_u64(static_cast<std::uint64_t>(art.cairn_files.size()));
        for (const V1FileDigest& d : art.cairn_files) {
            cb.add_str(d.rel_path).add_u64(d.size).add_str(d.sha256_hex);
            ++counts.cairn_files;
        }
        st = put_rec("ai.cairn", art.ai_name, cb);
        if (!st.ok()) return st;
    }

    if (Status st = domain_staged("memory_cairns"); !st.ok()) return st;

    // 5. A9 Durable Bus state (NXBUS\t2) + board attachment blobs
    const auto bus_state = build_v2_bus_state(world);
    {
        AdditiveRecordBuilder bb(v10);
        bb.add_str(nexus::app::bus::encode_state(bus_state));
        Status st = put_rec("bus.engine", "state", bb);
        if (!st.ok()) return st;
    }
    counts.wakes_and_timers = world.notes.wakes.size();
    counts.board_notes = world.notes.board.size();

    for (const V1BoardNote& b : world.notes.board) {
        for (const V1NoteFile& nf : b.files) {
            AdditiveRecordBuilder ab(v10);
            ab.add_str(b.id).add_str(nf.name).add_u64(nf.size).add_str(nf.sha256_hex)
              .add_bytes(ByteSpan(nf.bytes.data(), nf.bytes.size()));
            Status st = put_rec("bus.board_attachment", b.id + "/" + nf.name, ab);
            if (!st.ok()) return st;
            if (write_disk_blobs) {
                st = write_durable_bytes(blobs_dir + "/" + b.id + "/" + nf.name, nf.bytes);
                if (!st.ok()) return st;
            }
            ++counts.board_attachments;
        }
    }

    if (Status st = domain_staged("bus_notes"); !st.ok()) return st;

    // 6. Sprint store (S7 keys)
    if (world.sprint.present) {
        {
            AdditiveRecordBuilder mb(v10);
            mb.add_str(world.sprint.meta_json);
            Status st = put_rec("sprint", "sprint/meta", mb);
            if (!st.ok()) return st;
        }
        for (const V1SprintStream& ss : world.sprint.streams) {
            AdditiveRecordBuilder b(v10);
            b.add_str(ss.id).add_str(ss.repo).add_str(ss.base_branch)
             .add_str(ss.status).add_str(ss.canonical_json);
            Status st = put_rec("sprint", "sprint/stream/" + ss.id, b);
            if (!st.ok()) return st;
            ++counts.sprint_streams;
        }
        for (const V1SprintCard& sc : world.sprint.cards) {
            AdditiveRecordBuilder b(v10);
            b.add_str(sc.id).add_str(sc.stream_id).add_str(sc.state)
             .add_str(sc.assigned_ai).add_str(sc.base_sha).add_str(sc.head_sha)
             .add_str(sc.canonical_json);
            Status st = put_rec("sprint", "sprint/card/" + sc.id, b);
            if (!st.ok()) return st;
            ++counts.sprint_cards;
        }
        for (const V1SprintRecord& r : world.sprint.consumers) {
            AdditiveRecordBuilder b(v10);
            b.add_str(r.id).add_str(r.canonical_json);
            Status st = put_rec("sprint", "sprint/consumer/" + r.id, b);
            if (!st.ok()) return st;
        }
        for (const V1SprintRecord& r : world.sprint.rows) {
            AdditiveRecordBuilder b(v10);
            b.add_str(r.id).add_str(r.canonical_json);
            Status st = put_rec("sprint", "sprint/row/" + r.id, b);
            if (!st.ok()) return st;
        }
        for (const V1SprintRecord& r : world.sprint.judges) {
            AdditiveRecordBuilder b(v10);
            b.add_str(r.id).add_str(r.canonical_json);
            Status st = put_rec("sprint", "sprint/judge/" + r.id, b);
            if (!st.ok()) return st;
        }
    }

    // 7. macOS Client (~/.nexus/client: config, kept-drafts, composers, ui-layer.json, prefs)
    if (world.client.present) {
        if (world.client.config.present) {
            AdditiveRecordBuilder cb(v10);
            cb.add_str(world.client.config.server_host)
              .add_u64(world.client.config.server_set ? 1u : 0u)
              .add_str(world.client.config.nova_config)
              .add_str(world.client.config.server_command);
            Status st = put_rec("client.config", "settings", cb);
            if (!st.ok()) return st;
        }
        for (const V1KeptDraft& kd : world.client.kept_drafts) {
            AdditiveRecordBuilder db(v10);
            db.add_str(kd.server).add_str(kd.ai).add_str(kd.draft);
            Status st = put_rec("client.kept_draft", kd.server + "/" + kd.ai, db);
            if (!st.ok()) return st;
            ++counts.client_kept_drafts;
        }
        for (const V1ComposerEntry& ce : world.client.composers) {
            AdditiveRecordBuilder cb(v10);
            cb.add_str(ce.server).add_str(ce.ai).add_str(ce.held).add_str(ce.draft);
            Status st = put_rec("client.composer", ce.server + "/" + ce.ai, cb);
            if (!st.ok()) return st;
            ++counts.client_composers;
        }
        if (world.client.ui_layer_present) {
            AdditiveRecordBuilder ub(v10);
            ub.add_str(world.client.ui_layer_canonical_json)
              .add_u64(static_cast<std::uint64_t>(world.client.ui_layer_key_count));
            Status st = put_rec("client.ui_layer", "overrides", ub);
            if (!st.ok()) return st;
            counts.client_ui_keys = world.client.ui_layer_key_count;
        }
        for (std::size_t i = 0; i < world.client.ui_layer_history_lines.size(); ++i) {
            AdditiveRecordBuilder hb(v10);
            hb.add_str(world.client.ui_layer_history_lines[i]);
            Status st = put_rec("client.ui_history", std::to_string(i), hb);
            if (!st.ok()) return st;
        }

        AdditiveRecordBuilder pb(v10);
        pb.add_str(world.client.selected_tab_raw)
          .add_str(world.client.text_scale_raw)
          .add_u64(world.client.hide_mode ? 1u : 0u)
          .add_str(world.client.layout_selected)
          .add_u64(static_cast<std::uint64_t>(world.client.tab_order.size()));
        for (const std::string& t : world.client.tab_order) pb.add_str(t);
        pb.add_u64(static_cast<std::uint64_t>(world.client.layout_tabs.size()));
        for (const V1LayoutTab& lt : world.client.layout_tabs) {
            pb.add_str(lt.key).add_str(lt.group).add_str(lt.detail);
        }
        pb.add_u64(static_cast<std::uint64_t>(world.client.terminals.size()));
        for (const std::string& td : world.client.terminals) pb.add_str(td);
        Status st = put_rec("client.prefs", "window", pb);
        if (!st.ok()) return st;
    }

    if (Status st = domain_staged("sprint_ui"); !st.ok()) return st;

    auto cst = tx->commit();
    if (!cst.is_ok()) {
        return Status::IoError("A2 atomic cutover transaction commit failed: " + cst.message());
    }
    auto kst = a2_store.compact();
    if (!kst.is_ok()) {
        return Status::IoError("A2 store SNA2 compaction failed: " + kst.message());
    }
    counts.a2_records_committed = staged_records;
    return Status::Ok();
}

std::string resolve_seat_for_account(const V1Registry& reg, std::string_view account) {
    for (const V1Ai& ai : reg.ais) {
        if (std::find(ai.accounts.begin(), ai.accounts.end(), account) != ai.accounts.end()) {
            return ai.name;
        }
    }
    return "server";
}

// The server's wrapping-key store for opts.v2_root_dir (HandoverOptions::vault_wrap_store says which).
Status handover_wrap_store(const HandoverOptions& opts, std::shared_ptr<nexus::app::vault::WrapKeyStore>& out) {
    if (opts.vault_wrap_store) {
        out = opts.vault_wrap_store;
        return Status::Ok();
    }
    const auto ws = nexus::app::vault::make_file_server_wrap_key_store(opts.v2_root_dir, out);
    if (!ws.ok()) return Status::Refused("A3 vault wrapping key: " + ws.format());
    return Status::Ok();
}

Status stage_secrets_into_a3_vault(const V1World& world,
                                   const std::string& vault_dir,
                                   const std::string& owner,
                                   const std::string& mas_owner,
                                   std::shared_ptr<nexus::app::vault::WrapKeyStore> wrap_store,
                                   HandoverCounts& counts) {
    using namespace nexus::app::vault;
    if (Status cst = check_vault_secret_names_distinct(world.secrets); !cst.ok()) return cst;
    VaultStore vault(vault_dir, std::move(wrap_store), mas_owner);
    auto vst = vault.load();
    if (!vst.ok()) {
        return Status::IoError("A3 VaultStore::load failed: " + vst.message);
    }

    std::map<std::string, PqIdentity> seat_keys;
    auto ensure_seat = [&](const std::string& seat, const std::string& ai_name,
                           bool is_admin, bool is_server) -> Status {
        if (seat_keys.find(seat) != seat_keys.end()) return Status::Ok();
        PqIdentity id;
        if (vault.find_seat(seat) != nullptr) {
            auto lst = vault.load_local_identity(seat, id);
            if (!lst.ok()) return Status::IoError("A3 load_local_identity(" + seat + "): " + lst.message);
        } else {
            auto cst = vault.create_seat_identity(seat, ai_name, parse_owner(owner), id, is_admin, is_server);
            if (!cst.ok()) return Status::IoError("A3 create_seat_identity(" + seat + "): " + cst.message);
        }
        seat_keys.emplace(seat, std::move(id));
        return Status::Ok();
    };

    Status st = ensure_seat("server", "server", /*is_admin=*/true, /*is_server=*/true);
    if (!st.ok()) return st;
    for (std::size_t i = 0; i < world.registry.ais.size(); ++i) {
        const V1Ai& ai = world.registry.ais[i];
        st = ensure_seat(ai.name, ai.name, /*is_admin=*/(i == 0 && ai.admin), /*is_server=*/false);
        if (!st.ok()) return st;
    }

    std::map<std::string, std::map<std::string, SecretBytes>> per_seat;
    for (const V1SecretFile& sec : world.secrets) {
        const std::string seat = resolve_seat_for_account(world.registry, sec.account);
        const std::string key_name = canonical_vault_secret_name(sec.account, sec.what);
        const auto [it_ins, inserted] =
            per_seat[seat].emplace(key_name, SecretBytes(sec.value.data(), sec.value.size()));
        (void)it_ins;
        if (!inserted) {
            return Status::Refused("duplicate vault secret key " + key_name + " for seat " + seat);
        }
    }

    for (const auto& [seat, entries] : per_seat) {
        std::size_t imported = 0;
        auto mst = compat::migrate_entries_to_pq_vault(vault, seat, seat_keys.at(seat), entries, &imported);
        if (!mst.ok()) {
            return Status::IoError("A3 migrate_entries_to_pq_vault(" + seat + ") failed: " + mst.message);
        }
        counts.vault_secrets += imported;
    }
    return Status::Ok();
}

} // namespace

namespace {

struct ServiceCommand {
    std::vector<std::string> argv;
    bool ignore_stop_error = false;
};

std::string format_argv_line(const std::vector<std::string>& argv) {
    std::string out;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        if (i > 0) out.push_back(' ');
        out += argv[i];
    }
    return out;
}

std::string resolve_systemctl_bin(const std::string& configured) {
    if (!configured.empty()) return configured;
    std::error_code ec;
    return fs::exists("/usr/bin/systemctl", ec) ? "/usr/bin/systemctl" : "/bin/systemctl";
}

std::string resolve_launchd_domain(const std::string& configured) {
    if (!configured.empty()) return configured;
#if !defined(_WIN32)
    return "gui/" + std::to_string(static_cast<unsigned long>(::geteuid()));
#else
    return "gui/0";
#endif
}

std::vector<ServiceCommand> build_service_commands(const HandoverOptions& opts,
                                                   const std::string& launchctl_bin,
                                                   const std::string& systemctl_bin,
                                                   const std::string& domain,
                                                   bool activating_v2) {
    std::vector<ServiceCommand> cmds;
    if (opts.v1.host == HostKind::MacOs) {
        if (!opts.v1.server_service_unit_path.empty()) {
            const char* stop_lbl = activating_v2
                ? "/com.robotgamedevelopers.nexus-server"
                : "/com.robotgamedevelopers.nexus-core";
            cmds.push_back({{launchctl_bin, "bootout", domain + stop_lbl}, true});
            cmds.push_back({{launchctl_bin, "bootstrap", domain, opts.v1.server_service_unit_path}, false});
        }
        if (!opts.v1.macos_client_plist_path.empty()) {
            cmds.push_back({{launchctl_bin, "bootout", domain + "/com.robotgamedevelopers.nexus-client"}, true});
            cmds.push_back({{launchctl_bin, "bootstrap", domain, opts.v1.macos_client_plist_path}, false});
        }
    } else if (!opts.v1.server_service_unit_path.empty()) {
        std::string unit = fs::path(opts.v1.server_service_unit_path).filename().string();
        if (unit.empty()) unit = "nexus-server.service";
        cmds.push_back({{systemctl_bin, "--user", "stop", unit}, true});
        cmds.push_back({{systemctl_bin, "--user", "daemon-reload"}, false});
        cmds.push_back({{systemctl_bin, "--user", "start", unit}, false});
    }
    return cmds;
}

Status run_posix_service_commands(const std::vector<ServiceCommand>& cmds,
                                  std::vector<std::string>& actions_out) {
    for (const ServiceCommand& cmd : cmds) {
        const std::string formatted = format_argv_line(cmd.argv);
        actions_out.push_back(formatted);
        nexus::core::platform::Handle parent_end, child_end;
        auto pst = nexus::core::platform::local_pair(parent_end, child_end);
        if (!pst.ok()) return Status::IoError("service local_pair failed: " + pst.what);

        nexus::core::platform::SpawnOptions sopts;
        sopts.argv = cmd.argv;
        sopts.handles = {{1, child_end.get()}, {2, child_end.get()}};
        nexus::core::platform::Process proc;
        auto sp = nexus::core::platform::Process::spawn(sopts, proc);
        child_end.reset();
        if (!sp.ok()) return Status::IoError("service spawn failed (" + formatted + "): " + sp.what);

        std::string output;
        char buf[1024];
        for (;;) {
            std::size_t got = 0;
            if (!nexus::core::platform::read_some(parent_end, buf, sizeof(buf), got).ok() || got == 0) break;
            if (output.size() < 4096) output.append(buf, std::min<std::size_t>(got, 4096 - output.size()));
        }
        parent_end.reset();

        nexus::core::platform::ExitStatus exit_st{};
        auto wst = proc.wait(exit_st);
        if (!wst.ok()) return Status::IoError("service wait failed (" + formatted + "): " + wst.what);
        if (exit_st.signaled) {
            return Status::IoError("service command killed by signal " + std::to_string(exit_st.code) + " (" + formatted + ")");
        }
        if (exit_st.code != 0 && !cmd.ignore_stop_error) {
            return Status::IoError("service command exited " + std::to_string(exit_st.code) +
                                   " (" + formatted + ")" + (output.empty() ? "" : ": " + output));
        }
    }
    return Status::Ok();
}

Status verify_v1_data_scopes_unchanged(const V1LoadPaths& paths,
                                       const V1Registry& reg,
                                       const V1ChecksumManifest& baseline) {
    V1LoadPaths data_only = paths;
    data_only.server_service_unit_path.clear();
    data_only.macos_client_plist_path.clear();
    V1ChecksumManifest data_now;
    Status cst = capture_v1_manifest(data_only, &reg, data_now);
    if (!cst.ok()) return cst;

    std::vector<V1FileDigest> expected_data;
    for (const V1FileDigest& d : baseline.files) {
        if (d.scope.rfind("service:", 0) != 0) expected_data.push_back(d);
    }
    if (data_now.files != expected_data) {
        return Status::ConcurrentV1Mutation("v1 file digest/mtime_ns/size/ino changed during cutover");
    }
    return Status::Ok();
}

Status verify_v1_tree_and_live_units_unchanged(const V1LoadPaths& paths,
                                               const V1World& world,
                                               const V1ChecksumManifest& baseline) {
    Status dst = verify_v1_data_scopes_unchanged(paths, world.registry, baseline);
    if (!dst.ok()) return dst;

    auto chk = [](const std::string& p, bool was_present, const std::string& exp_sha,
                  std::uint64_t exp_sz, std::int64_t exp_mtime, std::uint64_t exp_ino) -> Status {
        if (p.empty()) return Status::Ok();
        bool exists = false;
        std::uint64_t sz = 0, ino = 0;
        std::int64_t mtime = 0;
        std::string sha;
        Status st = stat_v1_regular_nofollow(p, exists, sz, mtime, ino, sha);
        if (!st.ok()) return st;
        if (exists != was_present || (exists && (sz != exp_sz || mtime != exp_mtime || ino != exp_ino || sha != exp_sha))) {
            return Status::ConcurrentV1Mutation("live service unit mutated on disk at " + p);
        }
        return Status::Ok();
    };
    Status ust = chk(paths.server_service_unit_path, world.services.server_unit_present,
                     world.services.server_unit_sha256, world.services.server_unit_bytes.size(),
                     world.services.server_unit_mtime_ns, world.services.server_unit_ino);
    if (!ust.ok()) return ust;
    return chk(paths.macos_client_plist_path, world.services.macos_client_plist_present,
               world.services.macos_client_plist_sha256, world.services.macos_client_plist_bytes.size(),
               world.services.macos_client_plist_mtime_ns, world.services.macos_client_plist_ino);
}

Status verify_v2_stores_equivalence(const V1World& expected, const HandoverOptions& opts) {
    using nexus::app::store::AdditiveRecordView;
    using nexus::app::store::ByteSpan;
    using nexus::app::store::SchemaVersion;

    auto disk_fs = nexus::app::store::make_os_fs();
    nexus::app::store::OpenOptions store_opts;
    store_opts.read_only = true;
    store_opts.create_if_missing = false;
    std::unique_ptr<nexus::app::store::Store> store;
    auto ost = nexus::app::store::Store::open(*disk_fs, opts.v2_root_dir + "/store", store_opts, store);
    if (!ost.is_ok()) return Status::Corrupt("A2 Store::open failed: " + ost.message());
    if (store->list("account").size() != expected.registry.accounts.size()) return Status::Corrupt("account count mismatch");
    if (store->list("ai").size() != expected.registry.ais.size() ||
        store->list("ai.user_seat").size() != expected.registry.ais.size()) return Status::Corrupt("AI / A4 seat mismatch");
    if (store->list("session").size() != expected.store.sessions.size()) return Status::Corrupt("session count mismatch");

    for (const auto& [sid, exp_sess] : expected.store.sessions) {
        auto rec = store->get("session", std::to_string(sid));
        if (!rec) return Status::Corrupt("missing session " + std::to_string(sid));
        SchemaVersion sv;
        AdditiveRecordView view;
        if (!AdditiveRecordView::parse(ByteSpan(rec->value.data(), rec->value.size()), sv, view).is_ok())
            return Status::Corrupt("corrupt AdditiveRecord for session " + std::to_string(sid));
        const auto raw_frame = view.bytes(14);
        if (!raw_frame) return Status::Corrupt("missing session raw frame");
        V1StoreState decoded;
        if (!parse_v1_store_bytes(encode_v1_snapshot_file(1, *raw_frame), true, {}, false, decoded).ok() ||
            decoded.sessions.count(sid) == 0 || !(decoded.sessions.at(sid) == exp_sess))
            return Status::Corrupt("session " + std::to_string(sid) + " deep field mismatch");
    }
    if (store->list("ledger.own").size() != expected.store.ownerships.size()) return Status::Corrupt("own-* ledger mismatch");
    if (store->list("sync.applied").size() != expected.store.client_counters.size()) return Status::Corrupt("sync counter mismatch");
    if (store->list("account.credits").size() != expected.credits.size()) return Status::Corrupt("credits book mismatch");
    if (expected.sprint.present &&
        (store->list("sprint", "sprint/stream/").size() != expected.sprint.streams.size() ||
         store->list("sprint", "sprint/card/").size() != expected.sprint.cards.size()))
        return Status::Corrupt("S7 sprint stream/card mismatch");
    if (expected.client.present) {
        if (store->list("client.kept_draft").size() != expected.client.kept_drafts.size() ||
            store->list("client.composer").size() != expected.client.composers.size())
            return Status::Corrupt("macOS client kept-drafts/composers mismatch");
        if (expected.client.ui_layer_present && !store->get("client.ui_layer", "overrides").has_value())
            return Status::Corrupt("missing client.ui_layer overrides");
    }
    {
        A2BusStoreBackend bus_backend(*store);
        nexus::app::bus::ManualClock clock(expected.now_ms);
        nexus::app::bus::BuiltinSecretScanner scanner;
        nexus::app::bus::NullWakeSink sink;
        nexus::app::bus::BusEngine bus(bus_backend, clock, scanner, sink);
        const auto bsnap = bus.snapshot();
        if (bsnap.wakes.size() != expected.notes.wakes.size() || bsnap.board.size() != expected.notes.board.size())
            return Status::Corrupt("A9 BusEngine wakes/board mismatch");
        for (const V1BoardNote& b : expected.notes.board) {
            for (const V1NoteFile& nf : b.files) {
                std::string disk_blob;
                if (!nexus::core::platform::read_file(opts.v2_root_dir + "/blobs/" + b.id + "/" + nf.name,
                                                      16 * 1024 * 1024, disk_blob).ok() ||
                    sha256_hex_str(disk_blob) != nf.sha256_hex)
                    return Status::Corrupt("board attachment SHA-256 mismatch for " + b.id + "/" + nf.name);
            }
        }
    }
    (void)store->close();

    // The vault is checked whether or not v1 had any secret: every staged seat opens, under the server's wrapping
    // key, and the open finds no plaintext seat key left.
    {
        std::shared_ptr<nexus::app::vault::WrapKeyStore> wrap_store;
        if (Status ws = handover_wrap_store(opts, wrap_store); !ws.ok()) return ws;
        nexus::app::vault::VaultStore vault(opts.v2_root_dir + "/vault", wrap_store, opts.mas_owner);
        if (!vault.load().ok()) return Status::Corrupt("A3 VaultStore::load failed");
        if (!vault.wraps_seat_keys()) return Status::Corrupt("A3 vault seat keys are not wrapped");
        std::vector<std::string> seats{"server"};
        for (const V1Ai& ai : expected.registry.ais) seats.push_back(ai.name);
        for (const std::string& seat : seats) {
            nexus::app::vault::PqIdentity id;
            if (vault.find_seat(seat) == nullptr || !vault.load_local_identity(seat, id).ok())
                return Status::Corrupt("missing or unreadable PQ identity for " + seat);
        }
        for (const V1SecretFile& sec : expected.secrets) {
            const std::string seat = resolve_seat_for_account(expected.registry, sec.account);
            const std::string key_name = canonical_vault_secret_name(sec.account, sec.what);
            nexus::app::vault::PqIdentity id;
            if (!vault.load_local_identity(seat, id).ok()) return Status::Corrupt("missing PQ identity for " + seat);
            nexus::app::vault::SecretBytes plain;
            if (!vault.unwrap_secret(seat == "server" ? "server" : seat, seat, key_name, id, plain).ok())
                return Status::Corrupt("failed to unwrap PQ secret " + key_name);
            if (plain.size() != sec.value.size() || std::memcmp(plain.data(), sec.value.data(), sec.value.size()) != 0)
                return Status::Corrupt("decrypted PQ secret byte mismatch for " + key_name);
        }
    }
    return Status::Ok();
}

} // namespace

AdvisoryFileLock::AdvisoryFileLock(AdvisoryFileLock&& other) noexcept
    : handle_(other.handle_), path_(std::move(other.path_)) { other.handle_ = -1; }

AdvisoryFileLock& AdvisoryFileLock::operator=(AdvisoryFileLock&& other) noexcept {
    if (this != &other) {
        release();
        handle_ = other.handle_;
        path_ = std::move(other.path_);
        other.handle_ = -1;
    }
    return *this;
}

AdvisoryFileLock::~AdvisoryFileLock() { release(); }

Status AdvisoryFileLock::try_acquire_exclusive(const std::string& path, AdvisoryFileLock& out) {
    out.release();
    if (path.empty()) return Status::Refused("empty advisory lock path");
    std::error_code ec;
    const auto lst = fs::symlink_status(path, ec);
    if (!ec && fs::exists(lst) && fs::is_symlink(lst))
        return Status::Refused("refusing symlink advisory lock target: " + path);
#if !defined(_WIN32)
    int flags = O_RDWR | O_CREAT | O_CLOEXEC;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags, 0600);
    if (fd < 0) {
#ifdef ELOOP
        if (errno == ELOOP) return Status::Refused("refusing symlink advisory lock target: " + path);
#endif
        return Status::IoError("open failed for advisory lock " + path);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return Status::Refused("advisory lock target is not a regular file: " + path);
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int e = errno;
        ::close(fd);
        if (e == EWOULDBLOCK || e == EAGAIN)
            return Status::Busy("v1 advisory lock held exclusively: " + path);
        return Status::IoError("flock(LOCK_EX|LOCK_NB) failed at " + path);
    }
    out.handle_ = static_cast<std::intptr_t>(fd);
    out.path_ = path;
    return Status::Ok();
#else
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    HANDLE h = ::CreateFileW(fs::path(path).wstring().c_str(), GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return Status::IoError("CreateFileW failed for " + path);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        ::CloseHandle(h);
        return Status::Refused("advisory lock target is reparse point or directory: " + path);
    }
    OVERLAPPED ov{};
    if (!::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &ov)) {
        const DWORD err = ::GetLastError();
        ::CloseHandle(h);
        return (err == ERROR_LOCK_VIOLATION) ? Status::Busy("v1 LockFileEx held: " + path)
                                             : Status::IoError("LockFileEx failed at " + path);
    }
    out.handle_ = reinterpret_cast<std::intptr_t>(h);
    out.path_ = path;
    return Status::Ok();
#endif
}

void AdvisoryFileLock::release() noexcept {
    if (handle_ == -1) return;
#if !defined(_WIN32)
    const int fd = static_cast<int>(handle_);
    (void)::flock(fd, LOCK_UN);
    ::close(fd);
#else
    HANDLE h = reinterpret_cast<HANDLE>(handle_);
    OVERLAPPED ov{};
    (void)::UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov);
    ::CloseHandle(h);
#endif
    handle_ = -1;
    path_.clear();
}

DryRunServiceController::DryRunServiceController(std::string launchd_domain)
    : launchd_domain_(std::move(launchd_domain)) {}

Status DryRunServiceController::activate_v2(const HandoverOptions& opts, std::vector<std::string>& actions_out) {
    ++activate_calls_;
    for (const auto& c : build_service_commands(opts, "launchctl", "systemctl", launchd_domain_, true))
        actions_out.push_back(format_argv_line(c.argv));
    return Status::Ok();
}

Status DryRunServiceController::restore_v1(const HandoverOptions& opts, std::vector<std::string>& actions_out) {
    ++restore_calls_;
    for (const auto& c : build_service_commands(opts, "launchctl", "systemctl", launchd_domain_, false))
        actions_out.push_back(format_argv_line(c.argv));
    return Status::Ok();
}

PosixSubprocessServiceController::PosixSubprocessServiceController() = default;
PosixSubprocessServiceController::PosixSubprocessServiceController(Config cfg) : cfg_(std::move(cfg)) {}

Status PosixSubprocessServiceController::activate_v2(const HandoverOptions& opts, std::vector<std::string>& actions_out) {
    return run_posix_service_commands(
        build_service_commands(opts, cfg_.launchctl_executable, resolve_systemctl_bin(cfg_.systemctl_executable),
                               resolve_launchd_domain(cfg_.launchd_domain), true),
        actions_out);
}

Status PosixSubprocessServiceController::restore_v1(const HandoverOptions& opts, std::vector<std::string>& actions_out) {
    return run_posix_service_commands(
        build_service_commands(opts, cfg_.launchctl_executable, resolve_systemctl_bin(cfg_.systemctl_executable),
                               resolve_launchd_domain(cfg_.launchd_domain), false),
        actions_out);
}

HandoverEngine::HandoverEngine(HandoverObserver* observer) : observer_(observer) {}
HandoverEngine::~HandoverEngine() { release_quiesce_locks(); }

void HandoverEngine::emit(std::string_view op, std::string_view domain) {
    if (observer_ != nullptr) observer_->on_step(op, domain);
}

Status HandoverEngine::acquire_quiesce_locks(const V1LoadPaths& paths) {
    release_quiesce_locks();
    std::error_code ec;
    if (!paths.v1_server_dir.empty()) {
        const auto sst = fs::symlink_status(paths.v1_server_dir, ec);
        if (sst.type() == fs::file_type::none) return Status::IoError("could not look at " + paths.v1_server_dir);
        if (fs::exists(sst)) {
            if (fs::is_symlink(sst) || !fs::is_directory(sst))
                return Status::Refused("refusing symlink or non-directory v1_server_dir: " + paths.v1_server_dir);
            for (const char* sub : {"/store", "/supervise"}) {
                Status bst = check_v1_flock_not_busy(paths.v1_server_dir + sub);
                if (!bst.ok()) return bst;
            }
            AdvisoryFileLock srv_lock;
            Status lst = AdvisoryFileLock::try_acquire_exclusive(paths.v1_server_dir + "/.cutover.lock", srv_lock);
            if (!lst.ok()) return lst;
            quiesce_locks_.push_back(std::move(srv_lock));
        }
    }
    if (!paths.v1_client_dir.empty()) {
        const auto cst = fs::symlink_status(paths.v1_client_dir, ec);
        if (cst.type() == fs::file_type::none) {
            release_quiesce_locks();
            return Status::IoError("could not look at " + paths.v1_client_dir);
        }
        if (fs::exists(cst)) {
            if (fs::is_symlink(cst) || !fs::is_directory(cst)) {
                release_quiesce_locks();
                return Status::Refused("refusing symlink or non-directory v1_client_dir: " + paths.v1_client_dir);
            }
            for (const char* lname : {"/kept-drafts.lock", "/composers.lock"}) {
                AdvisoryFileLock cli_lock;
                Status lst = AdvisoryFileLock::try_acquire_exclusive(paths.v1_client_dir + lname, cli_lock);
                if (!lst.ok()) {
                    release_quiesce_locks();
                    return lst;
                }
                quiesce_locks_.push_back(std::move(cli_lock));
            }
        }
    }
    return Status::Ok();
}

void HandoverEngine::release_quiesce_locks() noexcept { quiesce_locks_.clear(); }

HandoverReport HandoverEngine::dry_run(const HandoverOptions& opts) {
    HandoverReport rep;
    rep.dry_run = true;
    phase_ = HandoverPhase::DryRunOk;
    emit("dry_run_begin");

    V1World world;
    rep.status = load_v1_world(opts.v1, world);
    if (!rep.status.ok()) {
        phase_ = HandoverPhase::V1Running;
        emit("dry_run_end");
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        return rep;
    }
    rep.v1_baseline_sha256 = world.baseline_manifest.combined_sha256;

    nexus::app::store::MemFs mem_fs;
    nexus::app::store::OpenOptions store_opts;
    std::unique_ptr<nexus::app::store::Store> mem_store;
    auto ost = nexus::app::store::Store::open(mem_fs, "/dryrun/store", store_opts, mem_store);
    if (!ost.is_ok()) {
        rep.status = Status::IoError("MemFs A2 open failed: " + ost.message());
        phase_ = HandoverPhase::V1Running;
        emit("dry_run_end");
        return rep;
    }

    rep.status = stage_all_into_a2_store(world, *mem_store, rep.counts, "", /*write_disk_blobs=*/false);
    if (rep.status.ok()) rep.status = check_vault_secret_names_distinct(world.secrets);
    if (rep.status.ok()) {
        rep.counts.vault_secrets = world.secrets.size();
        A2BusStoreBackend bus_backend(*mem_store);
        nexus::app::bus::ManualClock clock(world.now_ms);
        nexus::app::bus::BuiltinSecretScanner scanner;
        nexus::app::bus::NullWakeSink sink;
        nexus::app::bus::BusEngine bus(bus_backend, clock, scanner, sink);
        const auto snap = bus.snapshot();
        if (snap.wakes.size() != world.notes.wakes.size() || snap.board.size() != world.notes.board.size())
            rep.status = Status::Corrupt("dry-run A9 BusEngine state count mismatch");
    }

    Status vst = verify_v1_manifest(opts.v1, &world.registry, world.baseline_manifest);
    rep.v1_byte_identical = vst.ok();
    if (!vst.ok() && rep.status.ok()) rep.status = Status::ConcurrentV1Mutation(vst.message);

    phase_ = HandoverPhase::V1Running;
    emit("dry_run_end");
    rep.phase = phase_;
    rep.active_engine = active_engine_;
    rep.service_owner = service_owner_;
    rep.marker = cutover_marker_;
    rep.v2_fenced = v2_fenced_;
    return rep;
}

Status HandoverEngine::perform_rollback_internal(const HandoverOptions& opts,
                                                 const V1World* world,
                                                 bool from_health_fail,
                                                 bool force_unit_restore,
                                                 bool v1_tree_known_dirty,
                                                 std::string_view reason,
                                                 std::vector<std::string>& service_actions,
                                                 std::string& rescue_banner_out) {
    DryRunServiceController dry_ctrl; PosixSubprocessServiceController live_ctrl;
    ServiceController& ctrl = opts.service_controller ? *opts.service_controller : (dry_run_controller_allowed(opts) ? static_cast<ServiceController&>(dry_ctrl) : static_cast<ServiceController&>(live_ctrl));

    v2_fenced_ = true;
    l3_last_good_ = "v1";
    l3_probation_ = "none";
    if (from_health_fail) v2_shunned_ = true;
    else { a2_committed_ = false; v2_health_ = "none"; }

    Status svc_restore_st = Status::Ok();
    bool any_unit_restored = false;
    if (!opts.v2_root_dir.empty()) {
        (void)write_durable_text(opts.v2_root_dir + "/v2.fenced", std::string(reason) + "\n");

        const std::string l3_dir = opts.v2_root_dir + "/core";
        const auto now_ms =
            static_cast<std::int64_t>(world != nullptr ? world->now_ms : migration_clock(opts.v1).now_ms());
        nexus::core::record::CoreRecord rec;
        if (nexus::core::record::load(l3_dir, rec, nullptr, /*allow_missing=*/true).ok()) {
            if (rec.probation.active)
                (void)nexus::core::record::rollback_probation(rec, std::string(reason), now_ms);
            else if (from_health_fail && rec.last_good.id == opts.v2_build_id)
                // v2's probation was committed (a cutover stopped after its L3 commit, or a committed one rolled
                // back): step last_good back to v1 and shun v2, as core's own rollback does (core/supervisor/cli.cpp).
                // shun_build alone would leave the shunned v2 as last_good.
                (void)nexus::core::record::step_back_good_ring(rec, std::string(reason), now_ms);
            else if (from_health_fail)
                (void)nexus::core::record::shun_build(rec, opts.v2_build_id, std::string(reason), now_ms);
            if (!v1_bootable_) {
                rec.rescue_build = opts.v2_build_id;
                rec.rescue_reason = std::string(reason);
            }
            (void)nexus::core::record::save(l3_dir, rec);
        }

        const std::string backup_dir = opts.v2_root_dir + "/service-backup";
        auto restore_if_changed = [&](const std::string& live_path, const std::string& bak_path) {
            if (live_path.empty() || !svc_restore_st.ok()) return;
            std::string bak, cur;
            if (nexus::core::platform::read_file(bak_path, 1024 * 1024, bak).ok()) {
                if (!nexus::core::platform::read_file(live_path, 1024 * 1024, cur).ok() || cur != bak) {
                    Status ws = write_durable_text(live_path, bak);
                    if (!ws.ok()) {
                        svc_restore_st = ws;
                        return;
                    }
                    any_unit_restored = true;
                }
            }
        };
        restore_if_changed(opts.v1.server_service_unit_path, backup_dir + "/v1-server.unit");
        if (opts.v1.host == HostKind::MacOs)
            restore_if_changed(opts.v1.macos_client_plist_path, backup_dir + "/v1-client.plist");
    }
    // An early abort may have stopped v1 before creating the v2 state directory.
    if (svc_restore_st.ok() && (any_unit_restored || force_unit_restore))
        svc_restore_st = ctrl.restore_v1(opts, service_actions);

    // Leave the previous marker available for retry if service restoration fails.
    if (svc_restore_st.ok() && !opts.v2_root_dir.empty())
        svc_restore_st = write_durable_text(opts.v2_root_dir + "/cutover.marker", "rolled_back\n");
    if (svc_restore_st.ok())
        cutover_marker_ = CutoverMarker::RolledBack;

    bool v1_engine_intact = (v1_baseline_hash_ == 0 || v1_disk_hash_ == v1_baseline_hash_);
    if (v1_engine_intact && !v1_tree_known_dirty && !captured_manifest_.files.empty()) {
        if (!verify_v1_manifest(opts.v1, world ? &world->registry : nullptr, captured_manifest_).ok())
            v1_engine_intact = false;
    }

    if (v1_bootable_ && v1_engine_intact && svc_restore_st.ok()) {
        phase_ = HandoverPhase::RolledBackToV1;
        active_engine_ = ActiveEngine::V1;
        service_owner_ = ServiceOwner::V1;
        v1_quiesced_ = false;
        v1_concurrent_dirty_ = false;
        release_quiesce_locks();
    } else {
        phase_ = HandoverPhase::L9Rescue;
        active_engine_ = ActiveEngine::Rescue;
        service_owner_ = ServiceOwner::Rescue;
        rescue_banner_out = "NEXUS L9 RESCUE [Ctrl+Alt+Shift+Esc] — v2 cutover failed (" +
                            std::string(reason) + ") and v1 fallback is unbootable; stores fenced";
    }
    return svc_restore_st;
}

#if !defined(NEXUS_ENABLE_CUTOVER)
#define NEXUS_ENABLE_CUTOVER 0
#endif

bool HandoverEngine::cutover_enabled_in_build() noexcept { return NEXUS_ENABLE_CUTOVER != 0; }

namespace {
// The one refusal of a build not configured to cut over: said before any lock, unit, marker or backup is touched.
HandoverReport cutover_not_built() {
    HandoverReport rep;
    rep.status = Status::Refused(
        "v1 -> v2 cutover is not built in: review findings C1-C5 and H1-H3 are open (the unit boots a deleted "
        "core, the login item opens no window, it commits without v2 having run, v2 never reads the migrated bus "
        "state, a re-run destroys the only v1 backup, recover_interrupted has no caller, rollback drops what v2 "
        "did, an abort reports RolledBackToV1 with v1 stopped); nothing was touched. Configure with "
        "-DNEXUS_ENABLE_CUTOVER=ON to build a cutover that runs",
        "fix the findings, then configure with -DNEXUS_ENABLE_CUTOVER=ON");
    return rep;
}
} // namespace

HandoverReport HandoverEngine::execute_cutover(const HandoverOptions& opts,
                                               const HealthProbeFn& health_probe) {
    HandoverReport rep;
    if (!cutover_enabled_in_build()) return cutover_not_built();
    auto fill_rep = [&]() {
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
    };

    if (!dry_run_controller_allowed(opts) && dynamic_cast<DryRunServiceController*>(opts.service_controller) != nullptr) { rep.status = Status::Refused("live cutover refuses DryRunServiceController (a test stand-in that runs nothing)"); fill_rep(); return rep; }
    // A failed or interrupted switch must be recovered before staging can replace its stores.
    if (!opts.v2_root_dir.empty()) {
        const auto path = opts.v2_root_dir + "/cutover.marker";
        std::error_code ec;
        const bool present = fs::exists(path, ec);
        std::string marker;
        if (ec || (present && !nexus::core::platform::read_file(path, 256, marker).ok())) {
            rep.status = Status::IoError("cannot read the existing cutover marker");
            fill_rep();
            return rep;
        }
        if (present && marker != "rolled_back\n") {
            rep.status = Status::Refused(
                marker == "committed\n" ? "cutover already committed on this host" :
                marker == "probation\n" ? "cutover is in probation on this host" :
                                            "cutover marker requires recovery",
                "recover the previous cutover or roll back to v1 before retrying");
            fill_rep();
            return rep;
        }
    }
    if (!health_probe) {
        rep.status = Status::Refused(
            "live cutover requires a non-empty health_probe (t-v2-cutover-n1)",
            "supply a health_probe callback that verifies v2 booted and served a real check");
        fill_rep();
        return rep;
    }
    v1_bootable_ = true;
    Status qst = acquire_quiesce_locks(opts.v1);
    if (!qst.ok()) { rep.status = qst; fill_rep(); return rep; }

    phase_ = HandoverPhase::Quiesced;
    active_engine_ = ActiveEngine::Quiesced;
    service_owner_ = ServiceOwner::V1;
    v1_quiesced_ = true;
    v1_baseline_hash_ = 0;
    v1_concurrent_dirty_ = false;
    imported_.clear();
    a2_committed_ = false;
    l3_probation_ = "none";
    v2_shunned_ = false;
    cutover_marker_ = CutoverMarker::Absent;
    v2_health_ = "none";
    v2_fenced_ = true;
    v1_epoch_writes_ = 0;
    ++attempts_;
    emit("quiesce");
    // v1's fallback may be found unbootable at any point while it is stopped; from then on every way this attempt
    // ends that would hand back to v1 ends in L9 Rescue (the model's InjectV1Unbootable, allowed from Quiesced on).
    if (!v1_found_bootable(opts)) {
        v1_bootable_ = false;
        emit("v1_unbootable");
    }

    auto abort_pre = [&](const V1World* w, Status st, std::string_view why = {}) -> HandoverReport {
        // Cutover H3 (t-v2-cutover-h3): v1 was stopped/quiesced before cutover, so any pre-activation
        // abort MUST call ctrl.restore_v1() (force_unit_restore = true) before reporting RolledBackToV1.
        (void)perform_rollback_internal(opts, w, false, /*force_unit_restore=*/true, false,
                                        why.empty() ? std::string_view(st.message) : why,
                                        rep.service_actions, rep.rescue_banner);
        emit("abort_pre");
        rep.status = std::move(st);
        fill_rep();
        return rep;
    };

    if (opts.v2_root_dir.empty())
        return abort_pre(nullptr, Status::Refused("v2_root_dir must not be empty"), "empty v2_root_dir");
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    if (test_faults(opts).crash_at == CrashPoint::AfterQuiesce)
        return abort_pre(nullptr, Status::IoError("crash injected at AfterQuiesce; rolled back cleanly"),
                         "simulated crash after quiesce");
#endif

    V1World world;
    Status lst = load_v1_world_quiesced(opts.v1, world, /*quiesce_locks_held=*/true);
    if (!lst.ok()) return abort_pre(nullptr, std::move(lst));

    const std::string l3_dir = opts.v2_root_dir + "/core";
    std::string staged_v2_server_unit, staged_v2_client_plist;
    if (!opts.v1.server_service_unit_path.empty()) {
        const auto kind = (opts.v1.host == HostKind::MacOs)
            ? nexus::core::boot::Service::launchd : nexus::core::boot::Service::systemd;
        auto bst = nexus::core::boot::service_text(kind, opts.v2_boot_executable, l3_dir, staged_v2_server_unit);
        if (!bst.ok()) return abort_pre(nullptr, Status::Refused("core::boot::service_text refused: " + bst.what), bst.what);
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
        const bool check_boot_target = !test_faults(opts).skip_v2_boot_target_check;
#else
        const bool check_boot_target = true;
#endif
        if (check_boot_target) {
            if (Status vt = verify_v2_boot_target_installed(opts.v2_boot_executable, l3_dir); !vt.ok()) {
                return abort_pre(nullptr, std::move(vt));
            }
        }
    }
    if (opts.v1.host == HostKind::MacOs && !opts.v1.macos_client_plist_path.empty())
        staged_v2_client_plist = render_v2_macos_client_plist(opts.v2_window_executable, opts.v2_root_dir);

    captured_manifest_ = world.baseline_manifest;
    rep.v1_baseline_sha256 = captured_manifest_.combined_sha256;
    phase_ = HandoverPhase::Snapshotted;
    v1_baseline_hash_ = v1_disk_hash_;
    emit("snapshot");

    (void)write_durable_text(opts.v2_root_dir + "/v2.fenced", "staging\n");
    (void)write_durable_text(opts.v2_root_dir + "/v1-baseline.sha256", captured_manifest_.combined_sha256 + "\n");
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    if (test_faults(opts).crash_at == CrashPoint::AfterSnapshot)
        return abort_pre(&world, Status::IoError("crash injected at AfterSnapshot; rolled back cleanly"),
                         "simulated crash after snapshot");
#endif

    {
        std::error_code ec;
        for (const char* sub : {"/store", "/vault", "/blobs"})
            fs::remove_all(opts.v2_root_dir + sub, ec);
        // Cutover C1: never remove_all <v2_root>/core — it holds installed boot, cores/,
        // current, fallback, and apps/ that the generated service unit boots. Reset only
        // stale L3 survival record files before re-initializing survival storage.
        for (const char* rec_file : {"record.slot.a", "record.slot.b", "ballast", "record", "record.lock"})
            fs::remove(l3_dir + "/" + rec_file, ec);
        nexus::core::record::SurvivalOptions surv{opts.l3_slot_bytes, opts.l3_ballast_bytes};
        auto ist = nexus::core::record::init_survival_storage(l3_dir, surv);
        if (!ist.ok()) return abort_pre(&world, Status::IoError("L3 init_survival_storage failed: " + ist.what));

        nexus::core::record::CoreRecord rec;
        (void)nexus::core::record::set_last_good(rec, {opts.v1_build_id, opts.v1.v1_server_dir, 1, 0, 1, 1});
        (void)nexus::core::record::begin_probation(
            rec, {opts.v2_build_id, opts.v2_boot_executable, 1, 0, 2, 1},
            static_cast<std::int64_t>(world.now_ms), static_cast<std::int64_t>(world.now_ms + 120000));
        auto sst = nexus::core::record::save(l3_dir, rec);
        if (!sst.ok()) return abort_pre(&world, Status::IoError("L3 save failed: " + sst.what));
    }

    // Write-once v1 service-unit backup preservation (t-v2-cutover-c5): never overwrite an existing
    // v1 backup from a prior cutover run with a potentially already-swapped v2 unit.
    {
        std::error_code bak_ec;
        const std::string srv_bak = opts.v2_root_dir + "/service-backup/v1-server.unit";
        if (world.services.server_unit_present && !fs::exists(srv_bak, bak_ec)) {
            if (bak_ec) return abort_pre(&world, Status::IoError("cannot inspect server service backup"));
            Status bst = write_durable_text(srv_bak, world.services.server_unit_bytes);
            if (!bst.ok()) return abort_pre(&world, std::move(bst));
        }
        const std::string cli_bak = opts.v2_root_dir + "/service-backup/v1-client.plist";
        if (world.services.macos_client_plist_present && !fs::exists(cli_bak, bak_ec)) {
            if (bak_ec) return abort_pre(&world, Status::IoError("cannot inspect client service backup"));
            Status bst = write_durable_text(cli_bak, world.services.macos_client_plist_bytes);
            if (!bst.ok()) return abort_pre(&world, std::move(bst));
        }
    }
    if (!staged_v2_server_unit.empty())
        (void)write_durable_text(opts.v2_root_dir + "/service-staged/v2-server.unit", staged_v2_server_unit);
    if (!staged_v2_client_plist.empty())
        (void)write_durable_text(opts.v2_root_dir + "/service-staged/v2-client.plist", staged_v2_client_plist);

    phase_ = HandoverPhase::Importing;
    l3_probation_ = "v2";
    cutover_marker_ = CutoverMarker::Staged;
    (void)write_durable_text(opts.v2_root_dir + "/cutover.marker", "staged\n");
    emit("begin_import");

    // Each import_domain step is told by the staging code as it stages that domain (M15 of the 2026-12-22 audit):
    // a partial import is what the trace sees.
    bool stopped_short = false;  // only a test fault (IncompleteImport) stops the staging and goes on
    auto domain_staged = [&](std::string_view domain) -> Status {
        imported_.insert(std::string(domain));
        emit("import_domain", domain);
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
        if (imported_.size() == 3u && test_faults(opts).crash_at == CrashPoint::MidImport)
            return Status::IoError("crash injected at MidImport; rolled back cleanly");
        if (imported_.size() == 3u && test_faults(opts).trace_bug == TraceBug::IncompleteImport) {
            stopped_short = true;
            return Status::IoError("staging stopped short (test fault IncompleteImport)");
        }
#endif
        return Status::Ok();
    };
    {
        auto disk_fs = nexus::app::store::make_os_fs();
        nexus::app::store::OpenOptions store_opts;
        std::unique_ptr<nexus::app::store::Store> a2_store;
        auto ost = nexus::app::store::Store::open(*disk_fs, opts.v2_root_dir + "/store", store_opts, a2_store);
        if (!ost.is_ok()) return abort_pre(&world, Status::IoError("A2 Store::open failed: " + ost.message()));
        Status sst = stage_all_into_a2_store(world, *a2_store, rep.counts, opts.v2_root_dir + "/blobs", true,
                                             domain_staged);
        (void)a2_store->close();
        if (!sst.ok() && !stopped_short) return abort_pre(&world, std::move(sst));
        if (!stopped_short) {
            std::shared_ptr<nexus::app::vault::WrapKeyStore> wrap_store;
            Status vst = handover_wrap_store(opts, wrap_store);
            if (vst.ok()) {
                vst = stage_secrets_into_a3_vault(world, opts.v2_root_dir + "/vault", opts.owner, opts.mas_owner, wrap_store,
                                                  rep.counts);
            }
            if (!vst.ok()) return abort_pre(&world, std::move(vst));
            if (Status dst = domain_staged("vault_secrets"); !dst.ok()) return abort_pre(&world, std::move(dst));
        }
    }

    auto abort_concurrent = [&](Status st) -> HandoverReport {
        v1_concurrent_dirty_ = true;
        emit("concurrent_v1_write");
        (void)perform_rollback_internal(opts, &world, false, false, /*v1_tree_known_dirty=*/true,
                                        st.message, rep.service_actions, rep.rescue_banner);
        emit("abort_concurrent_v1");
        rep.v1_byte_identical = false;
        rep.status = Status::ConcurrentV1Mutation(st.message, st.fix);
        fill_rep();
        return rep;
    };

    if (Status pre_chk = verify_v1_tree_and_live_units_unchanged(opts.v1, world, captured_manifest_); !pre_chk.ok())
        return abort_concurrent(std::move(pre_chk));

    // Enter CutoverProbation WITH live service units STILL owned by v1!
    phase_ = HandoverPhase::CutoverProbation;
    active_engine_ = ActiveEngine::V2Probation;
    service_owner_ = ServiceOwner::V1;
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    if (test_faults(opts).trace_bug == TraceBug::EarlyUnitSwap) service_owner_ = ServiceOwner::V2Staged;
#endif
    a2_committed_ = (imported_.size() == std::size(kAllDomains));
    cutover_marker_ = CutoverMarker::Probation;
    v2_health_ = "probing";
    (void)write_durable_text(opts.v2_root_dir + "/cutover.marker", "probation\n");
    emit("enter_probation");

#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    if (test_faults(opts).trace_bug == TraceBug::PromoteUnhealthy) {
        phase_ = HandoverPhase::V2Committed;
        active_engine_ = ActiveEngine::V2;
        service_owner_ = ServiceOwner::V2;
        l3_last_good_ = "v2";
        l3_probation_ = "none";
        cutover_marker_ = CutoverMarker::Committed;
        v2_health_ = "fail";
        v2_fenced_ = false;
        emit("faulty_unhealthy");
        rep.status = Status::Ok();
        fill_rep();
        return rep;
    }
#endif

    std::string health_err;
    bool healthy = true;
#if defined(NEXUS_MIGRATION_TEST_SEAM) && NEXUS_MIGRATION_TEST_SEAM
    const bool crash_before_probe = test_faults(opts).crash_at == CrashPoint::BeforeHealthProbe;
#else
    const bool crash_before_probe = false;
#endif
    if (crash_before_probe) {
        healthy = false;
        health_err = "v2 crashed before L7 initial health probe ready";
    } else if (Status eq_st = verify_v2_stores_equivalence(world, opts); !eq_st.ok()) {
        healthy = false;
        health_err = "v2 store-equivalence probe failed: " + eq_st.message;
    } else if (!health_probe) {
        healthy = false;
        health_err = "missing required L7 health_probe (t-v2-cutover-n1)";
    } else {
        healthy = health_probe(opts.v2_root_dir, health_err);
    }

    if (!healthy) {
        v2_health_ = "fail";
        (void)perform_rollback_internal(opts, &world, /*from_health_fail=*/true, false, false,
                                        health_err.empty() ? "L7 health probe failed" : health_err,
                                        rep.service_actions, rep.rescue_banner);
        emit("fail_health");
        rep.status = Status::HealthFailed(health_err.empty() ? "L7 health probe failed" : health_err,
                                          "v2 shunned in L3 and rolled back with live v1 units untouched");
        fill_rep();
        if (phase_ == HandoverPhase::RolledBackToV1)
            rep.v1_byte_identical = verify_v1_tree_and_live_units_unchanged(opts.v1, world, captured_manifest_).ok();
        return rep;
    }

    // Post-probe v1_byte_identical re-verification BEFORE live unit file modification or swap!
    if (Status post_chk = verify_v1_tree_and_live_units_unchanged(opts.v1, world, captured_manifest_); !post_chk.ok())
        return abort_concurrent(std::move(post_chk));

    // Only now swap launchd/systemd unit files + activate via ServiceController + commit L3 probation!
    DryRunServiceController dry_ctrl; PosixSubprocessServiceController live_ctrl;
    ServiceController& ctrl = opts.service_controller ? *opts.service_controller : (dry_run_controller_allowed(opts) ? static_cast<ServiceController&>(dry_ctrl) : static_cast<ServiceController&>(live_ctrl));

    v2_health_ = "pass";
    service_owner_ = ServiceOwner::V2Staged;
    emit("stage_units");

    auto abort_activation = [&](Status st, bool force_svc, bool dirty) -> HandoverReport {
        v2_health_ = "fail";
        (void)perform_rollback_internal(opts, &world, /*from_health_fail=*/true, force_svc, dirty,
                                        st.message, rep.service_actions, rep.rescue_banner);
        emit("fail_activation");
        rep.v1_byte_identical = !dirty && (phase_ == HandoverPhase::RolledBackToV1
            ? verify_v1_manifest(opts.v1, &world.registry, captured_manifest_).ok() : false);
        rep.status = std::move(st);
        fill_rep();
        return rep;
    };

    Status unit_st = Status::Ok();
    if (!opts.v1.server_service_unit_path.empty())
        unit_st = write_durable_text(opts.v1.server_service_unit_path, staged_v2_server_unit);
    if (unit_st.ok() && opts.v1.host == HostKind::MacOs && !opts.v1.macos_client_plist_path.empty())
        unit_st = write_durable_text(opts.v1.macos_client_plist_path, staged_v2_client_plist);
    if (!unit_st.ok()) return abort_activation(std::move(unit_st), false, false);

    if (Status act_st = ctrl.activate_v2(opts, rep.service_actions); !act_st.ok())
        return abort_activation(std::move(act_st), true, false);

    if (Status final_chk = verify_v1_data_scopes_unchanged(opts.v1, world.registry, captured_manifest_); !final_chk.ok())
        return abort_activation(Status::ConcurrentV1Mutation(final_chk.message), true, true);

    {
        nexus::core::record::CoreRecord rec;
        if (!nexus::core::record::load(l3_dir, rec).ok() ||
            !nexus::core::record::commit_probation(rec).ok() ||
            !nexus::core::record::save(l3_dir, rec).ok())
            return abort_activation(Status::IoError("L3 commit_probation failed"), true, false);
    }
    l3_last_good_ = "v2";
    l3_probation_ = "none";
    emit("l3_commit");

    // The cutover is committed only when cutover.marker says "committed\n": recover_interrupted reads nothing else,
    // and rolls any other marker back. So the fence comes off first, then the marker is written, and only then is
    // the cutover committed and reported Ok. A failed write of either fails stop (row 3.8, JOBS-1): the failure is
    // reported by name, memory stays as the disk now is (never V2Committed, so v1 and v2 both refuse live writes),
    // and nothing more is written. What then settles the host is recover_interrupted (which reads the marker) or
    // rollback_to_v1; neither has a caller in any build yet, and the cutover itself is built only with
    // NEXUS_ENABLE_CUTOVER, so the words below say what to run, not that anything runs it.
    auto fail_stop = [&](Status st, std::string_view op) -> HandoverReport {
        emit(op);
        rep.status = std::move(st);
        fill_rep();
        return rep;
    };
    const std::string settle =
        "the host stays mid-cutover until HandoverEngine::recover_interrupted (it reads cutover.marker) or "
        "rollback_to_v1 runs; nothing calls either yet";
    const std::string fence_path = opts.v2_root_dir + "/v2.fenced";
    std::error_code fence_ec;
    fs::remove(fence_path, fence_ec);
    if (fence_ec)
        return fail_stop(Status::IoError("cannot remove " + fence_path + " (" + fence_ec.message() +
                                             "); the cutover is not committed and stops here",
                                         "remove what blocks v2.fenced; " + settle +
                                             ", and with \"probation\" in the marker either rolls back to v1"),
                         "fence_remove_failed");
    v2_fenced_ = false;
    emit("unfence");

    const std::string marker_path = opts.v2_root_dir + "/cutover.marker";
    if (Status mst = write_durable_text(marker_path, "committed\n"); !mst.ok()) {
        // durable_replace can fail after its rename landed (the final directory sync): then "committed" is what the
        // marker says now, but not known durable. That is uncertain, never "not written".
        std::string now;
        if (nexus::core::platform::read_file(marker_path, 256, now).ok() && now == "committed\n") {
            cutover_marker_ = CutoverMarker::Committed;
            return fail_stop(Status::Uncertain("cutover.marker says \"committed\" but is not known durable (" +
                                                   mst.message + "); the cutover is not reported committed and "
                                                   "stops here",
                                               "do not run the cutover again; " + settle +
                                                   ", and keeps v2 if the marker still says \"committed\""),
                             "marker_write_uncertain");
        }
        return fail_stop(Status::IoError("the committed cutover.marker was not written (" + mst.message +
                                             "); the cutover is not committed and stops here",
                                         "clear what blocks " + marker_path + "; " + settle +
                                             ", and with \"probation\" in the marker either rolls back to v1"),
                         "marker_write_failed");
    }

    phase_ = HandoverPhase::V2Committed;
    active_engine_ = ActiveEngine::V2;
    service_owner_ = ServiceOwner::V2;
    cutover_marker_ = CutoverMarker::Committed;
    v2_health_ = "pass";
    emit("pass_health");

    rep.v1_byte_identical = true;
    rep.status = Status::Ok();
    fill_rep();
    return rep;
}

HandoverReport HandoverEngine::recover_interrupted(const HandoverOptions& opts) {
    if (!cutover_enabled_in_build()) return cutover_not_built();
    HandoverReport rep;
    // As execute_cutover and rollback_to_v1: a recovery restores live units, so a stand-in controller that runs
    // nothing is refused before any marker, record or unit is touched.
    if (!dry_run_controller_allowed(opts) && dynamic_cast<DryRunServiceController*>(opts.service_controller) != nullptr) {
        rep.status = Status::Refused("live recovery refuses DryRunServiceController (a test stand-in that runs nothing)");
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }
    std::string marker_txt;
    if (nexus::core::platform::read_file(opts.v2_root_dir + "/cutover.marker", 256, marker_txt).ok() &&
        marker_txt == "committed\n") {
        // "committed\n" is written only after the L3 commit and the fence's removal (execute_cutover), so v2 stays.
        // The fence is taken as the disk says: one put back by a rollback that could not finish keeps v2 fenced.
        phase_ = HandoverPhase::V2Committed;
        active_engine_ = ActiveEngine::V2;
        service_owner_ = ServiceOwner::V2;
        cutover_marker_ = CutoverMarker::Committed;
        l3_last_good_ = "v2";
        l3_probation_ = "none";
        std::error_code fence_ec;
        v2_fenced_ = fs::exists(opts.v2_root_dir + "/v2.fenced", fence_ec) || fence_ec;
        emit("recover_committed");
        rep.status = Status::Ok();
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }
    v1_bootable_ = v1_found_bootable(opts);
    (void)perform_rollback_internal(opts, nullptr, /*from_health_fail=*/true, false, false,
                                    "interrupted cutover recovered on boot",
                                    rep.service_actions, rep.rescue_banner);
    emit("recover_rollback");
    rep.status = Status::Ok();
    rep.phase = phase_;
    rep.active_engine = active_engine_;
    rep.service_owner = service_owner_;
    rep.marker = cutover_marker_;
    rep.v2_fenced = v2_fenced_;
    return rep;
}

Status HandoverEngine::rollback_to_v1(const HandoverOptions& opts, std::string_view reason) {
    if (!cutover_enabled_in_build()) return cutover_not_built().status;
    // Allow rollback from staged, probation, or committed (t-v2-cutover-h4); refuse absent/rolled_back without touching disk.
    std::string marker;
    if (!nexus::core::platform::read_file(opts.v2_root_dir + "/cutover.marker", 256, marker).ok() ||
        (marker != "staged\n" && marker != "probation\n" && marker != "committed\n")) {
        return Status::Refused("rollback refused: nothing to roll back, " + opts.v2_root_dir +
                               "/cutover.marker does not say this host cut over (staged, probation, or committed); nothing was touched");
    }
    if (!dry_run_controller_allowed(opts) && dynamic_cast<DryRunServiceController*>(opts.service_controller) != nullptr) {
        return Status::Refused("live rollback refuses DryRunServiceController (a test stand-in that runs nothing)");
    }
    std::vector<std::string> actions;
    std::string banner;
    v1_bootable_ = v1_found_bootable(opts);
    return perform_rollback_internal(opts, nullptr, /*from_health_fail=*/true, /*force_unit_restore=*/true, false,
                                     reason, actions, banner);
}

Status HandoverEngine::accept_v1_live_write() {
    if (phase_ == HandoverPhase::RolledBackToV1 && active_engine_ == ActiveEngine::V1 &&
        service_owner_ == ServiceOwner::V1 && v2_fenced_) {
        ++v1_epoch_writes_;
        emit("v1_write");
        return Status::Ok();
    }
    if (phase_ == HandoverPhase::V1Running && active_engine_ == ActiveEngine::V1) return Status::Ok();
    return Status::Refused("v1 live write refused: v1 is quiesced or superseded by v2");
}

Status HandoverEngine::accept_v2_live_write(const std::string& v2_root_dir) {
    std::string fenced_txt;
    const bool disk_fenced = !v2_root_dir.empty() &&
        nexus::core::platform::read_file(v2_root_dir + "/v2.fenced", 256, fenced_txt).ok();
    if (v2_fenced_ || disk_fenced || phase_ != HandoverPhase::V2Committed ||
        active_engine_ != ActiveEngine::V2 || service_owner_ != ServiceOwner::V2)
        return Status::Refused("v2 live write refused: v2 is fenced or not yet committed");
    ++v2_live_writes_;
    emit("v2_write");
    return Status::Ok();
}

Status HandoverEngine::verify_v2_parity(const V1World& expected, const HandoverOptions& opts) {
    Status eq = verify_v2_stores_equivalence(expected, opts);
    if (!eq.ok()) return Status::Corrupt("verify_v2_parity: " + eq.message);
    nexus::core::record::CoreRecord rec;
    if (!nexus::core::record::load(opts.v2_root_dir + "/core", rec).ok())
        return Status::Corrupt("verify_v2_parity: L3 CoreRecord load failed");
    if (rec.probation.active || rec.last_good.id != opts.v2_build_id)
        return Status::Corrupt("verify_v2_parity: L3 last_good is not promoted v2 build");
    const bool v1_in_ring = std::any_of(rec.good_ring.begin(), rec.good_ring.end(),
                                        [&](const auto& b) { return b.id == opts.v1_build_id; });
    if (!v1_in_ring) return Status::Corrupt("verify_v2_parity: v1 build missing from L3 good_ring");
    return Status::Ok();
}

} // namespace nexus::app::migration
