// Made-up secrets in the forms the redactor registers. A stream, finish included, hides at least what one shot hides.
// A read that stops early does too. A marker after a secret is kept once for each time it was fed.
//
// One cut is tried at every byte of every input here, and finish() runs on every prefix.
// A pair of cuts is tried only when the whole input is under 40 bytes. On a longer input that second cut is left out.
// One short CRLF key and one short escaped key are under 40 bytes, so pairs run on those. Longer key blocks stay a single cut.
// The million-dash read is one feed of the dashes, then the rest. A cut at every dash is left out.
// A secret after a 16 KiB run of token characters is two feeds, not a cut at every byte of that run.
#include "check.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/redactor.h"

#include <cstdio>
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

void expect(const std::string& out, std::string_view fed, const std::vector<std::string>& secrets,
            std::string_view keep = {}) {
    if (has(fed, "keep-me")) CHECK(has(out, "keep-me"));
    if (!keep.empty() && has(fed, keep)) CHECK(has(out, keep));
    for (const auto& secret : secrets) hides_window(out, secret);
    CHECK(count_of(out, "<<MARK>>") == count_of(fed, "<<MARK>>"));
}

void check_forms(const Redactor& red, const std::string& in, const std::vector<std::string>& secrets,
                 std::string_view keep = {}) {
    expect(red.scrub(in), in, secrets, keep);
    for (std::size_t cut = 0; cut <= in.size(); ++cut) expect(streamed(red, in, cut, cut), in, secrets, keep);
    for (std::size_t n = 0; n <= in.size(); ++n) expect(cut_short(red, in, n), in.substr(0, n), secrets, keep);
    if (in.size() >= 40) return;
    for (std::size_t a = 0; a <= in.size(); ++a) {
        for (std::size_t b = a; b <= in.size(); ++b) expect(streamed(red, in, a, b), in, secrets, keep);
    }
}

std::string upper_hex(std::string hex) {
    for (char& ch : hex) {
        if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
    }
    return hex;
}

std::string to_url_alphabet(std::string s) {
    for (char& ch : s) {
        if (ch == '+') ch = '-';
        else if (ch == '/') ch = '_';
    }
    return s;
}

// Same shifted core add_secret_view registers: lead NUL bytes, then the unpadded core, optional URL alphabet.
std::string shifted_core(std::string_view value, std::size_t lead, bool url) {
    std::string shifted(lead, '\0');
    shifted.append(value.data(), value.size());
    const std::string enc = crypto::base64_encode(shifted.data(), shifted.size(), false);
    const std::size_t first = lead == 0 ? 0 : 4;
    const std::size_t last = (shifted.size() / 3) * 4;
    if (last <= first) return {};
    std::string core = enc.substr(first, last - first);
    return url ? to_url_alphabet(std::move(core)) : core;
}

void check_piece(const Redactor& red, const std::string& mark, const std::string& piece,
                 const std::vector<std::string>& secrets) {
    if (piece.size() < 6) return;
    check_forms(red, "keep-me " + piece + "\n" + mark, secrets);
}

void check_token(const std::string& token, const std::string& mark) {
    Redactor red;
    red.add_secret_view("TOK", token);
    const std::string in = "keep-me " + token + mark + std::string(16384, 'F') + token + mark + "\n";
    check_forms(red, in, {token});
}

void check_token_run(const std::string& token, const std::string& mark) {
    Redactor red;
    red.add_secret_view("TOK", token);
    const std::string in = "keep-me " + std::string(16390, 'F') + token + "\n" + mark;
    check_forms(red, in, {token});
    RedactorConfig cfg;
    cfg.scrub_structural_keys = false;
    Redactor plain(cfg);
    plain.add_secret_view("M", "mzzzzzm");
    check_forms(plain, "keep-me mzzzzzm\n" + mark, {"mzzzzzm"});
    {
        Redactor cuts_red;
        cuts_red.add_secret_view("TOK", "SYNTH-SECRET-0001");
        StreamRedactor stream(cuts_red);
        const std::string secret_head = "keep-me SYNTH-SECRET-00";
        (void)stream.feed(secret_head);
        (void)stream.take_cuts();
        CHECK(stream.mark_cut());
        const std::string cut_out = stream.finish();
        const auto cuts = stream.take_cuts();
        CHECK(!cuts.empty());
        for (const auto cut : cuts) CHECK(cut <= cut_out.size());
        hides_window(cut_out, "SYNTH-SECRET-00");
    }
}

void check_password(const std::string& mark) {
    const std::string pw = "p@ss:word1";
    {
        Redactor red;
        red.add_secret_view("PW", pw);
        check_forms(red, "keep-me p@ss:word1\n" + mark, {pw});
        check_forms(red, "keep-me Basic realm=p@ss:word1\n" + mark, {pw});
    }
    {
        Redactor red;
        red.add_secret_view("PW", pw);
        StreamRedactor glued(red);
        std::string out = glued.feed("keep-me " + std::string(16390, 'F') + "p");
        const std::string rest = "@ss:word1\n" + mark;
        out += glued.feed(rest);
        out += glued.finish();
        expect(out, std::string("keep-me ") + rest, {pw});
    }
    {
        Redactor red;
        red.add_secret_view("PW", pw);
        StreamRedactor glued(red);
        std::string out = glued.feed(std::string(16400, 'F'));
        const std::string rest = "p@ss:word1\n" + mark;
        out += glued.feed(rest);
        out += glued.finish();
        expect(out, rest, {pw});
    }
    {
        Redactor red;
        red.add_secret_view("PW", "p@ss:word1");
        StreamRedactor stream(red);
        std::string out = stream.feed(std::string(16399, 'F') + "p");
        out += stream.feed("CCCCCC");
        out += stream.finish();
        CHECK(!has(out, "pCCCCC"));
        CHECK(!has(out, "CCCCCC"));
    }
    {
        Redactor red;
        red.add_secret_view("PW", "p@ss:word1");
        StreamRedactor stream(red);
        std::string out = stream.feed(std::string(16400, 'F'));
        out += stream.feed("pp@ss:word1\n" + mark);
        out += stream.finish();
        expect(out, std::string("\n") + mark, {pw});
    }
}

void check_url(const std::string& mark) {
    Redactor red;
    red.add_secret_view("PW", "p@ss:word1");
    std::string url = "http://made-up.example/";
    while (url.size() < 16385) url.push_back('a');
    url.replace(url.size() - 5, 5, "p@ss:");
    check_forms(red, "keep-me " + url + "word1\n" + mark, {"p@ss:word1"});
}

void check_encoded(const std::string& mark) {
    {
        Redactor red;
        red.add_secret_view("SL", "abc/defgh1");
        check_forms(red, "keep-me abc\\/defgh1\"" + mark, {"abc/defgh1", "abc\\/defgh1"});
        check_forms(red, "keep-me abc%2Fdefgh1\n" + mark, {"abc/defgh1", "abc%2Fdefgh1"});
    }
    {
        const std::string raw = "synthkey";
        Redactor red;
        red.add_secret_view("K", raw);
        const std::string b64 = crypto::base64_encode(raw.data(), raw.size(), true);
        const std::string b64_raw = crypto::base64_encode(raw.data(), raw.size(), false);
        const std::string hex = crypto::hex_encode(raw.data(), raw.size());
        const std::string hex_up = upper_hex(hex);
        // Several encodings on one line is over 40 bytes, so only single cuts run on it.
        check_forms(red, "keep-me " + b64 + " " + hex + " " + hex_up + "\n" + mark, {raw, b64, hex, hex_up});
        check_piece(red, mark, b64_raw, {raw, b64_raw});
        for (std::size_t lead = 1; lead <= 2; ++lead) {
            const std::string core = shifted_core(raw, lead, false);
            const std::string url_core = shifted_core(raw, lead, true);
            check_piece(red, mark, core, {raw, core});
            if (url_core != core) check_piece(red, mark, url_core, {raw, url_core});
        }
    }
    {
        const std::string raw = "~~key~~";
        Redactor red;
        red.add_secret_view("K", raw);
        const std::string b64 = crypto::base64_encode(raw.data(), raw.size(), true);
        const std::string b64_raw = crypto::base64_encode(raw.data(), raw.size(), false);
        const std::string url = to_url_alphabet(b64_raw);
        check_piece(red, mark, b64, {raw, b64});
        check_piece(red, mark, b64_raw, {raw, b64_raw});
        if (url != b64_raw) check_piece(red, mark, url, {raw, url});
        for (std::size_t lead = 0; lead < 3; ++lead) {
            const std::string core = shifted_core(raw, lead, false);
            const std::string url_core = shifted_core(raw, lead, true);
            check_piece(red, mark, core, {raw, core});
            if (url_core != core) check_piece(red, mark, url_core, {raw, url_core});
        }
    }
}

void check_pem(const std::string& mark) {
    {
        Redactor red;
        check_forms(red, "-----BEGIN RSA PRIVATE KEY-----\r\nABCD", {"ABCD"});
    }
    {
        Redactor red;
        check_forms(red, "-----BEGIN PRIVATE KEY-----\\nABCDEF", {"ABCDEF"});
    }
    const std::string body = "MIIEowIBAAKCAQEASYNTHPEMBODYAAAAAAAAAAAAAAAAAAAAAAAA";
    const std::string line_b = "QUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQQ==";
    const std::string pgp = "lQdGSYNTHPGPBODYAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN PRIVATE KEY-----\\n" + std::string("MIIE\\/ab") +
                               "SYNTHBODYAAAA\\n-----END PRIVATE KEY-----\\n" + mark;
        check_forms(red, in, {std::string("MIIE\\/ab") + "SYNTHBODYAAAA"});
    }
    {
        Redactor red;
        const std::string in =
            "keep-me\n-----BEGIN RSA PRIVATE KEY-----\n" + body + " \n-----END RSA PRIVATE KEY-----\n" + mark;
        check_forms(red, in, {body});
    }
    {
        Redactor red;
        const std::string in =
            "keep-me\n-----BEGIN RSA PRIVATE KEY----- \n" + body + "\n-----END RSA PRIVATE KEY-----\n" + mark;
        check_forms(red, in, {body});
    }
    {
        Redactor red;
        const std::string in = "keep-me\r\n-----BEGIN RSA PRIVATE KEY-----\r\n" + body + "\r\n" + line_b +
                               "\r\n-----END RSA PRIVATE KEY-----\r\n" + mark;
        check_forms(red, in, {body, line_b});
    }
    {
        Redactor red;
        const std::string in = "keep-me\\r\\n-----BEGIN RSA PRIVATE KEY-----\\r\\n" + body + "\\r\\n" + line_b +
                               "\\r\\n-----END RSA PRIVATE KEY-----\\r\\n" + mark;
        check_forms(red, in, {body, line_b});
    }
    {
        Redactor red;
        const std::string in = "keep-me\n-----BEGIN PGP PRIVATE KEY BLOCK-----\n\n" + pgp +
                               "\n-----END PGP PRIVATE KEY BLOCK-----\n" + mark;
        check_forms(red, in, {pgp});
    }
    {
        Redactor red;
        const std::string prose = "Normal prose after the key.";
        const std::string in =
            "keep-me\n-----BEGIN RSA PRIVATE KEY-----\n" + body + "\n" + prose + "\n" + mark;
        check_forms(red, in, {body}, prose);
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
}

void check_certificate(const std::string& token, const std::string& mark) {
    Redactor red;
    red.add_secret_view("TOK", token);
    std::string in = "-----BEGIN CERTIFICATE-----\nkeep-me ";
    while (in.size() < 16380) in.push_back('x');
    in += token;
    in += "\n" + mark;
    check_forms(red, in, {token});
}

} // namespace

int main(int argc, char** argv) {
    const std::string_view form = argc >= 2 ? argv[1] : "";
    const std::string token = "SYNTH-SECRET-0001";
    const std::string mark = "<<MARK>>";
    if (form == "token") check_token(token, mark);
    else if (form == "token_run") check_token_run(token, mark);
    else if (form == "password") check_password(mark);
    else if (form == "url") check_url(mark);
    else if (form == "encoded") check_encoded(mark);
    else if (form == "pem") check_pem(mark);
    else if (form == "certificate") check_certificate(token, mark);
    else {
        std::fprintf(stderr, "redactor_stream_forms_test: pass a form\n");
        return 1;
    }
    const std::string name = std::string("redactor_stream_forms_") + std::string(form);
    return check::finish(name.c_str());
}
