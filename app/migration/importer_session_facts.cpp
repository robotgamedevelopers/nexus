// The session facts kind (row 5.3): what v1 keeps of a session or an AI that v2 has nothing to read yet, kept in the v2
// store (importer.h kV1SessionFactsKind, kV1NotesOffKind) so that it outlives v1's directory. v2 acts on none of it. With
// them goes the name the person gave a session, which v2 does read.
//
// Where v1 keeps it (v1.0.80): the session's info in its store (src/store/store.h Info: goal, goal_next_ms, harness_name,
// prompt_name, archived_ms, auto_account, clean) and the unfinished turn of its goal (Driver: goal_turn, continuation_prompt),
// kept here too as v1 had them, though the sessions kind gives v2's driver those of an open session; and the friend notes an AI turned off, one applied counter each,
// "nexus:notify:<ai>:<kind>", odd while off (src/sync/hub.cpp Hub::notifyOff).
#include "importer.h"
#include "importer_v1_state.h"
#include "importer_v2_bus.h"

#include "../store/schema.h"
#include "../sync/session_called.h"

#include "v1_parsers.h"

#include <algorithm>
#include <map>
#include <set>

namespace nexus::app::migration {

namespace {

constexpr std::string_view kKind = "session_facts";
constexpr const char* kV2SessionNameKind = "session_name";
const store::SchemaVersion kSchema{1, 0, 1};

class SessionFactsKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        puts_.clear();
        notices_.clear();
        V1StoreState store;
        if (const Status st = read_v1_session_store(v1, kKind, store); !st.ok()) return st;
        std::size_t names = 0, archived = 0, automatic = 0, clean = 0;
        for (const auto& [id, s] : store.sessions) {
            V1SessionInfo i = s.info;
            // The one line v1 still shows of what a /clear put away: an archived session with no name is listed by its first prompt,
            // wherever that stands (v1.0.80 src/server/durable.cpp archivedPage, src/sync/hub.cpp).
            if (const std::size_t context = v1_context_start(s.transcript); context != 0 && i.closed && i.name.empty() && i.harness_name.empty() && i.prompt_name.empty()) {
                const auto first = std::find_if(s.transcript.begin(), s.transcript.end(), [](const V1Entry& e) { return e.kind == 0; });
                if (first < s.transcript.begin() + static_cast<std::ptrdiff_t>(context)) i.prompt_name = sync::kept_session_name(first->text);
            }
            // The person's /name, as v2's own keeps it (app/sync/prompt_outbox.h kKindSessionName): the session menu and
            // nexus_bus_status show sessions read it.
            if (!i.name.empty()) puts_.push_back(V2Put{kV2SessionNameKind, std::to_string(id), i.name, store::SchemaVersion{}});
            const bool goal_turn = s.driver.goal_turn && !s.driver.continuation_prompt.empty();
            const bool named = !i.harness_name.empty() || !i.prompt_name.empty();
            if (i.goal.empty() && !goal_turn && !named && i.archived_ms == 0 && !i.auto_account && !i.clean) continue;
            names += named ? 1 : 0;
            archived += i.archived_ms != 0 ? 1 : 0;
            automatic += i.auto_account ? 1 : 0;
            clean += i.clean ? 1 : 0;
            store::AdditiveRecordBuilder rec(kSchema);
            rec.add_str(i.goal).add_u64(i.goal_next_ms).add_u64(goal_turn ? 1 : 0);
            rec.add_str(goal_turn ? s.driver.continuation_prompt : std::string());
            rec.add_str(i.harness_name).add_str(i.prompt_name).add_u64(i.archived_ms);
            rec.add_u64(i.auto_account ? 1 : 0).add_u64(i.clean ? 1 : 0);
            put(kV1SessionFactsKind, std::to_string(id), rec);
        }
        if (names + archived + automatic + clean != 0) {
            notices_.push_back("v2 has nothing yet that reads these; they are kept in its store as " +
                               std::string(kV1SessionFactsKind) + ": the harness's or first prompt's name of " +
                               std::to_string(names) + ", when " + std::to_string(archived) +
                               " were archived, the automatic account of " + std::to_string(automatic) +
                               ", the clean mark of " + std::to_string(clean));
        }
        const std::string head = "nexus:notify:";
        std::map<std::string, std::vector<std::string>> off;
        for (auto it = store.raw_applied.lower_bound(head);
             it != store.raw_applied.end() && it->first.compare(0, head.size(), head) == 0; ++it) {
            const auto colon = it->first.rfind(':');
            if (it->second % 2 == 1 && colon > head.size()) {
                off[it->first.substr(head.size(), colon - head.size())].push_back(it->first.substr(colon + 1));
            }
        }
        std::set<std::string> which;
        for (const auto& [ai, kinds] : off) {
            which.insert(kinds.begin(), kinds.end());
            store::AdditiveRecordBuilder rec(kSchema);
            rec.add_u64(kinds.size());
            for (const std::string& k : kinds) rec.add_str(k);
            put(kV1NotesOffKind, ai, rec);
        }
        if (!off.empty()) {
            std::string names;
            for (const std::string& k : which) names += (names.empty() ? "" : ", ") + k;
            notices_.push_back(std::to_string(off.size()) + (off.size() == 1 ? " AI has" : " AIs have") +
                               " turned off kinds of friend notes (" + names + "): v2 has no such setting yet and gives them; kept in its "
                               "store as " + std::string(kV1NotesOffKind));
        }
        return Status::Ok();
    }

    Status write(V1Source&, ImportSink& v2) override {
        // Checksum: as put_v2_records. Count: the records.
        std::string summed;
        if (const Status st = put_v2_records(v2, kKind, puts_, summed); !st.ok()) return st;
        tally_ = KindTally{puts_.size(), sha256_hex_str(summed)};
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    void put(const char* kind, std::string key, store::AdditiveRecordBuilder& rec) {
        const store::Bytes b = rec.finish();
        puts_.push_back(V2Put{kind, std::move(key), std::string(b.begin(), b.end()), kSchema});
    }

    std::vector<V2Put> puts_;
    std::vector<std::string> notices_;
    KindTally tally_;
};

}  // namespace

std::unique_ptr<ImportKind> make_session_facts_kind() { return std::make_unique<SessionFactsKind>(); }

}  // namespace nexus::app::migration
