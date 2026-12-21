// /merge and /close all carried out for nexus v2 (docs/merge.md; v1 src/sync/hub_merge.cpp, Hub::startMerge and
// Hub::serveMerges, ported to v2's layers). The pure part is merge.h; this is the part with a store and a host.
//
// The coordinator never touches a driver, the bus or a window itself: the engine gives it a Host (the bus's
// open_session/set_session_slug/archive_session, the driver sessions' per-session blank-slate stop, a pass session on
// the AI's own harness, and the giving of a prompt to the AI). Every merge is kept in the A2 store, kind "merge", key
// "<ai>:<new session id>", written before each step it takes, so a server that starts again takes up every merge not
// ended (resume): what was archived stays archived, a pass that was running runs again once, and an opening owed is
// given again under the same key (the host gives each key once).
//
// User-visible behaviour kept from v1: never asks, never refuses a busy tab, stops a busy session and archives it at
// once; one new session with the "Merging" bubble, named "merged" until the AI names it; one summary pass over the
// whole interleaved transcript, at the highest model and effort among the merged sessions; the opening "You are
// <ai>.<id>. You have now merged into one session, from ..."; prompts sent to the new session before its opening wait
// and go after it, in order; /clear in it ends the merge as /close all; the person closing the pass's session is no
// failure. Changed for v2 (merge.h): a failure never un-archives a source.

#pragma once

#include "merge.h"

#include "store.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::merge {

struct Result {
    bool ok = true;
    std::string why;
    static Result Ok() { return {}; }
    static Result No(std::string why) { return {false, std::move(why)}; }
};

// A session as the merge reads it: the harness it runs, its model and effort ("" or "default": the harness's), and
// its transcript (Stream's label is set by the coordinator).
struct SourceView {
    std::string harness;
    std::string model;
    std::string effort;
    Stream stream;
};

// What the engine gives the coordinator. Every call is synchronous; none may wait on a turn.
class Host {
public:
    virtual ~Host() = default;
    // Whether `id` is the primary conversation: one session, never merged (v1 Hub::startMerge).
    virtual bool is_primary(SessionId id) = 0;
    // The AI's live (not archived) sessions, in id order, the primary conversation left out.
    virtual std::vector<SessionId> live_sessions(const std::string& ai) = 0;
    // Any session of the AI, archived ones included. False: no such session.
    virtual bool read(SessionId id, SourceView& out) = 0;
    // The AI's own harness (the new session and the pass run on it), and what its catalog says.
    virtual std::string harness_of(const std::string& ai) = 0;
    virtual Catalog catalog(const std::string& ai, const std::string& harness) = 0;
    // The blank slate's per-session stop (docs/merge.md 2; v1 Hub::blankSession): its turn stopped at the harness, its
    // child agents and background work stopped, its queued prompts dropped (returned in `dropped`, oldest first).
    // `worked`: whether it had anything to stop (a turn, child agents, background work or a queue). Idle sessions answer
    // ok with nothing dropped. Never waits for the turn's end.
    virtual Result stop(SessionId id, std::vector<std::string>& dropped, bool& worked) = 0;
    // One-way archive (bus::BusEngine::archive_session, then the session's driver ended).
    virtual Result archive(SessionId id) = 0;
    // The new session: on the AI's own harness, with the model and effort given ("" keeps the AI's own default), its
    // first transcript entry the bubble (a compaction notice, `bubble`). No name yet: see name_session.
    virtual Result open_session(const std::string& ai, const std::string& model, const std::string& effort,
                                const std::string& bubble, SessionId& out) = 0;
    // Name the new session (bus::BusEngine::set_session_slug, kept lowercase). Called once every source is archived,
    // so a source that held the name (the last merge's "merged") has given it up and the address is free.
    virtual Result name_session(SessionId made, const std::string& name) = 0;
    // The one summary pass: a session of its own named kSummaryName on the AI's own harness and account, given
    // `prompt` as its one turn. Its end comes back as Coordinator::pass_ended (or pass_closed).
    virtual Result start_pass(const std::string& ai, const std::string& model, const std::string& effort,
                              const std::string& prompt, SessionId& out) = 0;
    // Give `text` to the AI in session `made` as a prompt (`opening`: to the AI only, no transcript entry, as
    // Command-N's opening). Exactly once per `key`: a key already given answers ok and gives nothing.
    virtual Result give(SessionId made, const std::string& text, const std::string& key, bool opening) = 0;
    // A notice in a session's transcript, and a line in the server log.
    virtual void say(SessionId session, const std::string& text) = 0;
    virtual void log(const std::string& ai, const std::string& text) = 0;
};

inline constexpr char kRecordKind[] = "merge";

class Coordinator {
public:
    // `rankings`: the policy config's "merge" "ranking", per harness. `inputBytes`: merge.input_bytes (480000 as v1
    // ships it, policy/rules/config.json), the most of the merged transcript the pass reads (kept, with the prompt around it, to kPromptLine once escaped).
    Coordinator(store::Store& store, Host& host, std::map<std::string, Ranking> rankings,
                std::size_t inputBytes = 480000);

    // At server start: every merge kept and not ended is taken up again (archived stays archived; a pass that was
    // running is archived and runs again once, on the next serve(); an opening owed is given again under its key).
    Result resume();

    // /merge (closeAll false) or /close all, typed in session `typedIn` of `ai`. It never asks: one that cannot start
    // says why in `typedIn` and changes nothing. Every busy source is stopped and archived in this call.
    Result start(const std::string& ai, SessionId typedIn, bool closeAll, SessionId* made = nullptr);

    // Every pass of the server: carries each merge on (a source left open by a crash, a pass to run again).
    void serve();

    // The pass's turn ended: `ok` with its text as the summary, else `cause` (could not run, out of credits, ...).
    void pass_ended(SessionId pass, bool ok, const std::string& text, const std::string& cause = {});
    // The person archived or closed the pass's session: no failure; the merge ends as /clear ends it.
    void pass_closed(SessionId pass);
    // A source was archived or closed by someone else meanwhile: it counts as archived.
    void session_gone(SessionId id);
    // /clear typed in the new session while the merge runs: true when it was a merge's (the merge ends as /close all,
    // its held prompts dropped with one line saying how many). False: no merge holds it; /clear as ever.
    bool clear(SessionId made);
    // A prompt the person sent the new session before its opening: held (true) and given after the opening, in order.
    // False: nothing holds it; send it as ever.
    bool hold_prompt(SessionId made, const std::string& text);

    // The engine's gates: a new session whose opening has not gone takes no prompt, message or wake (holds); the pass's
    // session is the merge's own, so the blank slate never stops it and it takes no prompt (is_pass).
    bool holds(SessionId made) const;
    bool is_pass(SessionId id) const;
    std::optional<Phase> phase_of(const std::string& ai) const;

private:
    struct M {
        std::string ai;
        SessionId made = 0;
        SessionId typedIn = 0;
        Run run{std::vector<SessionId>{}};
        std::vector<std::string> labels;
        std::set<SessionId> stopped;
        std::map<SessionId, std::vector<std::string>> dropped;
        SessionId pass = 0;
        std::string model;
        std::string effort;
        std::vector<std::string> held;
        bool named = false;
        bool opening_owed = false;
        std::string opening;
        std::string why;
    };

    Result keep(const M& m);
    std::string encode(const M& m) const;
    bool decode(const std::string& text, M& out) const;
    M* by_made(SessionId made);
    const M* by_made(SessionId made) const;
    void step(M& m);
    Result archive_step(M& m);
    Result summarize(M& m);
    void open_with(M& m, const std::string& summary);
    Result give_owed(M& m);
    void failed(M& m, const std::string& why);
    void end(M& m);

    store::Store& store_;
    Host& host_;
    std::map<std::string, Ranking> rankings_;
    std::size_t inputBytes_;
    std::map<std::string, M> merges_;   // by AI: at most one under way each
};

} // namespace nexus::app::merge
