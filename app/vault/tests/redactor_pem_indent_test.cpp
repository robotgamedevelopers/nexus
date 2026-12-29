// An indented or quoted private key, trailing blanks included, is redacted whole.
#include "check.h"
#include "nexus/vault/redactor.h"

#include <string>
#include <vector>

using namespace nexus::app::vault;

namespace {

bool contains(std::string_view h, std::string_view n) { return h.find(n) != std::string_view::npos; }

} // namespace

int main() {
    Redactor red;
    const std::string body = "MIIEowIBAAKCAQEASYNTHPEMBODYAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    const std::vector<std::string> inputs = {
        "key: |\n  -----BEGIN RSA PRIVATE KEY-----\n  " + body + "\n  " + body + "\n  -----END RSA PRIVATE KEY-----\nnext: 1\n",
        "-----BEGIN PRIVATE KEY-----\n" + body + " \n" + body + "\t\n-----END PRIVATE KEY-----\nnext: 1\n",
        "> -----BEGIN RSA PRIVATE KEY-----\n> " + body + "\n> " + body + "\n> -----END RSA PRIVATE KEY-----\nnext: 1\n",
        "\t-----BEGIN EC PRIVATE KEY-----\n\t" + body + "\n\t-----END EC PRIVATE KEY-----\nnext: 1\n",
        "    -----BEGIN RSA PRIVATE KEY-----\r\n    Proc-Type: 4,ENCRYPTED\r\n    DEK-Info: AES-128-CBC,AB\r\n    \r\n    " + body +
            "\r\n    -----END RSA PRIVATE KEY-----\r\nnext: 1\n",
        // Unindented encrypted key: a read ending inside the armor header must not end the span there.
        "-----BEGIN RSA PRIVATE KEY-----\nProc-Type: 4,ENCRYPTED\nDEK-Info: AES-128-CBC,AB\n\n" + body + "\n" + body +
            "\n-----END RSA PRIVATE KEY-----\nnext: 1\n",
        "1\t-----BEGIN RSA PRIVATE KEY-----\n2\t" + body + "\n3\t" + body + "\n4\t-----END RSA PRIVATE KEY-----\nnext: 1\n",
        "-----BEGIN RSA PRIVATE KEY-----\n12:" + body + "\n13:" + body + "\n-----END RSA PRIVATE KEY-----\nnext: 1\n",
        "3:-----BEGIN RSA PRIVATE KEY-----\n4:" + body + "\n5:" + body + "\n6:-----END RSA PRIVATE KEY-----\nnext: 1\n",
        "-----BEGIN RSA PRIVATE KEY-----\n-" + body + "\n-" + body + "\n-----END RSA PRIVATE KEY-----\nnext: 1\n",
        "-----BEGIN RSA PRIVATE KEY-----\n|" + body + "\n|" + body + "\n-----END RSA PRIVATE KEY-----\nnext: 1\n",
        // A line number, then a dash, then the key. grep -n -A prints the dash.
        "1------BEGIN RSA PRIVATE KEY-----\n2-" + body + "\n3-" + body + "\n4------END RSA PRIVATE KEY-----\nnext: 1\n",
        // A diff plus, then a blank, then an indented key.
        "+ -----BEGIN RSA PRIVATE KEY-----\n+ " + body + "\n+\t" + body + "\n+ -----END RSA PRIVATE KEY-----\nnext: 1\n",
        std::string("-----BEGIN RSA PRIVATE KEY-----\n1") + "\xE2" "\x86" "\x92" + body +
            "\n-----END RSA PRIVATE KEY-----\nnext: 1\n",
    };
    for (const auto& in : inputs) {
        const std::string one = red.scrub(in);
        CHECK(!contains(one, "SYNTHPEMBODY"));
        CHECK(contains(one, "[REDACTED:PRIVATE_KEY]"));
        CHECK(contains(one, "next: 1\n"));
        for (std::size_t cut = 0; cut <= in.size(); ++cut) {
            StreamRedactor s(red);
            std::string out = s.feed(std::string_view(in).substr(0, cut));
            out += s.feed(std::string_view(in).substr(cut));
            out += s.finish();
            CHECK(!contains(out, "SYNTHPEMBODY"));
        }
    }
    // A key indented and cut off at EOF (truncated paste) is still redacted.
    {
        const std::string trunc = "cfg:\n  -----BEGIN OPENSSH PRIVATE KEY-----\n  " + body + "\n  " + body;
        CHECK(!contains(red.scrub(trunc), "SYNTHPEMBODY"));
    }
    // Prose after a header is not swallowed.
    {
        const std::string prose = "  -----BEGIN RSA PRIVATE KEY-----\n  this is not base64, keep me\n";
        CHECK(contains(red.scrub(prose), "this is not base64, keep me"));
    }
    // A line number and an arrow, then the key body.
    {
        const std::string arrow = std::string("1") + "\xE2" "\x86" "\x92" + body;
        const std::string in = "-----BEGIN RSA PRIVATE KEY-----\n" + arrow + "\n-----END RSA PRIVATE KEY-----\nnext: 1\n";
        CHECK(!contains(red.scrub(in), "SYNTHPEMBODY"));
        CHECK(contains(red.scrub(in), "[REDACTED:PRIVATE_KEY]"));
        CHECK(contains(red.scrub(in), "next: 1\n"));
        StreamRedactor s(red);
        std::string out = s.feed(in);
        out += s.finish();
        CHECK(!contains(out, "SYNTHPEMBODY"));
        CHECK(contains(out, "next: 1\n"));
    }
    return check::finish("redactor_pem_indent_test");
}
