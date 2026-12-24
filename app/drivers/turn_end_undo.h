#pragma once

// Row 3.8 (after-commit), DRV-4: a turn's end (Done, Error) is applied to the session in memory, then committed; if
// the commit fails, memory goes back to what the store still holds (the turn open), so the window and the bus are
// never told of a closed turn the store does not have. Taken after the turn's redactor is flushed (the text the driver
// sent is kept either way) and before the end changes anything; a turn's end only appends to the transcript, so the
// transcript is not copied: it is cut back to its length.

#include "adapters.h"
#include "sessions.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

class TurnEndUndo {
public:
    TurnEndUndo(SessionSnapshot& snap, const HarnessAdapter& adapter)
        : transcript_size_(snap.transcript.size()), adapter_(adapter.snapshot_turn_context()) {
        std::vector<SessionSnapshot::TranscriptItem> transcript = std::move(snap.transcript);
        snap.transcript.clear();
        snap_ = snap;
        snap.transcript = std::move(transcript);
    }

    void restore(SessionSnapshot& snap, HarnessAdapter& adapter) {
        std::vector<SessionSnapshot::TranscriptItem> transcript = std::move(snap.transcript);
        transcript.resize(transcript_size_);
        snap = std::move(snap_);
        snap.transcript = std::move(transcript);
        adapter.undo_turn_end(adapter_);
    }

private:
    SessionSnapshot snap_;
    std::size_t transcript_size_;
    HarnessAdapter::TurnContextSnapshot adapter_;
};

}  // namespace nexus::app::drivers
