#include "terminal_book.h"

#include <algorithm>
#include <random>
#include <stdexcept>
#include <utility>

namespace nexus::app::terminals {
namespace {

std::uint32_t bounded(std::uint32_t value, std::uint32_t fallback, std::uint32_t most) {
    return value == 0 ? fallback : std::min(value, most);
}

}  // namespace

TerminalBook::TerminalBook(std::uint32_t epoch) : epoch_(epoch) {
    if (epoch == 0) throw std::logic_error("TerminalBook: epoch 0");
}

const TerminalBook::Entry* TerminalBook::find(TerminalId id) const {
    const auto it = terminals_.find(id);
    return it == terminals_.end() ? nullptr : &it->second;
}

void TerminalBook::drop_kept(std::size_t at, std::vector<TerminalId>& ends) {
    ends.push_back(kept_[at].id);
    terminals_.erase(kept_[at].id);
    kept_.erase(kept_.begin() + static_cast<std::ptrdiff_t>(at));
}

std::vector<TerminalId> TerminalBook::expire(std::uint64_t now_ms) {
    std::vector<TerminalId> ends;
    for (std::size_t i = 0; i < kept_.size();) {
        if (now_ms >= kept_[i].until_ms) drop_kept(i, ends);
        else ++i;
    }
    return ends;
}

TerminalOutcome TerminalBook::apply(TerminalAction& action, bool owner, std::uint64_t now_ms) {
    TerminalOutcome out;
    InputBytes input = std::move(action.input);
    action.input.clear();
    const auto refuse = [&](const char* why) {
        wipe(input);
        out.refused = why;
        return out;
    };
    if (!owner) return refuse(kNotOwner);
    if (action.kind == ActionKind::Create) {
        if (next_ == 0) return refuse(kRunFull);
        const TerminalId id = (TerminalId(epoch_) << 32) | next_++;
        Entry e;
        e.columns = bounded(action.columns, kDefaultTerminalColumns, kMaxTerminalColumns);
        e.rows = bounded(action.rows, kDefaultTerminalRows, kMaxTerminalRows);
        out.effect.kind = TerminalEffect::Kind::Spawn;
        out.effect.id = id;
        out.effect.columns = e.columns;
        out.effect.rows = e.rows;
        out.effect.opener = action.opener;
        out.effect.directory = action.directory;
        terminals_.emplace(id, std::move(e));
        return out;
    }
    if (action.kind == ActionKind::Reopen) {
        out.ends = expire(now_ms);
        if (kept_.empty()) return refuse(kNoneKept);
        Entry& newest = terminals_[kept_.back().id];
        newest.kept = false;
        newest.reopened_as = action.opener;
        kept_.pop_back();
        return out;
    }
    const auto it = terminals_.find(action.terminal);
    if (it == terminals_.end() || it->second.kept) {
        return refuse(action.terminal != 0 && epoch_of(action.terminal) != epoch_ ? kRestarted : kNoTerminal);
    }
    Entry& e = it->second;
    out.effect.id = action.terminal;
    switch (action.kind) {
        case ActionKind::Create:
        case ActionKind::Reopen:
            break;  // above
        case ActionKind::Input:
            if (e.state != State::Running) {
                return refuse(kShellEnded);
            }
            if (input.size() > kMaxTerminalInput) {
                return refuse(kInputTooLong);
            }
            if (!input.empty()) {
                out.effect.kind = TerminalEffect::Kind::Write;
                out.effect.input = std::move(input);
            }
            return out;
        case ActionKind::Resize:
            e.columns = bounded(action.columns, e.columns, kMaxTerminalColumns);
            e.rows = bounded(action.rows, e.rows, kMaxTerminalRows);
            out.effect.kind = TerminalEffect::Kind::Resize;
            out.effect.columns = e.columns;
            out.effect.rows = e.rows;
            return out;
        case ActionKind::Close:
            if (e.state == State::Running && action.keep_seconds > 0 && action.keep_most > 0) {
                e.kept = true;
                kept_.push_back({action.terminal, now_ms + std::uint64_t{action.keep_seconds} * 1000u});
                while (kept_.size() > action.keep_most) drop_kept(0, out.ends);
                return out;
            }
            out.effect.kind = TerminalEffect::Kind::Close;
            terminals_.erase(it);
            return out;
    }
    return refuse(kNoTerminal);
}

bool TerminalBook::ended(TerminalId id, std::string how) {
    const auto it = terminals_.find(id);
    if (it == terminals_.end() || it->second.state == State::Ended) return false;
    if (it->second.kept) {
        std::vector<TerminalId> ends;
        for (std::size_t i = 0; i < kept_.size(); ++i) {
            if (kept_[i].id == id) return drop_kept(i, ends), true;
        }
    }
    it->second.state = State::Ended;
    it->second.ended = how.empty() ? std::string("exit 0") : std::move(how);
    return false;
}

std::string ended_code(bool signaled, int code) {
    return (signaled ? "signal " : "exit ") + std::to_string(code);
}

std::uint32_t new_epoch() {
    std::random_device random;
    std::uint32_t epoch = 0;
    while (epoch == 0) epoch = static_cast<std::uint32_t>(random());
    return epoch;
}

}  // namespace nexus::app::terminals
