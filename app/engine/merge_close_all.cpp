// /merge and /close all, typed (v1.0.80 docs/merge.md; fixtures tests/fixtures/v1-parity/merge-close/): every
// session of the AI is stopped first with the blank slate's per-session stop and archived at once, never waited on
// and never refused for busyness, and one session is left. Neither touches another AI. /merge names the new session
// "merged" and opens it with the v1 words; its summary pass is the named deviation: v2 runs no pass yet, and each
// archived transcript stays loadable. /close all leaves a fresh session with the AI's own model and effort, an empty
// context and a Closed all notice, and sends nothing to the AI. A merge is kept in the store (merge_record.h) from
// before anything is archived until it is done; what is still merging at the next start is failed instead: its
// sources come back and what its stops dropped is queued again, once. Archiving the new session revives nothing: no
// failure, cancel or resume path un-archives a source.
#include "app/engine/engine.h"

#include "app/engine/merge_record.h"
#include "app/starlark/json_lite.h"
#include "app/sync/prompt_outbox.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <cstdio>
#include <string>
#include <system_error>
#include <vector>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;

store::Bytes to_bytes(std::string_view sv) {
    return store::Bytes(reinterpret_cast<const std::uint8_t*>(sv.data()),
                        reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
}

std::uint64_t numeric_id(std::string_view sid) {
    std::uint64_t id = 0;
    const auto end = sid.data() + sid.size();
    const auto parsed = std::from_chars(sid.data(), end, id);
    return parsed.ec == std::errc{} && parsed.ptr == end ? id : 0;
}

// The game's words (scripts/policy/merge.star); the fallback when the script gives no answer.
std::string merge_words(starlark::StarlarkHost* host, const char* fn, const std::string& args,
                        const std::string& fallback) {
    if (host == nullptr) return fallback;
    const auto called = host->call("scripts/policy/merge.star", fn, args);
    jl::JsonValue value;
    std::string why;
    if (called.ok && jl::parse_json(called.result_json, value, why) && value.as_string()) return *value.as_string();
    std::fprintf(stderr, "nexus engine: scripts/policy/merge.star %s failed: %s\n", fn,
                 called.ok ? why.c_str() : called.error.c_str());
    return fallback;
}

}  // namespace

std::vector<MergeWork> UnifiedServerEngine::merge_sources(const std::string& ai) {
    std::vector<MergeWork> sources;
    for (const auto& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr || snap->config.ai_name != ai || snap->closed) continue;
        MergeWork source;
        source.sid = sid;
        source.id = numeric_id(sid);
        if (source.id == 0) continue;
        sources.push_back(std::move(source));
    }
    std::sort(sources.begin(), sources.end(),
              [](const MergeWork& lhs, const MergeWork& rhs) { return lhs.id < rhs.id; });
    return sources;
}

drivers::Status UnifiedServerEngine::write_merge_record(const StoredMerge& stored) {
    const auto written = store_->transact([&](store::Transaction& tx) {
        return tx.put(kMergeRecordKind, stored.key, encode_merge_record(stored.record));
    });
    if (!written.is_ok()) return drivers::Status::failed(written.message());
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::make_merge_session(const std::string& ai, const std::string& typed_sid,
                                                        const std::vector<MergeWork>& sources, std::string& fresh) {
    if (const auto made = make_session_like(ai, typed_sid); !made.is_ok())
        return drivers::Status::failed(made.message());
    // The one open session of the AI that was not a source: the request above runs now, so there is exactly one.
    const auto routes = window_prompt_routes();
    std::string found;
    for (const auto& endpoint : routes.sessions) {
        if (endpoint.ai_name != ai || endpoint.instance != "local" || endpoint.archived) continue;
        const bool source = std::any_of(sources.begin(), sources.end(),
                                        [&](const MergeWork& s) { return s.id == endpoint.id; });
        if (source || endpoint.id == 0) continue;
        if (!found.empty()) return drivers::Status::failed("more than one new session was made for " + ai);
        found = std::to_string(endpoint.id);
    }
    if (found.empty()) return drivers::Status::failed("no new session was made for " + ai);
    fresh = found;
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::stop_archive_sources(const std::vector<MergeWork>& sources,
                                                         const std::string& heir) {
    const std::string heading = unsent_heading();
    for (const auto& source : sources) {
        // The blank slate's per-session stop, as /stop's: the turn and its children end at the harness, the queue
        // is dropped, and no turn opens; then the archive, whose end takes every program the session ran.
        if (const auto stopped = drivers_->blank_slate(source.sid); !stopped.is_ok()) return stopped;
        if (const auto aside = drivers_->set_aside_session(source.sid, heading, heir); !aside.is_ok()) return aside;
        if (const auto gone = finish_close(source.sid, source.id); !gone.is_ok()) return gone;
    }
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::fail_merge_record(const StoredMerge& stored, const std::string& why) {
    (void)why;  // reported by the caller; the conversation gets the game's words below
    const MergeRecord& record = stored.record;
    std::vector<std::string> stopped;
    std::size_t dropped = 0;
    for (const auto& source : record.sources) {
        if (source.stopped) stopped.push_back(record.ai + "." + std::to_string(source.id));
        dropped += source.dropped.size();
    }
    // One the person loaded back meanwhile leaves it for good; the rest come back, and what the stops dropped is
    // queued again. Every step below is done again whole: a restart finishes what this pass cut short, once, since
    // the record below is marked failed only after this pass, and settling skips what is no longer merging.
    std::string said_in;
    if (record.new_id != 0) {
        const auto fresh = std::to_string(record.new_id);
        const auto* snap = drivers_->session(fresh);
        if (snap != nullptr && !snap->closed) said_in = fresh;
    }
    for (const auto& source : record.sources) {
        const std::string sid = std::to_string(source.id);
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr || !snap->closed) continue;
        const auto restored = bus_->restore_session(source.id, record.ai);
        if (!restored.ok) return drivers::Status::failed(restored.message);
        if (const auto back = drivers_->take_back_session(sid); !back.is_ok()) return back;
        if (!source.dropped.empty()) {
            // Already there from a cut-short pass: retried settling must not queue them twice.
            std::map<std::string, std::size_t> queued;
            if (const auto* live = drivers_->session(sid); live != nullptr) {
                for (const auto& prompt : live->queue) {
                    if (!prompt.is_peer && !prompt.is_wake) ++queued[prompt.text];
                }
            }
            std::vector<std::string> owed;
            for (const auto& text : source.dropped) {
                auto found = queued.find(text);
                if (found != queued.end() && found->second > 0) {
                    --found->second;
                    continue;
                }
                owed.push_back(text);
            }
            if (!owed.empty()) {
                if (const auto queued_back = drivers_->requeue_prompts(sid, owed); !queued_back.is_ok())
                    return queued_back;
            }
        }
        if (said_in.empty()) said_in = sid;
    }
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return drivers::Status::failed(listed.message());
    MergeRecord ended{MergePhase::Failed, record.ai, record.new_id, record.close_all, record.sources};
    if (const auto marked = write_merge_record({stored.key, ended}); !marked.is_ok()) return marked;
    const std::string args = "[[" + [&] {
        std::string list;
        for (const auto& label : stopped) list += (list.empty() ? "\"" : ",\"") + label + "\"";
        return list;
    }() + "]," + std::to_string(dropped) + "]";
    const std::string failed = record.close_all
        ? merge_words(starlark_.get(), "close_all_failed", args,
                      "The close-all could not finish. It stopped work in " +
                          (stopped.empty() ? std::string("no session") : stopped.front()) +
                          "; that work does not start again by itself.")
        : merge_words(starlark_.get(), "merge_failed", args,
                      "The merge could not finish. Its sources are back; what its stops dropped is queued again.");
    if (!said_in.empty()) {
        if (const auto said = drivers_->append_mid_turn_notice(said_in, failed); !said.is_ok()) return said;
    } else {
        std::fprintf(stderr, "nexus engine: %s: %s\n", record.ai.c_str(), failed.c_str());
    }
    return drivers::Status::ok();
}

// The live commands' failure path: the failure is handled above, then reported as the dispatch's outcome.
drivers::Status UnifiedServerEngine::abort_merge(const StoredMerge& stored, const std::string& why) {
    if (const auto handled = fail_merge_record(stored, why); !handled.is_ok()) return handled;
    return drivers::Status::failed(why);
}

drivers::Status UnifiedServerEngine::merge_sessions(const std::string& sid, std::uint64_t now_ms) {
    const auto* self = drivers_->session(sid);
    if (self == nullptr) return drivers::Status::not_found("unknown session: " + sid);
    const std::string ai = self->config.ai_name;

    auto sources = merge_sources(ai);
    if (sources.empty()) return drivers::Status::failed("no open session of " + ai);
    // Read before anything stops: a failure queues them again.
    for (auto& source : sources) {
        const auto* snap = drivers_->session(source.sid);
        for (const auto& prompt : snap->queue) {
            if (!prompt.is_peer && !prompt.is_wake) source.dropped.push_back(prompt.text);
        }
        for (const auto& steer : snap->pending_steers) {
            if (steer.person) source.dropped.push_back(steer.text);
        }
        source.stopped = snap->open_turn != 0;
    }
    MergeRecord record{MergePhase::Merging, ai, 0, false, {}};
    for (const auto& source : sources) record.sources.push_back({source.id, source.stopped, source.dropped});
    const std::string key = "merge:" + sid + ":" + std::to_string(now_ms);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;

    std::string fresh;
    if (const auto made = make_merge_session(ai, sid, sources, fresh); !made.is_ok())
        return abort_merge({key, record}, made.message());
    record.new_id = numeric_id(fresh);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
        return abort_merge({key, record}, kept.message());
    if (const auto archived = stop_archive_sources(sources, fresh); !archived.is_ok())
        return abort_merge({key, record}, archived.message());

    if (const auto named = store_->transact([&](store::Transaction& tx) {
            return tx.put(sync::kKindSessionName, fresh, to_bytes("merged"));
        });
        !named.is_ok())
        return abort_merge({key, record}, named.message());
    const std::string notice =
        merge_words(starlark_.get(), "merge_notice", "[\"" + ai + "\"," + std::to_string(sources.size()) + "]",
                    "Merged " + std::to_string(sources.size()) + " sessions of " + ai + " into one.");
    if (const auto said = drivers_->append_mid_turn_notice(fresh, notice); !said.is_ok())
        return abort_merge({key, record}, said.message());

    std::string ids = "[";
    for (const auto& source : sources) ids += (ids.size() == 1 ? "" : ",") + std::to_string(source.id);
    ids += "]";
    const std::string opening =
        merge_words(starlark_.get(), "merge_opening",
                    "[\"" + ai + "\"," + std::to_string(record.new_id) + "," + ids + "]",
                    "You are " + ai + "." + fresh + ". You have now merged into one session.");
    if (const auto sent = drivers_->submit_opening(fresh, opening, now_ms); !sent.is_ok())
        return abort_merge({key, record}, sent.message());
    if (!person_starts_ai(fresh, now_ms))
        return abort_merge({key, record}, "the merged session could not start its AI");
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return abort_merge({key, record}, listed.message());
    record.phase = MergePhase::Done;
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::close_all_sessions(const std::string& sid, std::uint64_t now_ms) {
    const auto* self = drivers_->session(sid);
    if (self == nullptr) return drivers::Status::not_found("unknown session: " + sid);
    const std::string ai = self->config.ai_name;

    auto sources = merge_sources(ai);
    if (sources.empty()) return drivers::Status::failed("no open session of " + ai);
    for (auto& source : sources) {
        const auto* snap = drivers_->session(source.sid);
        for (const auto& prompt : snap->queue) {
            if (!prompt.is_peer && !prompt.is_wake) source.dropped.push_back(prompt.text);
        }
        for (const auto& steer : snap->pending_steers) {
            if (steer.person) source.dropped.push_back(steer.text);
        }
        source.stopped = snap->open_turn != 0;
    }
    MergeRecord record{MergePhase::Merging, ai, 0, true, {}};
    for (const auto& source : sources) record.sources.push_back({source.id, source.stopped, source.dropped});
    const std::string key = "close-all:" + sid + ":" + std::to_string(now_ms);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;

    std::string fresh;
    if (const auto made = make_merge_session(ai, sid, sources, fresh); !made.is_ok())
        return abort_merge({key, record}, made.message());
    record.new_id = numeric_id(fresh);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
        return abort_merge({key, record}, kept.message());
    if (const auto archived = stop_archive_sources(sources, fresh); !archived.is_ok())
        return abort_merge({key, record}, archived.message());

    // One fresh session with the AI's own model and effort (the template above), an empty context and the Closed
    // all notice; nothing is sent to the AI, and the AI itself goes on.
    const std::string notice = merge_words(starlark_.get(), "close_all_notice", "[\"" + ai + "\"]",
                                           "Closed all sessions of " + ai + ". This is a fresh session.");
    if (const auto said = drivers_->append_mid_turn_notice(fresh, notice); !said.is_ok())
        return abort_merge({key, record}, said.message());
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return abort_merge({key, record}, listed.message());
    record.phase = MergePhase::Done;
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;
    (void)now_ms;
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::settle_merges() {
    for (const auto& stored : store_->list(kMergeRecordKind)) {
        MergeRecord record;
        if (!decode_merge_record(store::ByteSpan(stored.value), record) || record.phase != MergePhase::Merging)
            continue;
        // Best effort, retried at the next start when handling itself errored.
        if (const auto settled = fail_merge_record({stored.key, record},
                                                   "the server stopped before the merge finished");
            !settled.is_ok())
            std::fprintf(stderr, "nexus engine: merge %s was not settled: %s\n", stored.key.c_str(),
                         settled.message().c_str());
    }
    return drivers::Status::ok();
}

}  // namespace nexus::app::engine
