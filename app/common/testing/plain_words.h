// For tests: ordinary English and ordinary code that no secret check may touch or refuse, and made-up secrets, in every form
// one takes, that each must still catch. Every value here is made up, and put together from pieces so that the file itself
// holds none.
#pragma once

#include <string>
#include <vector>

namespace nexus::app::testing {

inline std::vector<std::string> plain_lines() {
    return {
        "I ran the basic checks, and the basic authentication flow still works.",
        "The bearer tokens are renewed by the bearer authentication scheme (basic GitHub setup).",
        "A bearer certificate, a pall bearer named Montgomery; Basic English, BASIC programming in 1984.",
        "See the basic 2026-12-29-release-plan.md, basic src/server/http2_test.cpp and basic v1.0.80-to-v2.0.0 steps.",
        "The basic GitHubActionsWorkflow and the basic AuthenticationProviderFactory are unchanged.",
        "The secret: patience. The password: whatever you are given. Her secret = perseverance and practice.",
        "password = os.environ.pop(\"DB_PASSWORD\", None)",
        "password = os.environ.pop('PASSWORD_FOR_TESTS_2')",
        "secret = config.client_secret_name",
        "secret: settings::secret_for(account_name),",
        "api_key=self.settings.api_key_from_environment",
        "client_secret=$CLIENT_SECRET_FROM_THE_VAULT",
        "access_token = response.json()[\"access_token\"]",
        "refresh_token: std::move(next.refresh_token),",
        "oauth-token = vault/claude/oauth-token",
        "password: getPasswordFromEnvironment,",
        "bot_token = BOT_TOKEN_FROM_VAULT_V2",
        "password == other.password_before_2026;",
        "headers[\"Authorization\"] = \"Bearer \" + token;",
        "headers.set(\"Authorization\", `Bearer ${token}`);",
        "curl -H \"Authorization: Bearer $TOKEN\" https://example.com/api",
        "std::basic_string<char16_t> basic_constraints(basic, bearer);  // Authorization is checked above",
    };
}

inline std::string plain_page() {
    std::string page;
    for (const std::string& line : plain_lines()) page += line + "\n";
    return page;
}

struct Form {
    std::string text;    // as it stands in a message or a file
    std::string secret;  // the part that must not be there afterwards
};

// What every check catches by its look alone.
inline std::vector<Form> secret_forms() {
    const std::string mixed = std::string("q7Rz2mXw9K") + "pL4vTn8sYd3Bc";
    const std::string cut = std::string("aB3-xK9_mQ2-") + "zT7_wL5-pR8_nV4";
    const std::string uuid = std::string("3fa85f64-5717-") + "4562-b3fc-2c963f66afa6";
    const std::string pair = std::string("YWRhOm1hZGUt") + "dXAtd29yZA==";      // ada:made-up-word
    const std::string hex = std::string("9f86d081884c7d65") + "9a2feaa0c55ad015";
    const auto at = [](const std::string& before, const std::string& secret, const std::string& after = {}) {
        return Form{before + secret + after, secret};
    };
    return {
        at("Authorization: Bearer ", mixed),
        at("authorization:  bearer ", "swordfish"),                     // a header holds one, whatever it looks like
        at("Proxy-Authorization: Basic ", "opensesame"),
        at("{\"Authorization\": \"Bearer ", "swordfish", "\"}"),
        at("curl -H 'Authorization: Basic ", pair, "' https://example.com"),
        at("req.headers[\"Authorization\"] = \"Bearer ", "swordfish", "\""),
        at("it said Bearer ", mixed, " and went on"),
        at("Bearer ", cut),
        at("bearer ", uuid),
        at("BEARER ", hex),
        at("then basic ", pair, ", as sent"),
        at("key ", "sk-ant-" + ("api03-" + mixed)),
        at("key ", "sk-proj-" + mixed),
        at("key ", "ghp" + ("_" + mixed + "abcdefghijklm")),
        at("key ", "github_pat" + ("_" + mixed)),
        at("key ", "xoxb" + ("-1234567890-" + mixed)),
        at("key ", "AKIA" + std::string("ABCDEFGHIJKLMNOP")),
        at("key ", "AGE-SECRET-KEY-" + std::string("1QQPQZRYQQPQZRYQQPQZRYQQPQZRY")),
        at("key ", "NXKEY-SECRET-V2-" + std::string("ABCDEFGHIJKLMNOPQRST1234")),
        at("-----BEGIN PRIVATE ", std::string("KEY-----\nMIIFAKE") + "KEYBODYLINE\n-----END PRIVATE KEY-----"),
    };
}

// What the bus refuses besides: a field named like a secret, set to something that looks like one.
inline std::vector<Form> field_forms() {
    const std::string mixed = std::string("q7Rz2mXw9K") + "pL4vTn8sYd3Bc";
    const std::string made = std::string("Blue-Horse") + "!Staple42";
    return {
        {"password = \"" + mixed + "\"", mixed},   {"password: " + made, made},
        {"api_key=" + mixed.substr(0, 14), mixed.substr(0, 14)},
        {"client_secret: tok_live_" + mixed, mixed}, {"secret = decode(" + mixed + ")", mixed},
    };
}

}  // namespace nexus::app::testing
