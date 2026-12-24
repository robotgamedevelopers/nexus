#include "bus_hooks.h"

#include "nova_bus.h"

#include <charconv>
#include <utility>

namespace nexus::app::bus {

bool hook_loopback_address(std::string_view address) {
    constexpr std::string_view kHost = "127.0.0.1:";
    if (address.substr(0, kHost.size()) != kHost) return false;
    address.remove_prefix(kHost.size());
    unsigned port = 0;
    const auto [end, ec] = std::from_chars(address.data(), address.data() + address.size(), port);
    return ec == std::errc() && end == address.data() + address.size() && port > 0 && port <= 65535;
}

std::string hook_exec_line(const std::vector<std::string>& words) {
    std::string line = "exec";
    for (const std::string& w : words) {
        line += " '";
        for (char c : w) {
            if (c == '\'') {
                line += "'\\''";
            } else {
                line.push_back(c);
            }
        }
        line += '\'';
    }
    return line;
}

Status hook_command(std::string_view inbox, std::string_view redis_address, bool prefixed,
                    const std::vector<std::string>& deliver_words, HookCommand& out) {
    out = HookCommand{};
    if (!bus_peer_name(inbox) || inbox.front() == '-') {
        return Status::Refused("bad_inbox", "the inbox is not a message bus name", "hook an AI's inbox by its name");
    }
    if (!hook_loopback_address(redis_address)) {
        return Status::Refused("bad_address", "the inbox's bus address is not a loopback Redis port",
                               "grant 127.0.0.1:<port>");
    }
    if (deliver_words.empty() || deliver_words.front().empty()) {
        return Status::Refused("bad_exec", "the hook has no delivery helper to run", "name the delivery helper");
    }
    out.helper = "nova-bus";
    out.args = {"hook", "--as", outside_bus_name(inbox, prefixed)};
    if (prefixed) out.args.emplace_back("--nexus-server");
    out.args.emplace_back("--exec");
    out.args.push_back(hook_exec_line(deliver_words));
    out.env = {"NOVA_BUS_REDIS=" + std::string(redis_address), "NOVA_BUS_USER=bus"};
    return Status::Ok();
}

InboundMail hook_inbound_mail(std::string_view inbox, const HookDelivery& d) {
    return InboundMail{"nexus/" + ascii_lower(inbox), d.id, d.from, d.subject, d.body, d.reply_to};
}

HookAnswer hook_answer(const InboundResult& result) {
    return result.acknowledge() ? HookAnswer::Acknowledge : HookAnswer::Withhold;
}

std::uint64_t hook_refused_wait(std::uint64_t refusals, const HookTiming& timing) {
    // v1 BusListeners::refusedRetryAfter: 1 s, doubling to 32 s, never past the cap.
    std::uint64_t shift = refusals == 0 ? 0 : refusals - 1;
    if (shift > 5) shift = 5;
    const std::uint64_t wait = timing.refused_first_ms << shift;
    return wait < timing.refused_cap_ms ? wait : timing.refused_cap_ms;
}

BusHooks::BusHooks(HookTiming timing) : timing_(timing) {}

HookView BusHooks::fresh(const std::string& address, std::uint64_t now_ms) {
    HookView v;
    v.address = address;
    v.retry_at_ms = now_ms;
    return v;
}

BusHooks::Hook* BusHooks::live(const std::string& inbox, std::uint64_t generation) {
    const auto it = hooks_.find(inbox);
    if (it == hooks_.end() || it->second.v.generation != generation || generation == 0) return nullptr;
    const HookPhase p = it->second.v.phase;
    if (p != HookPhase::Running && p != HookPhase::Releasing && p != HookPhase::Killing) return nullptr;
    return &it->second;
}

void BusHooks::say(Hook& hook, const std::string& inbox, HookNoticeKind kind, std::string detail, HookEvents& ev) {
    if (hook.last_said == kind && hook.last_detail == detail) return;
    hook.last_said = kind;
    hook.last_detail = detail;
    ev.notices.push_back(HookNotice{kind, inbox, std::move(detail)});
}

void BusHooks::ask_release(Hook& hook, const std::string& inbox, std::uint64_t now_ms, HookEvents& ev) {
    hook.v.phase = HookPhase::Releasing;
    hook.v.deadline_ms = now_ms + timing_.release_wait_ms;
    ev.actions.push_back(HookAction{HookAction::Kind::Release, inbox, hook.v.generation, {}});
}

void BusHooks::finished(std::map<std::string, Hook>::iterator it, std::uint64_t now_ms) {
    if (!it->second.v.wanted) {
        hooks_.erase(it);
        return;
    }
    const std::string address = it->second.v.address;
    const std::uint64_t generation = it->second.v.generation;
    it->second = Hook{};
    it->second.v = fresh(address, now_ms);
    it->second.v.generation = generation;
}

HookEvents BusHooks::configure(const std::map<std::string, std::string>& inboxes, std::uint64_t now_ms) {
    HookEvents ev;
    releasing_ = false;
    for (auto it = hooks_.begin(); it != hooks_.end();) {
        Hook& h = it->second;
        const auto want = inboxes.find(it->first);
        const bool keep = want != inboxes.end();
        if (keep && want->second == h.v.address) {
            h.v.wanted = true;
            ++it;
            continue;
        }
        switch (h.v.phase) {
            case HookPhase::Running:
                ask_release(h, it->first, now_ms, ev);
                break;
            case HookPhase::Releasing:
            case HookPhase::Killing: break;
            case HookPhase::Waiting:
            case HookPhase::Parked:
                if (!keep) {
                    it = hooks_.erase(it);
                    continue;
                }
                {
                    const std::uint64_t generation = h.v.generation;
                    h = Hook{};
                    h.v = fresh(want->second, now_ms);
                    h.v.generation = generation;
                }
                break;
        }
        h.v.wanted = keep;
        if (keep) h.v.address = want->second;
        ++it;
    }
    for (const auto& [inbox, address] : inboxes) {
        if (hooks_.count(inbox) != 0) continue;
        if (!bus_peer_name(inbox) || inbox.front() == '-' || !hook_loopback_address(address)) {
            ev.notices.push_back(HookNotice{HookNoticeKind::InvalidGrant, inbox, {}});
            continue;
        }
        hooks_[inbox].v = fresh(address, now_ms);
    }
    return ev;
}

void BusHooks::set_mark_problem(std::string problem) { mark_problem_ = std::move(problem); }

HookEvents BusHooks::tick(std::uint64_t now_ms) {
    HookEvents ev;
    for (auto it = hooks_.begin(); it != hooks_.end();) {
        Hook& h = it->second;
        const std::string& inbox = it->first;
        if (h.v.phase == HookPhase::Waiting && h.v.wanted && h.v.retry_at_ms <= now_ms) {
            if (!mark_problem_.empty()) {
                // No hook starts without the server's mark: said once (and kept in the status) until it is there.
                if (mark_said_ != mark_problem_) {
                    ev.notices.push_back(HookNotice{HookNoticeKind::MarkMissing, {}, mark_problem_});
                    mark_said_ = mark_problem_;
                }
                h.v.retry_at_ms = now_ms + timing_.retry_ms;
                ++it;
                continue;
            }
            if (!mark_said_.empty()) {
                ev.notices.push_back(HookNotice{HookNoticeKind::MarkInPlace, {}, {}});
                mark_said_.clear();
            }
            h.v.phase = HookPhase::Running;
            h.v.generation = next_generation_++;
            h.v.refused = false;
            h.v.too_old = false;
            h.v.mark_refused = false;
            ev.actions.push_back(HookAction{HookAction::Kind::Start, inbox, h.v.generation, h.v.address});
        } else if (h.v.phase == HookPhase::Releasing && h.v.deadline_ms <= now_ms) {
            if (fault_ == HookFault::ReleaseNoKill) {
                // The witness: forgotten past its wait, never killed.
                const auto next = std::next(it);
                finished(it, now_ms);
                it = next;
                continue;
            }
            // Past the release wait: killed, and its presence key stays to its TTL (said).
            h.v.phase = HookPhase::Killing;
            ev.actions.push_back(HookAction{HookAction::Kind::Kill, inbox, h.v.generation, {}});
            ev.notices.push_back(HookNotice{HookNoticeKind::KilledPastRelease, inbox, {}});
        }
        ++it;
    }
    return ev;
}

bool BusHooks::next_due(std::uint64_t& at_ms) const {
    bool any = false;
    for (const auto& [inbox, h] : hooks_) {
        (void)inbox;
        std::uint64_t t = 0;
        if (h.v.phase == HookPhase::Waiting && h.v.wanted) {
            t = h.v.retry_at_ms;
        } else if (h.v.phase == HookPhase::Releasing) {
            t = h.v.deadline_ms;
        } else {
            continue;
        }
        if (!any || t < at_ms) at_ms = t;
        any = true;
    }
    return any;
}

HookEvents BusHooks::status_line(const std::string& inbox, std::uint64_t generation, std::string_view line,
                                 std::uint64_t now_ms) {
    (void)now_ms;
    HookEvents ev;
    Hook* h = live(inbox, generation);
    if (h == nullptr || h->v.phase != HookPhase::Running) return ev;
    // v1 reads a status line's first 64 bytes (Hook::drainStatus); never the rest, never logged.
    line = line.substr(0, 64);
    auto starts = [&](std::string_view p) { return line.substr(0, p.size()) == p; };
    if (starts("HOOK WAIT name=")) {
        say(*h, inbox, HookNoticeKind::InboxHeld, {}, ev);
    } else if (starts("nova-bus hook: redis") || starts("nova-bus hook: cannot reach")) {
        say(*h, inbox, HookNoticeKind::BusUnavailable, {}, ev);
    } else if (starts("HOOK OK name=")) {
        h->last_said.reset();
        h->last_detail.clear();
        // The claim (BusClaimGate): the rehook runs now on a hook that stays; while the inbox refuses, the hook ends
        // at its next delivery, so the claim is held (said once) and runs when a delivery is taken.
        if (h->v.refusals == 0 || fault_ == HookFault::RehookWhileRefused) {
            h->v.held = false;
            ev.rehooks.push_back(inbox);
        } else if (!h->v.held) {
            h->v.held = true;
            ev.notices.push_back(HookNotice{HookNoticeKind::ClaimHeld, inbox, {}});
        }
    } else if (starts("HOOK RECONNECTED name=")) {
        h->last_said.reset();
        h->last_detail.clear();
    } else if (starts("nova-bus ") && line.find(": unknown flag --nexus-server") != std::string_view::npos) {
        h->v.too_old = true;
    } else if (starts("nova-bus hook: --nexus-server refused")) {
        h->v.mark_refused = true;
    }
    return ev;
}

void BusHooks::took(Hook& hook, const std::string& inbox, HookEvents& ev) {
    hook.v.refused = false;
    hook.v.refusals = 0;
    hook.last_said.reset();
    hook.last_detail.clear();
    hook.bad_frame_said = false;
    if (hook.v.held) {
        hook.v.held = false;
        ev.rehooks.push_back(inbox);
    }
}

HookDeliverResult BusHooks::deliver(const std::string& inbox, std::uint64_t generation, const HookDelivery& delivery,
                                    const Apply& apply, std::uint64_t now_ms) {
    HookDeliverResult r;
    Hook* h = live(inbox, generation);
    // Only a running hook of this generation delivers: one asked to release, or replaced, is withheld unapplied.
    if (h == nullptr || h->v.phase != HookPhase::Running || h->v.refused || !apply) return r;
    r.applied = true;
    r.result = apply(hook_inbound_mail(inbox, delivery));
    r.answer = hook_answer(r.result);
    if (r.answer == HookAnswer::Acknowledge) {
        took(*h, inbox, r.events);
        return r;
    }
    // Withheld: the helper exits nonzero, the message stays on the outside bus, and the hook ends by design.
    h->v.refused = true;
    if (fault_ == HookFault::AckWithoutCommit) r.answer = HookAnswer::Acknowledge;
    if (fault_ == HookFault::StartWhileRunning) {
        // The witness: waiting again before the hook has ended.
        h->v.refused = false;
        h->v.phase = HookPhase::Waiting;
        h->v.exited_at_ms = now_ms;
        h->v.retry_at_ms = now_ms + hook_refused_wait(++h->v.refusals, timing_);
        h->v.last_exit_refused = true;
    }
    return r;
}

HookEvents BusHooks::delivery_invalid(const std::string& inbox, std::uint64_t generation) {
    HookEvents ev;
    Hook* h = live(inbox, generation);
    if (h == nullptr || h->bad_frame_said) return ev;
    h->bad_frame_said = true;
    ev.notices.push_back(HookNotice{HookNoticeKind::InvalidEnvelope, inbox, {}});
    return ev;
}

HookEvents BusHooks::exited(const std::string& inbox, std::uint64_t generation, bool launched, std::uint64_t now_ms,
                            std::string detail) {
    HookEvents ev;
    Hook* h = live(inbox, generation);
    if (h == nullptr) return ev;
    if (h->v.phase != HookPhase::Running) {
        // Releasing or killed: it has ended, so the inbox is free for its next hook.
        finished(hooks_.find(inbox), now_ms);
        return ev;
    }
    h->v.exited_at_ms = now_ms;
    if (h->v.refused) {
        // Ended by design after a withheld delivery: 1 s, doubling while the inbox keeps refusing.
        h->v.refused = false;
        ++h->v.refusals;
        h->v.retry_at_ms =
            fault_ == HookFault::RestartAtOnce ? now_ms : now_ms + hook_refused_wait(h->v.refusals, timing_);
        h->v.last_exit_refused = true;
        h->v.phase = HookPhase::Waiting;
        return ev;
    }
    h->v.last_exit_refused = false;
    if (h->v.too_old || h->v.mark_refused) {
        // Never a silent retry: parked, said, until what it waits for changes (unpark).
        h->v.phase = HookPhase::Parked;
        ev.notices.push_back(HookNotice{
            h->v.too_old ? HookNoticeKind::ParkedTooOld : HookNoticeKind::ParkedMarkRefused, inbox, {}});
        return ev;
    }
    say(*h, inbox, launched ? HookNoticeKind::Exited : HookNoticeKind::StartFailed, std::move(detail), ev);
    h->v.retry_at_ms = now_ms + timing_.retry_ms;
    h->v.phase = HookPhase::Waiting;
    return ev;
}

HookEvents BusHooks::unpark(const std::string& inbox, std::uint64_t now_ms) {
    HookEvents ev;
    const auto it = hooks_.find(inbox);
    if (it == hooks_.end() || it->second.v.phase != HookPhase::Parked) return ev;
    it->second.v.phase = HookPhase::Waiting;
    it->second.v.retry_at_ms = now_ms;
    ev.notices.push_back(HookNotice{HookNoticeKind::Unparked, inbox, {}});
    return ev;
}

HookEvents BusHooks::release(std::uint64_t now_ms) {
    HookEvents ev = configure({}, now_ms);
    releasing_ = true;
    return ev;
}

bool BusHooks::released() const { return releasing_ && hooks_.empty(); }

std::optional<HookView> BusHooks::view(const std::string& inbox) const {
    const auto it = hooks_.find(inbox);
    if (it == hooks_.end()) return std::nullopt;
    return it->second.v;
}

std::vector<std::string> BusHooks::inboxes() const {
    std::vector<std::string> out;
    for (const auto& [inbox, h] : hooks_) {
        (void)h;
        out.push_back(inbox);
    }
    return out;
}

}  // namespace nexus::app::bus
