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

OutsideBus::OutsideBus(bus::StoreBackend& store, OutsideRunner& runner, OutsideBusHost host, OutsideNames names,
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
        report("outbox_unreadable", {}, st.message);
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
                        runner_.answer(w->second.generation, w->second.number, OutsideReply::Withhold);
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

bool OutsideBus::decide(const std::string& inbox, const Waiting& w, std::uint64_t now_ms) {
    enum class Sort { Turn, Filter, Quiet } sort = Sort::Turn;
    bus::HookDelivery shown = w.delivery;
    if (w.kept || shown.from.find('/') != std::string::npos) {
        // Filtered once stays filtered; and no AI outside nexus has a name with '/' (v1 busAdmit).
        sort = Sort::Filter;
    } else if (shown.from == kSprintBusName) {
        if (!sort_sprint_mail(w.delivery.subject, w.delivery.body, shown.body)) sort = Sort::Quiet;
    } else if (fault_ != OutsideFault::ApplyUnasked) {
        switch (grants_.sender(inbox, shown.id, shown.from)) {
            case bus::BusPeer::Pending: refresh_due_ = true; return false;
            case bus::BusPeer::Other: sort = Sort::Filter; break;
            case bus::BusPeer::AI: break;
        }
    }
    shown.subject = subject_line(shown.subject);
    bool keep = sort == Sort::Filter;
    const auto apply_one = [&](const bus::InboundMail& mail) -> bus::InboundResult {
        if (sort == Sort::Quiet) return not_shown("sprint_nag");
        if (sort == Sort::Filter) return not_shown("not_an_ai");
        // A message this bus has already is acknowledged whatever the AI does now (v1 hasBusReceipt).
        const bool had = host_.applied &&
                         host_.applied(bus::OutsideBridge::inbound_key(mail.inbox, mail.outside_id));
        std::string why;
        if (!had && fault_ != OutsideFault::ApplyWhileAway && host_.takes_mail && !host_.takes_mail(inbox, why)) {
            return withheld("away", why);
        }
        return bridge_.receive(mail);
    };
    bus::HookDeliverResult r;
    if (fault_ == OutsideFault::TakeAfterRelease && !serving(inbox, w.generation)) {
        // The witness: applied, though its hook was asked to go.
        r.applied = true;
        r.result = apply_one(bus::hook_inbound_mail(inbox, shown));
        r.answer = bus::hook_answer(r.result);
    } else {
        r = hooks_.deliver(inbox, w.generation, shown, apply_one, now_ms);
    }
    if (r.applied && r.result.kind == bus::InboundResult::Kind::Retry) {
        report_once(inbox, r.result.status.code == "away" ? "left_" + r.result.status.message : "not_taken",
                    r.result.status.code == "away" ? std::string() : r.result.status.message);
    } else if (r.applied) {
        refused_.erase(inbox);
        if (sort == Sort::Turn && r.result.kind == bus::InboundResult::Kind::Refused) {
            // Never deliverable here (too long, not text, a secret in it): kept as a filtered one is, so that it is
            // not lost, and said, so that nothing behind it waits on it.
            keep = true;
            report("refused_for_good", inbox, "message " + w.delivery.id + " from " + w.delivery.from + ": " +
                                                  r.result.status.message);
        }
    }
    const bool take = r.answer == bus::HookAnswer::Acknowledge;
    runner_.answer(w.generation, w.number,
                   !take ? OutsideReply::Withhold : keep ? OutsideReply::KeepAndAcknowledge : OutsideReply::Acknowledge);
    apply(std::move(r.events), now_ms);
    return true;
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
            Waiting w{event.generation, event.number, std::move(event.delivery), event.kept};
            // A hook delivers one message at a time: a later one means the helper of the one before was cut.
            waiting_.erase(event.inbox);
            if (!serving(event.inbox, w.generation) && fault_ != OutsideFault::TakeAfterRelease) {
                runner_.answer(w.generation, w.number, OutsideReply::Withhold);  // a hook asked to go takes nothing
                return;
            }
            if (!decide(event.inbox, w, now_ms)) waiting_[event.inbox] = std::move(w);
            return;
        }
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
            if (sending_.erase(event.key) == 0) return;
            bus::BridgeState st;
            bus::OutboundMail mail;
            if (bridge_.load(st).ok) {
                const auto e = st.entries.find(event.key);
                if (e != st.entries.end()) mail = e->second.mail;
            }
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
    for (const std::string& inbox : inboxes) {
        const auto it = waiting_.find(inbox);
        if (it == waiting_.end()) continue;
        const Waiting w = it->second;
        if (decide(inbox, w, now_ms)) waiting_.erase(inbox);
    }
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
    if (!releasing_) {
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
                sending_.insert(mail.key);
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

bool OutsideBus::released() const {
    return releasing_ && ((hooks_.released() && sending_.empty()) || fault_ == OutsideFault::ForgetHooks);
}

std::string OutsideBus::waiting(const std::string& inbox) const {
    const auto it = waiting_.find(inbox);
    return it == waiting_.end() ? std::string() : it->second.delivery.id;
}

}  // namespace nexus::app::engine
