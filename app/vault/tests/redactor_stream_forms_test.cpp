// Made-up secrets in the forms the redactor registers. A stream, finish included, hides at least what one shot hides. A read that stops early does too. A marker after a secret is kept once for each time it was fed.
#include "check.h"
#include "nexus/vault/crypto.h"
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

std::size_t count_of(std::string_view hay, std::string_view needle) {
    std::size_t n = 0;
    for (std::size_t p = 0; (p = hay.find(needle, p)) != std::string_view::npos; p += needle.size()) ++n;
    return n;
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

std::string cut_short(const Redactor& red, std::string_view in, std::size_t n) {
    StreamRedactor stream(red);
    std::string out = stream.feed(in.substr(0, n));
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

void expect(const std::string& out, std::string_view fed, const std::vector<std::string>& secrets) {
    if (has(fed, "keep-me")) CHECK(has(out, "keep-me"));
    for (const auto& secret : secrets) hides_window(out, secret);
    CHECK(count_of(out, "<<MARK>>") == count_of(fed, "<<MARK>>"));
}

void check_forms(const Redactor& red, const std::string& in, const std::vector<std::string>& secrets, bool pairs) {
    expect(red.scrub(in), in, secrets);
    auto check_out = [&](const std::string& out) { expect(out, in, secrets); };
    for (std::size_t cut = 0; cut <= in.size(); ++cut) check_out(streamed(red, in, cut, cut));
    for (std::size_t n = 0; n <= in.size(); ++n) expect(cut_short(red, in, n), in.substr(0, n), secrets);
    if (!pairs) return;
    for (std::size_t a = 0; a <= in.size(); ++a) {
        for (std::size_t b = a; b <= in.size(); ++b) check_out(streamed(red, in, a, b));
    }
}

std::string upper_hex(std::string hex) {
    for (char& ch : hex) {
        if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
    }
    return hex;
}

} // namespace

int main() {
    const std::string token = "SYNTH-SECRET-0001";
    const std::string mark = "<<MARK>>";
    {
        Redactor red;
        red.add_secret_view("TOK", token);
        std::string in = "keep-me " + token + mark + std::string(16384, 'F') + token + mark + "\n";
        check_forms(red, in, {token}, false);
    }
    {
        Redactor red;
        red.add_secret_view("PW", "p@ss:word1");
        check_forms(red, "keep-me p@ss:word1\n" + mark, {"p@ss:word1"}, true);
        check_forms(red, "keep-me Basic realm=p@ss:word1\n" + mark, {"p@ss:word1"}, true);
    }
    {
        Redactor red;
        red.add_secret_view("PW", "p@ss:word1");
        std::string url = "http://made-up.example/";
        while (url.size() < 16384) url.push_back('a');
        url.replace(url.size() - 5, 5, "p@ss:");
        check_forms(red, "keep-me " + url + "word1\n" + mark, {"p@ss:word1"}, false);
    }
    {
        Redactor red;
        red.add_secret_view("TOK", token);
        std::string in = "keep-me " + std::string(16390, 'F') + token + "\n" + mark;
        check_forms(red, in, {token}, false);
    }
    {
        Redactor red;
        red.add_secret_view("SL", "abc/defgh1");
        check_forms(red, "keep-me abc\\/defgh1\"" + mark, {"abc/defgh1", "abc\\/defgh1"}, true);
        check_forms(red, "keep-me abc%2Fdefgh1\n" + mark, {"abc/defgh1", "abc%2Fdefgh1"}, true);
    }
    {
        const std::string raw = "synthkey";
        Redactor red;
        red.add_secret_view("K", raw);
        const std::string b64 = crypto::base64_encode(raw.data(), raw.size(), true);
        const std::string hex = crypto::hex_encode(raw.data(), raw.size());
        const std::string hex_up = upper_hex(hex);
        check_forms(red, "keep-me " + b64 + " " + hex + " " + hex_up + "\n" + mark, {raw, b64, hex, hex_up}, true);
    }
    {
        RedactorConfig cfg;
        cfg.scrub_structural_keys = false;
        Redactor red(cfg);
        red.add_secret_view("M", "mzzzzzm");
        check_forms(red, "keep-me mzzzzzm\n" + mark, {"mzzzzzm"}, true);
    }
    const std::string body = "MIIEowIBAAKCAQEASYNTHPEMBODYAAAAAAAAAAAAAAAAAAAAAAAA";
    const std::string line_b = "QUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQQ==";
    const std::string pgp = "lQdGSYNTHPGPBODYAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN PRIVATE KEY-----\\n" + std::string("MIIE\\/ab") +
                               "SYNTHBODYAAAA\\n-----END PRIVATE KEY-----\\n" + mark;
        check_forms(red, in, {std::string("MIIE\\/ab") + "SYNTHBODYAAAA"}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN RSA PRIVATE KEY-----\n" + body + " \n-----END RSA PRIVATE KEY-----\n" + mark;
        check_forms(red, in, {body}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN RSA PRIVATE KEY----- \n" + body + "\n-----END RSA PRIVATE KEY-----\n" + mark;
        check_forms(red, in, {body}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\r\n-----BEGIN RSA PRIVATE KEY-----\r\n" + body + "\r\n" + line_b +
                               "\r\n-----END RSA PRIVATE KEY-----\r\n" + mark;
        check_forms(red, in, {body, line_b}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\\r\\n-----BEGIN RSA PRIVATE KEY-----\\r\\n" + body + "\\r\\n" + line_b +
                               "\\r\\n-----END RSA PRIVATE KEY-----\\r\\n" + mark;
        check_forms(red, in, {body, line_b}, true);
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN PGP PRIVATE KEY BLOCK-----\n\n" + pgp +
                               "\n-----END PGP PRIVATE KEY BLOCK-----\n" + mark;
        check_forms(red, in, {pgp}, true);
    }
    {
        Redactor red;
        red.add_secret_view("TOK", token);
        std::string in = "-----BEGIN CERTIFICATE-----\nkeep-me ";
        while (in.size() < 16380) in.push_back('x');
        in += token;
        in += "\n" + mark;
        check_forms(red, in, {token}, false);
    }
    {
        Redactor red;
        const std::string dashes(1000000, '-');
        const std::string rest = "\nkeep-me\n-----BEGIN RSA PRIVATE KEY-----\n" + body +
                                 "\n-----END RSA PRIVATE KEY-----\n" + mark;
        StreamRedactor stream(red);
        std::string out = stream.feed(dashes);
        out += stream.feed(rest);
        out += stream.finish();
        expect(out, std::string("keep-me") + rest, {body});
    }
    return check::finish("redactor_stream_forms_test");
}
