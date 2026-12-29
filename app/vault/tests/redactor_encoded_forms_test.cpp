// Encoded forms of one made-up value.
#include "check.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/redactor.h"

#include <string>
#include <string_view>

using namespace nexus::app::vault;

int main() {
    const std::string value = "synthetic/probe+value-0123456789abcdefghijklmnopqrstuvwxyz-ABCDEFGHI";
    CHECK(value.size() % 3 == 2);
    Redactor red;
    red.add_secret_view("PROBE", value);
    auto b64 = [](std::string_view s) { return crypto::base64_encode(s.data(), s.size(), true); };
    auto survives = [&](const std::string& text, std::string_view piece) {
        return red.scrub(text).find(piece) != std::string::npos;
    };
    const std::string with_tail = b64(value + "|tail");
    CHECK(!survives(with_tail, with_tail.substr(0, 48)));
    const std::string user = b64("u:" + value);
    CHECK(!survives("cred=" + user, user.substr(8, 40)));
    const std::string one = b64("x" + value);
    CHECK(!survives("blob " + one, one.substr(8, 40)));
    std::string one_url = one;
    for (char& c : one_url) c = (c == '+') ? '-' : (c == '/' ? '_' : c);
    CHECK(!survives(one_url, one_url.substr(8, 40)));
    std::string hex = crypto::hex_encode(value.data(), value.size());
    for (char& c : hex)
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
    CHECK(!survives(hex, hex));
    std::string json_slash;
    for (char c : value) {
        if (c == '/') json_slash += "\\/";
        else json_slash.push_back(c);
    }
    CHECK(!survives("{\"k\":\"" + json_slash + "\"}", "probe+value-0123456789abcdefghijklmnopqrstuvwxyz"));
    CHECK(red.scrub("plain text with no secret in it") == "plain text with no secret in it");
    return check::finish("redactor_encoded_forms_test");
}
