// /merge and /close all carried out (coordinator.h). Ported from v1 src/sync/hub_merge.cpp to v2's layers.

#include "coordinator.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace nexus::app::merge {

namespace {

std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(d[c >> 4]);
        out.push_back(d[c & 15]);
    }
    return out;
}

bool unhex(std::string_view h, std::string& out) {
    if (h.size() % 2 != 0) return false;
    out.clear();
    const auto v = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < h.size(); i += 2) {
        const int a = v(h[i]), b = v(h[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back(static_cast<char>(a * 16 + b));
    }
    return true;
}

bool number(std::string_view s, std::uint64_t& out) {
    if (s.empty() || s.size() > 19) return false;
    out = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + static_cast<std::uint64_t>(c - '0');
    }
    return true;
}

std::vector<std::string_view> split(std::string_view s, char by) {
    std::vector<std::string_view> out;
    if (s.empty()) return out;
    for (;;) {
        const auto at = s.find(by);
        out.push_back(s.substr(0, at));
        if (at == std::string_view::npos) break;
        s.remove_prefix(at + 1);
    }
    return out;
}

std::string ids(const std::vector<SessionId>& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? "," : "") + std::to_string(v[i]);
    return out;
}

std::string listed(const std::vector<std::string>& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + v[i];
    return out;
}

std::string recordKey(const std::string& ai, SessionId made) { return ai + ":" + std::to_string(made); }

store::Bytes bytesOf(const std::string& s) { return store::Bytes(s.begin(), s.end()); }

bool isDefaultModel(const std::string& m) { return m.empty() || m == "default"; }

} // namespace

Coordinator::Coordinator(store::Store& store, Host& host, std::map<std::string, Ranking> rankings,
                         std::size_t inputBytes)
    : store_(store), host_(host), rankings_(std::move(rankings)), inputBytes_(inputBytes) {}

// ---- the record ----
//
// One line per field, "<name> <value>"; strings in hex, so no text a session holds can break a line. Written whole
// before each step: a crash at any point leaves the last step's record, which resume() takes up.

std::string Coordinator::encode(const M& m) const {
    std::string out;
    out += "ai " + hex(m.ai) + "\n";
    out += "made " + std::to_string(m.made) + "\n";
    out += "typed " + std::to_string(m.typedIn) + "\n";
    out += std::string("fresh ") + (m.run.fresh() ? "1" : "0") + "\n";
    out += std::string("phase ") + phaseName(m.run.phase()) + "\n";
    out += "sources " + ids(m.run.sources()) + "\n";
    out += "archived " + ids(std::vector<SessionId>(m.run.archivedSet().begin(), m.run.archivedSet().end())) + "\n";
    out += "stopped " + ids(std::vector<SessionId>(m.stopped.begin(), m.stopped.end())) + "\n";
    for (const auto& [id, prompts] : m.dropped) {
        std::string line = "dropped " + std::to_string(id);
        for (const auto& p : prompts) line += " " + hex(p);
        out += line + "\n";
    }
    out += "pass " + std::to_string(m.pass) + "\n";
    out += "model " + hex(m.model) + "\n";
    out += "effort " + hex(m.effort) + "\n";
    for (const auto& h : m.held) out += "held " + hex(h) + "\n";
    out += std::string("named ") + (m.named ? "1" : "0") + "\n";
    out += std::string("owed ") + (m.opening_owed ? "1" : "0") + "\n";
    out += "opening " + hex(m.opening) + "\n";
    out += "why " + hex(m.why) + "\n";
    return out;
}

bool Coordinator::decode(const std::string& text, M& out) const {
    Phase phase = Phase::Failed;
    bool fresh = false, havePhase = false;
    std::vector<SessionId> sources;
    std::set<SessionId> archived;
    for (const auto line : split(text, '\n')) {
        if (line.empty()) continue;
        const auto sp = line.find(' ');
        const auto name = line.substr(0, sp);
        const auto value = sp == std::string_view::npos ? std::string_view() : line.substr(sp + 1);
        std::uint64_t n = 0;
        const auto idList = [&](auto add) {
            for (const auto one : split(value, ',')) {
                if (!number(one, n)) return false;
                add(n);
            }
            return true;
        };
        if (name == "ai") {
            if (!unhex(value, out.ai)) return false;
        } else if (name == "made") {
            if (!number(value, out.made)) return false;
        } else if (name == "typed") {
            if (!number(value, out.typedIn)) return false;
        } else if (name == "fresh") {
            fresh = value == "1";
        } else if (name == "phase") {
            if (!phaseFrom(value, phase)) return false;
            havePhase = true;
        } else if (name == "sources") {
            if (!idList([&](SessionId id) { sources.push_back(id); })) return false;
        } else if (name == "archived") {
            if (!idList([&](SessionId id) { archived.insert(id); })) return false;
        } else if (name == "stopped") {
            if (!idList([&](SessionId id) { out.stopped.insert(id); })) return false;
        } else if (name == "dropped") {
            const auto parts = split(value, ' ');
            if (parts.empty() || !number(parts[0], n)) return false;
            auto& list = out.dropped[n];
            for (std::size_t i = 1; i < parts.size(); ++i) {
                std::string p;
                if (!unhex(parts[i], p)) return false;
                list.push_back(std::move(p));
            }
        } else if (name == "pass") {
            if (!number(value, out.pass)) return false;
        } else if (name == "model") {
            if (!unhex(value, out.model)) return false;
        } else if (name == "effort") {
            if (!unhex(value, out.effort)) return false;
        } else if (name == "held") {
            std::string p;
            if (!unhex(value, p)) return false;
            out.held.push_back(std::move(p));
        } else if (name == "named") {
            out.named = value == "1";
        } else if (name == "owed") {
            out.opening_owed = value == "1";
        } else if (name == "opening") {
            if (!unhex(value, out.opening)) return false;
        } else if (name == "why") {
            if (!unhex(value, out.why)) return false;
        }
    }
    if (!havePhase || out.ai.empty() || out.made == 0 || sources.empty()) return false;
    out.run = Run(sources, fresh);
    out.run.restore(phase, fresh, archived);
    for (const SessionId id : sources) out.labels.push_back(label(out.ai, id));
    return true;
}

Result Coordinator::keep(const M& m) {
    const std::string key = recordKey(m.ai, m.made);
    const std::string value = encode(m);
    const auto st = store_.transact([&](store::Transaction& tx) { return tx.put(kRecordKind, key, bytesOf(value)); });
    if (!st.is_ok()) return Result::No("the store did not keep the merge's record: " + st.message());
    return Result::Ok();
}

Coordinator::M* Coordinator::by_made(SessionId made) {
    for (auto& [ai, m] : merges_)
        if (m.made == made) return &m;
    return nullptr;
}

const Coordinator::M* Coordinator::by_made(SessionId made) const {
    for (const auto& [ai, m] : merges_)
        if (m.made == made) return &m;
    return nullptr;
}

// ---- start ----

Result Coordinator::start(const std::string& ai, SessionId typedIn, bool closeAll, SessionId* made) {
    const std::string command = closeAll ? "/close all" : "/merge";
    const auto refuse = [&](const std::string& text) {
        host_.say(typedIn, text);
        return Result::No(text);
    };
    if (host_.is_primary(typedIn))
        return refuse(closeAll ? "The primary conversation is one session: /close all does not apply to it."
                               : "The primary conversation is one session: there is nothing to merge.");
    if (const auto it = merges_.find(ai); it != merges_.end())
        return refuse(std::string(it->second.run.fresh() ? "A /close all" : "A merge") + " of " + ai +
                      "'s sessions is already under way.");
    const std::vector<SessionId> sources = host_.live_sessions(ai);
    if (sources.empty()) return refuse(command + ": " + ai + " has no open session.");
    const std::string harness = host_.harness_of(ai);
    std::vector<std::string> labels;
    std::vector<Setting> found;
    Setting typed;
    for (const SessionId id : sources) {
        labels.push_back(label(ai, id));
        SourceView v;
        if (!host_.read(id, v)) return refuse(command + " could not start: " + labels.back() + " could not be read.");
        // The new session runs the AI's own harness: a session on another has no model it could start on.
        if (v.harness == harness) found.push_back({labels.back(), v.model, v.effort});
        if (id == typedIn && v.harness == harness) typed = found.back();
    }
    Choice choice;
    if (closeAll) {
        // /close all: the AI's current model and effort, the tab's it was typed in, never the highest across tabs.
        choice.ok = true;
        choice.model = isDefaultModel(typed.model) ? std::string() : typed.model;
        choice.effort = typed.effort;
    } else {
        const auto r = rankings_.find(harness);
        choice = highest(harness, r == rankings_.end() ? std::nullopt : std::optional<Ranking>(r->second), found,
                         host_.catalog(ai, harness));
    }
    if (!choice.ok) return refuse(choice.why);
    if (!choice.note.empty()) host_.log(ai, "merge: " + choice.note);

    SessionId newId = 0;
    const Result opened = host_.open_session(ai, choice.model, choice.effort, bubbleText(labels, closeAll), newId);
    if (!opened.ok || newId == 0) return refuse(command + " could not start: no new session: " + opened.why);
    M m;
    m.ai = ai;
    m.made = newId;
    m.typedIn = typedIn;
    m.run = Run(sources, closeAll);
    m.labels = labels;
    m.model = choice.model;
    m.effort = choice.effort;
    // Its record before any source is touched: a server that stops anywhere after it takes the merge up again.
    if (const Result k = keep(m); !k.ok) {
        host_.say(newId, command + " did not start: " + k.why + " No session was archived.");
        return Result::No(k.why);
    }
    host_.log(ai, std::string(closeAll ? "close all" : "merge") + " of " + std::to_string(sources.size()) +
                      " sessions started on " + harness + " (model " +
                      (m.model.empty() ? "the harness's default" : m.model) + ", effort " +
                      (m.effort.empty() ? "the harness's default" : m.effort) + ")");
    if (made != nullptr) *made = newId;
    auto& kept = merges_.emplace(ai, std::move(m)).first->second;
    step(kept);
    return Result::Ok();
}

// ---- steps ----

Result Coordinator::archive_step(M& m) {
    const Effects e = m.run.tick();
    const std::vector<SessionId> live = host_.live_sessions(m.ai);
    for (const SessionId id : e.archive) {
        if (std::find(live.begin(), live.end(), id) == live.end()) {
            // Archived or closed by someone else meanwhile (or by this merge before a crash): counts as archived.
            m.run.gone(id);
            continue;
        }
        // Stop first, then archive, never waiting (StoppedBeforeArchived, NeverWaits). What the stop dropped is kept in
        // the record before the archive, so a failure, a restart between included, gives it back word for word.
        std::vector<std::string> dropped;
        bool worked = false;
        if (const Result s = host_.stop(id, dropped, worked); !s.ok)
            return Result::No("the work in " + label(m.ai, id) + " could not be stopped: " + s.why);
        if (worked) m.stopped.insert(id);
        if (!dropped.empty()) {
            auto& list = m.dropped[id];
            list.insert(list.end(), dropped.begin(), dropped.end());
        }
        if (const Result k = keep(m); !k.ok) return k;
        if (const Result a = host_.archive(id); !a.ok)
            return Result::No("session " + label(m.ai, id) + " could not be archived: " + a.why);
        m.run.archived(id);
        if (const Result k = keep(m); !k.ok) return k;
    }
    if (e.archive.empty() || m.run.phase() != Phase::Archiving) return keep(m);
    return Result::Ok();
}

Result Coordinator::summarize(M& m) {
    std::vector<Stream> streams;
    for (const SessionId id : m.run.sources()) {
        SourceView v;
        if (!host_.read(id, v)) continue;
        // A blank slate already removed the person's queue before this read.
        if (const auto dropped = m.dropped.find(id); dropped != m.dropped.end())
            v.stream.queued = dropped->second;
        v.stream.label = label(m.ai, id);
        streams.push_back(std::move(v.stream));
    }
    const std::vector<Line> lines = interleave(streams);
    // The merged transcript within merge.input_bytes, and the whole prompt within one driver line once escaped.
    std::size_t budget = inputBytes_;
    std::string prompt;
    for (;;) {
        std::size_t left = 0;
        const std::string transcript = within(lines, budget, &left);
        prompt = summaryPrompt(m.ai, m.labels, transcript, left);
        const std::size_t size = escapedSize(prompt);
        if (size <= kPromptLine || budget == 0) break;
        const std::size_t over = size - kPromptLine;
        budget = budget > over ? budget - over : 0;
    }
    if (escapedSize(prompt) > kPromptLine) return Result::No("the summary pass's prompt does not fit one driver line.");
    SessionId pass = 0;
    if (const Result r = host_.start_pass(m.ai, m.model, m.effort, prompt, pass); !r.ok || pass == 0)
        return Result::No("the summary pass could not run: " + r.why);
    m.pass = pass;
    return keep(m);
}

void Coordinator::step(M& m) {
    if (m.run.phase() == Phase::Archiving) {
        if (const Result r = archive_step(m); !r.ok) return failed(m, r.why);
    }
    if (m.run.phase() == Phase::Archiving) return;      // a source left open (only across a crash): next pass
    if (!m.run.fresh() && !m.named) {
        // "merged" to begin with (Glenn, 2026-12-08), once every source is archived and has let go of its name (the
        // last merge's "merged" among them). Not a failure if refused: the session goes on, and the log says why.
        if (const Result r = host_.name_session(m.made, kMergedName); !r.ok)
            host_.log(m.ai, "merge: the new session was not named \"" + std::string(kMergedName) + "\": " + r.why);
        m.named = true;
        (void)keep(m);
    }
    if (m.run.phase() == Phase::Done) {
        // /close all (or /clear meanwhile): every session is archived, a busy one stopped first; the fresh one stands.
        host_.log(m.ai, "close all done: " + std::to_string(m.run.sources().size()) + " sessions archived");
        (void)give_owed(m);
        return end(m);
    }
    if (m.run.phase() == Phase::Compacting) {
        const Effects e = m.run.tick();
        if (e.summarize) {
            if (const Result r = summarize(m); !r.ok) return failed(m, r.why);
        }
    }
}

void Coordinator::serve() {
    std::vector<std::string> ais;
    for (const auto& [ai, m] : merges_) ais.push_back(ai);
    for (const auto& ai : ais)
        if (auto it = merges_.find(ai); it != merges_.end()) step(it->second);
}

// ---- the pass's end ----

void Coordinator::pass_ended(SessionId pass, bool ok, const std::string& text, const std::string& cause) {
    M* m = nullptr;
    for (auto& [ai, one] : merges_)
        if (one.pass == pass && one.run.phase() == Phase::Compacting) m = &one;
    if (m == nullptr) return;
    (void)host_.archive(pass);
    std::string summary = text;
    while (!summary.empty() && (summary.back() == '\n' || summary.back() == ' ')) summary.pop_back();
    if (!ok) return failed(*m, cause.empty() ? "the summary pass could not run." : cause);
    if (summary.empty()) {
        (void)m->run.summarized(false);
        return failed(*m, "the summary pass answered with no text.");
    }
    (void)m->run.summarized(true);
    open_with(*m, summary);
}

void Coordinator::pass_closed(SessionId pass) {
    for (auto& [ai, m] : merges_) {
        if (m.pass != pass || m.run.phase() != Phase::Compacting) continue;
        // The person closing the pass's session is no error (docs/merge.md 7): no summary, nothing comes back.
        m.run.makeFresh();
        m.pass = 0;
        host_.log(m.ai, "merge ended with no summary: the summary pass's session was closed before it answered");
        (void)give_owed(m);
        return end(m);
    }
}

void Coordinator::session_gone(SessionId id) {
    for (auto& [ai, m] : merges_)
        if (m.run.phase() == Phase::Archiving) m.run.gone(id);
}

void Coordinator::open_with(M& m, const std::string& summary) {
    m.opening = opening(m.ai, m.made, m.labels, summary);
    m.opening_owed = true;
    if (const Result k = keep(m); !k.ok) return failed(m, k.why);
    if (const Result g = give_owed(m); !g.ok) return failed(m, g.why);
    end(m);
}

// The opening (when owed), then each prompt held for the new session, in order, each under its own key, so a restart
// between gives none twice (the host gives each key once).
// Never ends the merge itself: a refused opening is the caller's to fail.
Result Coordinator::give_owed(M& m) {
    if (m.opening_owed) {
        const Result r = host_.give(m.made, m.opening, "merge-open:" + recordKey(m.ai, m.made), true);
        m.opening_owed = false;
        if (!r.ok) return Result::No("the new session could not be opened: " + r.why);
    }
    for (std::size_t i = 0; i < m.held.size(); ++i) {
        const auto key = "merge-held:" + recordKey(m.ai, m.made) + ":" + std::to_string(i);
        if (!host_.give(m.made, m.held[i], key, false).ok) {
            std::string unsent = "Held prompts could not be sent. Check the transcript before retrying:";
            for (; i < m.held.size(); ++i) unsent += "\n• " + m.held[i];
            host_.say(m.made, unsent);
            break;
        }
    }
    m.held.clear();
    return Result::Ok();
}

void Coordinator::failed(M& m, const std::string& why) {
    (void)m.run.fail();
    m.why = why;
    if (m.pass != 0) (void)host_.archive(m.pass);
    std::string text = std::string(m.run.fresh() ? "/close all did not finish: " : "The merge did not finish: ") + why;
    std::vector<std::string> arch;
    for (const SessionId id : m.run.sources())
        if (m.run.isArchived(id)) arch.push_back(label(m.ai, id));
    // v2: archiving is one way, so nothing archived comes back by itself; the session goes on here.
    if (!arch.empty()) text += " These sessions stay archived: " + listed(arch) + ".";
    if (!m.stopped.empty()) {
        std::vector<std::string> s;
        for (const SessionId id : m.stopped) s.push_back(label(m.ai, id));
        text += " It had stopped the work in " + listed(s) + "; that work does not start again by itself.";
    }
    std::string back;
    for (const auto& [id, prompts] : m.dropped)
        for (const auto& p : prompts) back += "\n• " + label(m.ai, id) + ": " + p;
    if (!back.empty()) text += " Prompts its stop dropped, word for word; send again any you still want:" + back;
    host_.say(m.made, text);
    host_.log(m.ai, "merge failed: " + why);
    // What was held for the new session goes now: it is an ordinary session from here on (its opening never came).
    m.opening_owed = false;
    (void)give_owed(m);
    end(m);
}

void Coordinator::end(M& m) {
    (void)keep(m);
    merges_.erase(m.ai);
}

// ---- the person's acts in the new session ----

bool Coordinator::clear(SessionId made) {
    M* m = by_made(made);
    if (m == nullptr) return false;
    // /clear (Glenn, 2026-12-08: "/clear doesn't cancel the merge. it clears the current session, and all the sessions
    // that are merging are archived."): ends as /close all; a pass running is dropped; held prompts dropped.
    m->run.makeFresh();
    if (m->pass != 0) (void)host_.archive(m->pass);
    m->pass = 0;
    if (!m->held.empty()) {
        const std::size_t n = m->held.size();
        host_.say(made, std::to_string(n) + " prompt" + (n == 1 ? "" : "s") + " sent before the merge's opening " +
                            (n == 1 ? "was" : "were") + " dropped by /clear.");
        m->held.clear();
    }
    m->opening_owed = false;
    if (m->run.phase() == Phase::Archiving) {
        (void)keep(*m);
        step(*m);
        return true;
    }
    end(*m);
    return true;
}

bool Coordinator::hold_prompt(SessionId made, const std::string& text) {
    M* m = by_made(made);
    if (m == nullptr || m->run.fresh()) return false;
    m->held.push_back(text);
    if (!keep(*m).ok) {
        m->held.pop_back();
        return false;
    }
    return true;
}

bool Coordinator::holds(SessionId made) const {
    const M* m = by_made(made);
    return m != nullptr && !m->run.fresh();
}

bool Coordinator::is_pass(SessionId id) const {
    for (const auto& [ai, m] : merges_)
        if (m.pass == id && id != 0) return true;
    return false;
}

std::optional<Phase> Coordinator::phase_of(const std::string& ai) const {
    const auto it = merges_.find(ai);
    if (it == merges_.end()) return std::nullopt;
    return it->second.run.phase();
}

// ---- restart ----

Result Coordinator::resume() {
    for (const store::Record& rec : store_.list(kRecordKind)) {
        M m;
        if (!decode(std::string(rec.value.begin(), rec.value.end()), m)) {
            host_.log(std::string(), "merge: record " + rec.key + " could not be read; left as it is");
            continue;
        }
        if (m.run.ended()) {
            // An ended merge is never taken up again, save an opening or held prompts it still owed (given once each).
            if (m.opening_owed || !m.held.empty()) {
                (void)give_owed(m);
                (void)keep(m);
            }
            continue;
        }
        if (merges_.count(m.ai) != 0) continue;
        m.run.restarted();
        if (m.run.phase() == Phase::Compacting && m.pass != 0) {
            // The pass's session from before is archived; the pass runs again once, from the transcripts as they stand.
            (void)host_.archive(m.pass);
            m.pass = 0;
        }
        host_.log(m.ai, std::string("merge taken up again after a restart, ") + phaseName(m.run.phase()));
        merges_.emplace(m.ai, std::move(m));
    }
    return Result::Ok();
}

} // namespace nexus::app::merge
