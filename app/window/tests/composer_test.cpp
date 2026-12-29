// The prompt's texts (composer.h): v1.0.80's cases of holding and sending (tests/window/test_input.cpp
// enterHoldsAndEmptyEnterSendsExactlyTheText, commandEnterSendsTheHeldAndTheDraft; tests/model's restore_held).
#include "composer.h"
#include "sent_pictures.h"

#include <cstdio>
#include <memory>
#include <string>

using namespace nexus::app::window;

static int failures = 0;
#define CHECK(what) \
    do { \
        if (!(what)) { \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #what); \
            ++failures; \
        } \
    } while (false)

namespace {

// v1's View::keepSentPicture, forgetSending and checkImage.
void sent_pictures_are_the_newest() {
    const auto bytes = std::make_shared<const std::string>("bytes");
    SentPictures held;
    // Forty messages of one image each: on its way by its marker, then placed at its path, then settled.
    std::string on_its_way;
    const auto sending = [&](std::uint64_t, const std::string& line) { return line == on_its_way; };
    for (int i = 0; i < 40; ++i) {
        on_its_way = "[" + std::to_string(i) + "]";
        held.keep(7, on_its_way, bytes, 4, 3, true);
        held.settle(sending);
        CHECK(held.find(7, on_its_way) != nullptr);
        held.keep(7, "incoming/" + std::to_string(i), bytes, 4, 3);
        on_its_way.clear();
        held.settle(sending);
    }
    // The last message had two of the 32 while its file was placed; its marker's is free again (as v1).
    CHECK(held.size() == SentPictures::kMost - 1 && SentPictures::kMost == 32);
    CHECK(held.find(7, "[39]") == nullptr && held.find(7, "incoming/39") != nullptr);
    CHECK(held.find(7, "incoming/9") != nullptr && held.find(7, "incoming/8") == nullptr);
    CHECK(held.find(8, "incoming/39") == nullptr);
    // One whose send ended without a place leaves nothing.
    held.keep(8, "[lost]", bytes, 4, 3, true);
    held.settle(sending);
    CHECK(held.find(8, "[lost]") == nullptr);
    // v1's bounds: 8192 a side, 32 Mi pixels, 10 MiB.
    SentPictures bounds;
    bounds.keep(1, "side", bytes, 8193, 1);
    bounds.keep(1, "none", bytes, 0, 5);
    bounds.keep(1, "area", bytes, 8192, 4097);
    bounds.keep(1, "bytes", std::make_shared<const std::string>(10 * 1024 * 1024 + 1, 'x'), 4, 3);
    CHECK(bounds.size() == 0);
    bounds.keep(1, "most", bytes, 8192, 4096);
    CHECK(bounds.size() == 1);
}

void held_text_is_exactly_what_was_typed() {
    DraftState d;
    d.text = "  one\ntwo ";
    CHECK(composer::hold(d) && d.held_text == "  one\ntwo " && d.text.empty() && d.caret == 0);
    d.text = " \n\t";
    CHECK(!composer::hold(d) && d.text == " \n\t");
    d.text = "three";
    CHECK(composer::hold(d) && d.held_text == "  one\ntwo \n\nthree");
    d.text = "last";
    CHECK(composer::take(d) == "  one\ntwo \n\nthree\n\nlast" && d.text.empty() && d.held_text.empty());
    CHECK(composer::take(d).empty());
}

void quoted_text_goes_ahead_of_the_words() {
    DraftState d;
    d.quoted_text_blocks = {"a\n\nb\n", "c"};
    d.text = "why?";
    CHECK(composer::body(d) == "> a\n>\n> b\n\n> c\n\nwhy?");
    CHECK(composer::hold(d) && d.held_text == "> a\n>\n> b\n\n> c\n\nwhy?" && d.quoted_text_blocks.empty());
}

void a_message_holds_32_kib() {
    DraftState d;
    d.held_text.assign(kPromptBytes - 5, 'a');
    d.text = "abc";
    CHECK(!composer::over_limit(d));    // the join is two bytes of it
    d.text = "abcd";
    CHECK(composer::over_limit(d));
    d.text = "    ";
    CHECK(!composer::over_limit(d));
}

void what_comes_back_is_held_first() {
    DraftState d;
    d.held_text = "since";
    d.text = "typing";
    composer::hold_again(d, 4, "sent");
    CHECK(d.held_text == "sent\n\nsince" && d.text == "typing");
    composer::hold_again(d, 5, "");
    CHECK(d.held_text == "sent\n\nsince");
    // Two that come back stand in the order they were sent, ahead of what was held since, and after a release anew.
    composer::hold_again(d, 8, "sent after");
    CHECK(d.returned.size() == 2);
    CHECK(d.held_text == "sent\n\nsent after\n\nsince");
    d.text.clear();
    CHECK(composer::take(d) == "sent\n\nsent after\n\nsince" && d.returned.empty());
    // They need not come back in that order: an upload can fail before the server refuses what was sent ahead of it.
    d = DraftState{};
    const auto image = [](const char* path) { return std::vector<QuotedImageRef>{{path, "", "", {1}, {}}}; };
    d.held_text = "since";
    d.quoted_images = image("since");
    composer::hold_again(d, composer::pressed_after(2), "b", image("b"));
    composer::hold_again(d, composer::pressed_after(2) + 4, "", image("d"));
    composer::hold_again(d, composer::order_of_command(4), "c", image("c"));
    composer::hold_again(d, composer::order_of_command(2), "a", image("a"));
    CHECK(d.held_text == "a\n\nb\n\nc\n\nsince");
    std::string images;
    for (const auto& i : d.quoted_images) images += i.path + " ";
    CHECK(images == "a b c d since ");
    auto fewer = d;
    for (int i = 0; i < 2; ++i) composer::remove_newest_image(fewer);     // since, then d
    fewer.quoted_images.push_back(image("s")[0]);
    composer::hold_again(fewer, 100, "", image("e"));
    CHECK(fewer.returned.size() == 4 && fewer.quoted_images.size() == 5 && fewer.quoted_images[3].path == "e");
    CHECK(composer::take_images(d).size() == 5 && d.returned.size() == 3);
    composer::hold_again(d, composer::order_of_command(1), "z", image("z"));
    CHECK(d.held_text == "z\n\na\n\nb\n\nc\n\nsince" && d.quoted_images.size() == 1);
}

void a_message_with_files_comes_back_as_it_was_written() {
    SentPrompts sent;
    for (std::uint64_t id : {1, 2}) {
        SentPrompt prompt{id, 7, "[a.png (1 bytes) #1]\nlook"};
        prompt.typed = "look";
        prompt.images.push_back({"a.png", "", "", {1}, {}});
        sent.sent(std::move(prompt));
    }
    sent.sent({3, 7, "/model x", std::size_t{0}});
    DraftState d;
    d.quoted_images.push_back({"since.png", "", "", {2}, {}});
    composer::take_back(d, *sent.answered(1, false));
    CHECK(d.held_text == "look" && d.quoted_images.size() == 2 && d.quoted_images[0].path == "a.png");
    CHECK(sent.answered(2, true) && sent.all().front().images.empty() && sent.bubbles(7).size() == 1);
    d.text = "typed since";
    auto command = *sent.answered(3, false);
    composer::take_back(d, command);
    CHECK(d.text == "typed since" && d.held_text == "look");
    d.text.clear();
    composer::take_back(d, command);
    CHECK(d.text == "/model x" && d.caret == 8);
}

void clearing_clears_everything() {
    DraftState d;
    CHECK(!composer::clear(d));
    // A file that is loading or failed goes with no message, and is the person's until he clears it.
    {
        DraftState waits;
        const auto chip = [&](const char* name, QuotedFileState state) {
            QuotedImageRef image;
            image.path = name;
            image.file_state = state;
            waits.quoted_images.push_back(image);
        };
        chip("a", QuotedFileState::Loading);
        CHECK(!composer::holds(waits) && composer::unsent(waits) && composer::take_images(waits).empty());
        chip("b", QuotedFileState::Ready);
        chip("c", QuotedFileState::Failed);
        chip("d", QuotedFileState::Ready);
        waits.returned = {{3, 0, 2}, {5, 0, 1}};
        CHECK(composer::holds(waits));
        const auto taken = composer::take_images(waits);
        CHECK(taken.size() == 2 && taken[0].path == "b" && taken[1].path == "d");
        CHECK(waits.quoted_images.size() == 2 && waits.quoted_images[0].path == "a" && waits.quoted_images[1].path == "c");
        CHECK(waits.returned.size() == 2 && waits.returned[0].images == 1 && waits.returned[1].images == 1);
    }
    d.quoted_images.push_back({});
    CHECK(composer::holds(d) && composer::clear(d) && d.quoted_images.empty());
    d.held_text = "x";
    CHECK(composer::clear(d) && d.held_text.empty());
}

void a_bubble_stands_until_the_state_shows_it() {
    SentPrompts sent;
    sent.sent({1, 7, "one", std::nullopt, false});
    sent.sent({2, 7, "/info", std::size_t{0}, false});
    sent.sent({3, 8, "other", std::nullopt, false});
    sent.sent({4, 7, "four", std::nullopt, false});
    CHECK((sent.bubbles(7) == std::vector<std::string>{"one", "four"}));
    CHECK(sent.answered(1, true).has_value() && sent.bubbles(7).size() == 2);
    CHECK(!sent.answered(1, true).has_value());     // one answer
    sent.settle(7, {1, 4});
    CHECK(sent.bubbles(7).size() == 2);
    sent.settle(8, {});
    CHECK(sent.bubbles(7).size() == 2 && sent.bubbles(8).size() == 1);      // not answered: it stays
    sent.settle(7, {4});
    CHECK((sent.bubbles(7) == std::vector<std::string>{"four"}));
    const auto refused = sent.answered(4, false);
    CHECK(refused && refused->text == "four" && sent.bubbles(7).empty());
    CHECK(sent.answered(2, true) && sent.unanswered().size() == 1);
}

}  // namespace

int main() {
    sent_pictures_are_the_newest();
    held_text_is_exactly_what_was_typed();
    quoted_text_goes_ahead_of_the_words();
    a_message_holds_32_kib();
    what_comes_back_is_held_first();
    a_message_with_files_comes_back_as_it_was_written();
    clearing_clears_everything();
    a_bubble_stands_until_the_state_shows_it();
    if (failures == 0) std::printf("composer: 7 cases passed\n");
    return failures == 0 ? 0 : 1;
}
