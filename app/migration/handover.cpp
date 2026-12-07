#include "handover.h"
#include "v1_json.h"

#include "../bus/bus.h"
#include "../store/fs.h"
#include "../store/schema.h"
#include "../store/store.h"
#include "../vault/include/nexus/vault/compat.h"
#include "../vault/include/nexus/vault/vault.h"
#include "../../core/boot/boot.h"
#include "../../core/platform/platform.h"
#include "../../core/record/record.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>

namespace nexus::app::migration {

namespace fs = std::filesystem;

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
            return nexus::app::bus::Status::Refused("cas_conflict", st.message());
        }
        st = tx->commit();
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

Status stage_all_into_a2_store(const V1World& world,
                               nexus::app::store::Store& a2_store,
                               HandoverCounts& counts,
                               const std::string& blobs_dir,
                               bool write_disk_blobs) {
    using nexus::app::store::AdditiveRecordBuilder;
    using nexus::app::store::ByteSpan;
    using nexus::app::store::SchemaVersion;
    const SchemaVersion v10{1, 0, 1};

    auto tx = a2_store.begin();
    std::size_t staged_records = 0;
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
        b.add_str(acc.name)
         .add_str(acc.provider)
         .add_str(acc.billing == V1Billing::Api ? "api" : "subscription")
         .add_str(acc.label)
         .add_u64(acc.sign_in_on_use ? 1u : 0u)
         .add_str(acc.email);
        Status st = put_rec("account", acc.name, b);
        if (!st.ok()) return st;
        ++counts.accounts;
    }

    std::uint32_t next_hidden_uid = 451;
    for (std::size_t i = 0; i < world.registry.ais.size(); ++i) {
        const V1Ai& ai = world.registry.ais[i];
        const bool is_admin_seat = (i == 0 && ai.admin) || (i == 0 && world.registry.ais.size() == 1 && ai.admin);
        AdditiveRecordBuilder b(v10);
        b.add_str(ai.name)
         .add_str(ai.preferred)
         .add_u64(ai.limit ? 1u : 0u)
         .add_u64(ai.admin ? 1u : 0u)
         .add_u64(ai.retire_at_idle ? 1u : 0u)
         .add_str(ai.memory_dir)
         .add_u64(ai.memory_on.has_value() ? (*ai.memory_on ? 2u : 1u) : 0u)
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
        ub.add_str(ai.name)
          .add_str(unix_slug)
          .add_u64(is_admin_seat ? 1u : 0u)
          .add_u64(uid)
          .add_u64(450u); // nexus-ai shared group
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
        sb.add_str(world.server_settings.machine)
          .add_str(world.server_settings.claude_path)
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
        sb.add_u64(sid)
          .add_str(s.info.ai_name)
          .add_str(s.info.harness)
          .add_str(s.info.account)
          .add_str(s.info.model)
          .add_str(s.info.effort)
          .add_str(s.info.instance)
          .add_u64(s.info.closed ? 1u : 0u)
          .add_u64(s.info.archived ? 1u : 0u)
          .add_u64(s.info.archived_ms)
          .add_str(s.info.name)
          .add_str(s.info.goal)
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
        ob.add_str(own.ai_name)
          .add_str(own.id)
          .add_str(own.what)
          .add_str(own.how_to_stop)
          .add_u64(own.since_ms)
          .add_u64(own.until_ms)
          .add_u64(own.session)
          .add_u64(own.active ? 1u : 0u);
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

std::string canonical_vault_secret_name(std::string_view account, std::string_view what) {
    std::string out = "ACCT_";
    auto append_norm = [&](std::string_view s) {
        for (unsigned char c : s) {
            if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>(c - 'a' + 'A'));
            else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
            else out.push_back('_');
        }
    };
    append_norm(account);
    out.push_back('_');
    append_norm(what);
    if (out.size() > 120) out.resize(120);
    return out;
}

std::string resolve_seat_for_account(const V1Registry& reg, std::string_view account) {
    for (const V1Ai& ai : reg.ais) {
        if (std::find(ai.accounts.begin(), ai.accounts.end(), account) != ai.accounts.end()) {
            return ai.name;
        }
    }
    return "server";
}

Status stage_secrets_into_a3_vault(const V1World& world,
                                   const std::string& vault_dir,
                                   HandoverCounts& counts) {
    using namespace nexus::app::vault;
    VaultStore vault(vault_dir);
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
            auto cst = vault.create_seat_identity(seat, ai_name, Owner::glenn, id, is_admin, is_server);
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
        per_seat[seat].emplace(key_name, SecretBytes(sec.value.data(), sec.value.size()));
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

HandoverEngine::HandoverEngine(HandoverObserver* observer) : observer_(observer) {}

void HandoverEngine::emit(std::string_view op, std::string_view domain) {
    if (observer_ != nullptr) observer_->on_step(op, domain);
}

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

    // Simulate full A2 + A9 import strictly in MemFs (zero disk touches).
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
    if (rep.status.ok()) {
        rep.counts.vault_secrets = world.secrets.size();
        A2BusStoreBackend bus_backend(*mem_store);
        nexus::app::bus::ManualClock clock(opts.v1.now_ms);
        nexus::app::bus::BuiltinSecretScanner scanner;
        nexus::app::bus::NullWakeSink sink;
        nexus::app::bus::BusEngine bus(bus_backend, clock, scanner, sink);
        const auto snap = bus.snapshot();
        if (snap.wakes.size() != world.notes.wakes.size() ||
            snap.board.size() != world.notes.board.size()) {
            rep.status = Status::Corrupt("dry-run A9 BusEngine state count mismatch");
        }
    }

    // Prove zero disk bytes were changed in v1.
    Status vst = verify_v1_manifest(opts.v1, &world.registry, world.baseline_manifest);
    rep.v1_byte_identical = vst.ok();
    if (!vst.ok() && rep.status.ok()) rep.status = vst;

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
                                                 std::string_view reason,
                                                 std::vector<std::string>& service_actions,
                                                 std::string& rescue_banner_out) {
    v2_fenced_ = true;
    l3_last_good_ = "v1";
    l3_probation_ = "none";
    cutover_marker_ = CutoverMarker::RolledBack;
    if (from_health_fail) {
        v2_shunned_ = true;
    } else {
        a2_committed_ = false;
        v2_health_ = "none";
    }

    if (!opts.v2_root_dir.empty()) {
        (void)write_durable_text(opts.v2_root_dir + "/v2.fenced", std::string(reason) + "\n");
        (void)write_durable_text(opts.v2_root_dir + "/cutover.marker", "rolled_back\n");

        const std::string l3_dir = opts.v2_root_dir + "/core";
        nexus::core::record::CoreRecord rec;
        if (nexus::core::record::load(l3_dir, rec, nullptr, /*allow_missing=*/true).ok()) {
            if (rec.probation.active) {
                (void)nexus::core::record::rollback_probation(
                    rec, std::string(reason), static_cast<std::int64_t>(opts.v1.now_ms));
            } else if (from_health_fail) {
                (void)nexus::core::record::shun_build(
                    rec, opts.v2_build_id, std::string(reason), static_cast<std::int64_t>(opts.v1.now_ms));
            }
            if (!opts.v1_bootable_on_rollback) {
                rec.rescue_build = opts.v2_build_id;
                rec.rescue_reason = std::string(reason);
            }
            (void)nexus::core::record::save(l3_dir, rec);
        }

        // Restore backed-up v1.0.38/v1.0.39 service units byte-for-byte.
        const std::string backup_dir = opts.v2_root_dir + "/service-backup";
        if (!opts.v1.server_service_unit_path.empty()) {
            std::string bak;
            if (nexus::core::platform::read_file(backup_dir + "/v1-server.unit", 1024 * 1024, bak).ok()) {
                (void)write_durable_text(opts.v1.server_service_unit_path, bak);
                if (opts.v1.host == HostKind::MacOs) {
                    service_actions.push_back("launchctl bootout gui/$UID/com.robotgamedevelopers.nexus-core");
                    service_actions.push_back("launchctl bootstrap gui/$UID " + opts.v1.server_service_unit_path);
                    service_actions.push_back("launchctl kickstart -k gui/$UID/com.robotgamedevelopers.nexus-server");
                } else {
                    service_actions.push_back("systemctl --user disable --now nexus-core.service");
                    service_actions.push_back("systemctl --user daemon-reload && systemctl --user restart nexus-server.service");
                }
            }
        }
        if (opts.v1.host == HostKind::MacOs && !opts.v1.macos_client_plist_path.empty()) {
            std::string cbak;
            if (nexus::core::platform::read_file(backup_dir + "/v1-client.plist", 1024 * 1024, cbak).ok()) {
                (void)write_durable_text(opts.v1.macos_client_plist_path, cbak);
                service_actions.push_back("launchctl bootout gui/$UID/com.robotgamedevelopers.nexus-client");
                service_actions.push_back("launchctl bootstrap gui/$UID " + opts.v1.macos_client_plist_path);
                service_actions.push_back("launchctl kickstart -k gui/$UID/com.robotgamedevelopers.nexus-client");
            }
        }
    }

    bool v1_hash_ok = (v1_baseline_hash_ == 0 || v1_disk_hash_ == v1_baseline_hash_);
    if (v1_hash_ok && !captured_manifest_.files.empty()) {
        Status mv = verify_v1_manifest(opts.v1, world ? &world->registry : nullptr, captured_manifest_);
        if (!mv.ok()) v1_hash_ok = false;
    }

    if (v1_bootable_ && v1_hash_ok) {
        phase_ = HandoverPhase::RolledBackToV1;
        active_engine_ = ActiveEngine::V1;
        service_owner_ = ServiceOwner::V1;
        v1_quiesced_ = false;
    } else {
        phase_ = HandoverPhase::L9Rescue;
        active_engine_ = ActiveEngine::Rescue;
        service_owner_ = ServiceOwner::Rescue;
        rescue_banner_out = "NEXUS L9 RESCUE [Ctrl+Alt+Shift+Esc] — v2 cutover failed (" +
                            std::string(reason) + ") and v1 fallback is unbootable; stores fenced";
    }
    return Status::Ok();
}

HandoverReport HandoverEngine::execute_cutover(const HandoverOptions& opts,
                                               const HealthProbeFn& health_probe) {
    HandoverReport rep;
    v1_bootable_ = opts.v1_bootable_on_rollback;

    // Phase 1a: Quiesce v1
    phase_ = HandoverPhase::Quiesced;
    active_engine_ = ActiveEngine::Quiesced;
    service_owner_ = ServiceOwner::V1;
    v1_quiesced_ = true;
    v1_baseline_hash_ = 0;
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

    if (opts.v2_root_dir.empty()) {
        (void)perform_rollback_internal(opts, nullptr, false, "empty v2_root_dir",
                                        rep.service_actions, rep.rescue_banner);
        emit("abort_pre");
        rep.status = Status::Refused("v2_root_dir must not be empty");
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }

    if (opts.crash_at == CrashPoint::AfterQuiesce) {
        (void)perform_rollback_internal(opts, nullptr, false, "simulated crash after quiesce",
                                        rep.service_actions, rep.rescue_banner);
        emit("abort_pre");
        rep.status = Status::IoError("crash injected at AfterQuiesce; rolled back cleanly");
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }

    // Load & validate all v1.0.38/v1.0.39 files read-only before mutating anything in v2.
    V1World world;
    Status lst = load_v1_world(opts.v1, world);
    if (!lst.ok()) {
        (void)perform_rollback_internal(opts, nullptr, false, lst.message,
                                        rep.service_actions, rep.rescue_banner);
        emit("abort_pre");
        rep.status = lst;
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }

    // Phase 1b: Capture non-destructive SHA-256 baseline manifest
    captured_manifest_ = world.baseline_manifest;
    rep.v1_baseline_sha256 = captured_manifest_.combined_sha256;
    phase_ = HandoverPhase::Snapshotted;
    v1_baseline_hash_ = v1_disk_hash_;
    emit("snapshot");

    (void)write_durable_text(opts.v2_root_dir + "/v2.fenced", "staging\n");
    (void)write_durable_text(opts.v2_root_dir + "/v1-baseline.sha256",
                             captured_manifest_.combined_sha256 + "\n");

    if (opts.crash_at == CrashPoint::AfterSnapshot) {
        (void)perform_rollback_internal(opts, &world, false, "simulated crash after snapshot",
                                        rep.service_actions, rep.rescue_banner);
        emit("abort_pre");
        rep.status = Status::IoError("crash injected at AfterSnapshot; rolled back cleanly");
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }

    // Phase 2a: Initialize L3 survival slots (v1 = last_good, v2 = probation) + backup v1 service units
    const std::string l3_dir = opts.v2_root_dir + "/core";
    {
        std::error_code ec;
        fs::remove_all(opts.v2_root_dir + "/store", ec);
        fs::remove_all(opts.v2_root_dir + "/vault", ec);
        fs::remove_all(opts.v2_root_dir + "/blobs", ec);
        fs::remove_all(l3_dir, ec);

        nexus::core::record::SurvivalOptions surv;
        surv.slot_bytes = opts.l3_slot_bytes;
        surv.ballast_bytes = opts.l3_ballast_bytes;
        auto ist = nexus::core::record::init_survival_storage(l3_dir, surv);
        if (!ist.ok()) {
            (void)perform_rollback_internal(opts, &world, false, "L3 init failed: " + ist.what,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = Status::IoError("L3 init_survival_storage failed: " + ist.what);
            rep.phase = phase_;
            return rep;
        }
        nexus::core::record::CoreRecord rec;
        nexus::core::record::BuildInfo b_v1{opts.v1_build_id, opts.v1.v1_server_dir, 1, 0, 1, 1};
        nexus::core::record::BuildInfo b_v2{opts.v2_build_id, opts.v2_boot_executable, 1, 0, 2, 1};
        (void)nexus::core::record::set_last_good(rec, b_v1);
        (void)nexus::core::record::begin_probation(
            rec, b_v2, static_cast<std::int64_t>(opts.v1.now_ms),
            static_cast<std::int64_t>(opts.v1.now_ms + 120000));
        auto sst = nexus::core::record::save(l3_dir, rec);
        if (!sst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, "L3 save failed: " + sst.what,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = Status::IoError("L3 save failed: " + sst.what);
            rep.phase = phase_;
            return rep;
        }
    }

    if (world.services.server_unit_present) {
        Status bst = write_durable_text(opts.v2_root_dir + "/service-backup/v1-server.unit",
                                        world.services.server_unit_bytes);
        if (!bst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, bst.message,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = bst;
            rep.phase = phase_;
            return rep;
        }
    }
    if (world.services.macos_client_plist_present) {
        Status bst = write_durable_text(opts.v2_root_dir + "/service-backup/v1-client.plist",
                                        world.services.macos_client_plist_bytes);
        if (!bst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, bst.message,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = bst;
            rep.phase = phase_;
            return rep;
        }
    }

    phase_ = HandoverPhase::Importing;
    l3_probation_ = "v2";
    cutover_marker_ = CutoverMarker::Staged;
    (void)write_durable_text(opts.v2_root_dir + "/cutover.marker", "staged\n");
    emit("begin_import");

    // Phase 2b: Stage domains into A2 Store, A3 PQ Vault, and A9 Durable Bus
    const std::size_t domain_limit = (opts.trace_bug == TraceBug::IncompleteImport) ? 3u : 6u;
    for (std::size_t i = 0; i < domain_limit; ++i) {
        imported_.insert(kAllDomains[i]);
        emit("import_domain", kAllDomains[i]);
        if (opts.crash_at == CrashPoint::MidImport && i == 2) {
            (void)perform_rollback_internal(opts, &world, false, "simulated crash mid-import",
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = Status::IoError("crash injected at MidImport; rolled back cleanly");
            rep.phase = phase_;
            rep.active_engine = active_engine_;
            rep.service_owner = service_owner_;
            rep.marker = cutover_marker_;
            rep.v2_fenced = v2_fenced_;
            return rep;
        }
    }

    if (opts.trace_bug != TraceBug::IncompleteImport) {
        auto disk_fs = nexus::app::store::make_os_fs();
        nexus::app::store::OpenOptions store_opts;
        std::unique_ptr<nexus::app::store::Store> a2_store;
        auto ost = nexus::app::store::Store::open(*disk_fs, opts.v2_root_dir + "/store", store_opts, a2_store);
        if (!ost.is_ok()) {
            (void)perform_rollback_internal(opts, &world, false, "A2 open failed: " + ost.message(),
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = Status::IoError("A2 Store::open failed: " + ost.message());
            rep.phase = phase_;
            return rep;
        }
        Status sst = stage_all_into_a2_store(world, *a2_store, rep.counts,
                                             opts.v2_root_dir + "/blobs", /*write_disk_blobs=*/true);
        (void)a2_store->close();
        if (!sst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, sst.message,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = sst;
            rep.phase = phase_;
            return rep;
        }

        Status vst = stage_secrets_into_a3_vault(world, opts.v2_root_dir + "/vault", rep.counts);
        if (!vst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, vst.message,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = vst;
            rep.phase = phase_;
            return rep;
        }
    }

    // Re-verify v1 baseline manifest BEFORE entering CutoverProbation (excluding service files about to stage).
    {
        V1LoadPaths data_only = opts.v1;
        data_only.server_service_unit_path.clear();
        data_only.macos_client_plist_path.clear();
        V1ChecksumManifest data_before, data_now;
        for (const V1FileDigest& d : captured_manifest_.files) {
            if (d.scope.rfind("service:", 0) != 0) data_before.files.push_back(d);
        }
        Status cst = capture_v1_manifest(data_only, &world.registry, data_now);
        if (!cst.ok() || data_now.files != data_before.files) {
            (void)perform_rollback_internal(opts, &world, false, "v1 data mutated during import",
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = Status::Corrupt("v1 data files changed during staging");
            rep.phase = phase_;
            return rep;
        }
    }

    // Stage v2 launchd / systemd service units
    if (!opts.v1.server_service_unit_path.empty()) {
        std::string v2_svc;
        const auto kind = (opts.v1.host == HostKind::MacOs)
            ? nexus::core::boot::Service::launchd
            : nexus::core::boot::Service::systemd;
        auto bst = nexus::core::boot::service_text(kind, opts.v2_boot_executable, l3_dir, v2_svc);
        if (!bst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, bst.what,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = Status::Refused("core::boot::service_text refused: " + bst.what);
            rep.phase = phase_;
            return rep;
        }
        Status wst = write_durable_text(opts.v1.server_service_unit_path, v2_svc);
        if (!wst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, wst.message,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = wst;
            rep.phase = phase_;
            return rep;
        }
    }
    if (opts.v1.host == HostKind::MacOs && !opts.v1.macos_client_plist_path.empty()) {
        const std::string cplist = render_v2_macos_client_plist(opts.v2_window_executable, opts.v2_root_dir);
        Status wst = write_durable_text(opts.v1.macos_client_plist_path, cplist);
        if (!wst.ok()) {
            (void)perform_rollback_internal(opts, &world, false, wst.message,
                                            rep.service_actions, rep.rescue_banner);
            emit("abort_pre");
            rep.status = wst;
            rep.phase = phase_;
            return rep;
        }
    }

    // Phase 2c: Enter CutoverProbation under L7 health gate
    phase_ = HandoverPhase::CutoverProbation;
    active_engine_ = ActiveEngine::V2Probation;
    service_owner_ = ServiceOwner::V2Staged;
    a2_committed_ = (imported_.size() == 6u);
    cutover_marker_ = CutoverMarker::Probation;
    v2_health_ = "probing";
    (void)write_durable_text(opts.v2_root_dir + "/cutover.marker", "probation\n");
    emit("enter_probation");

    if (!opts.v1_bootable_on_rollback) {
        v1_bootable_ = false;
        emit("v1_unbootable");
    }

    if (opts.trace_bug == TraceBug::PromoteUnhealthy) {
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
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        return rep;
    }

    std::string health_err;
    bool healthy = true;
    if (opts.crash_at == CrashPoint::BeforeHealthProbe) {
        healthy = false;
        health_err = "v2 crashed before L7 initial health probe ready";
    } else if (health_probe) {
        healthy = health_probe(opts.v2_root_dir, health_err);
    }

    if (!healthy) {
        v2_health_ = "fail";
        (void)perform_rollback_internal(opts, &world, /*from_health_fail=*/true,
                                        health_err.empty() ? "L7 health probe failed" : health_err,
                                        rep.service_actions, rep.rescue_banner);
        emit("fail_health");
        rep.status = Status::HealthFailed(health_err.empty() ? "L7 health probe failed" : health_err,
                                          "v2 shunned in L3 and rolled back automatically");
        rep.phase = phase_;
        rep.active_engine = active_engine_;
        rep.service_owner = service_owner_;
        rep.marker = cutover_marker_;
        rep.v2_fenced = v2_fenced_;
        if (phase_ == HandoverPhase::RolledBackToV1) {
            rep.v1_byte_identical = verify_v1_manifest(opts.v1, &world.registry, captured_manifest_).ok();
        }
        return rep;
    }

    // Phase 3a: Health probe passed -> commit L3 probation, unfence v2!
    {
        nexus::core::record::CoreRecord rec;
        auto lst2 = nexus::core::record::load(l3_dir, rec);
        if (!lst2.ok() || !nexus::core::record::commit_probation(rec).ok() ||
            !nexus::core::record::save(l3_dir, rec).ok()) {
            v2_health_ = "fail";
            (void)perform_rollback_internal(opts, &world, /*from_health_fail=*/true,
                                            "L3 commit_probation failed",
                                            rep.service_actions, rep.rescue_banner);
            emit("fail_health");
            rep.status = Status::IoError("L3 commit_probation failed");
            rep.phase = phase_;
            return rep;
        }
    }

    std::error_code ec;
    fs::remove(opts.v2_root_dir + "/v2.fenced", ec);
    (void)write_durable_text(opts.v2_root_dir + "/cutover.marker", "committed\n");

    if (opts.v1.host == HostKind::MacOs) {
        rep.service_actions.push_back("launchctl bootout gui/$UID/com.robotgamedevelopers.nexus-server");
        rep.service_actions.push_back("launchctl bootstrap gui/$UID " + opts.v1.server_service_unit_path);
        rep.service_actions.push_back("launchctl kickstart -k gui/$UID/com.robotgamedevelopers.nexus-core");
        if (!opts.v1.macos_client_plist_path.empty()) {
            rep.service_actions.push_back("launchctl kickstart -k gui/$UID/com.robotgamedevelopers.nexus-client");
        }
    } else {
        rep.service_actions.push_back("systemctl --user disable --now nexus-server.service");
        rep.service_actions.push_back("systemctl --user daemon-reload && systemctl --user enable --now nexus-core.service");
    }

    phase_ = HandoverPhase::V2Committed;
    active_engine_ = ActiveEngine::V2;
    service_owner_ = ServiceOwner::V2;
    l3_last_good_ = "v2";
    l3_probation_ = "none";
    cutover_marker_ = CutoverMarker::Committed;
    v2_health_ = "pass";
    v2_fenced_ = false;
    emit("pass_health");

    // Verify v1 data directories remain 100% byte-identical even after v2 commit!
    {
        V1LoadPaths data_only = opts.v1;
        data_only.server_service_unit_path.clear();
        data_only.macos_client_plist_path.clear();
        V1ChecksumManifest data_now;
        rep.v1_byte_identical = capture_v1_manifest(data_only, &world.registry, data_now).ok();
        for (const V1FileDigest& d : captured_manifest_.files) {
            if (d.scope.rfind("service:", 0) == 0) continue;
            if (std::find(data_now.files.begin(), data_now.files.end(), d) == data_now.files.end()) {
                rep.v1_byte_identical = false;
            }
        }
    }

    rep.status = Status::Ok();
    rep.phase = phase_;
    rep.active_engine = active_engine_;
    rep.service_owner = service_owner_;
    rep.marker = cutover_marker_;
    rep.v2_fenced = v2_fenced_;
    return rep;
}

HandoverReport HandoverEngine::recover_interrupted(const HandoverOptions& opts) {
    HandoverReport rep;
    std::string marker_txt;
    if (nexus::core::platform::read_file(opts.v2_root_dir + "/cutover.marker", 256, marker_txt).ok()) {
        if (marker_txt == "committed\n") {
            phase_ = HandoverPhase::V2Committed;
            active_engine_ = ActiveEngine::V2;
            service_owner_ = ServiceOwner::V2;
            cutover_marker_ = CutoverMarker::Committed;
            v2_fenced_ = false;
            rep.status = Status::Ok();
            rep.phase = phase_;
            rep.active_engine = active_engine_;
            rep.service_owner = service_owner_;
            rep.marker = cutover_marker_;
            rep.v2_fenced = v2_fenced_;
            return rep;
        }
    }
    v1_bootable_ = opts.v1_bootable_on_rollback;
    (void)perform_rollback_internal(opts, nullptr, /*from_health_fail=*/true,
                                    "interrupted cutover recovered on boot",
                                    rep.service_actions, rep.rescue_banner);
    rep.status = Status::Ok();
    rep.phase = phase_;
    rep.active_engine = active_engine_;
    rep.service_owner = service_owner_;
    rep.marker = cutover_marker_;
    rep.v2_fenced = v2_fenced_;
    return rep;
}

Status HandoverEngine::rollback_to_v1(const HandoverOptions& opts, std::string_view reason) {
    std::vector<std::string> actions;
    std::string banner;
    v1_bootable_ = opts.v1_bootable_on_rollback;
    return perform_rollback_internal(opts, nullptr, /*from_health_fail=*/true, reason, actions, banner);
}

Status HandoverEngine::accept_v1_live_write() {
    if (phase_ == HandoverPhase::RolledBackToV1 && active_engine_ == ActiveEngine::V1 &&
        service_owner_ == ServiceOwner::V1 && v2_fenced_) {
        ++v1_epoch_writes_;
        emit("v1_write");
        return Status::Ok();
    }
    if (phase_ == HandoverPhase::V1Running && active_engine_ == ActiveEngine::V1) {
        return Status::Ok();
    }
    return Status::Refused("v1 live write refused: v1 is quiesced or superseded by v2");
}

Status HandoverEngine::accept_v2_live_write(const std::string& v2_root_dir) {
    if (phase_ == HandoverPhase::RolledBackToV1 || phase_ == HandoverPhase::CutoverProbation) {
        if (observer_ != nullptr && v2_fenced_ == false) {
            // Unreachable unless faulty trace mode forced unfenced
        }
    }
    std::string fenced_txt;
    const bool disk_fenced = !v2_root_dir.empty() &&
        nexus::core::platform::read_file(v2_root_dir + "/v2.fenced", 256, fenced_txt).ok();
    if (v2_fenced_ || disk_fenced || phase_ != HandoverPhase::V2Committed ||
        active_engine_ != ActiveEngine::V2 || service_owner_ != ServiceOwner::V2) {
        return Status::Refused("v2 live write refused: v2 is fenced or not yet committed");
    }
    ++v2_live_writes_;
    emit("v2_write");
    return Status::Ok();
}

Status HandoverEngine::verify_v2_parity(const V1World& expected, const HandoverOptions& opts) {
    using nexus::app::store::AdditiveRecordView;
    using nexus::app::store::ByteSpan;
    using nexus::app::store::SchemaVersion;

    // 1. Open A2 Store from cold disk in read-only mode
    auto disk_fs = nexus::app::store::make_os_fs();
    nexus::app::store::OpenOptions store_opts;
    store_opts.read_only = true;
    store_opts.create_if_missing = false;
    std::unique_ptr<nexus::app::store::Store> store;
    auto ost = nexus::app::store::Store::open(*disk_fs, opts.v2_root_dir + "/store", store_opts, store);
    if (!ost.is_ok()) {
        return Status::Corrupt("verify_v2_parity: A2 Store::open failed: " + ost.message());
    }

    if (store->list("account").size() != expected.registry.accounts.size()) {
        return Status::Corrupt("verify_v2_parity: account count mismatch in A2");
    }
    if (store->list("ai").size() != expected.registry.ais.size() ||
        store->list("ai.user_seat").size() != expected.registry.ais.size()) {
        return Status::Corrupt("verify_v2_parity: AI / A4 seat count mismatch in A2");
    }
    if (store->list("session").size() != expected.store.sessions.size()) {
        return Status::Corrupt("verify_v2_parity: session count mismatch in A2");
    }

    // Verify every single session's exact transcript, queue, and 0xA1..0xAE driver/info fields!
    for (const auto& [sid, exp_sess] : expected.store.sessions) {
        auto rec = store->get("session", std::to_string(sid));
        if (!rec) return Status::Corrupt("verify_v2_parity: missing session " + std::to_string(sid));
        SchemaVersion sv;
        AdditiveRecordView view;
        if (!AdditiveRecordView::parse(ByteSpan(rec->value.data(), rec->value.size()), sv, view).is_ok()) {
            return Status::Corrupt("verify_v2_parity: corrupt AdditiveRecord for session " + std::to_string(sid));
        }
        const auto raw_frame = view.bytes(14);
        if (!raw_frame) return Status::Corrupt("verify_v2_parity: missing session raw frame");
        const auto snap_file = encode_v1_snapshot_file(1, *raw_frame);
        V1StoreState decoded;
        Status pst = parse_v1_store_bytes(snap_file, true, {}, false, decoded);
        if (!pst.ok() || decoded.sessions.count(sid) == 0 || !(decoded.sessions.at(sid) == exp_sess)) {
            return Status::Corrupt("verify_v2_parity: session " + std::to_string(sid) + " deep field mismatch");
        }
    }

    if (store->list("ledger.own").size() != expected.store.ownerships.size()) {
        return Status::Corrupt("verify_v2_parity: own-* ledger count mismatch");
    }
    if (store->list("sync.applied").size() != expected.store.client_counters.size()) {
        return Status::Corrupt("verify_v2_parity: client sync counter mismatch");
    }
    if (store->list("account.credits").size() != expected.credits.size()) {
        return Status::Corrupt("verify_v2_parity: credits book count mismatch");
    }
    if (expected.sprint.present) {
        if (store->list("sprint", "sprint/stream/").size() != expected.sprint.streams.size() ||
            store->list("sprint", "sprint/card/").size() != expected.sprint.cards.size()) {
            return Status::Corrupt("verify_v2_parity: S7 sprint stream/card mismatch");
        }
    }
    if (expected.client.present) {
        if (store->list("client.kept_draft").size() != expected.client.kept_drafts.size() ||
            store->list("client.composer").size() != expected.client.composers.size()) {
            return Status::Corrupt("verify_v2_parity: macOS client kept-drafts/composers mismatch");
        }
        if (expected.client.ui_layer_present && !store->get("client.ui_layer", "overrides").has_value()) {
            return Status::Corrupt("verify_v2_parity: missing client.ui_layer overrides");
        }
    }

    // 2. Verify A9 Durable Bus state from A2 Store
    {
        A2BusStoreBackend bus_backend(*store);
        nexus::app::bus::ManualClock clock(opts.v1.now_ms);
        nexus::app::bus::BuiltinSecretScanner scanner;
        nexus::app::bus::NullWakeSink sink;
        nexus::app::bus::BusEngine bus(bus_backend, clock, scanner, sink);
        const auto bsnap = bus.snapshot();
        if (bsnap.wakes.size() != expected.notes.wakes.size() ||
            bsnap.board.size() != expected.notes.board.size()) {
            return Status::Corrupt("verify_v2_parity: A9 BusEngine wakes/board mismatch");
        }
        for (const V1BoardNote& b : expected.notes.board) {
            for (const V1NoteFile& nf : b.files) {
                std::string disk_blob;
                if (!nexus::core::platform::read_file(
                        opts.v2_root_dir + "/blobs/" + b.id + "/" + nf.name,
                        16 * 1024 * 1024, disk_blob).ok() ||
                    sha256_hex_str(disk_blob) != nf.sha256_hex) {
                    return Status::Corrupt("verify_v2_parity: board attachment SHA-256 mismatch for " +
                                           b.id + "/" + nf.name);
                }
            }
        }
    }
    (void)store->close();

    // 3. Verify A3 Post-Quantum Vault decryption parity for every migrated v1 secret
    if (!expected.secrets.empty()) {
        nexus::app::vault::VaultStore vault(opts.v2_root_dir + "/vault");
        if (!vault.load().ok()) {
            return Status::Corrupt("verify_v2_parity: A3 VaultStore::load failed");
        }
        for (const V1SecretFile& sec : expected.secrets) {
            const std::string seat = resolve_seat_for_account(expected.registry, sec.account);
            const std::string key_name = canonical_vault_secret_name(sec.account, sec.what);
            nexus::app::vault::PqIdentity id;
            if (!vault.load_local_identity(seat, id).ok()) {
                return Status::Corrupt("verify_v2_parity: missing PQ identity for seat " + seat);
            }
            nexus::app::vault::SecretBytes plain;
            const std::string caller = (seat == "server") ? "server" : seat;
            if (!vault.unwrap_secret(caller, seat, key_name, id, plain).ok()) {
                return Status::Corrupt("verify_v2_parity: failed to unwrap PQ secret " + key_name);
            }
            if (plain.size() != sec.value.size() ||
                std::memcmp(plain.data(), sec.value.data(), sec.value.size()) != 0) {
                return Status::Corrupt("verify_v2_parity: decrypted PQ secret byte mismatch for " + key_name);
            }
        }
    }

    // 4. Verify L3 CoreRecord last_good == v2 and v1 preserved in good_ring
    {
        nexus::core::record::CoreRecord rec;
        if (!nexus::core::record::load(opts.v2_root_dir + "/core", rec).ok()) {
            return Status::Corrupt("verify_v2_parity: L3 CoreRecord load failed");
        }
        if (rec.probation.active || rec.last_good.id != opts.v2_build_id) {
            return Status::Corrupt("verify_v2_parity: L3 last_good is not promoted v2 build");
        }
        const bool v1_in_ring = std::any_of(rec.good_ring.begin(), rec.good_ring.end(),
                                            [&](const auto& b) { return b.id == opts.v1_build_id; });
        if (!v1_in_ring) {
            return Status::Corrupt("verify_v2_parity: v1 build missing from L3 good_ring");
        }
    }

    return Status::Ok();
}

} // namespace nexus::app::migration
