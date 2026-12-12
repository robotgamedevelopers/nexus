#include "sync/actions.h"

#include <stdexcept>

#include "sync/codec.h"
#include "sync/wire.h"

namespace nexus::sync {

namespace {

bool isSecret(ActionKind kind) {
    return kind == ActionKind::SecretAnswer || kind == ActionKind::SecretCancel;
}

bool isSignIn(ActionKind kind) {
    return kind == ActionKind::SignInClaim || kind == ActionKind::SignInOpened || kind == ActionKind::SignInCallback ||
        kind == ActionKind::SignInCancel || kind == ActionKind::SignInCode;
}

// A diff: the number of its first action and the actions from there, one unbroken run (sync/codec.h).
std::string encode(std::uint64_t start, const std::vector<Action>& held, std::size_t from) {
    return codec::writeActionsTables(start, held, from);
}

const char* kindName(ActionKind kind) {
    switch (kind) {
        case ActionKind::Unknown: return "unknown";
        case ActionKind::Send: return "send";
        case ActionKind::Queue: return "queue";
        case ActionKind::Stop: return "stop";
        case ActionKind::Create: return "create";
        case ActionKind::Ensure: return "ensure";
        case ActionKind::SetAccount: return "set-account";
        case ActionKind::SetModel: return "set-model";
        case ActionKind::SetEffort: return "set-effort";
        case ActionKind::AddAccount: return "add-account";
        case ActionKind::RemoveAccount: return "remove-account";
        case ActionKind::AddAI: return "add-ai";
        case ActionKind::LinkAccount: return "link-account";
        case ActionKind::UnlinkAccount: return "unlink-account";
        case ActionKind::SetDefault: return "set-default";
        case ActionKind::SecretAnswer: return "secret-answer";
        case ActionKind::SecretCancel: return "secret-cancel";
        case ActionKind::SignInClaim: return "sign-in-claim";
        case ActionKind::SignInOpened: return "sign-in-opened";
        case ActionKind::SignOut: return "sign-out";
        case ActionKind::SignInCallback: return "sign-in-callback";
        case ActionKind::SignInCode: return "sign-in-code";
        case ActionKind::SignInCancel: return "sign-in-cancel";
        case ActionKind::ResolveLimit: return "resolve-limit";
        case ActionKind::Close: return "close";
        case ActionKind::View: return "view";
        case ActionKind::TakeQueue: return "take-queue";
        case ActionKind::TerminalCreate: return "terminal-create";
        case ActionKind::TerminalInput: return "terminal-input";
        case ActionKind::TerminalResize: return "terminal-resize";
        case ActionKind::TerminalClose: return "terminal-close";
        case ActionKind::Load: return "load";
    }
    return "unknown";
}

} // namespace

std::string describe(const Action& action) {
    std::string out = "action " + std::to_string(action.num) + " (" + kindName(action.kind);
    if (isSecret(action.kind)) {
        out += " for secret request " + std::to_string(action.request);
    } else if (isSignIn(action.kind)) {
        out += " for sign-in " + std::to_string(action.request);
    } else if (isTerminal(action.kind) && action.kind != ActionKind::TerminalCreate) {
        out += " for terminal " + std::to_string(action.terminal);  // never its input
    }
    return out + ")";
}

Actions::Actions() : held_(std::make_shared<const std::vector<Action>>()) {}

Actions::Actions(std::uint64_t next) : first_(next == 0 ? 1 : next), held_(std::make_shared<const std::vector<Action>>()) {}

std::uint64_t Actions::add(Action action) {
    auto held = std::make_shared<std::vector<Action>>(*held_);
    const std::uint64_t num = next();
    action.num = num;
    held->push_back(std::move(action));
    held_ = std::move(held);
    return num;
}

std::string Actions::diff_from(const Actions& existing) const {
    if (existing.next() > next())
        throw std::logic_error("Actions::diff_from: the state diffed from is ahead of this one (" +
            std::to_string(existing.next()) + " > " + std::to_string(next()) + ")");
    if (existing.next() == next())
        return std::string();
    if (existing.next() < first_)
        throw std::logic_error("Actions::diff_from: this state no longer holds actions " +
            std::to_string(existing.next()) + " to " + std::to_string(first_ - 1) + " that the state diffed from lacks");
    return encode(existing.next(), *held_, static_cast<std::size_t>(existing.next() - first_));
}

std::string Actions::init_diff() const {
    return held_->empty() ? std::string() : encode(first_, *held_, 0);
}

std::vector<Action> Actions::parse(const std::string& diff, int* unknown) {
    if (unknown != nullptr) {
        *unknown = 0;
    }
    if (diff.empty())
        return std::vector<Action>();
    int skipped = 0;
    std::vector<Action> out = codec::readActionsTables(diff, &skipped);
    if (unknown != nullptr) {
        *unknown = skipped;
    }
    return out;
}

void Actions::apply_string(const std::string& diff) {
    if (closed_ && *closed_) {
        throw BadDiff("the session is shutting down");
    }
    const std::vector<Action> actions = parse(diff);
    if (actions.empty())
        return;
    if (actions.front().num > next())
        throw BadDiff("actions diff starts at " + std::to_string(actions.front().num) + " but this state ends at " +
            std::to_string(next() - 1) + ": actions in between are missing");
    if (actions.back().num < next())
        return;
    auto held = std::make_shared<std::vector<Action>>(*held_);
    std::uint64_t want = next();
    for (const Action& a : actions) {
        if (a.num == want) {
            held->push_back(a);
            ++want;
        }
    }
    held_ = std::move(held);
}

bool Actions::operator==(const Actions& x) const {
    return first_ == x.first_ && (held_ == x.held_ || *held_ == *x.held_);
}

void Actions::subtract(const Actions* prefix) {
    const std::uint64_t upto = prefix->next();  // read before a subtraction of this state from itself changes it
    if (upto <= first_)
        return;
    if (upto >= next()) {
        first_ = next();
        held_ = std::make_shared<const std::vector<Action>>();
        return;
    }
    const auto drop = static_cast<std::ptrdiff_t>(upto - first_);
    held_ = std::make_shared<const std::vector<Action>>(held_->begin() + drop, held_->end());
    first_ = upto;
}

void ActionOutbox::retain(const Action& numbered) {
    if (numbered.num != first_ + held_.size())
        throw std::logic_error("ActionOutbox: non-consecutive action");
    held_.push_back(numbered);
}

void ActionOutbox::observe(const Sessions& durableState) {
    // Ignore old states, a missing counter (zero), or a claim past anything sent.
    const auto next = durableState.nextAction();
    if (next <= first_ || next - first_ > held_.size()) return;
    held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(next - first_));
    first_ = next;
}

std::vector<Action> Applier::apply(const std::vector<Action>& actions, std::string* refused) {
    std::vector<Action> fresh;
    if (actions.empty())
        return fresh;
    if (actions.front().num > applied_ + 1) {
        if (refused != nullptr)
            *refused = "actions " + std::to_string(actions.front().num) + " to " + std::to_string(actions.back().num) +
                " arrived after action " + std::to_string(applied_) + ": " +
                std::to_string(actions.front().num - applied_ - 1) + " in between are missing, so none were applied";
        return fresh;
    }
    for (const Action& a : actions) {
        if (a.num == applied_ + 1) {
            fresh.push_back(a);
            ++applied_;
        }
    }
    return fresh;
}

} // namespace nexus::sync
