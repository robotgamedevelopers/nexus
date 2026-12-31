// /merge and /close all, typed (v1.0.80 docs/merge.md; fixtures tests/fixtures/v1-parity/merge-close/): every
// session of the AI is stopped first with the blank slate's per-session stop and archived at once, never waited on
// and never refused for busyness, and one session is left. Neither touches another AI. /merge names the new session
// "merged", runs one summary pass over the merged transcript on the AI's own harness and account, and opens the new
// session with the v1 opening; the choice of model and effort is ranked over the sources as v1 ranks it. /close all
// leaves a fresh session with the AI's own model and effort, an empty context and a Closed all notice, and sends
// nothing to the AI. A merge is kept in the store (merge_record.h) from before anything is archived until it is done;
// what is still open at the next start is resumed or failed instead: its sources come back and what its stops dropped
// is queued again, once. Archiving the new session revives nothing: no failure, cancel or resume path un-archives a
// source.
//
// Deviations from v1.0.80, all named: the merged session is created first, as v1's, with the Merging
// bubble; prompts typed to it while the pass runs wait in the record and go after the opening, with a waiting
// notice, where v1 shows the prompt itself waiting; peer mail arriving mid-pass is
// delivered at once and may precede the opening (v1 holds it); when the merged session is archived mid-pass the merge
// fails and its sources come back (v1 waits with the opening for a load-back); the ranking lives compiled in v2
// (only claude, codex and grok, exactly v1.0.80's tables) and its refusal words say so; v2 has no model-limit signal
// for the pass and no session-count gate, so those two v1 failure causes are not checked; closed-for-good sessions do
// not exist in v2 (archiving is one-way), so there is no left-out list beyond sessions loaded back mid-pass.
#include "app/engine/engine.h"

#include "app/engine/merge_ranking.h"
#include "app/engine/merge_record.h"
#include "app/engine/merge_transcript.h"
#include "app/sync/prompt_outbox.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace nexus::app::engine {
namespace {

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

// The merged transcript's budget: v1.0.80 policy/rules/config.json merge.input_bytes, compiled in v2.
inline constexpr std::size_t kMergeInputBytes = 480000;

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

drivers::Status UnifiedServerEngine::open_fresh_session(const std::string& ai, const std::string& template_sid,
                                                        const std::vector<std::uint64_t>& excluded,
                                                        const std::string& name, std::string& fresh) {
    if (const auto made = make_session_like(ai, template_sid); !made.is_ok())
        return drivers::Status::failed(made.message());
    // The one open session of the AI that was not excluded: the request above runs now, so there is exactly one.
    const auto routes = window_prompt_routes();
    std::string found;
    for (const auto& endpoint : routes.sessions) {
        if (endpoint.ai_name != ai || endpoint.instance != "local" || endpoint.archived) continue;
        if (std::find(excluded.begin(), excluded.end(), endpoint.id) != excluded.end() || endpoint.id == 0) continue;
        if (!found.empty()) return drivers::Status::failed("more than one new session was made for " + ai);
        found = std::to_string(endpoint.id);
    }
    if (found.empty()) return drivers::Status::failed("no new session was made for " + ai);
    if (!name.empty()) {
        if (const auto named = store_->transact([&](store::Transaction& tx) {
                return tx.put(sync::kKindSessionName, found, to_bytes(name));
            });
            !named.is_ok())
            return drivers::Status::failed(named.message());
    }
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

namespace {

// What a harness's model list says, for the ranked choice: v1's Catalog from v2's HarnessCatalog.
merge::Catalog catalogFor(const drivers::DriverSessionManager& drivers, drivers::Harness harness,
                          const std::string& account) {
    merge::Catalog out;
    const drivers::HarnessCatalog* found = drivers.catalog(harness, account);
    if (found == nullptr) return out;
    for (const auto& model : found->models) {
        out.order.push_back(model.id);
        if (model.is_default && out.defaultModel.empty()) out.defaultModel = model.id;
        if (!model.resolved.empty()) out.resolved[model.id] = model.resolved;
        if (!model.value.empty()) out.values[model.id] = model.value;
        if (!model.default_effort.empty()) out.defaultEfforts[model.id] = model.default_effort;
        if (!model.efforts.empty()) out.efforts[model.id] = model.efforts;
    }
    return out;
}

std::string joined(const std::vector<std::string>& labels) {
    std::string out;
    for (const auto& label : labels) out += (out.empty() ? "" : ", ") + label;
    return out;
}

}  // namespace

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
        const std::string fresh = std::to_string(record.new_id);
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
    // The pass's own session ends with the merge: stopped first, then archived, like any source.
    if (record.pass_id != 0) {
        const std::string pass = std::to_string(record.pass_id);
        if (const auto* snap = drivers_->session(pass); snap != nullptr && !snap->closed) {
            if (const auto archived =
                    stop_archive_sources({{pass, record.pass_id, false, {}}}, std::string());
                !archived.is_ok())
                return archived;
        }
    }
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return drivers::Status::failed(listed.message());
    MergeRecord ended{MergePhase::Failed, record.ai,         record.new_id, record.close_all, record.pass_id,
                      record.summary_from, record.model,  record.effort,   record.held,
                      record.streamed,     record.opening_sent, record.sources};
    if (const auto marked = write_merge_record({stored.key, ended}); !marked.is_ok()) return marked;
    const std::string head = record.close_all ? "The close-all could not finish. " : "The merge could not finish. ";
    std::string failed = head + "It stopped work in " + (stopped.empty() ? "no session" : joined(stopped)) +
                         "; that work does not start again by itself.";
    if (dropped == 1) failed += " One dropped prompt was queued again in the sessions that came back.";
    if (dropped > 1)
        failed += " " + std::to_string(dropped) + " dropped prompts were queued again in the sessions that came back.";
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
    for (const auto& stored : store_->list(kMergeRecordKind)) {
        MergeRecord busy;
        if (decode_merge_record(store::ByteSpan(stored.value), busy) && busy.ai == ai &&
            (busy.phase == MergePhase::Merging || busy.phase == MergePhase::Summarizing))
            return drivers::Status::failed("a merge of " + ai + " is already running");
    }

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
    // The ranked choice first: a refusal archives nothing.
    std::vector<merge::Setting> settings;
    for (const auto& source : sources) {
        const auto* snap = drivers_->session(source.sid);
        if (snap->config.harness != self->config.harness) continue;  // the new session runs the AI's own harness
        settings.push_back({merge::label(ai, source.id), snap->config.model, snap->config.effort});
    }
    const std::string harness(drivers::harness_name(self->config.harness));
    const auto table = merge::rankingFor(harness);
    const auto choice = merge::highest(harness, table ? std::optional<merge::Ranking>(*table) : std::nullopt,
                                       settings, catalogFor(*drivers_, self->config.harness, self->config.account));
    if (!choice.ok) return drivers::Status::failed(choice.why);
    MergeRecord record{MergePhase::Merging, ai, 0, false, 0, 0, choice.model,
                       choice.effort,      {}, {}, false, {}};
    for (const auto& source : sources) record.sources.push_back({source.id, source.stopped, source.dropped});
    const std::string key = "merge:" + sid + ":" + std::to_string(now_ms);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;

    std::vector<std::uint64_t> ids;
    for (const auto& source : sources) ids.push_back(source.id);
    std::string fresh;
    if (const auto made = open_fresh_session(ai, sid, ids, merge::kMergedName, fresh); !made.is_ok())
        return abort_merge({key, record}, made.message());
    record.new_id = numeric_id(fresh);
    // The ranked model and effort from the merged session's next turn on, said nowhere.
    if (const auto ranked = drivers_->set_model_or_effort(fresh, true, choice.model); !ranked.is_ok())
        return abort_merge({key, record}, "the merged session could not take its model: " + ranked.message());
    if (const auto ranked = drivers_->set_model_or_effort(fresh, false, choice.effort); !ranked.is_ok())
        return abort_merge({key, record}, "the merged session could not take its effort: " + ranked.message());
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
        return abort_merge({key, record}, kept.message());
    if (const auto archived = stop_archive_sources(sources, fresh); !archived.is_ok())
        return abort_merge({key, record}, archived.message());
    // The tab shows the one session left at once (v1: it opens in the tab), not when the pass completes.
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return abort_merge({key, record}, listed.message());
    // One session left, marked: the bubble names the archived sources, as v1's Merging bubble does.
    std::vector<std::string> labels;
    for (const auto id : ids) labels.push_back(merge::label(ai, id));
    if (const auto said = drivers_->append_mid_turn_notice(fresh, merge::bubbleText(labels)); !said.is_ok())
        return abort_merge({key, record}, said.message());

    // The one summary pass, on the AI's own harness and account, in a session of its own.
    return start_merge_pass(key, record, fresh, now_ms);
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
    MergeRecord record{MergePhase::Merging, ai, 0, true, 0, 0, {}, {}, {}, {}, false, {}};
    for (const auto& source : sources) record.sources.push_back({source.id, source.stopped, source.dropped});
    const std::string key = "close-all:" + sid + ":" + std::to_string(now_ms);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;

    std::vector<std::uint64_t> ids;
    for (const auto& source : sources) ids.push_back(source.id);
    std::string fresh;
    if (const auto made = open_fresh_session(ai, sid, ids, std::string(), fresh); !made.is_ok())
        return abort_merge({key, record}, made.message());
    record.new_id = numeric_id(fresh);
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
        return abort_merge({key, record}, kept.message());
    if (const auto archived = stop_archive_sources(sources, fresh); !archived.is_ok())
        return abort_merge({key, record}, archived.message());
    // The tab shows the one fresh session at once, as /merge's.
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return abort_merge({key, record}, listed.message());

    // One fresh session with the AI's own model and effort (the template above), an empty context and the Closed
    // all notice; nothing is sent to the AI, and the AI itself goes on.
    std::vector<std::string> labels;
    for (const auto id : ids) labels.push_back(merge::label(ai, id));
    if (const auto said = drivers_->append_mid_turn_notice(fresh, merge::bubbleText(labels, true)); !said.is_ok())
        return abort_merge({key, record}, said.message());
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return abort_merge({key, record}, listed.message());
    record.phase = MergePhase::Done;
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok()) return kept;
    (void)now_ms;
    return drivers::Status::ok();
}

namespace {

// The failure words for a summary pass that never answers.
const char* kPassEmpty = "the summary pass answered with no text.";
const char* kPassFit = "its summary pass's prompt could not be made to fit one driver line.";
const char* kPassCredits = "the summary pass's account is out of credits.";
const char* kPassGone = "its new session was archived before it opened.";
// A prompt typed where the pass runs, and one held for an opening not yet out.
const char* kPassTakesNone = "The summary pass takes no prompt.";
const char* kMergeWaits =
    "The merge is still summarizing; your prompt waits and will go after the opening.";
const char* kNoSummary = "The merge ended with no summary: the summary pass's session was closed before it answered.";

}  // namespace

std::vector<merge::Stream> UnifiedServerEngine::merge_streams(const std::string& ai,
                                                             const std::vector<std::uint64_t>& included,
                                                             const MergeRecord& record) {
    std::vector<merge::Stream> streams;
    for (const auto id : included) {
        const auto* snap = drivers_->session(std::to_string(id));
        if (snap == nullptr || !snap->closed) continue;  // loaded back mid-pass: named, not summarized
        merge::Stream stream;
        stream.label = merge::label(ai, id);
        for (const auto& entry : snap->transcript) stream.entries.push_back(&entry);
        for (const auto& source : record.sources) {
            if (source.id == id) {
                stream.queued = source.dropped;
                break;
            }
        }
        streams.push_back(std::move(stream));
    }
    return streams;
}

drivers::Status UnifiedServerEngine::start_merge_pass(const std::string& key, MergeRecord& record,
                                                      const std::string& fresh, std::uint64_t now_ms) {
    const std::string ai = record.ai;
    // What the pass summarizes: every source still archived. One loaded back meanwhile is named, not summarized.
    std::vector<std::uint64_t> included;
    for (const auto& source : record.sources) {
        const auto* snap = drivers_->session(std::to_string(source.id));
        if (snap != nullptr && snap->closed) included.push_back(source.id);
    }
    if (included.empty())
        return abort_merge({key, record},
                           "every one of its sessions was loaded back while it ran: there is nothing to merge.");
    record.streamed = included;
    std::vector<std::string> labels;
    for (const auto id : included) labels.push_back(merge::label(ai, id));
    const auto lines = merge::interleave(merge_streams(ai, included, record));
    std::size_t budget = kMergeInputBytes, left = 0;
    std::string prompt;
    for (int tries = 0; tries < 16; ++tries) {
        const std::string head = merge::summaryPrompt(ai, labels, std::string(), lines.size());
        const std::size_t room = budget > head.size() ? budget - head.size() : 0;
        prompt = merge::summaryPrompt(ai, labels, merge::within(lines, room, &left), left);
        const std::size_t escaped = merge::escapedSize(prompt);
        if (escaped <= merge::kPromptLine) break;
        budget = static_cast<std::size_t>(static_cast<double>(budget) * merge::kPromptLine / escaped * 0.9);
    }
    if (merge::escapedSize(prompt) > merge::kPromptLine)
        return abort_merge({key, record}, kPassFit);
    // Its own session on the merged session's harness, account, model and effort, named for the pass.
    std::vector<std::uint64_t> excluded = included;
    excluded.push_back(record.new_id);
    std::string pass;
    if (const auto made = open_fresh_session(ai, fresh, excluded, merge::kSummaryName, pass); !made.is_ok())
        return abort_merge({key, record}, std::string("the summary pass's session could not be made: ") + made.message());
    record.pass_id = numeric_id(pass);
    record.phase = MergePhase::Summarizing;
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
        return abort_merge({key, record}, kept.message());
    // The pass's prompt goes to the AI only, as Command-N's opening does: the transcript keeps no entry of it.
    if (const auto sent = drivers_->submit_opening(pass, prompt, now_ms); !sent.is_ok())
        return abort_merge({key, record}, std::string("the summary pass was not sent: ") + sent.message());
    if (!person_starts_ai(pass, now_ms))
        return abort_merge({key, record}, "the summary pass was not sent (its AI has no driver it can start).");
    if (const auto* snap = drivers_->session(pass); snap != nullptr) record.summary_from = snap->transcript.size();
    if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
        return abort_merge({key, record}, kept.message());
    return drivers::Status::ok();
}

bool UnifiedServerEngine::find_mid_pass(const std::string& sid, std::string& key, MergeRecord& record) {
    const std::uint64_t id = numeric_id(sid);
    if (id == 0) return false;
    for (const auto& stored : store_->list(kMergeRecordKind)) {
        MergeRecord candidate;
        if (!decode_merge_record(store::ByteSpan(stored.value), candidate) ||
            candidate.phase != MergePhase::Summarizing)
            continue;
        if (candidate.new_id == id || candidate.pass_id == id) {
            key = stored.key;
            record = candidate;
            return true;
        }
    }
    return false;
}

drivers::Status UnifiedServerEngine::hold_merge_prompt(const std::string& key, const MergeRecord& record,
                                                      const std::string& text) {
    MergeRecord waiting = record;
    waiting.held.push_back(text);
    if (const auto kept = write_merge_record({key, waiting}); !kept.is_ok())
        return drivers::Status::failed(kept.message());
    return drivers_->append_mid_turn_notice(std::to_string(record.new_id), kMergeWaits);
}

drivers::Status UnifiedServerEngine::refuse_pass_prompt(const std::string& sid) {
    return drivers_->append_mid_turn_notice(sid, kPassTakesNone);
}

drivers::Status UnifiedServerEngine::make_merge_fresh(const StoredMerge& stored) {
    const MergeRecord& record = stored.record;
    if (record.pass_id != 0) {
        const std::string pass = std::to_string(record.pass_id);
        if (const auto* snap = drivers_->session(pass); snap != nullptr && !snap->closed) {
            if (const auto archived =
                    stop_archive_sources({{pass, record.pass_id, false, {}}}, std::string());
                !archived.is_ok())
                return archived;
        }
    }
    if (record.new_id != 0) {
        const std::string fresh = std::to_string(record.new_id);
        if (const auto* snap = drivers_->session(fresh);
            snap != nullptr && !snap->closed && !record.close_all) {
            if (const auto said = drivers_->append_mid_turn_notice(fresh, kNoSummary); !said.is_ok()) return said;
        }
    }
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return drivers::Status::failed(listed.message());
    MergeRecord ended{MergePhase::Done, record.ai,         record.new_id, record.close_all, record.pass_id,
                      record.summary_from, record.model,  record.effort,   record.held,
                      record.streamed,     record.opening_sent, record.sources};
    if (const auto kept = write_merge_record({stored.key, ended}); !kept.is_ok()) return kept;
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::end_merge_for_clear(const std::string& sid) {
    std::string key;
    MergeRecord record;
    if (!find_mid_pass(sid, key, record) || record.new_id != numeric_id(sid)) return drivers::Status::ok();
    // /clear in the merged session ends the merge with no summary; the clear below runs as usual.
    return make_merge_fresh({key, record});
}

drivers::Status UnifiedServerEngine::complete_merge_pass(const StoredMerge& stored, const std::string& summary,
                                                         std::uint64_t now_ms) {
    const MergeRecord& record = stored.record;
    const std::string fresh = std::to_string(record.new_id);
    // Sessions loaded back while the pass ran are named, not summarized: their work until then is in it.
    std::vector<std::string> labels, late;
    for (const auto id : record.streamed) {
        const auto* snap = drivers_->session(std::to_string(id));
        if (snap != nullptr && !snap->closed) {
            late.push_back(merge::label(record.ai, id));
            continue;
        }
        labels.push_back(merge::label(record.ai, id));
    }
    // The summary pass's session is archived once it answered, never deleted.
    if (record.pass_id != 0) {
        const std::string pass = std::to_string(record.pass_id);
        if (const auto* snap = drivers_->session(pass); snap != nullptr && !snap->closed) {
            if (const auto archived =
                    stop_archive_sources({{pass, record.pass_id, false, {}}}, std::string());
                !archived.is_ok())
                return abort_merge(stored, archived.message());
        }
    }
    std::string text = merge::opening(record.ai, record.new_id, labels, summary);
    if (!late.empty()) {
        text += "\n\n[nexus: these sessions were loaded back while this summary was written: their work until then "
                "is in it, what they did after is not: " + joined(late) + ".]";
    }
    if (const auto sent = drivers_->submit_opening(fresh, text, now_ms); !sent.is_ok())
        return abort_merge(stored, "the merged session could not be opened: " + sent.message());
    if (!person_starts_ai(fresh, now_ms))
        return abort_merge(stored, "the merged session could not start its AI");
    MergeRecord done = record;
    done.opening_sent = true;
    if (const auto kept = write_merge_record({stored.key, done}); !kept.is_ok())
        return abort_merge(stored, kept.message());
    // What waited for the opening goes after it, in order.
    if (!record.held.empty()) {
        std::map<std::string, std::size_t> queued;
        if (const auto* live = drivers_->session(fresh); live != nullptr) {
            for (const auto& prompt : live->queue) {
                if (!prompt.is_peer && !prompt.is_wake) ++queued[prompt.text];
            }
        }
        std::vector<std::string> owed;
        for (const auto& held_text : record.held) {
            auto found = queued.find(held_text);
            if (found != queued.end() && found->second > 0) {
                --found->second;
                continue;
            }
            owed.push_back(held_text);
        }
        if (!owed.empty()) {
            if (const auto queued_back = drivers_->requeue_prompts(fresh, owed); !queued_back.is_ok())
                return abort_merge(stored, queued_back.message());
        }
    }
    if (const auto listed = publish_roster_sessions(); !listed.is_ok())
        return abort_merge(stored, listed.message());
    // What waited went after the opening, in order: nothing waits anymore.
    done.held.clear();
    done.phase = MergePhase::Done;
    if (const auto kept = write_merge_record({stored.key, done}); !kept.is_ok())
        return abort_merge(stored, kept.message());
    return drivers::Status::ok();
}

std::uint64_t UnifiedServerEngine::merge_now_ms() const {
    return bus_clock_ != nullptr ? bus_clock_->now_ms() : 0ULL;
}

drivers::Status UnifiedServerEngine::adopt_or_start_pass(const std::string& key, MergeRecord& record) {
    const std::uint64_t now_ms = merge_now_ms();
    const std::string ai = record.ai;
    // An orphan pass from a crash between its submit and the record's write: an open "merge summary" session of
    // the AI that no record references. Adopt it; its transcript holds nothing before the prompt.
    std::map<std::uint64_t, bool> referenced;
    for (const auto& stored : store_->list(kMergeRecordKind)) {
        MergeRecord other;
        if (decode_merge_record(store::ByteSpan(stored.value), other) && other.pass_id != 0)
            referenced[other.pass_id] = true;
    }
    std::string names;
    for (const auto& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr || snap->closed || snap->config.ai_name != ai) continue;
        if (numeric_id(sid) == record.new_id) continue;
        if (referenced.count(numeric_id(sid)) != 0) continue;
        const auto held = store_->get(sync::kKindSessionName, sid);
        if (!held || std::string(held->value.begin(), held->value.end()) != merge::kSummaryName) continue;
        if (!names.empty()) return drivers::Status::failed("more than one orphan summary pass of " + ai);
        names = sid;
    }
    if (!names.empty()) {
        record.pass_id = numeric_id(names);
        record.summary_from = 0;
        record.phase = MergePhase::Summarizing;
        if (const auto kept = write_merge_record({key, record}); !kept.is_ok())
            return drivers::Status::failed(kept.message());
        return drivers::Status::ok();
    }
    return start_merge_pass(key, record, std::to_string(record.new_id), now_ms);
}

drivers::Status UnifiedServerEngine::serve_merge_record(const StoredMerge& stored, std::uint64_t now_ms) {
    const MergeRecord& record = stored.record;
    const std::string fresh = std::to_string(record.new_id);
    if (const auto* snap = drivers_->session(fresh); snap == nullptr || snap->closed) {
        // v1 waits with the opening for a load-back; v2 fails instead: nothing is lost, the sources come back.
        return abort_merge(stored, kPassGone);
    }
    if (record.pass_id == 0) {
        // The crash came between the summarizing write and the pass: adopt the orphan or start again.
        MergeRecord resumed = record;
        if (const auto started = adopt_or_start_pass(stored.key, resumed); !started.is_ok()) return started;
        return drivers::Status::ok();
    }
    const auto* snap = drivers_->session(std::to_string(record.pass_id));
    if (snap == nullptr || snap->closed) {
        // The person archived or closed the pass's session: no error, the merge ends with no summary.
        if (const auto ended = make_merge_fresh(stored); !ended.is_ok()) return ended;
        return drivers::Status::ok();
    }
    if (snap->open_turn != 0) return drivers::Status::ok();  // the pass is still running
    if (snap->driver_down) {
        std::string why = "the summary pass could not run";
        if (!snap->last_error_message.empty()) why += ": " + snap->last_error_message;
        else why += ".";
        return abort_merge(stored, why);
    }
    if (snap->credits.out()) return abort_merge(stored, kPassCredits);
    std::string summary;
    for (std::size_t i = record.summary_from; i < snap->transcript.size(); ++i) {
        const auto& entry = snap->transcript[i];
        if (entry.kind != merge::TranscriptItem::Kind::AiText) continue;
        if (!summary.empty()) summary += "\n\n";
        summary += entry.text;
    }
    while (!summary.empty() && (summary.back() == '\n' || summary.back() == ' ')) summary.pop_back();
    if (summary.empty()) return abort_merge(stored, kPassEmpty);
    return complete_merge_pass(stored, summary, now_ms);
}

drivers::Status UnifiedServerEngine::serve_merges(std::uint64_t now_ms) {
    (void)now_ms;
    for (const auto& stored : store_->list(kMergeRecordKind)) {
        MergeRecord record;
        if (!decode_merge_record(store::ByteSpan(stored.value), record) || record.phase != MergePhase::Summarizing)
            continue;
        if (const auto served = serve_merge_record({stored.key, record}, now_ms); !served.is_ok()) return served;
    }
    return drivers::Status::ok();
}

drivers::Status UnifiedServerEngine::settle_merges() {
    for (const auto& stored : store_->list(kMergeRecordKind)) {
        MergeRecord record;
        if (!decode_merge_record(store::ByteSpan(stored.value), record)) continue;
        if (record.phase == MergePhase::Merging) {
            // All sources already archived: the crash came after the archive, so resume the pass.
            bool archived = record.new_id != 0;
            for (const auto& source : record.sources) {
                const auto* snap = drivers_->session(std::to_string(source.id));
                if (snap == nullptr || !snap->closed) {
                    archived = false;
                    break;
                }
            }
            if (archived) {
                if (const auto resumed = adopt_or_start_pass(stored.key, record); !resumed.is_ok()) return resumed;
                continue;
            }
            if (const auto failed = fail_merge_record({stored.key, record},
                                                      "the server stopped before the merge finished");
                !failed.is_ok())
                return failed;
        } else if (record.phase == MergePhase::Summarizing) {
            if (const auto served = serve_merge_record({stored.key, record}, 0); !served.is_ok()) return served;
        }
    }
    return drivers::Status::ok();
}

}  // namespace nexus::app::engine::merge
