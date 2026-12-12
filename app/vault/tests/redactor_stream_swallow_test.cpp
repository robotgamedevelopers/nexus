// Audit r1 (redaction): after a redaction anywhere in an emitted slice, StreamRedactor must not delete the held-back
// bytes that guard what follows ("-----BEGIN" of a private key, "Bearer" of an auth header).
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
    return check::finish("redactor_stream_swallow_test");
}
