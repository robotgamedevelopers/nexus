// The bus's secret scan takes time in the length of the text, not its square (fable H17, re-read 2026-12-22).
// Each text below is about 1 MiB, the most a bus body may be (the nexus_bus_send schema's maxLength, as in v1),
// built so that every prefix the scanner looks for fails its check and the scan goes on from one character later.
// Before the fix each of the first three (AWS, sk-, ghp_) took minutes on the engine's one event loop; the ctest
// TIMEOUT is the bound, so this is labelled functional. No clock is read and nothing sleeps. The PEM and
// short-key cases were never slow: they check findings, not time.
//
// Each case also ends with one real-looking key after the flood, which must still be found: the fix changes how
// often text is read, never what is found.
#include "traits.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const std::string& msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg.c_str());
    }
}

constexpr std::size_t kBody = 1u << 20;

std::string flood(const std::string& head, const std::string& unit) {
    std::string out = head;
    while (out.size() + unit.size() <= kBody - 64) out += unit;
    return out;
}

void expect_clean_then_found(const char* name, const std::string& body, const std::string& key,
                             const char* rule) {
    BuiltinSecretScanner scanner;
    const ScanResult clean = scanner.scan(body, SecretPolicy::Refuse);
    check(clean.clean && clean.findings.empty(), std::string(name) + ": the flood alone holds no secret");
    const std::string with_key = body + "\n" + key;
    const ScanResult found = scanner.scan(with_key, SecretPolicy::Refuse);
    check(!found.clean && found.findings.size() == 1 && found.findings.front().rule == rule &&
              found.findings.front().offset == body.size() + 1 && found.findings.front().length == key.size(),
          std::string(name) + ": the key after the flood is found, whole");
}

} // namespace

int main() {
    // Many AWS prefixes glued together: each is preceded by a letter, so none is a key.
    expect_clean_then_found("akia", flood("x", "AKIA"), "AKIAIOSFODNN7EXAMPLE", "aws_access_key");
    // Many "sk-" glued together: the tail of each runs to the end of the text.
    expect_clean_then_found("sk", flood("a", "sk-"), "sk-proj-abcdefghijklmnopqrstuvwxyz1234", "api_key");
    // Many "ghp_" glued together, likewise.
    expect_clean_then_found("ghp", flood("x", "ghp_"), "ghp_1234567890abcdef1234567890abcdef", "github_token");
    // Many PEM headers on one line with no PRIVATE KEY: each looked for one to the end of the text.
    expect_clean_then_found("pem", flood("", "-----BEGIN "),
                            "-----BEGIN OPENSSH PRIVATE KEY-----\nabc\n-----END OPENSSH PRIVATE KEY-----",
                            "pem_private_key");
    // Many keys too short to count, each found and dropped.
    expect_clean_then_found("short", flood("", "AKIA123 "), "AKIAIOSFODNN7EXAMPLE", "aws_access_key");
    std::printf("app_bus_scanner_flood_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
