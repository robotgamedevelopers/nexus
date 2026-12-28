// Made-up secrets in the forms the redactor registers. A stream, finish included, hides at least what one shot hides.
#include "check.h"
#include "nexus/vault/redactor.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace nexus::app::vault;

namespace {

bool has(std::string_view hay, std::string_view needle) {
    return hay.find(needle) != std::string_view::npos;
}

std::string streamed(const Redactor& red, std::string_view in, std::size_t a, std::size_t b) {
    if (b < a) std::swap(a, b);
    StreamRedactor stream(red);
    std::string out = stream.feed(in.substr(0, a));
    out += stream.feed(in.substr(a, b - a));
    out += stream.feed(in.substr(b));
    out += stream.finish();
    return out;
}

void hides_window(std::string_view out, std::string_view secret) {
    if (secret.size() < 6) {
        CHECK(!has(out, secret));
        return;
    }
    for (std::size_t i = 0; i + 6 <= secret.size(); ++i) CHECK(!has(out, secret.substr(i, 6)));
}

void check_forms(const Redactor& red, const std::string& in, const std::vector<std::string>& secrets, bool pairs) {
    const std::string shot = red.scrub(in);
    CHECK(has(shot, "keep-me"));
    for (const auto& secret : secrets) hides_window(shot, secret);
    auto check_out = [&](const std::string& out) {
        CHECK(has(out, "keep-me"));
        for (const auto& secret : secrets) hides_window(out, secret);
    };
    for (std::size_t cut = 0; cut <= in.size(); ++cut) check_out(streamed(red, in, cut, cut));
    if (!pairs) return;
    for (std::size_t a = 0; a <= in.size(); ++a) {
        for (std::size_t b = a; b <= in.size(); ++b) check_out(streamed(red, in, a, b));
    }
}

} // namespace

int main() {
    const std::string token = "SYNTH-SECRET-0001";
    {
        Redactor red;
        red.add_secret_view("TOK", token);
        std::string in = "keep-me " + token + std::string(16384, 'F') + token + "\n";
        check_forms(red, in, {token}, false);
    }
    {
        Redactor red;
        red.add_secret_view("PW", "p@ss:word1");
        check_forms(red, "keep-me p@ss:word1\n", {"p@ss:word1"}, true);
    }
    {
        Redactor red;
        red.add_secret_view("SL", "abc/defgh1");
        check_forms(red, "keep-me abc\\/defgh1\"", {"abc/defgh1", "abc\\/defgh1"}, true);
        check_forms(red, "keep-me abc%2Fdefgh1\n", {"abc/defgh1", "abc%2Fdefgh1"}, true);
    }
    {
        RedactorConfig cfg;
        cfg.scrub_structural_keys = false;
        Redactor red(cfg);
        red.add_secret_view("M", "mzzzzzm");
        check_forms(red, "keep-me mzzzzzm\n", {"mzzzzzm"}, true);
    }
    const std::string body = "MIIEowIBAAKCAQEASYNTHPEMBODYAAAAAAAAAAAAAAAAAAAAAAAA";
    const std::string pgp = "lQdGSYNTHPGPBODYAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN PRIVATE KEY-----\\n" + std::string("MIIE\\/ab") +
                               "SYNTHBODYAAAA\\n-----END PRIVATE KEY-----\\n";
        check_forms(red, in, {std::string("MIIE\\/ab") + "SYNTHBODYAAAA"}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN RSA PRIVATE KEY-----\n" + body + " \n-----END RSA PRIVATE KEY-----\n";
        check_forms(red, in, {body}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN RSA PRIVATE KEY----- \n" + body + "\n-----END RSA PRIVATE KEY-----\n";
        check_forms(red, in, {body}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN PGP PRIVATE KEY BLOCK-----\n\n" + pgp +
                               "\n-----END PGP PRIVATE KEY BLOCK-----\n";
        check_forms(red, in, {pgp}, true);
    }
    {
        Redactor red;
        red.add_secret_view("TOK", token);
        std::string in = "-----BEGIN CERTIFICATE-----\nkeep-me ";
        while (in.size() < 16380) in.push_back('x');
        in += token;
        in.push_back('\n');
        const std::string shot = red.scrub(in);
        CHECK(has(shot, "keep-me"));
        hides_window(shot, token);
        StreamRedactor stream(red);
        std::string out = stream.feed(std::string_view(in).substr(0, 16384));
        out += stream.feed(std::string_view(in).substr(16384));
        out += stream.finish();
        CHECK(has(out, "keep-me"));
        hides_window(out, token);
    }
    {
        Redactor red;
        const std::string dashes(1000000, '-');
        const std::string rest = "\nkeep-me\n-----BEGIN RSA PRIVATE KEY-----\n" + body +
                                 "\n-----END RSA PRIVATE KEY-----\n";
        StreamRedactor stream(red);
        std::string out = stream.feed(dashes);
        out += stream.feed(rest);
        out += stream.finish();
        CHECK(has(out, "keep-me"));
        hides_window(out, body);
    }
    return check::finish("redactor_stream_forms_test");
}
