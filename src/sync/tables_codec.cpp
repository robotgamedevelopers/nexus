// The state and the actions as schema's variable tables (sync/formats.h, docs/formats.md), SessionsDiff and
// ActionsDiff of schema/Nexus.schema, through the generated code (schema/gen, src/wire/tables.h). Nothing here encodes
// a byte by hand: this file and tables_actions.cpp copy between nexus's own types and the generated ones. This file
// holds the sessions and the text rule, tables_actions.cpp the actions, tables_shared.h what they share; two files so
// that they compile side by side.
//
// What crosses versions, by the tables' own rules: a field rides under the hash of its name, so a reader skips one it
// does not know (counted in report.unknown) and reads one an older writer left out as its declared default; an enum
// value it does not know reads None, counted too. A read refuses only bytes that do not load (damaged, cut short, or a
// form this build does not carry).
//
// Text: a table's text is well-formed UTF-8 with no zero byte, and a reader refuses the whole diff otherwise. nexus's
// strings are bytes, so text that breaks the rule is written with each offending byte as U+FFFD (tableText).

#include "sync/tables_shared.h"

namespace nexus::sync::codec {

namespace {

using namespace shared;

wire::EntryKind kindOut(EntryKind k) {
    switch (k) {
        case EntryKind::Person: return wire::EntryKind::Person;
        case EntryKind::AI: return wire::EntryKind::AI;
        case EntryKind::Notice: return wire::EntryKind::Notice;
        case EntryKind::Tool: return wire::EntryKind::Tool;
        case EntryKind::Bus: return wire::EntryKind::Bus;
    }
    return wire::EntryKind::Notice;
}

// An entry kind this build does not know (None: a later server's, or one an older writer did not set) is a notice, a
// plain dim line with the entry's text: the text is never lost, and a notice claims nothing about who wrote it.
EntryKind kindIn(wire::EntryKind k) {
    switch (k) {
        case wire::EntryKind::Person: return EntryKind::Person;
        case wire::EntryKind::AI: return EntryKind::AI;
        case wire::EntryKind::Notice: return EntryKind::Notice;
        case wire::EntryKind::Tool: return EntryKind::Tool;
        case wire::EntryKind::Bus: return EntryKind::Bus;
        default: return EntryKind::Notice;
    }
}

wire::Activity activityOut(Activity a) {
    switch (a) {
        case Activity::Idle: return wire::Activity::Idle;
        case Activity::Working: return wire::Activity::Working;
        case Activity::Busy: return wire::Activity::Busy;
        case Activity::Down: return wire::Activity::Down;
    }
    return wire::Activity::Busy;
}

// Absent reads its declared default, Idle (schema/Nexus.schema); a value this build does not know (None) reads busy:
// the server said the AI is neither idle nor down.
Activity activityIn(wire::Activity a) {
    switch (a) {
        case wire::Activity::Idle: return Activity::Idle;
        case wire::Activity::Working: return Activity::Working;
        case wire::Activity::Down: return Activity::Down;
        default: return Activity::Busy;
    }
}

wire::Readiness readinessOut(Readiness r) {
    switch (r) {
        case Readiness::Unknown: return wire::Readiness::Unknown;
        case Readiness::Checking: return wire::Readiness::Checking;
        case Readiness::Ready: return wire::Readiness::Ready;
        case Readiness::NotReady: return wire::Readiness::NotReady;
    }
    return wire::Readiness::Unknown;
}

// Absent (a server from before the health check) and a value this build does not know (None) read Unknown, which
// claims least: never ready, never a reason the window did not get.
Readiness readinessIn(wire::Readiness r) {
    switch (r) {
        case wire::Readiness::Checking: return Readiness::Checking;
        case wire::Readiness::Ready: return Readiness::Ready;
        case wire::Readiness::NotReady: return Readiness::NotReady;
        default: return Readiness::Unknown;
    }
}

} // namespace

bool tableText(std::string_view text) {
    return wire::TableUtf8Valid(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

void checkDiffSize(std::size_t diffBytes, const char* what) {
    if (diffBytes > kMaxDiffBytes) {
        throw BadDiff(std::string(what) + " of " + std::to_string(diffBytes) + " bytes is longer than the link carries ("
            + std::to_string(kMaxDiffBytes) + ")");
    }
}

void checkReadSize(std::size_t diffBytes, std::int64_t need, const char* what) {
    if (need < 0) {
        throw BadDiff(std::string(what) + " of " + std::to_string(diffBytes) + " bytes does not load as schema's "
            "tables (damaged, cut short, or a form this build does not read)");
    }
    if (static_cast<std::uint64_t>(need) > kMaxReadBytes) {
        throw BadDiff(std::string(what) + " of " + std::to_string(diffBytes) + " bytes would load into " +
            std::to_string(need) + " bytes, past the " + std::to_string(kMaxReadBytes) + " one read allocates");
    }
}

std::string writeTables(const SessionsChange& change) {
    // A URL is in an offer only in the state of the window that holds it (Hub::stateFor), and it is the one sign-in
    // secret this writer ever puts in a table: the builder then wipes its memory as an actions diff with a value does.
    bool url = false;
    for (const SignInOffer& o : change.offers) {
        url = url || !o.url.empty() || !o.pasteUrl.empty();
    }
    const wire::TableAllocator wipes = wiping();
    wire::SessionsDiffBuilder b(url ? wipes : wire::TableDefaultAllocator());
    wire::SessionsDiff* d = b.GetRoot();
    if (d == nullptr) {
        throw std::bad_alloc();
    }
    std::string scratch;
    // Each element is filled whole before the next is added to its list.
    for (const SessionChange& s : change.sessions) {
        wire::SessionChange* x = added(wire::SessionsDiffSessionsAdd(b.main, d->sessions));
        x->id = s.id;
        if (!s.changed) {
            continue;
        }
        x->changed = true;
        putText(b.main, x->info.ai_name, s.info.aiName, scratch);
        putText(b.main, x->info.harness, s.info.harness, scratch);
        putText(b.main, x->info.account, s.info.account, scratch);
        putText(b.main, x->info.model, s.info.model, scratch);
        putText(b.main, x->info.effort, s.info.effort, scratch);
        putText(b.main, x->info.instance, s.info.instance, scratch);
        x->info.limit_request = s.info.limitRequest;
        putText(b.main, x->info.limit_account, s.info.limitAccount, scratch);
        x->info.context_epoch = s.info.contextEpoch;
        putText(b.main, x->info.catalog, s.info.catalog, scratch);
        putText(b.main, x->info.goal, s.info.goal, scratch);
        x->info.goal_next_ms = s.info.goalNextMs;
        putText(b.main, x->info.name, s.info.name, scratch);
        putText(b.main, x->info.harness_name, s.info.harnessName, scratch);
        putText(b.main, x->info.prompt_name, s.info.promptName, scratch);
        x->info.archived_ms = s.info.archivedMs;
        putText(b.main, x->info.limit_model, s.info.limitModel, scratch);
        x->info.auto_account = s.info.autoAccount;
        x->info.clean = s.info.clean;
        putText(b.main, x->primary_name, s.info.primaryName, scratch);
        if (s.info.primaryAccount) {
            auto* choice = added(wire::AccountChoiceEmplace(b.main, x->primary_account));
            const auto& account = *s.info.primaryAccount;
            putText(b.main, choice->name, account.name, scratch);
            putText(b.main, choice->label, account.label, scratch);
            choice->needs_sign_in = account.needsSignIn;
            putText(b.main, choice->email, account.email, scratch);
        }
        x->activity = activityOut(s.activity);
        x->active_agents = s.activeAgents;
        x->out_of_credits = s.credits.out;
        x->credits_reset_at = s.credits.out ? s.credits.resetAt : 0;
        if (s.credits.out) putText(b.main, x->credits_account, s.credits.account, scratch);
        x->compacting = s.compacting;
        if (s.attention.level != AttentionLevel::None) {
            x->attention.level = static_cast<wire::Attention>(s.attention.level);
            x->attention.reason = static_cast<wire::AttentionReason>(s.attention.reason);
            x->attention.seq = s.attention.seq;
            putText(b.main, x->attention.text, s.attention.text, scratch);
        }
        if (s.busSenders) {
            x->bus_senders_known = true;
            for (const auto& name : *s.busSenders) {
                auto* sender = added(wire::SessionChangeBusSendersAdd(b.main, x->bus_senders));
                putText(b.main, sender->value, name, scratch);
            }
        }
        x->first = s.first;
        x->keep_from = s.keepFrom;
        for (const EntryChange& e : s.entries) {
            wire::EntryChange* y = added(wire::SessionChangeEntriesAdd(b.main, x->entries));
            y->kind = kindOut(e.kind);
            y->closed = e.closed;
            y->offset = e.offset;
            y->account_email_end = e.accountEmailEnd;
            y->detail_start = e.detailStart;
            y->answer = e.answer;
            y->continues = e.continues;
            y->peer = e.peer;
            y->compaction = e.compaction;
            putText(b.main, y->tail, e.tail, scratch);
        }
        x->queue_changed = s.queueChanged;
        x->queue_skip = s.queueSkip;
        x->queue_keep = s.queueKeep;
        for (const std::string& q : s.queue) {
            const std::string_view t = asText(q, scratch);
            const std::string owned(t);     // the generated append takes a zero-terminated string
            if (!wire::SessionChangeQueueAppend(b.main, *x, owned.c_str())) {
                throw std::bad_alloc();
            }
        }
    }
    for (const SecretRequest& q : change.requests) {
        wire::SecretRequest* r = added(wire::SessionsDiffRequestsAdd(b.main, d->requests));
        r->id = q.id;
        putText(b.main, r->account, q.account, scratch);
        putText(b.main, r->what, q.what, scratch);
        r->asker = q.asker;
        putText(b.main, r->asker_name, q.askerName, scratch);
        putText(b.main, r->why, q.why, scratch);
    }
    if (change.aisSent) {
        d->ais_sent = true;
        d->ais_known = change.aisKnown;
        for (const ServerAI& f : change.ais) {
            wire::AI* w = added(wire::SessionsDiffAisAdd(b.main, d->ais));
            putText(b.main, w->name, f.name, scratch);
            w->can_auto_account = f.canAutoAccount;
            w->readiness = readinessOut(f.readiness);
            if (!f.readyReason.empty()) putText(b.main, w->ready_reason, f.readyReason, scratch);
            if (!f.readyFix.empty()) putText(b.main, w->ready_fix, f.readyFix, scratch);
            for (const AccountChoice& account : f.accounts) {
                auto* choice = added(wire::AIAccountsAdd(b.main, w->accounts));
                putText(b.main, choice->name, account.name, scratch);
                putText(b.main, choice->label, account.label, scratch);
                choice->needs_sign_in = account.needsSignIn;
                putText(b.main, choice->email, account.email, scratch);
            }
        }
    }
    d->viewing = change.viewing;
    for (const Dashboard& x : change.dashboards) {
        wire::Dashboard* w = added(wire::SessionsDiffDashboardsAdd(b.main, d->dashboards));
        putText(b.main, w->name, x.name, scratch);
        putText(b.main, w->url, x.url, scratch);
        if (!x.id.empty()) putText(b.main, w->id, x.id, scratch);
    }
    d->next_action = change.nextAction;
    for (const SignInOffer& o : change.offers) {
        wire::SignInOffer* x = added(wire::SessionsDiffSigninsAdd(b.main, d->signins));
        x->id = o.id;
        x->code_wanted = o.codeWanted;
        x->cancel_supported = o.cancelSupported;
        putText(b.main, x->account, o.account, scratch);
        putText(b.main, x->provider, o.provider, scratch);
        putText(b.main, x->opener, o.opener, scratch);
        putText(b.main, x->host, o.host, scratch);
        putBytes(b.main, x->url, o.url.bytes());
        putBytes(b.main, x->paste_url, o.pasteUrl.bytes());
    }
    d->terminals_served = change.terminalsServed;
    d->terminal_epoch = change.terminalEpoch;
    for (const TerminalChange& t : change.terminals) {
        wire::TerminalChange* x = added(wire::SessionsDiffTerminalsAdd(b.main, d->terminals));
        x->id = t.id;
        if (!t.changed) {
            continue;
        }
        x->changed = true;
        putText(b.main, x->opener, t.opener, scratch);
        putText(b.main, x->title, t.title, scratch);
        x->columns = t.columns;
        x->rows = t.rows;
        x->cursor_column = t.cursorColumn;
        x->cursor_row = t.cursorRow;
        x->cursor_hidden = t.cursorHidden;
        putText(b.main, x->modes, t.modes, scratch);
        putText(b.main, x->ended, t.ended, scratch);
        for (const auto& [row, text] : t.lines) {
            wire::TerminalLine* y = added(wire::TerminalChangeLinesAdd(b.main, x->lines));
            y->row = row;
            putText(b.main, y->text, text, scratch);
        }
    }
    if (change.clientCallId) {
        d->client_call_id = change.clientCallId;
        putText(b.main, d->client_call, change.clientCall, scratch);
    }
    if (change.uiBundle) {
        putText(b.main, d->ui_bundle_stamp, change.uiBundle->stamp, scratch);
        putBytes(b.main, d->ui_bundle, change.uiBundle->bytes);
    }
    if (change.clientTemplate) putBytes(b.main, d->client_template, *change.clientTemplate);
    return saved(b, [](const wire::SessionsDiffBuilder& x) { return wire::SessionsDiffMeasure(x); },
        [](const wire::SessionsDiffBuilder& x, std::uint8_t* out, int64_t n) { return wire::SessionsDiffSave(x, out, n); },
        "sessions diff");
}

bool rosterFits(std::vector<ServerAI> ais) {
    SessionsChange state;
    state.aisSent = true;
    state.aisKnown = true;
    state.ais = std::move(ais);
    const std::string bytes = writeTables(state);
    if (bytes.size() > kRosterWireBytes) {
        return false;
    }
    const auto need = wire::SessionsDiffLoadMeasure(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    return need > 0 && static_cast<std::size_t>(need) <= kRosterReadBytes;
}

SessionsChange readTables(const std::string& diff, int* unknown) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(diff.data());
    const int64_t size = static_cast<int64_t>(diff.size());
    const std::size_t space = readNeed(diff, [](const std::uint8_t* b, int64_t n) {
        return wire::SessionsDiffLoadMeasure(b, n);
    }, "sessions diff");
    const int64_t need = static_cast<int64_t>(space);
    Region region;
    region.bytes.resize(space);
    wire::TableReport report;
    const wire::SessionsDiff* d = wire::SessionsDiffLoad(region.bytes.data(), need, bytes, size, &report);
    if (d == nullptr || report.damaged || report.refused) {
        throw BadDiff("sessions diff of " + std::to_string(diff.size()) + " bytes does not load as schema's "
            "SessionsDiff (damaged, cut short, or a form this build does not read)");
    }
    *unknown = report.unknown;
    SessionsChange out;
    out.nextAction = d->next_action;
    out.viewing = d->viewing;
    out.dashboards.reserve(static_cast<std::size_t>(d->dashboards.size()));
    for (const wire::Dashboard& x : d->dashboards) out.dashboards.push_back({textOf(x.name), textOf(x.url), textOf(x.id)});
    out.sessions.reserve(static_cast<std::size_t>(d->sessions.size()));
    for (const wire::SessionChange& x : d->sessions) {
        SessionChange s;
        s.id = x.id;
        s.changed = x.changed;
        if (s.changed) {
            s.info.aiName = textOf(x.info.ai_name);
            s.info.harness = textOf(x.info.harness);
            s.info.account = textOf(x.info.account);
            s.info.model = textOf(x.info.model);
            s.info.effort = textOf(x.info.effort);
            s.info.instance = textOf(x.info.instance);
            s.info.limitRequest = x.info.limit_request;
            s.info.limitAccount = textOf(x.info.limit_account);
            s.info.contextEpoch = x.info.context_epoch;
            s.info.catalog = textOf(x.info.catalog);
            s.info.goal = textOf(x.info.goal);
            s.info.goalNextMs = x.info.goal_next_ms;
            s.info.name = textOf(x.info.name);
            s.info.harnessName = textOf(x.info.harness_name);
            s.info.promptName = textOf(x.info.prompt_name);
            s.info.archivedMs = x.info.archived_ms;
            s.info.limitModel = textOf(x.info.limit_model);
            s.info.autoAccount = x.info.auto_account;
            s.info.clean = x.info.clean;
            s.info.primaryName = textOf(x.primary_name);
            if (const auto* choice = wire::AccountChoiceAt(x.primary_account))
                s.info.primaryAccount = AccountChoice{textOf(choice->name), textOf(choice->label), choice->needs_sign_in,
                                                      textOf(choice->email)};
            s.activity = activityIn(x.activity);
            s.activeAgents = x.active_agents;
            s.credits = Credits{x.out_of_credits, x.out_of_credits ? x.credits_reset_at : 0,
                                x.out_of_credits ? textOf(x.credits_account) : std::string()};
            s.compacting = x.compacting;
            // A level or reason this build does not know reads None (schema's rule): no mark, or a mark of no reason.
            if (x.attention.level == wire::Attention::NeedsYou) {      // an Unread from an older server is no mark
                s.attention.level = AttentionLevel::NeedsYou;
                const auto reason = static_cast<std::uint8_t>(x.attention.reason);
                s.attention.reason = reason <= static_cast<std::uint8_t>(AttentionReason::Failed)
                    ? static_cast<AttentionReason>(reason) : AttentionReason::None;
                s.attention.seq = x.attention.seq;
                s.attention.text = textOf(x.attention.text);
            }
            if (x.bus_senders_known) {
                auto& names = s.busSenders.emplace();
                names.reserve(static_cast<std::size_t>(x.bus_senders.size()));
                for (const auto& sender : x.bus_senders) {
                    auto name = textOf(sender.value);
                    if (name.empty() || (!names.empty() && name <= names.back())) {
                        throw BadDiff("sessions diff has an empty, repeated or out-of-order bus sender");
                    }
                    names.push_back(std::move(name));
                }
            }
            s.first = x.first;
            s.keepFrom = x.keep_from;
            s.entries.reserve(static_cast<std::size_t>(x.entries.size()));
            for (const wire::EntryChange& y : x.entries) {
                s.entries.push_back(EntryChange{kindIn(y.kind), y.closed, y.offset, textOf(y.tail), y.account_email_end,
                                                y.detail_start, y.answer, y.continues, y.peer, y.compaction});
            }
            s.queueChanged = x.queue_changed;
            s.queueSkip = x.queue_skip;
            s.queueKeep = x.queue_keep;
            for (const wire::SessionChangeQueueText& q : x.queue) {
                s.queue.push_back(textOf(q.value));
            }
        }
        out.sessions.push_back(std::move(s));
    }
    for (const wire::SecretRequest& r : d->requests) {
        SecretRequest q;
        q.id = r.id;
        q.account = textOf(r.account);
        q.what = textOf(r.what);
        q.asker = r.asker;
        q.askerName = textOf(r.asker_name);
        q.why = textOf(r.why);
        out.requests.push_back(std::move(q));
    }
    // Only a diff that says it carries the AIs sets them: without ais_sent the reader keeps what it held, and any
    // AIs such a diff names are ignored.
    out.aisSent = d->ais_sent;
    if (out.aisSent) {
        out.aisKnown = d->ais_known;
        out.ais.reserve(static_cast<std::size_t>(d->ais.size()));
        for (const wire::AI& f : d->ais) {
            ServerAI aiState{textOf(f.name)};
            aiState.canAutoAccount = f.can_auto_account;
            aiState.readiness = readinessIn(f.readiness);
            if (aiState.readiness == Readiness::NotReady) {
                aiState.readyReason = textOf(f.ready_reason);
                aiState.readyFix = textOf(f.ready_fix);
            }
            aiState.accounts.reserve(static_cast<std::size_t>(f.accounts.size()));
            for (const wire::AccountChoice& choice : f.accounts) {
                aiState.accounts.push_back(
                    {textOf(choice.name), textOf(choice.label), choice.needs_sign_in, textOf(choice.email)});
            }
            out.ais.push_back(std::move(aiState));
        }
    }
    for (const wire::SignInOffer& x : d->signins) {
        SignInOffer o;
        o.id = x.id;
        o.codeWanted = x.code_wanted;
        o.cancelSupported = x.cancel_supported;
        o.account = textOf(x.account);
        o.provider = textOf(x.provider);
        o.opener = textOf(x.opener);
        o.host = textOf(x.host);
        o.url = bytesOf(x.url);
        o.pasteUrl = bytesOf(x.paste_url);
        out.offers.push_back(std::move(o));
    }
    out.terminalsServed = d->terminals_served;
    out.terminalEpoch = d->terminal_epoch;
    for (const wire::TerminalChange& x : d->terminals) {
        TerminalChange t;
        t.id = x.id;
        t.changed = x.changed;
        if (t.changed) {
            t.opener = textOf(x.opener);
            t.title = textOf(x.title);
            t.columns = x.columns;
            t.rows = x.rows;
            t.cursorColumn = x.cursor_column;
            t.cursorRow = x.cursor_row;
            t.cursorHidden = x.cursor_hidden;
            t.modes = textOf(x.modes);
            t.ended = textOf(x.ended);
            t.lines.reserve(static_cast<std::size_t>(x.lines.size()));
            for (const wire::TerminalLine& y : x.lines) {
                t.lines.emplace_back(y.row, textOf(y.text));
            }
        }
        out.terminals.push_back(std::move(t));
    }
    const wire::TableBytesView snapshot = wire::TableBytesAt(d->client_template);
    if (snapshot.length > static_cast<std::int64_t>(kMaxClientTemplateBytes))
        throw BadDiff("sessions diff carries a client template larger than 64 KiB");
    if (snapshot.length > 0) {
        out.clientTemplate = std::make_shared<const std::string>(reinterpret_cast<const char*>(snapshot.data),
            static_cast<std::size_t>(snapshot.length));
    }
    out.clientCallId = d->client_call_id;
    out.clientCall = textOf(d->client_call);
    if (out.clientCall.size() > kMaxClientCallBytes || (out.clientCallId == 0) != out.clientCall.empty())
        throw BadDiff("invalid window preference request");
    // The client UI bundle, when the diff carries one: its bytes as sent, and the stamp they make, which must be the
    // one sent (mosh authenticates the bytes, so a difference is the sender's bug, refused as any malformed diff).
    if (const std::string stamp = textOf(d->ui_bundle_stamp); !stamp.empty()) {
        out.uiBundle = makeUiBundle(bytesOf(d->ui_bundle).bytes());
        if (out.uiBundle->stamp != stamp) {
            throw BadDiff("sessions diff carries a client UI bundle whose bytes make stamp " + out.uiBundle->stamp +
                ", not the " + stamp + " it names");
        }
    }
    return out;
}

} // namespace nexus::sync::codec
