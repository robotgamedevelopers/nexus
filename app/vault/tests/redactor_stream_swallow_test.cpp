// After a redaction in an emitted slice, the following bytes stay to be read, including a private key and an auth header.
#include "check.h"
#include "nexus/vault/redactor.h"

#include <string>
#include <vector>

using namespace nexus::app::vault;

namespace {

bool contains(std::string_view h, std::string_view n) { return h.find(n) != std::string_view::npos; }

std::string stream(const Redactor& red, const std::vector<std::string>& chunks) {
    StreamRedactor s(red);
    std::string out;
    for (const auto& c : chunks) out += s.feed(c);
    out += s.finish();
    return out;
}

} // namespace

int main() {
    Redactor red;
    red.add_secret_view("TOK", "SYNTH-SECRET-0001");
    const std::string body = "MIIEowIBAAKCAQEASYNTHPEMBODYAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

    // `printf '%s' "$TOK"; cat key.pem`, the read ending inside the key.
    {
        const std::string out = stream(red, {"SYNTH-SECRET-0001-----BEGIN RSA PRIVATE KEY-----\n" + body + "\n",
                                             body + "\n-----END RSA PRIVATE KEY-----\n"});
        CHECK(!contains(out, "SYNTHPEMBODY"));
        CHECK(!contains(out, "SYNTH-SECRET"));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
    }
    // `cat .env`: a registered secret on one line, a PEM value glued to '=' on the next.
    {
        const std::string out = stream(red, {"API=SYNTH-SECRET-0001\nKEY=-----BEGIN OPENSSH PRIVATE KEY-----\n" + body,
                                             "\n" + body + "\n-----END OPENSSH PRIVATE KEY-----\nNEXT=1\n"});
        CHECK(!contains(out, "SYNTHPEMBODY"));
        CHECK(contains(out, "API=<TOK>\nKEY=[REDACTED:PRIVATE_KEY]"));
        CHECK(contains(out, "NEXT=1\n"));
    }
    // A Bearer header glued to '=' after an earlier redaction, token in the next read.
    {
        const std::string out = stream(red, {"a=SYNTH-SECRET-0001 hdr=Bearer ", "SYNTHopaqueTOKEN123\n"});
        CHECK(!contains(out, "SYNTHopaque"));
        CHECK(contains(out, "hdr=Bearer [REDACTED:AUTH_TOKEN]"));
    }
    // A structural token cut by the boundary is still swallowed whole (the case the extension exists for).
    {
        const std::string out = stream(red, {"x Bearer " + std::string(20000, 'F'), std::string(500, 'F') + " tail\n"});
        CHECK(!contains(out, "FFFFFFFFFFFFFFFF"));
        CHECK(contains(out, " tail\n"));
    }
    // A letter that is not the secret, then the secret, after a long token.
    {
        Redactor pw;
        pw.add_secret_view("PW", "p@ss:word1");
        const std::string out = stream(pw, {std::string(16400, 'F'), "pp@ss:word1\n"});
        CHECK(!contains(out, "p@ss:w"));
        CHECK(!contains(out, "@ss:wo"));
        CHECK(contains(out, "\n"));
    }
    // A longer start that fails still leaves a secret that begins on a later letter.
    {
        Redactor two;
        two.add_secret_view("A", "abXXXXXX");
        two.add_secret_view("B", "bYYYYYYY");
        const std::string out = stream(two, {std::string(16400, 'F'), "abYYYYYYY\n"});
        CHECK(!contains(out, "bYYYYY"));
        CHECK(!contains(out, "YYYYYY"));
        CHECK(contains(out, "\n"));
    }
    // A long credential ending on a secret's first letter, then a new line.
    {
        Redactor pw;
        pw.add_secret_view("PW", "p@ss:word1");
        const std::string tok = std::string(16399, 'C') + "p";
        const std::string out = stream(pw, {"Bearer " + tok, "\nnext\n"});
        CHECK(!contains(out, "p\n"));
        CHECK(contains(out, "[REDACTED:AUTH_TOKEN]"));
        CHECK(contains(out, "\nnext\n"));
    }
    // The same letter, when the secret really follows, stays hidden with it.
    {
        Redactor pw;
        pw.add_secret_view("PW", "p@ss:word1");
        const std::string out = stream(pw, {std::string(16399, 'F') + "p", "@ss:word1\n"});
        CHECK(!contains(out, "p@ss:w"));
        CHECK(!contains(out, "@ss:wo"));
        CHECK(contains(out, "\n"));
    }
    // Many needles. A swallowed line still hides the one that is present.
    {
        Redactor many;
        for (int i = 0; i < 60; ++i) {
            const char first = static_cast<char>('A' + (i % 26));
            many.add_secret_view("N", std::string(1, first) + "SEC" + std::to_string(1000 + i));
        }
        for (int i = 0; i < 30; ++i) {
            many.add_secret_view("P", "pWORD" + std::to_string(100 + i));
        }
        many.add_secret_view("PW", "p@ss:word1");
        const std::string out = stream(many, {std::string(16400, 'F'), "pp@ss:word1\nkeep\n"});
        CHECK(!contains(out, "p@ss:w"));
        CHECK(!contains(out, "@ss:wo"));
        CHECK(contains(out, "keep\n"));
        const std::string zed = "ZSEC1025";
        const std::string hid = stream(many, {"keep " + zed + "\n"});
        CHECK(!contains(hid, zed));
        CHECK(contains(hid, "keep "));
        const std::string word = "pWORD100";
        const std::string hid_p = stream(many, {"keep " + word + "\n"});
        CHECK(!contains(hid_p, word));
    }
    // A letter, then a secret that begins at a mark which is not a token character.
    {
        Redactor two;
        two.add_secret_view("A", "abXXXXXX");
        two.add_secret_view("B", "b@secret1");
        const std::string out = stream(two, {std::string(16400, 'F'), "ab@secret1\n"});
        CHECK(!contains(out, "b@secret"));
        CHECK(!contains(out, "@secret"));
        CHECK(contains(out, "\n"));
    }
    return check::finish("redactor_stream_swallow_test");
}
