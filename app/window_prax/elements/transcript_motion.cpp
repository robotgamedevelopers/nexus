// The transcript's moving part, as far as the column needs one: it follows the newest entry, and each session keeps its
// place while another shows (v1.0.80 src/view.cpp keepScroll, leaveTranscript). Piece W2 replaces this file.
#include "transcript_motion.h"

#include <cstdint>
#include <map>

namespace nexus::app::window_prax {

namespace {

class PlainMotion final : public TranscriptMotion {
public:
    bool read(Reader&, const JsonValue*, const std::string&) override { return true; }
    void commit() override {}

    TranscriptPlace place(Frame& f, const TranscriptColumn& column, PrLayoutNode scroller, float) override {
        scroller_ = scroller;
        const std::uint64_t session = column.session();
        PrLayoutScrollInfo info{};
        const bool laid = prLayoutNodeScrollInfo(f.tree, scroller, &info) && info.scrollContainer;
        if (session == shown_ && !moved_) {
            if (laid && info.offset.y.raw < info.range.bottom.raw) {
                offsets_[session] = prLayoutUnitToPx(info.offset.y);
            } else {
                offsets_.erase(session);
            }
        }
        const bool came = session != shown_ || moved_;
        shown_ = session;
        if (f.serial != moved_serial_) moved_ = false;
        const auto kept = offsets_.find(session);
        if (kept == offsets_.end()) {
            // Past the end, which layout clamps to the end of the content this round makes; prUiFollowEnd reads the
            // last layout, which was another session's.
            if (came) prLayoutNodeSetScroll(f.tree, scroller, PrLayoutVec{prLayoutUnitFromPx(0), PrLayoutUnit{INT32_MAX}});
            prUiFollowEnd(f.ui, scroller);
            return {};
        }
        if (came) {
            prLayoutNodeSetScroll(f.tree, scroller, PrLayoutVec{prLayoutUnitFromPx(0), prLayoutUnitFromPx(kept->second)});
        }
        return {false, kept->second};
    }

    std::optional<float> scrolled(std::uint64_t session) const override {
        const auto kept = offsets_.find(session);
        return kept == offsets_.end() ? std::nullopt : std::optional<float>(kept->second);
    }

    void stand(std::uint64_t session, std::optional<float> offset) override {
        if (offset) {
            offsets_[session] = *offset;
        } else {
            offsets_.erase(session);
        }
        if (session == shown_) moved_ = true;
    }

private:
    std::map<std::uint64_t, float> offsets_;   // of the sessions scrolled up
    std::uint64_t shown_ = 0;
    PrLayoutNode scroller_ = kPrLayoutNodeNone;
    bool moved_ = false;
    std::uint64_t moved_serial_ = 0;
};

}  // namespace

std::unique_ptr<TranscriptMotion> make_transcript_motion() { return std::make_unique<PlainMotion>(); }

}  // namespace nexus::app::window_prax
