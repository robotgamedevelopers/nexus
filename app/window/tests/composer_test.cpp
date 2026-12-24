// The prompt's texts (composer.h): v1.0.80's cases of holding and sending (tests/window/test_input.cpp
// enterHoldsAndEmptyEnterSendsExactlyTheText, commandEnterSendsTheHeldAndTheDraft; tests/model's restore_held).
#include "composer.h"

#include <cstdio>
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
    composer::hold_again(d, "sent");
    CHECK(d.held_text == "sent\n\nsince" && d.text == "typing");
    composer::hold_again(d, "");
    CHECK(d.held_text == "sent\n\nsince");
}

void clearing_clears_everything() {
    DraftState d;
    CHECK(!composer::clear(d));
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
    held_text_is_exactly_what_was_typed();
    quoted_text_goes_ahead_of_the_words();
    a_message_holds_32_kib();
    what_comes_back_is_held_first();
    clearing_clears_everything();
    a_bubble_stands_until_the_state_shows_it();
    if (failures == 0) std::printf("composer: 6 cases passed\n");
    return failures == 0 ? 0 : 1;
}
