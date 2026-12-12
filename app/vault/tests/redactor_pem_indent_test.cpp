// Audit r1 (redaction): an indented or quoted private key (YAML block scalar, kubeconfig, tab-indented code,
// '> ' quoted mail/Markdown, trailing blanks) must be redacted whole, not just its header line.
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
    return check::finish("redactor_pem_indent_test");
}
