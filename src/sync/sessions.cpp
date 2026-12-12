#include "sync/sessions.h"

#include <algorithm>
#include <stdexcept>

#include "sync/codec.h"
#include "sync/wire.h"

namespace nexus::sync {

namespace {

bool sameTemplate(const std::shared_ptr<const std::string>& a, const std::shared_ptr<const std::string>& b) {
    return a == b || (a && b && *a == *b);
}

bool sameEntry(const EntryRef& a, const EntryRef& b) {
    return a == b || *a == *b;
}

// The entry `s` holds at transcript index i, or null.
const EntryRef* entryAt(const SessionView* s, std::uint64_t i) {
    if (s == nullptr || i < s->first || i >= s->total()) {
        return nullptr;
    }
    return &s->entries[static_cast<std::size_t>(i - s->first)];
}

std::vector<SessionRef>::const_iterator lookup(const std::vector<SessionRef>& sessions, SessionId id) {
    auto it = std::lower_bound(sessions.begin(), sessions.end(), id,
        [](const SessionRef& s, SessionId n) { return s->id < n; });
    return it != sessions.end() && (*it)->id == id ? it : sessions.end();
}

std::string named(SessionId id) {
    return "session " + std::to_string(id);
}

// One entry of the diff: its kind, closed flag, the length of text `had` holds of it (non-zero only for an entry `had`
// holds open that only grew) and the rest of its text. An entry whose text is not a schema table's text goes
// whole, offset 0: the window holds such text with U+FFFD in place of the bytes it could not carry
// (codec::tableText), so an offset into it would not be where the server's is. Both texts are checked: the one held can
// be cut inside a character that the new one completes ("ab\xC3" growing to "ab\xC3\xA9"), and the window holds the cut
// text with U+FFFD, three bytes where the server's had one, so a growth from it would be refused on every later diff.
codec::EntryChange entryChange(const SessionEntry& e, const EntryRef* had) {
    std::size_t offset = 0;
    if (had != nullptr && !(*had)->closed && (*had)->kind == e.kind && (*had)->text.size() <= e.text.size() &&
            e.text.compare(0, (*had)->text.size(), (*had)->text) == 0 &&
            codec::tableText((*had)->text) && codec::tableText(e.text)) {
        offset = (*had)->text.size();
    }
    return codec::EntryChange{e.kind, e.closed, offset, e.text.substr(offset), e.accountEmailEnd, e.detailStart,
        e.answer, e.continues, e.peer, e.compaction};
}

// One changed session: what it is, its activity, its first index, the index k of the first entry `a` does not hold as
// it is, the entries from k to the end, and its queue if that changed: on a link of format 7 or later (`runs`) the run of
// `a`'s queue it keeps and the prompts after it (queueRun), so a queue sends what changed; before 7, whole.
codec::SessionChange sessionChange(const SessionView& b, const SessionView* a, bool runs) {
    codec::SessionChange c;
    c.id = b.id;
    c.changed = true;
    c.info = b.info;
    c.activity = b.activity;
    c.activeAgents = b.activeAgents;
    c.busSenders = b.busSenders;
    c.attention = b.attention;
    c.credits = b.credits;
    c.compacting = b.compacting;
    c.first = b.first;
    std::uint64_t k = b.first;
    while (k < b.total()) {
        const EntryRef* had = entryAt(a, k);
        if (had == nullptr || !sameEntry(*had, b.entries[static_cast<std::size_t>(k - b.first)])) {
            break;
        }
        ++k;
    }
    c.keepFrom = k;
    c.entries.reserve(static_cast<std::size_t>(b.total() - k));
    for (std::uint64_t i = k; i < b.total(); ++i) {
        c.entries.push_back(entryChange(*b.entries[static_cast<std::size_t>(i - b.first)], entryAt(a, i)));
    }
    c.queueChanged = a == nullptr || a->queue != b.queue;
    if (c.queueChanged) {
        const QueueRun run = runs && a != nullptr ? queueRun(a->queue, b.queue) : QueueRun{};
        c.queueSkip = run.skip;
        c.queueKeep = run.keep;
        c.queue.assign(b.queue.begin() + static_cast<std::ptrdiff_t>(run.keep), b.queue.end());
    }
    return c;
}

// A changed session as read, applied to `a`, what this state holds of it (or null): the entries it keeps must be ones
// `a` holds, and an entry that grows must grow from one `a` holds open at that length.
SessionRef applySession(codec::SessionChange&& c, const SessionView* a) {
    auto t = std::make_shared<SessionView>();
    t->id = c.id;
    const std::string name = named(c.id);
    t->info = std::move(c.info);
    t->activity = c.activity;
    t->activeAgents = c.activeAgents;
    t->busSenders = std::move(c.busSenders);
    t->attention = std::move(c.attention);
    t->credits = c.credits;
    t->compacting = c.compacting;
    t->first = c.first;
    const std::uint64_t k = c.keepFrom;
    const std::uint64_t count = c.entries.size();
    if (k < t->first) {
        throw BadDiff(name + ": diff sends from entry " + std::to_string(k) + ", before its tail's first, " +
            std::to_string(t->first));
    }
    // Entry numbers past 2^64 - 1 would wrap: the session's length, k + count, must be one a u64 holds.
    if (count > ~std::uint64_t(0) - k) {
        throw BadDiff(name + ": diff sends " + std::to_string(count) + " entries from entry " + std::to_string(k) +
            ", past the last entry number there can be");
    }
    if (k - t->first > (a == nullptr ? 0 : a->entries.size())) {
        throw BadDiff(name + ": diff keeps " + std::to_string(k - t->first) + " entries this state lacks");
    }
    t->entries.reserve(static_cast<std::size_t>(k - t->first + count));
    for (std::uint64_t i = t->first; i < k; ++i) {
        const EntryRef* had = entryAt(a, i);
        if (had == nullptr) {
            throw BadDiff(name + ": diff keeps entry " + std::to_string(i) + ", which this state lacks");
        }
        t->entries.push_back(*had);
    }
    std::uint64_t i = k;
    for (codec::EntryChange& e : c.entries) {
        std::string text = std::move(e.tail);
        if (e.offset != 0) {
            const EntryRef* had = entryAt(a, i);
            if (had == nullptr || (*had)->closed || (*had)->kind != e.kind || (*had)->text.size() != e.offset) {
                throw BadDiff(name + ": entry " + std::to_string(i) + " grows from " + std::to_string(e.offset) +
                    " bytes, which this state does not hold open");
            }
            text = (*had)->text + text;
        }
        t->entries.push_back(std::make_shared<const SessionEntry>(SessionEntry{e.kind, std::move(text), e.closed, e.accountEmailEnd, e.detailStart,
            e.answer, e.continues, e.peer, e.compaction}));
        ++i;
    }
    if (!c.queueChanged) {
        if (a == nullptr) {
            throw BadDiff(name + ": diff keeps the queue of a session this state lacks");
        }
        if (c.queueSkip != 0 || c.queueKeep != 0) {
            throw BadDiff(name + ": diff keeps a run of a queue it says did not change");
        }
        t->queue = a->queue;
    } else if (c.queueSkip == 0 && c.queueKeep == 0) {
        t->queue = std::move(c.queue);
    } else {
        // The run of the queue this state holds, then the prompts after it (format 7 on).
        const std::uint64_t held = a == nullptr ? 0 : a->queue.size();
        if (c.queueSkip > held || c.queueKeep > held - c.queueSkip) {
            throw BadDiff(name + ": diff keeps " + std::to_string(c.queueKeep) + " queued prompts from prompt " +
                std::to_string(c.queueSkip) + " of a queue of " + std::to_string(held) + " this state holds");
        }
        const auto from = a->queue.begin() + static_cast<std::ptrdiff_t>(c.queueSkip);
        t->queue.reserve(static_cast<std::size_t>(c.queueKeep) + c.queue.size());
        t->queue.assign(from, from + static_cast<std::ptrdiff_t>(c.queueKeep));
        for (std::string& q : c.queue) {
            t->queue.push_back(std::move(q));
        }
    }
    return t;
}

const std::shared_ptr<const std::vector<SecretRequest>>& noRequests() {
    static const auto none = std::make_shared<const std::vector<SecretRequest>>();
    return none;
}

const std::shared_ptr<const std::vector<ServerAI>>& noAIs() {
    static const auto none = std::make_shared<const std::vector<ServerAI>>();
    return none;
}

const std::shared_ptr<const std::vector<SignInOffer>>& noOffers() {
    static const auto none = std::make_shared<const std::vector<SignInOffer>>();
    return none;
}

const std::shared_ptr<const std::vector<TerminalRef>>& noTerminals() {
    static const auto none = std::make_shared<const std::vector<TerminalRef>>();
    return none;
}

// One changed terminal: all of it, and the rows `a` does not hold as they are (all of them when `a` has another
// number of rows).
codec::TerminalChange terminalChange(const TerminalView& b, const TerminalView* a) {
    codec::TerminalChange c;
    c.id = b.id;
    c.changed = true;
    c.opener = b.opener;
    c.title = b.title;
    c.columns = b.columns;
    c.rows = b.rows;
    c.cursorColumn = b.cursorColumn;
    c.cursorRow = b.cursorRow;
    c.cursorHidden = b.cursorHidden;
    c.modes = b.modes;
    c.ended = b.ended;
    const bool same = a != nullptr && a->lines.size() == b.lines.size();
    for (std::size_t i = 0; i < b.lines.size(); ++i) {
        if (same && (a->lines[i] == b.lines[i] || *a->lines[i] == *b.lines[i])) {
            continue;
        }
        c.lines.emplace_back(static_cast<std::uint32_t>(i), *b.lines[i]);
    }
    return c;
}

// A terminal read from a diff, against `a`, the one the state held (null: none). Throws BadDiff for a terminal whose
// screen is out of bounds or whose rows the diff and `a` do not make whole.
TerminalRef applyTerminal(codec::TerminalChange&& c, const TerminalView* a) {
    const std::string name = "terminal " + std::to_string(c.id);
    if (c.columns == 0 || c.rows == 0 || c.columns > kMaxTerminalColumns || c.rows > kMaxTerminalRows) {
        throw BadDiff("sessions diff gives " + name + " a screen of " + std::to_string(c.columns) + " by " +
            std::to_string(c.rows));
    }
    auto t = std::make_shared<TerminalView>();
    t->id = c.id;
    t->opener = std::move(c.opener);
    t->title = std::move(c.title);
    t->columns = c.columns;
    t->rows = c.rows;
    t->cursorColumn = c.cursorColumn;
    t->cursorRow = c.cursorRow;
    t->cursorHidden = c.cursorHidden;
    t->modes = std::move(c.modes);
    t->ended = std::move(c.ended);
    t->lines.resize(c.rows);
    const bool same = a != nullptr && a->lines.size() == c.rows;
    std::uint32_t last = 0;
    bool any = false;
    for (auto& [row, text] : c.lines) {
        if (row >= c.rows || (any && row <= last)) {
            throw BadDiff("sessions diff names row " + std::to_string(row) + " of " + name + " out of order or past "
                "its screen");
        }
        if (text.size() > kMaxTerminalLine) {
            throw BadDiff("sessions diff gives row " + std::to_string(row) + " of " + name + " " +
                std::to_string(text.size()) + " bytes");
        }
        t->lines[row] = std::make_shared<const std::string>(std::move(text));
        last = row;
        any = true;
    }
    static const LineRef blank = std::make_shared<const std::string>();
    for (std::uint32_t i = 0; i < c.rows; ++i) {
        if (t->lines[i]) {
            continue;
        }
        if (!same) {
            throw BadDiff("sessions diff keeps row " + std::to_string(i) + " of " + name + ", which this state lacks");
        }
        t->lines[i] = a->lines[i] ? a->lines[i] : blank;
    }
    return t;
}

} // namespace

// At most four starts are tried, so a queue of many equal prompts costs a few passes rather than its square.
QueueRun queueRun(const std::vector<std::string>& had, const std::vector<std::string>& now) {
    QueueRun best;
    if (now.empty()) {
        return best;
    }
    int tries = 0;
    for (std::size_t s = 0; s < had.size() && tries < 4; ++s) {
        if (had[s] != now[0]) {
            continue;
        }
        ++tries;
        std::size_t n = 1;
        while (s + n < had.size() && n < now.size() && had[s + n] == now[n]) {
            ++n;
        }
        if (n > best.keep) {
            best = QueueRun{s, n};
        }
        if (s + n == had.size() || n == now.size()) {
            break;
        }
    }
    return best;
}

void Sessions::setTerminals(bool served, std::uint64_t epoch, std::vector<TerminalRef> terminals) {
    for (std::size_t i = 0; i < terminals.size(); ++i) {
        if (terminals[i]->id == 0 || (i > 0 && !(terminals[i - 1]->id < terminals[i]->id))) {
            throw std::logic_error("Sessions: terminals out of id order, twice, or with id 0");
        }
    }
    terminalsServed_ = served;
    terminalEpoch_ = epoch;
    terminals_ = terminals.empty() ? noTerminals() :
        std::make_shared<const std::vector<TerminalRef>>(std::move(terminals));
}

const TerminalView* Sessions::findTerminal(TerminalId id) const {
    for (const TerminalRef& t : *terminals_) {
        if (t->id == id) {
            return t.get();
        }
    }
    return nullptr;
}

void Sessions::setRequests(std::vector<SecretRequest> requests) {
    requests_ = requests.empty() ? noRequests() :
        std::make_shared<const std::vector<SecretRequest>>(std::move(requests));
}

void Sessions::setAIs(std::vector<ServerAI> ais) {
    ais_ = ais.empty() ? noAIs() : std::make_shared<const std::vector<ServerAI>>(std::move(ais));
    aisKnown_ = true;
}

void Sessions::clearAIs() {
    ais_ = noAIs();
    aisKnown_ = false;
}

void Sessions::shareAIs(const Sessions& from) {
    ais_ = from.ais_;
    aisKnown_ = from.aisKnown_;
}

void Sessions::setOffers(std::vector<SignInOffer> offers) {
    offers_ = offers.empty() ? noOffers() : std::make_shared<const std::vector<SignInOffer>>(std::move(offers));
}

bool SessionView::operator==(const SessionView& x) const {
    if (id != x.id || !(info == x.info) || activity != x.activity || activeAgents != x.activeAgents || first != x.first ||
            entries.size() != x.entries.size() || queue != x.queue || busSenders != x.busSenders ||
            !(attention == x.attention) || !(credits == x.credits) || compacting != x.compacting) {
        return false;
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (!sameEntry(entries[i], x.entries[i])) {
            return false;
        }
    }
    return true;
}

bool visibleBus(std::string_view text, const SessionView& view) {
    if (text.empty()) return false;  // a redacted slot, still counted in raw transcript indexes
    const auto separator = text.find('\n');
    // A broadcast can arrive back in its sender's own inbox, including in saved history.
    if (separator != text.npos && text.substr(0, separator) == view.info.aiName) return false;
    if (!view.busSenders) return true;
    return separator != text.npos && std::binary_search(view.busSenders->begin(), view.busSenders->end(),
                                                        text.substr(0, separator));
}

SessionView tailOf(SessionId id, SessionInfo info, const std::vector<EntryRef>& transcript,
                   std::vector<std::string> queue, Tail tail, EntryRef open,
                   std::optional<std::vector<std::string>> busSenders) {
    SessionView t;
    t.id = id;
    t.info = std::move(info);
    t.queue = std::move(queue);
    t.busSenders = std::move(busSenders);
    // The tail of the closed entries, then the open entry, if any, which the tail's rules do not count: so a state
    // always carries the newest closed entry, and a window that missed entries always gets one after its notice.
    const std::size_t count = transcript.size();
    std::size_t from = count;
    std::size_t bytes = 0;
    while (from > 0) {
        EntryRef e = transcript[from - 1];
        if (e->kind == EntryKind::Bus && !visibleBus(e->text, t)) {
            // Preserve the durable position without sending any part of this event to a window.
            static const EntryRef hidden = std::make_shared<const SessionEntry>(SessionEntry{EntryKind::Bus, {}, true});
            e = hidden;
        }
        const std::size_t size = e->text.size();
        const bool newest = from == count;
        if (!newest && (count - from >= tail.entries || bytes + size > tail.bytes)) {
            break;
        }
        bytes += size;
        t.entries.push_back(std::move(e));
        --from;
    }
    t.first = from;
    std::reverse(t.entries.begin(), t.entries.end());
    if (open) {
        t.entries.push_back(std::move(open));
    }
    return t;
}

Sessions::Sessions()
    : sessions_(std::make_shared<const std::vector<SessionRef>>()), requests_(noRequests()), ais_(noAIs()),
      offers_(noOffers()), terminals_(noTerminals()) {}

Sessions::Sessions(std::vector<SessionRef> sessions)
    : requests_(noRequests()), ais_(noAIs()), offers_(noOffers()), terminals_(noTerminals()) {
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        if (sessions[i]->id == 0) {
            throw std::logic_error("Sessions: a session with id 0");
        }
        if (i > 0 && !(sessions[i - 1]->id < sessions[i]->id)) {
            throw std::logic_error("Sessions: sessions out of id order or with one id twice: " +
                std::to_string(sessions[i - 1]->id) + ", " + std::to_string(sessions[i]->id));
        }
        if (sessions[i]->info.aiName == kPrimaryChat && primaryChat_ == 0) primaryChat_ = sessions[i]->id;
    }
    sessions_ = std::make_shared<const std::vector<SessionRef>>(std::move(sessions));
}

const SessionView* Sessions::find(SessionId id) const {
    auto it = lookup(*sessions_, id);
    return it == sessions_->end() ? nullptr : it->get();
}

const SessionView* Sessions::first(const std::string& aiName) const {
    for (const SessionRef& s : *sessions_) {
        if (s->info.aiName == aiName) {
            return s.get();     // in id order: the first found has the lowest id
        }
    }
    return nullptr;
}

// A diff: for each session in id order, its id and whether `existing` holds it as it is; if not, the session
// (sessionChange). A session `existing` holds and this state lacks is not named, which removes it. Then the open secret
// requests, the server's AIs when it set them, and the sign-in flows. Written in this state's format (sync/codec.h).
std::string Sessions::diff_from(const Sessions& existing) const {
    if (*this == existing) {
        return std::string();
    }
    codec::SessionsChange change;
    change.sessions.reserve(sessions_->size());
    for (const SessionRef& b : *sessions_) {
        const SessionView* a = existing.find(b->id);
        if (a != nullptr && (a == b.get() || *a == *b)) {
            codec::SessionChange kept;
            kept.id = b->id;
            change.sessions.push_back(std::move(kept));
            continue;
        }
        change.sessions.push_back(sessionChange(*b, a, format_ >= kQueueRunFormat));
    }
    change.requests = *requests_;
    // The AIs only when they changed: the reader keeps the list it holds otherwise, so an unchanged list costs no
    // bytes however long it is. The hub shares one list between its states until a reload sets another, so the
    // comparison is of one pointer in the usual case.
    if (aisKnown_ != existing.aisKnown_ ||
            (ais_ != existing.ais_ && *ais_ != *existing.ais_)) {
        change.aisSent = true;
        change.aisKnown = aisKnown_;
        change.ais = *ais_;
    }
    change.offers = *offers_;
    change.nextAction = nextAction_;
    change.dashboards = dashboards_;    // whole in every diff
    change.viewing = viewing_;
    change.clientCallId = clientCallId_;
    change.clientCall = clientCall_;
    change.terminalsServed = terminalsServed_;
    change.terminalEpoch = terminalEpoch_;
    if (!sameTemplate(clientTemplate_, existing.clientTemplate_)) change.clientTemplate = clientTemplate_;
    // The client UI bundle only where its stamp changed: the reader keeps the one it holds otherwise.
    if (uiBundle_ && (!existing.uiBundle_ || existing.uiBundle_->stamp != uiBundle_->stamp)) change.uiBundle = uiBundle_;
    for (const TerminalRef& b : *terminals_) {
        const TerminalView* a = existing.findTerminal(b->id);
        if (a != nullptr && (a == b.get() || *a == *b)) {
            codec::TerminalChange kept;
            kept.id = b->id;
            change.terminals.push_back(std::move(kept));
            continue;
        }
        change.terminals.push_back(terminalChange(*b, a));
    }
    return codec::writeTables(change);
}

std::string Sessions::init_diff() const {
    return diff_from(Sessions());
}

void Sessions::apply_string(const std::string& diff) {
    if (diff.empty()) {
        return;
    }
    int unknown = 0;
    codec::SessionsChange change = codec::readTables(diff, &unknown);
    std::vector<SessionRef> sessions;
    sessions.reserve(change.sessions.size());
    SessionId primary = 0;
    for (codec::SessionChange& c : change.sessions) {
        const SessionId id = c.id;
        if (id == 0) {
            throw BadDiff("sessions diff names session 0; ids start at 1");
        }
        if (!sessions.empty() && !(sessions.back()->id < id)) {
            throw BadDiff("sessions diff names " + named(id) + " out of order or twice");
        }
        auto had = lookup(*sessions_, id);
        const SessionView* a = had == sessions_->end() ? nullptr : had->get();
        if (!c.changed) {
            if (a == nullptr) {
                throw BadDiff("sessions diff keeps " + named(id) + ", which this state lacks");
            }
            sessions.push_back(*had);
        } else {
            sessions.push_back(applySession(std::move(c), a));
        }
        if (sessions.back()->info.aiName == kPrimaryChat && primary == 0) primary = id;
    }
    for (std::size_t i = 0; i < change.requests.size(); ++i) {
        const SecretRequest& q = change.requests[i];
        if (q.id == 0 || (i > 0 && !(change.requests[i - 1].id < q.id))) {
            throw BadDiff("sessions diff names secret request " + std::to_string(q.id) + " out of order or twice");
        }
    }
    for (std::size_t i = 0; i < change.offers.size(); ++i) {
        const SignInOffer& o = change.offers[i];
        if (o.id == 0 || (i > 0 && !(change.offers[i - 1].id < o.id))) {
            throw BadDiff("sessions diff names sign-in " + std::to_string(o.id) + " out of order or twice");
        }
    }
    std::vector<TerminalRef> terminals;
    terminals.reserve(change.terminals.size());
    if (change.terminals.size() > kMaxTerminals) {
        throw BadDiff("sessions diff holds " + std::to_string(change.terminals.size()) + " terminals, more than " +
            std::to_string(kMaxTerminals));
    }
    for (codec::TerminalChange& c : change.terminals) {
        const TerminalId id = c.id;
        if (id == 0 || (!terminals.empty() && !(terminals.back()->id < id))) {
            throw BadDiff("sessions diff names terminal " + std::to_string(id) + " out of order, twice, or as 0");
        }
        const TerminalView* a = findTerminal(id);
        if (!c.changed) {
            if (a == nullptr) {
                throw BadDiff("sessions diff keeps terminal " + std::to_string(id) + ", which this state lacks");
            }
            for (const TerminalRef& t : *terminals_) {
                if (t->id == id) {
                    terminals.push_back(t);
                }
            }
        } else {
            terminals.push_back(applyTerminal(std::move(c), a));
        }
    }
    sessions_ = std::make_shared<const std::vector<SessionRef>>(std::move(sessions));
    primaryChat_ = primary;
    setTerminals(change.terminalsServed, change.terminalEpoch, std::move(terminals));
    setRequests(std::move(change.requests));
    if (change.aisSent && change.aisKnown) {
        setAIs(std::move(change.ais));
    } else if (change.aisSent) {
        clearAIs();
    }
    setOffers(std::move(change.offers));
    nextAction_ = change.nextAction;
    dashboards_ = std::move(change.dashboards);
    viewing_ = change.viewing;
    setClientCall(change.clientCallId, std::move(change.clientCall));
    if (change.uiBundle) uiBundle_ = std::move(change.uiBundle);
    if (change.clientTemplate) setClientTemplate(std::move(change.clientTemplate));
    unknown_ = unknown;
}

bool Sessions::operator==(const Sessions& x) const {
    if (!sameTemplate(clientTemplate_, x.clientTemplate_)) return false;
    if (clientCallId_ != x.clientCallId_ || clientCall_ != x.clientCall_) return false;
    if (nextAction_ != x.nextAction_ || dashboards_ != x.dashboards_ || viewing_ != x.viewing_) return false;
    if ((uiBundle_ ? uiBundle_->stamp : std::string()) != (x.uiBundle_ ? x.uiBundle_->stamp : std::string()))
        return false;
    if (requests_ != x.requests_ && *requests_ != *x.requests_) {
        return false;
    }
    if (aisKnown_ != x.aisKnown_ || (ais_ != x.ais_ && *ais_ != *x.ais_)) {
        return false;
    }
    if (offers_ != x.offers_ && *offers_ != *x.offers_) {
        return false;
    }
    if (terminalsServed_ != x.terminalsServed_ || terminalEpoch_ != x.terminalEpoch_ ||
            terminals_->size() != x.terminals_->size()) {
        return false;
    }
    for (std::size_t i = 0; i < terminals_->size(); ++i) {
        const TerminalRef& a = (*terminals_)[i];
        const TerminalRef& b = (*x.terminals_)[i];
        if (a != b && !(*a == *b)) {
            return false;
        }
    }
    if (sessions_ == x.sessions_) {
        return true;
    }
    if (sessions_->size() != x.sessions_->size()) {
        return false;
    }
    for (std::size_t i = 0; i < sessions_->size(); ++i) {
        const SessionRef& a = (*sessions_)[i];
        const SessionRef& b = (*x.sessions_)[i];
        if (a != b && !(*a == *b)) {
            return false;
        }
    }
    return true;
}

namespace {
constexpr const char* kStateFileTag = "nexus-state ";
}

std::string stateFile(const Sessions& state) {
    // No sign-in goes in a file: an offer's URL is for the window holding it alone.
    Sessions kept = state;
    kept.setOffers({});
    kept.setNextAction(0);
    kept.setViewing(0);
    // Nor any terminal's screen: what a shell shows is the person's, never a file's (docs/terminals.md, security).
    kept.setTerminals(state.terminalsServed(), state.terminalEpoch(), {});
    return kStateFileTag + std::to_string(state.format()) + "\n" + kept.init_diff();
}

bool readStateFile(const std::string& bytes, Sessions* out, std::string* why) {
    const std::size_t tag = std::char_traits<char>::length(kStateFileTag);
    const std::size_t end = bytes.find('\n');
    std::uint32_t format = 0;
    bool number = bytes.compare(0, tag, kStateFileTag) == 0 && end != std::string::npos && end > tag && end - tag < 10;
    for (std::size_t i = tag; number && i < end; ++i) {
        number = bytes[i] >= '0' && bytes[i] <= '9';
        format = format * 10 + std::uint32_t(bytes[i] - '0');
    }
    if (!number || format == 0) {
        *why = "not a state file: it does not start with a line \"nexus-state <format>\"";
        return false;
    }
    if (format < kMinPeer) {
        *why = "a state of format " + std::to_string(format) + ", older than this build reads (" +
            std::to_string(kMinPeer) + " on)";
        return false;
    }
    Sessions state;
    state.setFormat(linkFormat(format, kStateFormat));
    try {
        state.apply_string(bytes.substr(end + 1));
    } catch (const BadDiff& e) {
        *why = std::string("not a state of format ") + std::to_string(format) + ": " + e.what();
        return false;
    }
    *out = state;
    return true;
}

} // namespace nexus::sync
