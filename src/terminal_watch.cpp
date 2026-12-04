#include "terminal_watch.h"

#include <utility>

namespace nexus {

void takeForegroundWatch(const ForegroundSeen& shared, ForegroundSeen& seen) {
    if (shared.seq > seen.seq) {
        seen = shared;
    }
}

bool foregroundSettled(const ForegroundSeen& seen, int shell) {
    return seen.group == shell || seen.group < 0 || !seen.remote.empty();
}

bool foregroundNeedsArguments(const ForegroundSeen& seen, int group, int shell) {
    return seen.seq == 0 || group != seen.group || !foregroundSettled(seen, shell);
}

bool commitFrameForeground(ForegroundSeen& shared, ForegroundSeen& seen, int group, std::string remote) {
    const bool overlapped = shared.seq != seen.seq;
    const std::uint64_t next = (shared.seq > seen.seq ? shared.seq : seen.seq) + 1;
    seen = ForegroundSeen{next, group, std::move(remote)};
    shared = seen;
    return overlapped;
}

bool pollNeedsArguments(const ForegroundSeen& snapshot, int group, int shell) {
    return snapshot.seq == 0 || group != snapshot.group || !foregroundSettled(snapshot, shell);
}

PollCommit commitPollForeground(ForegroundSeen& shared, const ForegroundSeen& snapshot, int group, std::string remote) {
    if (shared.seq != snapshot.seq) {
        return PollCommit{false, true};
    }
    if (snapshot.seq != 0 && group == snapshot.group && remote == snapshot.remote) {
        return PollCommit{false, false};
    }
    shared = ForegroundSeen{snapshot.seq + 1, group, std::move(remote)};
    return PollCommit{true, false};
}

} // namespace nexus
