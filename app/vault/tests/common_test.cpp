#include "check.h"
#include "common/ai_name.h"
#include "common/json_needle.h"
#include "common/pem_scan.h"
#include "common/structural_scan.h"
#include "nexus/vault/redactor.h"

#include <limits>
#include <string>
#include <string_view>

namespace {

using namespace nexus::app;

void test_ai_name() {
    CHECK(ai_name::windows_alias_reason("emma") == nullptr);
    CHECK(ai_name::windows_alias_reason("rowan-2") == nullptr);
    CHECK(ai_name::windows_alias_reason("console") == nullptr);
    CHECK(ai_name::windows_alias_reason("com10") == nullptr);
    CHECK(ai_name::windows_alias_reason("lpt10") == nullptr);
    CHECK(ai_name::windows_alias_reason("emma.con") == nullptr);

    CHECK(ai_name::windows_alias_reason("emma.") != nullptr);
    CHECK(ai_name::windows_alias_reason("emma ") != nullptr);
    CHECK(ai_name::windows_alias_reason("emma~1") != nullptr);
    CHECK(ai_name::windows_alias_reason("CON") != nullptr);
    CHECK(ai_name::windows_alias_reason("con.txt") != nullptr);
    CHECK(ai_name::windows_alias_reason("PrN") != nullptr);
    CHECK(ai_name::windows_alias_reason("aux.tar.gz") != nullptr);
    CHECK(ai_name::windows_alias_reason("NuL") != nullptr);
    CHECK(ai_name::windows_alias_reason("com0") != nullptr);
    CHECK(ai_name::windows_alias_reason("COM9.log") != nullptr);
    CHECK(ai_name::windows_alias_reason("lpt0") != nullptr);
    CHECK(ai_name::windows_alias_reason("LPT9.bin") != nullptr);
}

void test_json_needle() {
    // Control chars, quotes, backslashes.
    CHECK(common::json_escape_needle("a\"b\\c\n\t", false, false, false) == "a\\\"b\\\\c\\n\\t");
    CHECK(common::json_escape_needle("\x01\n", true, false, false) == "\\u0001\\u000a");
    CHECK(common::json_escape_needle("\x01\x1f", true, false, true) == "\\u0001\\u001F");

    // Valid UTF-8 BMP and non-BMP (surrogate pair).
    CHECK(common::json_escape_needle("\xC3\xA9", false, true, false) == "\\u00e9");
    CHECK(common::json_escape_needle("\xE2\x82\xAC", false, true, true) == "\\u20AC");
    CHECK(common::json_escape_needle("\xF0\x9F\x9A\x80", false, true, true) == "\\uD83D\\uDE80");

    // Malformed UTF-8 lead bytes MUST NOT swallow following quotes, backslashes, or control chars.
    CHECK(common::json_escape_needle("\xC3\"secret\\", false, true, false) == "\xC3\\\"secret\\\\");
    CHECK(common::json_escape_needle("\xE2\x82\n", false, true, false) == "\xE2\x82\\n");
    // Overlong encodings, UTF-16 surrogates, and > U+10FFFF MUST be rejected cleanly.
    CHECK(common::json_escape_needle("\xC0\xA2", false, true, false) == "\xC0\xA2");
    CHECK(common::json_escape_needle("\xE0\x80\xA2", false, true, false) == "\xE0\x80\xA2");
    CHECK(common::json_escape_needle("\xED\xA0\x80", false, true, false) == "\xED\xA0\x80");
    CHECK(common::json_escape_needle("\xF7\xBF\xBF\xBF", false, true, false) == "\xF7\xBF\xBF\xBF");
    CHECK(common::json_escape_needle("\xF4\x90\x80\x80", false, true, false) == "\xF4\x90\x80\x80");
}

void test_pem_scan() {
    // Out-of-bounds pos must return 0 without throwing inside noexcept scan_pem_span.
    bool closed = true;
    CHECK(pem_scan::scan_pem_span("abc", 3, closed) == 0 && !closed);
    CHECK(pem_scan::scan_pem_span("abc", 99, closed) == 0 && !closed);

    // Multi-line unclosed PEM tail in PemStreamState::finish() must drain complete lines without leaking.
    {
        pem_scan::PemStreamState st;
        st.enter();
        std::size_t drop = 0;
        CHECK(st.finish("MIIE1234\nMIIF5678", drop));
        CHECK(drop == 17);
    }
    {
        pem_scan::PemStreamState st;
        st.enter();
        std::size_t drop = 0;
        CHECK(!st.finish("MIIE1234\nhello world!", drop));
        CHECK(drop == 9);
    }
    {
        pem_scan::PemStreamState st;
        st.enter();
        std::size_t drop = 0;
        CHECK(!st.finish("MIIE1234\n-----END RSA PRIVATE KEY----- trailing", drop));
        CHECK(drop == std::string_view("MIIE1234\n-----END RSA PRIVATE KEY-----").size());
    }

    // Split \r\n across streaming chunks must NOT prematurely exit PEM on the orphaned \n.
    {
        pem_scan::PemStreamState st;
        st.enter(true);  // BEGIN header ended at '\r'
        std::size_t drop = 0;
        CHECK(st.consume("\nMIIE1234\r", drop));
        CHECK(drop == 10);
        CHECK(!st.consume("\n-----END PRIVATE KEY----- ok", drop));
        CHECK(drop == std::string_view("\n-----END PRIVATE KEY-----").size());
        CHECK(!st.active);
    }

    // StreamRedactor end-to-end with \r\n PEM fed in 1-byte chunks (must redact whole key and keep suffix).
    {
        vault::Redactor red;
        vault::StreamRedactor sr(red);
        const std::string input =
            "pre -----BEGIN RSA PRIVATE KEY-----\r\n"
            "MIIEowIBAAKCAQEAtest1234\r\n"
            "MIIEowIBAAKCAQEAtest5678\r\n"
            "-----END RSA PRIVATE KEY----- post";
        std::string out;
        for (char c : input) {
            out += sr.feed(std::string_view(&c, 1));
        }
        out += sr.finish();
        CHECK(out.find("MIIEowIBAAKCAQEA") == std::string::npos);
        CHECK(out.find("[REDACTED:PRIVATE_KEY]") != std::string::npos);
        CHECK(out.find("pre ") != std::string::npos);
        CHECK(out.find(" post") != std::string::npos);
    }
}

void test_structural_scan() {
    // Integer-overflow guard in all_chars (must not wrap pos + len).
    constexpr std::size_t max_sz = std::numeric_limits<std::size_t>::max();
    CHECK(!structural_scan::all_chars("ABCD", max_sz - 1, 4, structural_scan::is_upper_alnum));
    CHECK(!structural_scan::all_chars("ABCD", 2, max_sz, structural_scan::is_upper_alnum));
    CHECK(structural_scan::all_chars("ABCD", 1, 2, structural_scan::is_upper_alnum));

    // Zero-allocation contains_structural_secret + scrub_structural coverage.
    CHECK(structural_scan::contains_structural_secret("key=sk-ant-123456"));
    CHECK(structural_scan::contains_structural_secret("AKIAIOSFODNN7EXAMPLE"));
    CHECK(structural_scan::contains_structural_secret("Authorization: Bearer secret_token_123"));
    CHECK(structural_scan::contains_structural_secret("https://alice:hunter2@example.invalid/api"));
    CHECK(structural_scan::contains_structural_secret("-----END PRIVATE KEY-----"));
    CHECK(!structural_scan::contains_structural_secret("hello normal text AKIA123"));

    CHECK(structural_scan::scrub_structural("https://alice:hunter2@example.invalid/api") ==
          "https://alice:[REDACTED:URL_CREDENTIAL]@example.invalid/api");
    CHECK(structural_scan::scrub_structural("eyJaaaaaaaaaa.eyJbbbbbbbbbb.sig1234") == "[REDACTED:JWT]");

    CHECK(structural_scan::could_be_secret_word("sk-ant"));
    CHECK(structural_scan::could_be_secret_word("https://"));
    CHECK(structural_scan::could_be_secret_word("M12345.abc"));
    CHECK(!structural_scan::could_be_secret_word("hello"));
}

}  // namespace

int main() {
    test_ai_name();
    test_json_needle();
    test_pem_scan();
    test_structural_scan();
    return check::finish("vault_common_test");
}
