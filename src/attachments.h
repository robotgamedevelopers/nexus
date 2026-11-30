#pragma once

// The prompt's pending attachments (models/PromptAttachments.tla): what the person pasted that becomes a file (a large
// text, an image, a clipboard file) waits in a strip above the prompt's text, in paste order, each loading, ready or
// failed. The text the person types stays below it and is never touched: a load that ends flips its attachment's state
// and nothing else, so there is no caret to keep and no placeholder to replace.
//
// A paste returns at once: begin() lists the attachment as loading, and the read, conversion and checks run off the
// frame thread (FrameHost::loadAttachment); the result comes back through finish() or fail(). A send (take) partitions
// a tab's list: the ready attachments go with the message, in order; the loading and failed ones stay, in order, and
// become part of the next message (a loading one finishes its load there). A failed one stays, showing why, until the
// person removes it. Nothing is staged while the window is locked: lock() cancels every load in flight (its result is
// dropped when it comes), keeps what is ready (as the draft is kept), and begin() and finish() are refused until
// unlock().
//
// The bytes staged are bounded from the start (budget): every paste reserves the most its load can bring as it is
// listed, and one that would take what is reserved and held past the budget is listed failed at once, never read. A
// reservation is held by the load, not the attachment: it ends when the load ends (finish, fail or release), whatever
// became of the attachment meanwhile, because the load's bytes are in memory until then. What is held counts the
// ready attachments, the reservations of every load not yet ended, and the attachments a send took that are still
// uploading (until restore or uploaded).
//
// No threads and no clock: the frame thread calls every member. The walk tests/model/attachments_walk.cpp binds it to
// the model by a trace.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nexus {

enum class AttachmentState : std::uint8_t { Loading, Ready, Failed };

struct Attachment {
    std::uint64_t id = 0;                       // from 1, in paste order across every tab
    std::size_t tab = 0;                        // the Tab::id it was pasted into
    std::string name;                           // the file's name: pasted.txt, pasted-image.png or the clipboard file's
    AttachmentState state = AttachmentState::Loading;
    std::shared_ptr<const std::string> bytes;   // while ready
    std::string error;                          // while failed: what went wrong and what to do
};

class PromptAttachments {
public:
    explicit PromptAttachments(std::size_t budget = std::numeric_limits<std::size_t>::max()) : budget_(budget) {}

    // A paste into `tab`: a loading attachment at the end of its list, reserving `reserve` bytes for its load, and its
    // id; 0 while locked (nothing listed). One whose reservation would take staged() past the budget is listed failed
    // at once, with `overBudget` as its error, and reserves nothing: its load never runs.
    std::uint64_t begin(std::size_t tab, std::string name, std::size_t reserve = 0, std::string overBudget = {});
    // A load's end: the loading attachment `id` becomes ready with `bytes`, or failed with `why`. False, and nothing
    // changes, when `id` is not listed as loading (removed, cancelled by the lock, or already ended) or while locked.
    // Either way the load's reservation ends.
    bool finish(std::uint64_t id, std::shared_ptr<const std::string> bytes);
    bool fail(std::uint64_t id, std::string why);
    // A load ended with no result to give (its attachment gone, or the window locked): its reservation ends.
    void release(std::uint64_t id) { reserved_.erase(id); }
    // An upload's end: what a send took no longer held, sent (uploaded) or listed again (restore).
    void uploaded(const std::vector<Attachment>& sent);
    // The person removes an attachment, in any state; a load still running for it ends unheard.
    bool remove(std::uint64_t id);
    // A send from `tab`: its ready attachments taken, in order; its loading and failed ones stay, in order.
    std::vector<Attachment> take(std::size_t tab);
    // A send that did not reach the server (its upload failed): the attachments it took listed again among those
    // left, in paste order (by id), unless one has since been removed; while locked they are listed too, as ready ones
    // are kept through a lock.
    void restore(std::vector<Attachment> sent);
    // The lock: every loading attachment cancelled; the count cancelled.
    std::size_t lock();
    void unlock() { locked_ = false; }
    bool locked() const { return locked_; }
    // Attachments of tabs no longer in the window dropped (`present` says which tab ids are).
    template <typename Present> std::size_t dropTabsNotIn(Present present) {
        const auto before = list_.size();
        std::erase_if(list_, [&](const Attachment& a) { return !present(a.tab); });
        return before - list_.size();
    }

    // `tab`'s attachments in paste order.
    std::vector<const Attachment*> of(std::size_t tab) const;
    bool readyIn(std::size_t tab) const;
    // The bytes every ready attachment holds, across tabs.
    std::size_t bytesHeld() const;
    // What the budget counts: the ready attachments, every load's reservation, and what is uploading.
    std::size_t staged() const;
    bool isLoading(std::uint64_t id) const;
    const std::vector<Attachment>& all() const { return list_; }
    const Attachment* find(std::uint64_t id) const;

private:
    std::size_t budget_;
    std::map<std::uint64_t, std::size_t> reserved_;     // each load not yet ended, by id: the most it can bring
    std::size_t uploading_ = 0;                         // the bytes a send took, until its upload ends
    std::vector<Attachment> list_;
    std::uint64_t next_ = 1;
    bool locked_ = false;
};

}  // namespace nexus
