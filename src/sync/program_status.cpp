#include "sync/program_status.h"

namespace nexus::sync {

using driver::BlockedKind;
using driver::StatusState;

ProgramStatus resolveStatus(Activity activity, const Credits& credits, const StatusFacts& facts, bool unseenDone) {
    if (credits.out) {
        return ProgramStatus{StatusState::Blocked, BlockedKind::Credits,
            credits.account.empty() ? std::string("Out of credits") : "Out of credits on " + credits.account,
            credits.resetAt};
    }
    if (facts.reported && facts.reported->state == StatusState::Blocked) return *facts.reported;
    if (activity == Activity::Down) {
        return ProgramStatus{StatusState::Blocked, facts.signedOut ? BlockedKind::Auth : BlockedKind::Error,
            facts.downWhy, 0};
    }
    const bool reportedWorking = facts.reported && facts.reported->state == StatusState::Working;
    if (activity == Activity::Busy || activity == Activity::Working || reportedWorking) {
        return ProgramStatus{StatusState::Working, BlockedKind::None, reportedWorking ? facts.reported->msg : std::string(), 0};
    }
    if (unseenDone) return ProgramStatus{StatusState::Done, BlockedKind::None, {}, 0};
    return ProgramStatus{};
}

std::string statusLine(const ProgramStatus& status) {
    std::string line(driver::statusStateName(status.state));
    if (status.state == StatusState::Blocked) line += " (" + std::string(driver::blockedKindName(status.kind)) + ")";
    if (!status.msg.empty()) line += ": " + status.msg;
    return line;
}

} // namespace nexus::sync
