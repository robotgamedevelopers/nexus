#include "draft_edit.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

using namespace nexus::app::window::draft_edit;

void check(bool passed, const char* message) {
    if (passed) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void test_cluster(std::string_view cluster) {
    std::string text = "a";
    text += cluster;
    const std::size_t after = text.size();
    text += "z";
    check(next_boundary(text, 1) == after, "forward cluster boundary");
    for (std::size_t i = 1; i < after; ++i) {
        check(boundary(text, i) == 1, "interior byte snaps to cluster start");
    }
    std::size_t caret = after;
    std::size_t anchor = caret;
    move(text, caret, anchor, false, true, false);
    check(caret == 1 && anchor == after, "selection extends one cluster");
    erase(text, caret, anchor, true);
    check(text == "az" && caret == 1 && anchor == 1, "selection erases one cluster");

    text.insert(1, cluster);
    erase(text, caret, anchor, true);
    check(text == "az" && caret == 1 && anchor == 1, "forward delete erases one cluster");
    text.insert(1, cluster);
    caret = anchor = after;
    erase(text, caret, anchor, false);
    check(text == "az" && caret == 1 && anchor == 1, "backspace erases one cluster");
}

int main() {
    test_cluster("\r\n");
    test_cluster(u8"e\u0301");
    test_cluster(u8"👩🏽‍💻");
    test_cluster(u8"🇺🇸");
    test_cluster(u8"1\ufe0f\u20e3");
    test_cluster(u8"\u1100\u1161\u11a8");
    test_cluster(u8"\u0915\u094d\u0937");
    test_cluster(u8"\u0600\u0627");
    test_cluster(u8"\u0915\u093e");

    const std::string flags = u8"🇦🇧🇨🇩🇪";
    check(boundary(flags, 12) == 8 && next_boundary(flags, 12) == 16, "regional indicator parity");
    check(next_boundary(flags, 16) == 20, "trailing regional indicator");
    const std::string mixed = u8"字字字e\u0301字";
    check(boundary(mixed, 12) == 12 && boundary(mixed, 11) == 9, "CJK and combining marks");

    const std::string malformed = "\x80\xe2" "a\xc0\xaf";
    for (std::size_t i = 0; i < malformed.size(); ++i) {
        check(next_boundary(malformed, i) == i + 1, "malformed UTF-8 preserves individual bytes");
    }
    check(boundary(malformed, 1000) == malformed.size(), "out-of-range persisted offset");

    std::string splice = "\rX\n";
    std::size_t caret = 2;
    std::size_t anchor = 1;
    erase(splice, caret, anchor, false);
    check(splice == "\r\n" && caret == 2 && anchor == 2, "deletion joins a CRLF safely");
    splice = u8"\u0301";
    caret = anchor = 0;
    replace_selection(splice, caret, anchor, "e");
    check(splice == u8"e\u0301" && caret == 3 && anchor == 3, "insert joins an existing combining mark");
}
