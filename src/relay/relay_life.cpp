#include "relay/relay_life.h"

#include <algorithm>
#include <utility>

namespace nexus::relay {

std::uint64_t RelayLife::send(const sync::Action& action) {
    if (stopped_) {
        if (!failure_.empty()) client_.ended("Action not sent. " + failure_);
        return 0;
    }
    Out o;
    o.action = true;
    o.number = ++sent_;
    o.bytes = client_.send(action);
    out_.push_back(std::move(o));
    return sent_;
}

void RelayLife::history(sync::SessionId id, std::uint64_t epoch, std::uint64_t before) {
    if (stopped_) return;
    Out o;
    o.bytes = client_.history(id, epoch, before);
    out_.push_back(std::move(o));
}

void RelayLife::archived(const std::string& ai, sync::SessionId before) {
    if (stopped_) {
        answered_.push_back(ArchivedPage{ai, before, {}, true,
            failure_.empty() ? "the window is closing" : failure_});
        return;
    }
    Out o;
    o.ask = true;
    o.bytes = client_.archived(ai, before);
    out_.push_back(std::move(o));
    asks_.emplace_back(ai, before);
}

std::vector<ArchivedPage> RelayLife::takeArchived() {
    for (auto& page : client_.takeArchived()) {
        if (!asks_.empty()) {
            asks_.pop_front();
            if (asksWritten_ > 0) --asksWritten_;
        }
        answered_.push_back(std::move(page));
    }
    return std::exchange(answered_, {});
}

bool RelayLife::poll(LinkState* out) {
    const bool shown = client_.poll(out);
    if (!shown && !changed_) return false;
    if (!shown) {
        // Only what this end holds moved: the rest of the state is the latest the client showed.
        LinkState latest;
        client_.peek(&latest);
        *out = std::move(latest);
    }
    // The window's next action the server has not applied, in the window's numbers (the relay's state has it in its
    // link's), where the state's format has one at all.
    if (out->sessions.nextAction() != 0) out->sessions.setNextAction(acked_ + 1);
    out->cut = std::move(untold_);
    untold_.clear();
    changed_ = false;
    return true;
}

void RelayLife::stop() {
    failure_.clear();
    discardPending("the window is closing");
}

void RelayLife::discardPending(const std::string& why) {
    stopped_ = true;
    for (auto& [ai, before] : asks_)
        answered_.push_back(ArchivedPage{ai, before, {}, true, why});
    asks_.clear();
    asksWritten_ = 0;
    for (Out& o : out_) wipe(&o.bytes);
    out_.clear();
    helloOwed_ = false;
}

RelayLife::Phase RelayLife::phase() const {
    if (!failure_.empty()) return Phase::Failed;
    if (stopped_) return Phase::Stopped;
    if (!live_) return Phase::Waiting;
    return client_.helloRead() ? Phase::Running : Phase::Hello;
}

bool RelayLife::mayStart(LifeMs now) const {
    return !stopped_ && !live_ && now >= dueAt_;
}

LifeMs RelayLife::waitMs(LifeMs now) const {
    if (stopped_ || live_) return kLastBackoffMs;
    return now >= dueAt_ ? 0 : dueAt_ - now;
}

LifeMs RelayLife::leftMs(LifeMs now) const {
    return phase() == Phase::Waiting ? waitMs(now) : 0;
}

bool RelayLife::started(LifeMs now) {
    if (!mayStart(now)) return false;
    live_ = true;
    ++relays_;
    startedAt_ = now;
    base_ = written_;
    // The new relay's link numbers its actions from 1: the first written to it is the window's base + 1.
    client_.open();
    helloOwed_ = true;
    return true;
}

bool RelayLife::wantsWrite() const {
    if (!live_ || stopped_) return false;
    if (helloOwed_) return true;
    // Nothing but the window's Hello goes to a relay whose own Hello is not yet read and found this build's
    // (models/RelayLife.tla: Write requires "running", HeldUntilHello): a missing relay (wsl.exe running a shell's
    // "not found") or another build's would take the actions and the secrets in them with it, cut. They wait, in
    // order, and go once the Hello is read; a relay that ends before it cuts nothing, and says why.
    return client_.helloRead() && !out_.empty();
}

bool RelayLife::take(std::string* bytes) {
    if (!wantsWrite()) return false;
    if (helloOwed_) {
        helloOwed_ = false;
        *bytes = helloFrame();
        return true;
    }
    Out o = std::move(out_.front());
    out_.pop_front();
    if (o.action) written_ = o.number;
    if (o.ask) ++asksWritten_;
    *bytes = std::move(o.bytes);
    return true;
}

bool RelayLife::feed(const char* data, std::size_t size, std::string* why) {
    if (!live_ || stopped_) return true;
    const bool ok = client_.feed(data, size, why);
    const std::uint64_t next = client_.nextAction();
    if (next != 0) {
        // The server applied the relay's actions before `next`: the window's up to base + next - 1, never past what
        // was written to it (a relay that says more is not believed beyond it).
        const std::uint64_t applied = std::min(base_ + next - 1, written_);
        if (applied > acked_) {
            acked_ = applied;
            changed_ = true;
        }
    }
    return ok;
}

void RelayLife::ended(const std::string& why, LifeMs now, bool retry) {
    if (!live_) return;
    live_ = false;
    helloOwed_ = false;
    if (stopped_) return;
    // Without a retry the entire unwritten suffix is lost too. Keep written_ truthful.
    const auto lastCut = retry ? written_ : sent_;
    for (std::uint64_t n = std::max(base_, acked_) + 1; n <= lastCut; ++n) {
        cut_.push_back(n);
        untold_.push_back(n);
    }
    std::string problem = why;
    if (!retry && why.empty()) problem = "Cannot confirm wsl.exe exited. Restart this window to reconnect";
    const std::size_t lost = written_ > std::max(base_, acked_) ? written_ - std::max(base_, acked_) : 0;
    if (lost > 0) {
        problem += "; " + std::to_string(lost) + (lost == 1 ? " action" : " actions") +
            " the server had not acknowledged went with it, not sent again";
    }
    if (!retry) {
        if (sent_ > written_) problem += ". Queued actions were not sent";
        failure_ = problem;
    }
    client_.ended(problem);
    changed_ = true;
    // Deliver completed replies first. Fail all remaining asks on terminal failure, or just
    // those already written if the unsent asks can wait for another relay.
    for (auto pages = client_.takeArchived(); auto& page : pages) {
        if (!asks_.empty()) asks_.pop_front();
        if (asksWritten_ > 0) --asksWritten_;
        answered_.push_back(std::move(page));
    }
    if (!retry) {
        discardPending(failure_);
        return;
    }
    for (; asksWritten_ > 0; --asksWritten_) {
        answered_.push_back(ArchivedPage{asks_.front().first, asks_.front().second, {}, true,
                                         "the link to the server ended before it answered: " + why});
        asks_.pop_front();
    }
    const LifeMs wait = now - startedAt_ >= kRanWellMs ? kFirstBackoffMs : backoff_;
    dueAt_ = now + wait;
    backoff_ = std::min(wait * 2, kLastBackoffMs);
}

} // namespace nexus::relay
