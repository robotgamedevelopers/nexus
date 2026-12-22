#include "v2_link_port.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

namespace tracer {

namespace {

namespace sync = nexus::sync;

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// v2's sync::Activity is Idle, Busy, Working, Down; v1's is Idle, Busy, Down, Working.
sync::Activity activityOf(int v2) {
    switch (v2) {
        case 1: return sync::Activity::Busy;
        case 2: return sync::Activity::Working;
        case 3: return sync::Activity::Down;
        default: return sync::Activity::Idle;
    }
}

nexus::EntryKind kindOf(int v2) {
    switch (v2) {
        case 0: return nexus::EntryKind::Person;
        case 1: return nexus::EntryKind::AI;
        default: return nexus::EntryKind::Notice;
    }
}

const char* kindName(sync::ActionKind kind) {
    switch (kind) {
        case sync::ActionKind::Unknown: return "Unknown";
        case sync::ActionKind::Send: return "Send";
        case sync::ActionKind::Queue: return "Queue";
        case sync::ActionKind::Stop: return "Stop";
        case sync::ActionKind::Create: return "Create";
        case sync::ActionKind::Ensure: return "Ensure";
        case sync::ActionKind::SetAccount: return "SetAccount";
        case sync::ActionKind::SetModel: return "SetModel";
        case sync::ActionKind::SetEffort: return "SetEffort";
        case sync::ActionKind::AddAccount: return "AddAccount";
        case sync::ActionKind::RemoveAccount: return "RemoveAccount";
        case sync::ActionKind::AddAI: return "AddAI";
        case sync::ActionKind::LinkAccount: return "LinkAccount";
        case sync::ActionKind::UnlinkAccount: return "UnlinkAccount";
        case sync::ActionKind::SetDefault: return "SetDefault";
        case sync::ActionKind::SecretAnswer: return "SecretAnswer";
        case sync::ActionKind::SecretCancel: return "SecretCancel";
        case sync::ActionKind::SignInClaim: return "SignInClaim";
        case sync::ActionKind::SignInOpened: return "SignInOpened";
        case sync::ActionKind::SignInCallback: return "SignInCallback";
        case sync::ActionKind::SignOut: return "SignOut";
        case sync::ActionKind::ResolveLimit: return "ResolveLimit";
        case sync::ActionKind::SignInCancel: return "SignInCancel";
        case sync::ActionKind::SignInCode: return "SignInCode";
        case sync::ActionKind::Close: return "Close";
        case sync::ActionKind::View: return "View";
        case sync::ActionKind::TakeQueue: return "TakeQueue";
        case sync::ActionKind::TerminalCreate: return "TerminalCreate";
        case sync::ActionKind::TerminalInput: return "TerminalInput";
        case sync::ActionKind::TerminalResize: return "TerminalResize";
        case sync::ActionKind::TerminalClose: return "TerminalClose";
        case sync::ActionKind::Load: return "Load";
    }
    return "?";
}

} // namespace

std::uint64_t V2LinkPort::send(sync::Action action) {
    const std::uint64_t num = nextNum_++;
    dirty_ = true;
    switch (action.kind) {
        case sync::ActionKind::Send:
        case sync::ActionKind::Queue: {
            Pending p;
            p.session = action.session;
            p.text = action.text;
            if (const auto had = lengths_.find(action.session); had != lengths_.end()) p.entriesAtSend = had->second;
            std::string why;
            if (side_.submitPrompt(action.session, action.text, &p.seq, &why)) {
                ++stats_.sends;
                pending_[num] = std::move(p);
            } else {
                stats_.refused.push_back("not queued: " + why);
                notes_.push_back("action " + std::to_string(num) + " (" + kindName(action.kind) +
                                 ") could not be queued as session.submit_prompt: " + why);
            }
            break;
        }
        case sync::ActionKind::Ensure:
        case sync::ActionKind::View:
            // v2's server makes each AI's primary session itself, and holds no view report: nothing to send.
            ++stats_.local;
            break;
        default:
            ++stats_.unmapped[kindName(action.kind)];
            notes_.push_back("action " + std::to_string(num) + " (" + kindName(action.kind) +
                             ") has no v2 command: dropped");
            break;
    }
    return num;
}

bool V2LinkPort::poll(nexus::LinkState* out) {
    ++stats_.polls;
    const auto done = side_.takeDone();
    for (const auto& d : done) {
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->second.seq != d.seq) continue;
            if (d.accepted) {
                it->second.acked = true;
                it->second.ackedAt = nowMs();
            } else {
                stats_.refused.push_back(d.reason);
                notes_.push_back("action " + std::to_string(it->first) + " was refused by the server: " + d.reason);
                pending_.erase(it);
            }
            break;
        }
    }
    const std::uint64_t seq = side_.appliedSeq();
    const bool ready = side_.ready();
    if (!dirty_ && done.empty() && seq == seenSeq_ && ready == seenReady_) return false;
    dirty_ = false;
    seenSeq_ = seq;
    seenReady_ = ready;

    const double began = nowMs();
    V2Snapshot snap;
    side_.snapshot(snap);

    std::vector<sync::SessionRef> sessions;
    sessions.reserve(snap.sessions.size());
    for (auto& s : snap.sessions) {
        if (s.id == 0) continue;
        auto view = std::make_shared<sync::SessionView>();
        view->id = s.id;
        view->info.aiName = s.ai;
        // v2's replica says nothing of the harness, the account, the model, the effort, the names or the goal.
        view->activity = s.hasCursor ? activityOf(s.activity) : sync::Activity::Idle;
        if (s.hasStatus && s.driverDown) view->activity = sync::Activity::Down;
        view->activeAgents = s.activeAgents;
        view->credits.out = s.creditsOut;
        view->first = 0;
        auto& cache = entries_[s.id];
        if (cache.size() > s.entries.size()) cache.resize(s.entries.size());
        view->entries.reserve(s.entries.size());
        for (std::size_t i = 0; i < s.entries.size(); ++i) {
            auto& e = s.entries[i];
            if (i < cache.size() && cache[i] && cache[i]->closed) {
                view->entries.push_back(cache[i]);
                continue;
            }
            auto entry = std::make_shared<sync::SessionEntry>();
            entry->kind = kindOf(e.kind);
            entry->text = std::move(e.text);
            entry->closed = e.kind != 1 || e.sealed;
            entry->continues = e.continues;
            entry->peer = e.peer;
            entry->answer = e.kind == 2;    // v2's only notices here answer the person's own command
            if (i < cache.size()) cache[i] = entry; else cache.push_back(entry);
            view->entries.push_back(std::move(entry));
        }
        view->queue = std::move(s.queue);
        lengths_[s.id] = view->entries.size();
        // A prompt is held as sending until the state holds it: v2's ack comes before its transcript does.
        for (auto it = pending_.begin(); it != pending_.end();) {
            Pending& p = it->second;
            bool shown = false;
            if (p.acked && p.session == s.id) {
                for (std::size_t i = p.entriesAtSend; i < view->entries.size() && !shown; ++i)
                    shown = view->entries[i]->kind == nexus::EntryKind::Person && view->entries[i]->text == p.text;
                shown = shown || std::find(view->queue.begin(), view->queue.end(), p.text) != view->queue.end();
            }
            if (shown) {
                stats_.lastAckToShownMs = nowMs() - p.ackedAt;
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        sessions.push_back(std::move(view));
    }

    out->sessions = sync::Sessions(std::move(sessions));
    if (!haveAIs_ || aiNames_ != snap.ais) {
        std::vector<sync::ServerAI> ais;
        for (const auto& name : snap.ais) {
            sync::ServerAI ai;
            ai.name = name;     // no accounts and no readiness: v2's roster carries neither
            ais.push_back(std::move(ai));
        }
        aiNames_ = snap.ais;
        held_ = sync::Sessions();
        held_.setAIs(std::move(ais));
        haveAIs_ = true;
    }
    out->sessions.shareAIs(held_);
    // One past the highest action applied: the oldest still pending, or the next number.
    out->sessions.setNextAction(pending_.empty() ? nextNum_ : pending_.begin()->first);
    out->phase = ready ? sync::LinkPhase::Connected : sync::LinkPhase::Connecting;
    out->problem.clear();
    out->heardMsAgo = 0;        // v2's WindowSync does not track when the server was last heard
    out->loopback = true;
    out->refused = false;
    out->capabilitiesKnown = false;
    out->cut.clear();

    ++stats_.builds;
    stats_.lastBuildMs = nowMs() - began;
    stats_.worstBuildMs = std::max(stats_.worstBuildMs, stats_.lastBuildMs);
    stats_.totalBuildMs += stats_.lastBuildMs;
    return true;
}

} // namespace tracer
