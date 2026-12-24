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

TerminalOutcome TerminalBook::apply(TerminalAction& action, bool owner) {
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
    const auto it = terminals_.find(action.terminal);
    if (it == terminals_.end()) {
        return refuse(action.terminal != 0 && epoch_of(action.terminal) != epoch_ ? kRestarted : kNoTerminal);
    }
    Entry& e = it->second;
    out.effect.id = action.terminal;
    switch (action.kind) {
        case ActionKind::Create:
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
            out.effect.kind = TerminalEffect::Kind::Close;
            terminals_.erase(it);
            return out;
    }
    return refuse(kNoTerminal);
}

void TerminalBook::ended(TerminalId id, std::string how) {
    const auto it = terminals_.find(id);
    if (it == terminals_.end() || it->second.state == State::Ended) return;
    it->second.state = State::Ended;
    it->second.ended = how.empty() ? std::string("exit 0") : std::move(how);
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
