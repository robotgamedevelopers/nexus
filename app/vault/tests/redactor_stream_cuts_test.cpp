// A made-up key and a made-up token, cut at every byte and at every indentation.
#include "check.h"
#include "nexus/vault/redactor.h"

#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::vault;

namespace {

bool contains(std::string_view hay, std::string_view needle) {
    return hay.find(needle) != std::string_view::npos;
}

bool piece(std::string_view out, std::string_view secret) {
    constexpr std::size_t n = 6;
    if (secret.size() < n) return contains(out, secret);
    for (std::size_t i = 0; i + n <= secret.size(); ++i) {
        if (contains(out, secret.substr(i, n))) return true;
    }
    return false;
}

std::string streamed(const Redactor& red, std::string_view in, std::size_t cut) {
    StreamRedactor stream(red);
    std::string out = stream.feed(in.substr(0, cut));
    out += stream.feed(in.substr(cut));
    out += stream.finish();
    return out;
}

void expect(const Redactor& red, const std::string& in, std::string_view body, std::string_view token) {
    auto check_one = [&](const std::string& out) {
        CHECK(!piece(out, body));
        CHECK(!piece(out, token));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(contains(out, "[REDACTED:AUTH_TOKEN]"));
        CHECK(contains(out, "next: 1\n"));
    };
    check_one(red.scrub(in));
    for (std::size_t cut = 0; cut <= in.size(); ++cut) check_one(streamed(red, in, cut));
}

} // namespace

int main() {
    Redactor red;
    const std::string body = std::string("MIIEowIBAAKCAQEASYNTHPEMBODY") + std::string(48, 'A');
    const std::string token = "SYNTHopaqueTOKEN123";
    std::vector<std::string> indents;
    for (int n = 0; n <= 8; ++n) indents.emplace_back(static_cast<std::size_t>(n), ' ');
    indents.emplace_back(1, '\t');
    indents.emplace_back(2, '\t');
    indents.push_back("> ");
    indents.push_back(">> ");
    indents.push_back("> > ");
    indents.push_back(">\t");
    indents.push_back(" \t");
    indents.push_back("\t ");
    const std::vector<std::string> seps = {"\t", "  "};
    for (const std::string& ind : indents) {
        for (const std::string& sep : seps) {
            const std::string in = "note:\n" + ind + "-----BEGIN RSA PRIVATE KEY-----\n" + ind + body + "\n" + ind +
                                   body + " \n" + ind + "-----END RSA PRIVATE KEY-----\n" + ind +
                                   "Authorization: Bearer" + sep + token + "\nnext: 1\n";
            expect(red, in, body, token);
        }
    }
    return check::finish("redactor_stream_cuts_test");
}
