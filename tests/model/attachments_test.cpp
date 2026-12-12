// Unit tests of the prompt's pending attachments (src/attachments.h): logic only, no threads, no clock. The model is
// models/PromptAttachments.tla; attachments_walk binds the code to it.

#include "attachments.h"

#include <cstdio>
#include <memory>
#include <string>

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::shared_ptr<const std::string> bytes(const char* text) { return std::make_shared<const std::string>(text); }

// Pastes list in paste order, loading, and each load flips its own attachment and nothing else.
void loadsFlipTheirOwn() {
    PromptAttachments a;
    const auto first = a.begin(1, "pasted.txt");
    const auto second = a.begin(1, "pasted-image.png");
    CHECK(first == 1 && second == 2);
    CHECK(a.of(1).size() == 2 && a.of(1)[0]->state == AttachmentState::Loading);
    CHECK(a.finish(second, bytes("png")));
    CHECK(a.of(1)[0]->state == AttachmentState::Loading && a.of(1)[1]->state == AttachmentState::Ready);
    CHECK(a.fail(first, "Could not read the clipboard."));
    CHECK(a.of(1)[0]->state == AttachmentState::Failed && a.of(1)[0]->error == "Could not read the clipboard.");
    // A load ends once: a second end is not heard.
    CHECK(!a.finish(first, bytes("late")) && !a.fail(second, "late"));
    CHECK(a.of(1)[1]->bytes && *a.of(1)[1]->bytes == "png");
}

// A send takes the tab's ready attachments in order; the loading and failed ones stay, in order, for the next message.
void sendCarriesUnreadyOver() {
    PromptAttachments a;
    const auto one = a.begin(1, "a.txt");
    const auto two = a.begin(1, "b.txt");
    const auto three = a.begin(1, "c.txt");
    const auto other = a.begin(2, "d.txt");
    CHECK(a.finish(one, bytes("1")) && a.finish(three, bytes("3")) && a.finish(other, bytes("4")));
    const auto sent = a.take(1);
    CHECK(sent.size() == 2 && sent[0].id == one && sent[1].id == three);
    CHECK(a.of(1).size() == 1 && a.of(1)[0]->id == two && a.of(1)[0]->state == AttachmentState::Loading);
    CHECK(a.of(2).size() == 1 && a.of(2)[0]->id == other);
    // The carried one finishes its load in the next message's strip, and goes with it.
    CHECK(a.finish(two, bytes("2")));
    const auto next = a.take(1);
    CHECK(next.size() == 1 && next[0].id == two && a.of(1).empty());
}

// A removed attachment's load ends unheard.
void removedLoadEndsUnheard() {
    PromptAttachments a;
    const auto id = a.begin(1, "pasted-image.png");
    CHECK(a.remove(id));
    CHECK(!a.finish(id, bytes("png")));
    CHECK(a.all().empty());
}

// The lock cancels the loads, keeps what is ready, refuses a paste, and drops a load that ends while locked.
void lockStagesNothing() {
    PromptAttachments a;
    const auto ready = a.begin(1, "a.txt");
    const auto loading = a.begin(1, "b.txt");
    CHECK(a.finish(ready, bytes("a")));
    CHECK(a.lock() == 1);
    CHECK(a.begin(1, "c.txt") == 0);
    CHECK(!a.finish(loading, bytes("b")));
    CHECK(a.of(1).size() == 1 && a.of(1)[0]->id == ready);
    a.unlock();
    CHECK(!a.finish(loading, bytes("b")));     // cancelled for good
    CHECK(a.begin(1, "c.txt") != 0);
}

// An upload that failed puts its attachments back in paste order, among one a send carried over.
void restoreKeepsPasteOrder() {
    PromptAttachments a;
    const auto one = a.begin(1, "a.txt");
    const auto two = a.begin(1, "b.txt");
    const auto three = a.begin(1, "c.txt");
    CHECK(a.finish(one, bytes("1")) && a.finish(three, bytes("3")));
    auto sent = a.take(1);
    a.restore(std::move(sent));
    const auto list = a.of(1);
    CHECK(list.size() == 3 && list[0]->id == one && list[1]->id == two && list[2]->id == three);
    CHECK(a.bytesHeld() == 2);
}

// The budget counts each load's reservation from its paste to its end, whatever became of its attachment, the ready
// ones, and what a send took until its upload ends; a paste that would go past it is listed failed at once.
void budgetCountsEveryByteHeld() {
    PromptAttachments a(6);
    const auto one = a.begin(1, "a.bin", 3, "over");
    const auto two = a.begin(1, "b.bin", 3, "over");
    CHECK(a.staged() == 6);
    const auto three = a.begin(1, "c.bin", 1, "over");
    CHECK(a.find(three)->state == AttachmentState::Failed && a.find(three)->error == "over");
    CHECK(a.staged() == 6);
    // A removed attachment's load still holds its bytes until it ends.
    CHECK(a.remove(one));
    CHECK(a.staged() == 6);
    CHECK(!a.finish(one, std::make_shared<const std::string>(3, 'x')));
    CHECK(a.staged() == 3);
    CHECK(a.finish(two, std::make_shared<const std::string>(2, 'x')));
    CHECK(a.staged() == 2);
    // A send's bytes count until its upload ends; restored, they count as ready again.
    auto sent = a.take(1);
    CHECK(sent.size() == 1 && a.staged() == 2);
    CHECK(a.begin(1, "d.bin", 5, "over") != 0 && a.all().back().state == AttachmentState::Failed);
    a.restore(std::move(sent));
    CHECK(a.staged() == 2);
    sent = a.take(1);
    a.uploaded(sent);
    CHECK(a.staged() == 0);
    // A load cancelled by the lock holds its reservation until it ends; release ends it with no result.
    const auto four = a.begin(1, "e.bin", 4, "over");
    a.lock();
    CHECK(a.staged() == 4);
    a.release(four);
    CHECK(a.staged() == 0);
}

}  // namespace

int main() {
    loadsFlipTheirOwn();
    sendCarriesUnreadyOver();
    removedLoadEndsUnheard();
    lockStagesNothing();
    restoreKeepsPasteOrder();
    budgetCountsEveryByteHeld();
    {
        PromptAttachments big;
        const auto a = big.begin(1, "a.bin", 1, "over");
        const auto b = big.begin(1, "b.bin", std::numeric_limits<std::size_t>::max() - 15, "over");
        CHECK(a != 0 && b != 0 && big.find(b)->state == AttachmentState::Loading);
        // Actual load larger than its initial 1-byte reservation pushes bytesHeld + reserved past SIZE_MAX.
        CHECK(big.finish(a, std::make_shared<const std::string>(20, 'x')));
        CHECK(big.staged() == std::numeric_limits<std::size_t>::max());
        const auto c = big.begin(1, "c.bin", 100, "over");
        CHECK(c != 0 && big.find(c)->state == AttachmentState::Failed && big.find(c)->error == "over");
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("attachments: all passed\n");
    return 0;
}
