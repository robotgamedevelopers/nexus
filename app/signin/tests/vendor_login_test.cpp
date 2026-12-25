// What is taken from a vendor's own login, and what is not (vendor_login.h, login_page.h, json_peek.h). v1's own cases:
// drivers/rpc/test_enroll.py, test_codex_account.py, test_grok_account.py, test_antigravity_account.py,
// test_muse_account.py, tests/server/claude_auth_helper_test.py. No process, no file, no time. Every value is made up.
#include "json_peek.h"
#include "login_page.h"
#include "signin.h"
#include "vendor_login.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus::app::signin;

int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::uint64_t kNow = 1798135200000;   // 2026-12-24T18:00:00Z

std::string b64(const std::string& s) {
    static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    std::uint32_t bits = 0;
    int have = 0;
    for (const char c : s) {
        bits = (bits << 8) | static_cast<unsigned char>(c);
        for (have += 8; have >= 6;) out += a[(bits >> (have -= 6)) & 63];
    }
    if (have > 0) out += a[(bits << (6 - have)) & 63];
    return out;
}

void links() {
    CHECK(vendor_link("grok", true, "open https://accounts.x.ai/device now") == "https://accounts.x.ai/device");
    CHECK(vendor_link("muse", true, "(https://auth.meta.com/oidc/device/).") == "https://auth.meta.com/oidc/device/");
    CHECK(vendor_link("codex", true, "https://auth.openai.com/codex/device\n") == "https://auth.openai.com/codex/device");
    CHECK(vendor_link("codex", false, "https://auth.openai.com/oauth/authorize?a=1 ") ==
          "https://auth.openai.com/oauth/authorize?a=1");
    CHECK(vendor_link("codex", false, "https://auth.openai.com/codex/device ").empty());
    CHECK(vendor_link("codex", true, "https://auth.openai.com/oauth/authorize?a=1 ").empty());
    // Any other host, however it is dressed, is passed over; the vendor's own after it is taken.
    for (const std::string bad : {"https://accounts.x.ai.evil.test/", "https://evil.test/https://accounts.x.ai/", "https://accounts.x.ai@evil.test/",
                                  "https://accounts.x.ai:444/", "http://accounts.x.ai/", "https://ACCOUNTS.x.ai/", "https://accounts.x.ai",
                                  "https://accounts.x.ai/a\\b"}) {
        CHECK(vendor_link("grok", true, bad + " ").empty());
        CHECK(vendor_link("grok", true, bad + " https://accounts.x.ai/ok ") == "https://accounts.x.ai/ok");
    }
    CHECK(vendor_link("grok", true, "https://accounts.x.ai/" + std::string(5000, 'a')).empty());
    CHECK(vendor_link("claude", false, "https://claude.ai/x ").empty() && vendor_link("mock", false, "https://x/").empty());

    CHECK(vendor_device_page("https://accounts.x.ai/device", "ABCD-1234") == "https://accounts.x.ai/device?user_code=ABCD-1234");
    CHECK(vendor_device_page("https://accounts.x.ai/d?user_code=OLD&x=1#f", "ABCD-1234") ==
          "https://accounts.x.ai/d?x=1&user_code=ABCD-1234");
    CHECK(vendor_device_page("", "ABCD-1234").empty() && vendor_device_page("https://accounts.x.ai/", "").empty());
}

void terminals() {
    // Codex's own words, as v1 recorded them: colours, and the code alone on the line after.
    VendorTerminal codex("codex", true);
    const std::string said = "\r\nFollow these steps\r\n1. Open this link\r\n   \x1b[94mhttps://auth.openai.com/codex/device\x1b[0m\r\n"
                             "2. Enter this one-time code \x1b[90m(expires in 15 minutes)\x1b[0m\r\n   \x1b[94mQX7P-4JK2N\x1b[0m";
    for (const char c : said) codex.feed(std::string_view(&c, 1));
    CHECK(codex.link().bytes() == "https://auth.openai.com/codex/device");
    CHECK(codex.code().empty());        // it may go on: nothing after it says it is whole
    codex.feed("\r\n");
    CHECK(codex.code().bytes() == "QX7P-4JK2N" && !codex.asks());
    CHECK(devicePage("codex", vendor_device_page(codex.link().bytes(), codex.code().bytes())));
    CHECK(codex.failed_status(1) == login_status::kFailed);
    codex.feed("Error: device code login is not enabled for this server\r\n");
    CHECK(codex.failed_status(1) == login_status::kAskedAgain);

    VendorTerminal grok("grok", true);
    grok.feed("Visit https://accounts.x.ai/device and enter code: FXTR-0001\nnot-AAAA-BBBB AAAA-BBBBC\n");
    CHECK(grok.link().bytes() == "https://accounts.x.ai/device" && grok.code().bytes() == "FXTR-0001");

    VendorTerminal agy("antigravity", false);
    agy.feed("\x1b]0;title https://accounts.google.com/no\x07Go to https://accounts.google.com/o/oauth2/auth?x=1\n");
    CHECK(agy.link().bytes() == "https://accounts.google.com/o/oauth2/auth?x=1" && !agy.asks());
    agy.feed("Paste the authorization code: ");
    CHECK(agy.asks());
    agy.answered();
    CHECK(!agy.asks());
    agy.feed("Error: invalid_grant\n");
    CHECK(!agy.asks() && agy.failed_status(1) == login_status::kCodeRejected && agy.failed_status(0) == login_status::kNotKept);
    agy.feed("Enter code");
    CHECK(agy.asks());
    VendorTerminal lines("antigravity", false);
    lines.feed("enter\r\ncode");        // not one question
    CHECK(!lines.asks());

    // However much it prints, only the last of it is held, and what comes then is still read.
    VendorTerminal much("grok", true);
    much.feed(std::string(300000, 'x') + " https://accounts.x.ai/d ZZZZ-9999 ");
    CHECK(much.link().bytes() == "https://accounts.x.ai/d" && much.code().bytes() == "ZZZZ-9999");
    std::string out;
    strip_terminal("a\x1b[31;1mb\x1b[2Kc\x1b]8;;x\x1b\\d\x1b", out);
    CHECK(out == "abcd\x1b");
}

void logins() {
    const std::string codex = R"({"auth_mode":"chatgpt","OPENAI_API_KEY":null,"tokens":{"id_token":"a.b.c","access_token":"x","refresh_token":"y"}})";
    CHECK(vendor_login_whole("codex", codex, kNow));
    CHECK(!vendor_login_whole("codex", codex.substr(0, codex.size() - 1), kNow));   // half a file
    CHECK(!vendor_login_whole("codex", codex + "x", kNow) && !vendor_login_whole("codex", "", kNow));
    CHECK(!vendor_login_whole("codex", R"({"auth_mode":"chatgpt","OPENAI_API_KEY":"sk-made-up","tokens":{"id_token":"a","access_token":"x","refresh_token":"y"}})", kNow));
    CHECK(!vendor_login_whole("codex", R"({"auth_mode":"apikey","tokens":{"id_token":"a","access_token":"x","refresh_token":"y"}})", kNow));
    CHECK(!vendor_login_whole("codex", R"({"auth_mode":"chatgpt","tokens":{"id_token":"a","access_token":"x","refresh_token":""}})", kNow));
    CHECK(!vendor_login_whole("grok", codex, kNow) && !vendor_login_whole("claude", codex, kNow));

    const auto grok = [](const std::string& refresh, const std::string& created, const std::string& expires) {
        return R"({"https://auth.x.ai::b1a00492-073a-47ea-816f-4c329264a828":{"auth_mode":"oidc","oidc_issuer":"https://auth.x.ai",)"
               R"("oidc_client_id":"b1a00492-073a-47ea-816f-4c329264a828","user_id":"u","key":"k","create_time":")" + created +
               "\",\"expires_at\":" + expires + ",\"refresh_token\":" + refresh + "}}";
    };
    CHECK(vendor_login_whole("grok", grok("\"r\"", "2026-01-01T00:00:00Z", "\"2026-01-02T00:00:00Z\""), kNow));   // it renews itself
    CHECK(!vendor_login_whole("grok", grok("null", "2026-01-01T00:00:00Z", "\"2026-01-02T00:00:00Z\""), kNow));
    CHECK(vendor_login_whole("grok", grok("null", "2026-12-24T00:00:00.123+01:00", "null"), kNow));     // 30 days, as Grok has it
    CHECK(!vendor_login_whole("grok", grok("null", "2026-11-01T00:00:00Z", "null"), kNow));
    CHECK(vendor_login_whole("grok", grok("null", "2026-12-01T00:00:00Z", "\"2026-12-24T19:00:01+01:00\""), kNow));
    CHECK(!vendor_login_whole("grok", grok("null", "2026-12-01T00:00:00Z", "\"2026-12-24T18:59:59+01:00\""), kNow));
    CHECK(!vendor_login_whole("grok", grok("\"r\"", "2026-12-24T00:00:00", "null"), kNow));     // no zone
    CHECK(!vendor_login_whole("grok", grok("\" \"", "2026-11-01T00:00:00Z", "null"), kNow));
    std::string twice = grok("\"r\"", "2026-12-24T00:00:00Z", "null");
    twice.insert(twice.find("\"key\""), "\"key\":\"other\",");
    CHECK(!vendor_login_whole("grok", twice, kNow));
    std::string more = grok("\"r\"", "2026-12-24T00:00:00Z", "null");
    more.insert(1, "\"another\":{},");
    CHECK(!vendor_login_whole("grok", more, kNow));

    CHECK(vendor_login_whole("muse", R"({"providers":{"meta":{"mechanism":"oauth","access_token":"t"}}})", kNow));
    CHECK(!vendor_login_whole("muse", R"({"providers":{"meta":{"mechanism":"api_key","access_token":"t"}}})", kNow));
    CHECK(vendor_login_whole("antigravity", R"({"token":{"access_token":"t"}})", kNow) &&
          vendor_login_whole("antigravity", R"({"access_token":"t"})", kNow));
    CHECK(!vendor_login_whole("antigravity", R"({"token":{"access_token":""}})", kNow) &&
          !vendor_login_whole("antigravity", R"(["access_token"])", kNow));

    const auto personal = [](const std::string& email, const std::string& plan, const std::string& account) {
        const std::string claims = R"({"email":")" + email + R"(","https://api.openai.com/auth":{"chatgpt_account_id":"ws1","chatgpt_plan_type":")" + plan + "\"}}";
        return R"({"tokens":{"account_id":")" + account + R"(","id_token":")" + b64("{}") + "." + b64(claims) + ".sig\"}}";
    };
    CHECK(codex_personal_login(personal("Pat@Example.com", "Plus", "ws1"), "pat@example.com") == login_status::kOk);
    CHECK(codex_personal_login(personal("ada@example.com", "plus", "ws1"), "pat@example.com") == login_status::kOtherEmail);
    CHECK(codex_personal_login(personal("pat@example.com", "free", "ws1"), "pat@example.com") == login_status::kFreePlan);
    CHECK(codex_personal_login(personal("pat@example.com", "business", "ws1"), "pat@example.com") == login_status::kNotPersonal);
    CHECK(codex_personal_login(personal("pat@example.com", "plus", "ws2"), "pat@example.com") == login_status::kNoIdentity);
    CHECK(codex_personal_login(R"({"tokens":{"id_token":"nodots"}})", "pat@example.com") == login_status::kNoIdentity);
}

void claude() {
    const auto file = [](const std::string& expires, const std::string& scopes) {
        return R"({"claudeAiOauth":{"accessToken":"a1","refreshToken":"r1","expiresAt":)" + expires + ",\"scopes\":" + scopes + "}}";
    };
    const std::string good = file(std::to_string(kNow + 1000), R"(["user:profile","user:inference"])");
    const auto grant = claude_grant(good, kNow);
    CHECK(grant && grant->expires_at_ms == kNow + 1000);
    CHECK(!claude_grant(file(std::to_string(kNow), R"(["user:inference"])"), kNow));
    CHECK(!claude_grant(file(std::to_string(kNow + 1000), R"(["user:profile"])"), kNow));
    CHECK(!claude_grant(file("\"soon\"", R"(["user:inference"])"), kNow) && !claude_grant("{}", kNow));
    if (grant) {
        const SecretValue record = claude_login_record("pat@example.com", grant->grant, kNow);
        const auto doc = peek::document(record.bytes());
        CHECK(doc && peek::member(*doc, "version") == "1" && peek::is_text(peek::member(*doc, "email"), "pat@example.com") &&
              peek::member(*doc, "credential") == grant->grant && peek::member(*doc, "obtainedAt") == std::to_string(kNow) &&
              !peek::member(*doc, "renewal"));
    }
    CHECK(claude_status_email(R"({"loggedIn":true,"authMethod":"claude.ai","apiProvider":"firstParty","email":"pat@example.com"})") ==
          "pat@example.com");
    for (const char* bad : {R"({"loggedIn":false,"authMethod":"claude.ai","apiProvider":"firstParty","email":"p@e.c"})",
                            R"({"loggedIn":true,"authMethod":"api_key","apiProvider":"firstParty","email":"p@e.c"})",
                            R"({"loggedIn":true,"authMethod":"claude.ai","apiProvider":"bedrock","email":"p@e.c"})",
                            R"({"loggedIn":true,"authMethod":"claude.ai","apiProvider":"firstParty","email":"a b"})", "x"}) {
        CHECK(claude_status_email(bad).empty());
    }
    CHECK(same_address("Pat@Example.com", "pat@example.COM") && !same_address("pat@example.com", "pat@example.co"));
}

void json() {
    using namespace peek;
    CHECK(document(" {\"a\":[1,-2.5e3,true,null,\"\\u00e9\\n\"]} ") && !document("{} {}") && !document("{\"a\":01}") &&
          !document("[1,]") && !document("{\"a\"}") && !document("\"\x01\"") && !document("tru") && !document("\"\\x\""));
    CHECK(document(std::string(60, '[') + std::string(60, ']')) && !document(std::string(70, '[') + std::string(70, ']')));
    CHECK(member("{\"a\":1,\"a\":2}", "a") == "2" && !member("{\"b\":{\"a\":1}}", "a") && !member("[1]", "a"));
    CHECK(some_string(member("{\"a\":\"\\\"\"}", "a")) && !plain_string(member("{\"a\":\"\\\"\"}", "a")));
}

void page() {
    PageWords words{{"title", "T <b>"}, {"waiting", "W"}, {"done", "</script>D"}};
    LoginPage p(4242, std::string(64, 'a'), std::string(64, 'b'), std::string(32, 'c'), words, false);
    const std::string path = "/nexus-signin/" + std::string(64, 'a');
    CHECK(p.url() == "http://127.0.0.1:4242" + path && isLocalSignInPage(p.url()));
    const auto get = [&](const std::string& at, const std::string& more, const std::string& host = "127.0.0.1:4242") {
        return "GET " + at + " HTTP/1.1\r\nHost: " + host + "\r\n" + more + "\r\n";
    };
    const std::string cookie = "Cookie: x=1; nexus_signin=" + std::string(64, 'b') + "\r\n";
    const SecretValue link("https://accounts.x.ai/device");
    const SecretValue code("FXTR-0001");
    LoginPage::Now now{LoginPage::Phase::Pending, &link, &code};
    const auto status = [&](const std::string& request) { return p.answer(request, now).bytes.substr(9, 3); };

    CHECK(!p.answer("GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:4242\r\n", now).whole);
    // Before it is claimed: its state is nobody's, and no request that a page elsewhere could make claims it.
    CHECK(status(get(path + "/status", "")) == "403" && status(get(path, "", "evil.test")) == "404" &&
          status(get(path, "Origin: https://evil.test\r\n")) == "404" && status(get(path, "Sec-Fetch-Site: cross-site\r\n")) == "404" &&
          status(get("/", "")) == "404" && status("POST " + get(path, "").substr(4)) == "404");
    const LoginPage::Answer first = p.answer(get(path, "Sec-Fetch-Site: none\r\n"), now);
    CHECK(first.whole && first.visited && first.bytes.find("Set-Cookie: nexus_signin=" + std::string(64, 'b')) != std::string::npos);
    CHECK(first.bytes.find("T &lt;b&gt;") != std::string::npos && first.bytes.find("</script>D") == std::string::npos);
    CHECK(first.bytes.find(link.bytes()) == std::string::npos);     // the page holds nothing of the login
    // Claimed: no other browser has it.
    CHECK(status(get(path, "")) == "403" && status(get(path + "/status", "Cookie: nexus_signin=" + std::string(64, 'x') + "\r\n")) == "403");
    CHECK(status(get(path + "/status", cookie + cookie)) == "403" && status(get(path, cookie)) == "200");
    const LoginPage::Answer told = p.answer(get(path + "/status", cookie), now);
    CHECK(told.bytes.find("\"says\":\"open\",\"url\":\"https://accounts.x.ai/device\",\"code\":\"FXTR-0001\"") != std::string::npos &&
          !told.told_the_end);
    now.phase = LoginPage::Phase::SignedIn;
    const LoginPage::Answer over = p.answer(get(path + "/status", cookie), now);
    CHECK(over.told_the_end && over.bytes.find("\"says\":\"done\",\"url\":\"\",\"code\":\"\"") != std::string::npos);
    CHECK(status(std::string(9000, 'x')) == "400");
}

}  // namespace

int main() {
    links();
    terminals();
    logins();
    claude();
    json();
    page();
    std::printf("vendor_login_test: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
