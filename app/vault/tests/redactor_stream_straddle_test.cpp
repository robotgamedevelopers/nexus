// Audit r1 (redaction): StreamRedactor must not cut a complete registered secret in two when the secret holds a
// non-token byte (space, '!', ':') and ends exactly at a read boundary.
#include "check.h"
#include "nexus/vault/redactor.h"

#include <string>
#include <vector>

using namespace nexus::app::vault;

namespace {


std::string stream(const Redactor& red, const std::vector<std::string_view>& chunks) {
    StreamRedactor s(red);
    std::string out;
    for (auto c : chunks) out += s.feed(c);
    out += s.finish();
    return out;
}

} // namespace

int main() {
    Redactor red;
    const std::vector<std::pair<std::string, std::string>> secrets = {
        {"PW_SPACE", "SYNTH secret word"},
        {"PW_BANG", "SYNTH-hunter2!xyzzy"},
        {"PW_COLON", "SYNTH:SECRET:VALUE"},
    };
    for (const auto& [n, v] : secrets) red.add_secret_view(n, v);

    for (const auto& [name, value] : secrets) {
        // The shape a job produces: the secret, then the newline in the next read.
        const std::string line = "pw=" + value;
        const std::string out = stream(red, {line, "\n"});
        CHECK(out == "pw=<" + name + ">\n");

        // Every two-chunk split of a line holding the secret.
        const std::string text = "login: " + value + " ok\n";
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            const std::string_view t(text);
            const std::string split = stream(red, {t.substr(0, cut), t.substr(cut)});
            CHECK(split == "login: <" + name + "> ok\n");
        }

        // One byte at a time.
        StreamRedactor s(red);
        std::string bytes;
        for (char c : text) bytes += s.feed(std::string_view(&c, 1));
        bytes += s.finish();
        CHECK(bytes == "login: <" + name + "> ok\n");
    }
    return check::finish("redactor_stream_straddle_test");
}
