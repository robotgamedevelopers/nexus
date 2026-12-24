#include "app/engine/outside_bus.h"

#include <algorithm>
#include <utility>

namespace nexus::app::engine {

namespace {

constexpr std::uint64_t kRefreshMs = 1000;  // how often the AIs this server runs are looked at again
constexpr std::uint64_t kLookMs = 2000;     // how often the mark, and what a parked hook waits for, is looked at
constexpr std::uint64_t kBridgeMs = 1000;   // how often the outbox is looked at with nothing asked for

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// The length in bytes of the control character that starts s, 0 for none (v1 src/sync/bus_envelope.cpp controlAt).
std::size_t control_at(std::string_view s) {
    const auto b = static_cast<unsigned char>(s[0]);
    if (b < 0x20 || b == 0x7f) return 1;
    if (b == 0xc2 && s.size() >= 2) {
        const auto c = static_cast<unsigned char>(s[1]);
        if (c >= 0x80 && c <= 0x9f) return 2;
    }
    if (b == 0xe2 && s.size() >= 3 && static_cast<unsigned char>(s[1]) == 0x80) {
        const auto c = static_cast<unsigned char>(s[2]);
        if (c == 0xa8 || c == 0xa9) return 3;
    }
    return 0;
}

// The subject on one line (v1 busSubjectLine). The outside bus takes an empty one; this bus does not.
std::string subject_line(std::string_view subject) {
    std::string out;
    while (!subject.empty()) {
        if (const std::size_t n = control_at(subject)) {
            out.push_back(' ');
            subject.remove_prefix(n);
        } else {
            out.push_back(subject.front());
            subject.remove_prefix(1);
        }
    }
    if (out.find_first_not_of(' ') == std::string::npos) out = "(no subject)";
    return out;
}

bool nag_line(std::string_view line) { return line.substr(0, 6) == "NUDGE " || line.substr(0, 8) == "MERGING "; }

bus::InboundResult withheld(std::string code, std::string why) {
    bus::InboundResult r;
    r.kind = bus::InboundResult::Kind::Retry;
    r.status = bus::Status::Refused(std::move(code), std::move(why), "the outside bus gives it again");
    return r;
}

bus::InboundResult not_shown(std::string code) {
    bus::InboundResult r;
    r.kind = bus::InboundResult::Kind::Refused;
    r.status = bus::Status::Refused(std::move(code), "not shown to the AI", "nothing to do");
    return r;
}

std::string problem_words(const bus::BusGrantsProblem& p) {
    switch (p.kind) {
        case bus::BusGrantsProblemKind::RosterNotLoaded: return "The message bus roster has not finished loading yet.";
        case bus::BusGrantsProblemKind::RosterUnreadable:
            return "Cannot read the message bus roster from the registry: " + p.detail;
        case bus::BusGrantsProblemKind::ReaderNotStarted:
            return "Cannot start the registry reader for the message bus: " + p.detail;
        case bus::BusGrantsProblemKind::SprintBusNotLoopback: return p.detail;
    }
    return p.detail;
}

const char* problem_kind(bus::BusGrantsProblemKind kind) {
    switch (kind) {
        case bus::BusGrantsProblemKind::RosterUnreadable: return "roster_unreadable";
        case bus::BusGrantsProblemKind::ReaderNotStarted: return "reader_not_started";
        case bus::BusGrantsProblemKind::RosterNotLoaded: return "roster_not_loaded";
        case bus::BusGrantsProblemKind::SprintBusNotLoopback: return "sprint_bus_not_loopback";
    }
    return "roster_unreadable";
}

const char* notice_kind(bus::HookNoticeKind kind) {
    switch (kind) {
        case bus::HookNoticeKind::InvalidGrant: return "invalid_grant";
        case bus::HookNoticeKind::StartFailed: return "start_failed";
        case bus::HookNoticeKind::Exited: return "exited";
        case bus::HookNoticeKind::InboxHeld: return "inbox_held";
        case bus::HookNoticeKind::BusUnavailable: return "bus_unavailable";
        case bus::HookNoticeKind::ParkedTooOld: return "parked_too_old";
        case bus::HookNoticeKind::ParkedMarkRefused: return "parked_mark_refused";
        case bus::HookNoticeKind::Unparked: return "unparked";
        case bus::HookNoticeKind::MarkMissing: return "mark_missing";
        case bus::HookNoticeKind::MarkInPlace: return "mark_in_place";
        case bus::HookNoticeKind::ClaimHeld: return "claim_held";
        case bus::HookNoticeKind::KilledPastRelease: return "killed_past_release";
        case bus::HookNoticeKind::InvalidEnvelope: return "invalid_envelope";
    }
    return "exited";
}

}  // namespace

bool parse_outside_names(std::string_view text, OutsideNames& out) {
    if (text == "off") out = OutsideNames::Off;
    else if (text == "bare") out = OutsideNames::Bare;
    else if (text == "prefixed") out = OutsideNames::Prefixed;
    else return false;
    return true;
}

std::string outside_names_setting(std::string_view text, OutsideNames& out) {
    out = OutsideNames::Off;
    OutsideNames asked = OutsideNames::Off;
    if (!parse_outside_names(text, asked)) return "takes off, bare or prefixed";
    if (asked == OutsideNames::Off) return {};
    return "is not ready to be turned on (outside-bus-blocked-inbox: one message can block an AI's inbox for good)";
}

bool sort_sprint_mail(std::string_view subject, std::string_view body, std::string& shown) {
    shown.clear();
    if (subject == "NUDGE") return false;
    if (subject != "SPRINT") {
        shown = std::string(body);
        return true;
    }
    bool kept = false, said = false;
    for (std::string_view rest = body;;) {
        const std::size_t eol = rest.find('\n');
        const std::string_view line = rest.substr(0, eol);
        if (!nag_line(line)) {
            if (kept) shown += '\n';
            shown.append(line.data(), line.size());
            kept = true;
            said = said || line.find_first_not_of(" \t\r") != std::string_view::npos;
        }
        if (eol == std::string_view::npos) break;
        rest.remove_prefix(eol + 1);
    }
    if (!said) shown.clear();
    return said;
}

OutsideBus::OutsideBus(bus::OutboxStore& store, OutsideRunner& runner, OutsideBusHost host, OutsideNames names,
                       bus::HookTiming timing)
    : runner_(runner),
      host_(std::move(host)),
      prefixed_(names == OutsideNames::Prefixed),
      bridge_(store, host_.apply, host_.tell),
      hooks_(timing),
      grants_([this](std::uint64_t ticket, std::string& why) {
          const OutsideRunner::Started s = runner_.start_query(ticket);
          why = s.why;
          return s.ok;
      }) {}

void OutsideBus::report(std::string kind, const std::string& inbox, std::string detail) {
    if (host_.report) host_.report(OutsideNotice{std::move(kind), inbox, std::move(detail)});
}

void OutsideBus::report_once(const std::string& inbox, std::string kind, std::string detail) {
    std::string& last = refused_[inbox];
    const std::string now = kind + "\n" + detail;
    if (last == now) return;
    last = now;
    report(std::move(kind), inbox, std::move(detail));
}

std::string OutsideBus::own_name(std::string_view ai) const {
    const std::string low = lower(ai);
    for (const auto& [name, harness] : local_) {
        (void)harness;
        if (lower(name) == low) return name;
    }
    return {};
}

void OutsideBus::start(std::uint64_t now_ms) {
    if (const bus::Status st = bridge_.recover(now_ms, bus::RecoverCause::Restart); !st.ok) {
        report("outbox_not_saved", {}, st.message);
    }
    bridge_due_ = true;
}

void OutsideBus::apply(bus::HookEvents events, std::uint64_t now_ms) {
    // Starting a hook can fail at once, which is an event of its own: taken here, in order, until none is left.
    while (true) {
        for (const bus::HookNotice& n : events.notices) report(notice_kind(n.kind), n.inbox, n.detail);
        bus::HookEvents more;
        const auto merge = [&more](bus::HookEvents e) {
            more.actions.insert(more.actions.end(), e.actions.begin(), e.actions.end());
            more.notices.insert(more.notices.end(), e.notices.begin(), e.notices.end());
        };
        for (const bus::HookAction& a : events.actions) {
            switch (a.kind) {
                case bus::HookAction::Kind::Start: {
                    bus::HookCommand command;
                    const bus::Status st =
                        bus::hook_command(a.inbox, a.address, prefixed_, runner_.deliver_words(), command);
                    OutsideRunner::Started s;
                    if (st.ok) s = runner_.start_hook(a.inbox, a.generation, command);
                    else s.why = st.message;
                    if (!s.ok) merge(hooks_.exited(a.inbox, a.generation, false, now_ms, s.why));
                    break;
                }
                case bus::HookAction::Kind::Release: {
                    // A delivery it still holds is answered no: its mail stays outside, for the next hook.
                    const auto w = waiting_.find(a.inbox);
                    if (w != waiting_.end() && fault_ != OutsideFault::TakeAfterRelease) {
                        runner_.answer(w->second.generation, w->second.number, false);
                        waiting_.erase(w);
                    }
                    runner_.release_hook(a.generation);
                    break;
                }
                case bus::HookAction::Kind::Kill: runner_.kill_hook(a.generation); break;
            }
        }
        if (more.actions.empty() && more.notices.empty()) return;
        events = std::move(more);
    }
}

bus::InboundMail OutsideBus::mail_of(const std::string& inbox, const Waiting& w) const {
    bus::InboundMail mail;
    mail.inbox = "nexus/" + lower(inbox);
    mail.outside_id = w.delivery->id;
    mail.from = w.delivery->from;
    mail.subject = subject_line(w.delivery->subject);
    mail.reply_to = w.delivery->reply_to;
    return mail;
}

void OutsideBus::decide(const std::string& inbox, std::uint64_t now_ms) {
    const auto at = waiting_.find(inbox);
    if (at == waiting_.end() || at->second.step != Step::Sender) return;
    Waiting& w = at->second;
    const std::string& from = w.delivery->from;
    // v1 busAdmit: filtered once stays filtered; no AI outside nexus has a name with '/'; the sprint is in no roster.
    bool filtered = w.kept || from.find('/') != std::string::npos;
    if (!filtered && from != kSprintBusName && fault_ != OutsideFault::ApplyUnasked) {
        switch (grants_.sender(inbox, w.delivery->id, from)) {
            case bus::BusPeer::Pending: refresh_due_ = true; return;
            case bus::BusPeer::Other: filtered = true; break;
            case bus::BusPeer::AI: break;
        }
    }
    if (filtered) {
        if (w.kept) return settle(inbox, not_shown("not_an_ai"), now_ms);
        w.step = Step::Kept;
        runner_.keep(w.generation, w.number, false);
        return;
    }
    if (std::string shown; from == kSprintBusName && !w.in_file &&
                           !sort_sprint_mail(w.delivery->subject, w.delivery->body, shown)) {
        return settle(inbox, not_shown("sprint_nag"), now_ms);
    }
    // A message this bus has already is acknowledged whatever the AI does now (v1 hasBusReceipt).
    const bus::InboundMail mail = mail_of(inbox, w);
    if (host_.applied && host_.applied(bus::OutsideBridge::inbound_key(mail.inbox, mail.outside_id))) {
        return settle(inbox, not_shown("duplicate"), now_ms);
    }
    if (fault_ != OutsideFault::ApplyWhileAway) {
        if (std::string why = host_.mail_waits ? host_.mail_waits(inbox) : std::string(); !why.empty()) {
            return settle(inbox, withheld("left", std::move(why)), now_ms);
        }
    }
    if (!w.in_file) return give(inbox, {}, now_ms);
    w.step = Step::Placed;
    runner_.place(w.generation, w.number, host_.working_dir ? host_.working_dir(inbox) : std::string());
}

void OutsideBus::give(const std::string& inbox, const std::string& file, std::uint64_t now_ms) {
    Waiting& w = waiting_.at(inbox);
    bus::InboundMail mail = mail_of(inbox, w);
    if (!file.empty()) {
        mail.file = file;
        mail.file_bytes = w.bytes;
    } else if (w.delivery->from == kSprintBusName) {
        (void)sort_sprint_mail(w.delivery->subject, w.delivery->body, mail.body);
    } else {
        mail.body = w.delivery->body;
    }
    bus::InboundResult result = bridge_.receive(mail);
    if (result.kind == bus::InboundResult::Kind::Refused) {
        // Never to be given: kept, and its recipient told, before it is acknowledged.
        w.code = result.status.code;
        w.step = Step::KeptRefused;
        runner_.keep(w.generation, w.number, true);
        return;
    }
    settle(inbox, std::move(result), now_ms);
}

void OutsideBus::step_done(const OutsideEvent& event, std::uint64_t now_ms) {
    const auto at = waiting_.find(event.inbox);
    if (at == waiting_.end() || at->second.generation != event.generation || at->second.number != event.number) return;
    Waiting& w = at->second;
    switch (w.step) {
        case Step::Sender: return;
        case Step::Kept:
            if (!event.ok && fault_ != OutsideFault::AckUnkept) {
                return settle(event.inbox, withheld("not_kept", event.text), now_ms);
            }
            return settle(event.inbox, not_shown("not_an_ai"), now_ms);
        case Step::KeptRefused: {
            if (!event.ok) return settle(event.inbox, withheld("not_kept", event.text), now_ms);
            const bus::InboundMail mail = mail_of(event.inbox, w);
            bus::BridgeReceiveRequest req;
            req.stream_name = mail.inbox;
            req.upstream_id = bus::OutsideBridge::inbound_key(mail.inbox, mail.outside_id);
            req.sender_name = mail.from;
            req.subject = mail.subject;
            const bus::Status told = host_.tell_undeliverable
                                         ? host_.tell_undeliverable(req, w.bytes, w.code)
                                         : bus::Status::Refused("no_bus", "no one to tell", "wire the bus");
            if (!told.ok) return settle(event.inbox, withheld("not_taken", told.message), now_ms);
            report("refused_for_good", event.inbox,
                   "message " + w.delivery->id + " from " + w.delivery->from + " (" + w.code + ")");
            return settle(event.inbox, not_shown(w.code), now_ms);
        }
        case Step::Placed:
            if (!event.ok) return settle(event.inbox, withheld("not_placed", event.text), now_ms);
            // The AI may have gone while the file was written.
            if (std::string why = host_.mail_waits ? host_.mail_waits(event.inbox) : std::string(); !why.empty()) {
                return settle(event.inbox, withheld("left", std::move(why)), now_ms);
            }
            return give(event.inbox, event.text, now_ms);
    }
}

void OutsideBus::settle(const std::string& inbox, bus::InboundResult result, std::uint64_t now_ms) {
    const auto at = waiting_.find(inbox);
    const Waiting w = std::move(at->second);
    waiting_.erase(at);
    const bool take = result.acknowledge();
    if (!take) {
        report_once(inbox, result.status.code == "left" || result.status.code == "not_kept" ||
                                   result.status.code == "not_placed"
                               ? result.status.code
                               : "not_taken",
                    result.status.message);
    } else {
        refused_.erase(inbox);
    }
    // The supervisor hears how it went; the text is the bus's by now, and is not passed again.
    bus::HookDelivery bare;
    bare.id = w.delivery->id;
    bare.from = w.delivery->from;
    bus::HookDeliverResult r = hooks_.deliver(
        inbox, w.generation, bare, [&](const bus::InboundMail&) { return result; }, now_ms);
    runner_.answer(w.generation, w.number, take && (r.applied || fault_ == OutsideFault::TakeAfterRelease));
    apply(std::move(r.events), now_ms);
}

bool OutsideBus::serving(const std::string& inbox, std::uint64_t generation) const {
    const auto hook = hooks_.view(inbox);
    return hook && hook->generation == generation && hook->phase == bus::HookPhase::Running;
}

void OutsideBus::take(OutsideEvent&& event, std::uint64_t now_ms) {
    switch (event.kind) {
        case OutsideEvent::Kind::HookLine:
            apply(hooks_.status_line(event.inbox, event.generation, event.text, now_ms), now_ms);
            return;
        case OutsideEvent::Kind::Delivery: {
            // A hook delivers one message at a time: a later one means the helper of the one before was cut.
            waiting_.erase(event.inbox);
            if (!serving(event.inbox, event.generation) && fault_ != OutsideFault::TakeAfterRelease) {
                runner_.answer(event.generation, event.number, false);  // a hook asked to go takes nothing
                return;
            }
            Waiting w;
            w.generation = event.generation;
            w.number = event.number;
            w.delivery = std::move(event.delivery);
            w.bytes = event.bytes;
            w.in_file = event.in_file;
            w.kept = event.kept;
            waiting_[event.inbox] = std::move(w);
            decide(event.inbox, now_ms);
            return;
        }
        case OutsideEvent::Kind::StepDone: step_done(event, now_ms); return;
        case OutsideEvent::Kind::BadDelivery:
            apply(hooks_.delivery_invalid(event.inbox, event.generation), now_ms);
            return;
        case OutsideEvent::Kind::HookEnded: {
            const auto w = waiting_.find(event.inbox);
            if (w != waiting_.end() && w->second.generation == event.generation) waiting_.erase(w);
            apply(hooks_.exited(event.inbox, event.generation, event.launched, now_ms, std::move(event.text)), now_ms);
            const auto view = hooks_.view(event.inbox);
            if (view && view->phase == bus::HookPhase::Parked) {
                const bool mark = !view->too_old;
                parked_[event.inbox] = Parked{mark, mark ? runner_.mark_signature() : runner_.helper_signature()};
            }
            return;
        }
        case OutsideEvent::Kind::SendEnded: {
            const auto sent = sending_.find(event.key);
            if (sent == sending_.end()) return;
            bus::OutboundMail mail;
            mail.endpoint = sent->second;
            sending_.erase(sent);
            const bus::RelayVerdict v = bus::sort_nova_bus_send(mail, event.send);
            if (const bus::Status fs = bridge_.finish(event.key, v.outcome, now_ms, v.words); !fs.ok) {
                report("outbox_not_saved", {}, fs.message);  // the next look settles it as unknown (recover)
            }
            bridge_due_ = true;
            return;
        }
        case OutsideEvent::Kind::QueryEnded:
            (void)grants_.complete(event.number, event.query, now_ms);
            refresh_due_ = true;
            return;
    }
}

std::size_t OutsideBus::pump(std::uint64_t now_ms) {
    std::size_t done = 0;
    for (OutsideEvent& ev : runner_.take_events()) {
        take(std::move(ev), now_ms);
        ++done;
    }
    if (refresh_due_) refresh(now_ms);
    if (bridge_due_) step_bridge(now_ms);
    return done;
}

void OutsideBus::refresh(std::uint64_t now_ms) {
    refresh_due_ = false;
    if (releasing_) return;
    next_refresh_ms_ = now_ms + kRefreshMs;
    local_ = host_.local_ais ? host_.local_ais() : std::map<std::string, std::string>{};
    grants_.refresh(local_, now_ms);
    if (grants_.problem() != problem_said_) {
        problem_said_ = grants_.problem();
        for (const auto& p : problem_said_) report(problem_kind(p.kind), {}, p.detail);
    }
    if (grants_.addresses() != addresses_) {
        addresses_ = grants_.addresses();
        for (auto it = refused_.begin(); it != refused_.end();) {
            it = addresses_.count(it->first) == 0 ? refused_.erase(it) : std::next(it);
        }
        for (auto it = parked_.begin(); it != parked_.end();) {
            it = addresses_.count(it->first) == 0 ? parked_.erase(it) : std::next(it);
        }
        apply(hooks_.configure(addresses_, now_ms), now_ms);
    }
    // A delivery that waited for this roster is decided now.
    std::vector<std::string> inboxes;
    for (const auto& w : waiting_) inboxes.push_back(w.first);
    for (const std::string& inbox : inboxes) decide(inbox, now_ms);
    refresh_due_ = false;  // one still waiting is looked at again when its query ends, or on the next tick
}

void OutsideBus::check_parked(std::uint64_t now_ms) {
    if (prefixed_) hooks_.set_mark_problem(runner_.mark_problem());
    for (auto it = parked_.begin(); it != parked_.end();) {
        const std::string now = it->second.mark ? runner_.mark_signature() : runner_.helper_signature();
        if (now == it->second.signature) {
            ++it;
            continue;
        }
        const std::string inbox = it->first;
        it = parked_.erase(it);
        apply(hooks_.unpark(inbox, now_ms), now_ms);
    }
}

void OutsideBus::tick(std::uint64_t now_ms) {
    (void)pump(now_ms);
    if (!releasing_) {
        if (now_ms >= next_look_ms_) {
            next_look_ms_ = now_ms + kLookMs;
            check_parked(now_ms);
        }
        if (now_ms >= next_refresh_ms_ || !waiting_.empty()) refresh(now_ms);
    }
    apply(hooks_.tick(now_ms), now_ms);
    if (now_ms >= next_bridge_ms_) step_bridge(now_ms);
}

void OutsideBus::step_bridge(std::uint64_t now_ms) {
    bridge_due_ = false;
    next_bridge_ms_ = now_ms + kBridgeMs;
    (void)bridge_.recover(now_ms, bus::RecoverCause::AnswerNotSaved);
    if (bridge_.unreadable() != unreadable_said_) {
        unreadable_said_ = bridge_.unreadable();
        report("outbox_unreadable", {}, std::to_string(unreadable_said_));
    }
    // Before the first roster nobody's inbox is known: what a server before this one was asked to send waits for it.
    const bool known = grants_.inspect({}).has_roster || !grants_.problem().empty();
    if (!releasing_ && known) {
        for (const bus::OutboundMail& mail : bridge_.take_due(now_ms)) {
            const std::string ai = own_name(mail.from_ai);
            const auto address = addresses_.find(ai);
            bus::NovaBusSend send;
            bus::Status st = bus::nova_bus_send(mail, prefixed_, send);
            if (st.ok && address == addresses_.end()) {
                st = bus::Status::Refused("no_inbox", no_inbox_words(mail.from_ai), "ask for an inbox");
            }
            if (!st.ok) {
                (void)bridge_.finish(mail.key, bus::RelayOutcome::Refused, now_ms, st.message);
                continue;
            }
            const OutsideRunner::Started s = runner_.start_send(mail.key, send, address->second);
            if (s.ok) {
                sending_[mail.key] = mail.endpoint;
            } else {
                (void)bridge_.finish(mail.key,
                                     s.why.empty() ? bus::RelayOutcome::NotStarted : bus::RelayOutcome::Refused, now_ms,
                                     s.why);
            }
        }
    }
    (void)bridge_.tell(now_ms);
}

std::string OutsideBus::no_inbox_words(const std::string& ai) const {
    const auto problem = grants_.lookup_problems().find(own_name(ai));
    if (problem != grants_.lookup_problems().end()) {
        return "temporary message bus lookup failure for " + ai + " (" + problem_words(problem->second) +
               "). Send it again shortly.";
    }
    return ai + " has no message bus inbox on this nexus server, and an AI sends on the bus only from its own. Ask for "
                "its nova-config row to name the bus.";
}

bus::Status OutsideBus::relay(const std::string& endpoint, const bus::SendRequest& req, std::uint64_t now_ms) {
    if (releasing_ || addresses_.count(own_name(req.from_ai)) == 0) {
        return bus::Status::Refused("not_sent", "Not sent to " + endpoint + ": " +
                                                    (releasing_ ? "this nexus server is ending. Send it again shortly."
                                                                : no_inbox_words(req.from_ai)),
                                    "send it again once that is put right");
    }
    bus::OutboundMail mail;
    mail.key = req.upstream_id;
    mail.endpoint = endpoint;
    mail.from_ai = own_name(req.from_ai);
    mail.subject = req.subject;
    mail.body = req.body;
    mail.reply_to = req.reply_to;
    if (const bus::Status st = bridge_.enqueue(mail, now_ms); !st.ok) {
        return bus::Status::Refused("not_sent",
                                    "Not sent to " + endpoint + ": the server could not record the send before making "
                                    "it. Send it again shortly.",
                                    st.message);
    }
    bridge_due_ = true;
    return bus::Status::Ok();
}

bool OutsideBus::may_send(std::string_view ai, const std::string& name) const {
    return !own_name(ai).empty() && grants_.known_senders().count(name) != 0;
}

std::set<std::string> OutsideBus::outside_names(std::string_view ai) const {
    std::set<std::string> out;
    if (own_name(ai).empty()) return out;
    for (const std::string& name : grants_.known_senders()) {
        if (own_name(name).empty()) out.insert(name);
    }
    return out;
}

void OutsideBus::release(std::uint64_t now_ms) {
    if (releasing_) return;
    releasing_ = true;
    addresses_.clear();
    parked_.clear();
    apply(hooks_.release(now_ms), now_ms);
}

const char* OutsideBus::waits_for(const std::string& inbox) const {
    const auto it = waiting_.find(inbox);
    if (it == waiting_.end()) return "none";
    switch (it->second.step) {
        case Step::Sender: return "sender";
        case Step::Kept: return "kept";
        case Step::KeptRefused: return "refused";
        case Step::Placed: return "placed";
    }
    return "none";
}

std::string OutsideBus::waiting(const std::string& inbox) const {
    const auto it = waiting_.find(inbox);
    return it == waiting_.end() ? std::string() : it->second.delivery->id;
}

}  // namespace nexus::app::engine
