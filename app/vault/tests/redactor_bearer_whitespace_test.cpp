// Audit r1 (redaction): "Bearer" followed by several blanks or a tab must be redacted in one shot and in a stream
// whose read ends after the token (the holdback used to recognise exactly one space).
#include "check.h"
#include "nexus/vault/redactor.h"

#include <string>

using namespace nexus::app::vault;

namespace {

bool contains(std::string_view h, std::string_view n) { return h.find(n) != std::string_view::npos; }

} // namespace

int main() {
    Redactor red;
    for (const std::string sep : {" ", "  ", "\t", " \t ", "    "}) {
        for (const std::string scheme : {"Bearer", "basic"}) {
            const std::string line = "Authorization: " + scheme + sep + "SYNTHopaqueTOKEN123";
            CHECK(!contains(red.scrub(line + "\n"), "SYNTHopaque"));
            for (std::size_t cut = 0; cut <= line.size(); ++cut) {
                StreamRedactor s(red);
                std::string out = s.feed(std::string_view(line).substr(0, cut));
                out += s.feed(std::string_view(line).substr(cut));
                out += s.feed("\n");
                out += s.finish();
                CHECK(!contains(out, "SYNTHopaque"));
                CHECK(contains(out, "Authorization: " + scheme));
            }
        }
    }
    CHECK(red.scrub("bearer\nSYNTHnotAToken99") == "bearer\nSYNTHnotAToken99");
    return check::finish("redactor_bearer_whitespace_test");
}
