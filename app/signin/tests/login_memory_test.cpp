// What a sign-in leaves in memory it gives back: nothing of a login, a token or a pasted code (login_run.h). The whole run,
// against small shell programs, with this program's operator delete replaced: every block is searched for the made-up
// values as it is freed. A block freed with one in it, on purpose, shows the search finds it. Functional, as
// login_run_test is; the vendors' own processes are not this memory.
#include "login_run.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <string_view>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(_WIN32)
#include <malloc.h>
#else
#include <malloc.h>
#endif

#if defined(__clang__) || defined(__GNUC__)
#define READS_FREED_BLOCKS __attribute__((no_sanitize("address"), noinline))
#else
#define READS_FREED_BLOCKS
#endif

namespace {

// Made up. Each lies in this program's own constants and in files, never in a string of the test's own while it watches.
constexpr char kSecret[] = "fakeRt8vQmTrXw4kGdHbN2pL7cJ9";
constexpr char kAddress[] = "fakeStPw3kGdHbX5rT8yU2iO4mN7";      // in an address
constexpr char kPasted[] = "fakePqZ8wX3cV6bN9mA2sD5fG7hJ";
constexpr char kToken[] = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iUqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqAA";

bool watching = false;
std::size_t left_behind = 0;

// Any 12 bytes in a row of any of the values: a piece left behind counts too.
READS_FREED_BLOCKS bool holds_value(const unsigned char* p, std::size_t n) {
    constexpr std::size_t kRun = 12;
    for (std::size_t i = 0; i + kRun <= n; ++i) {
        for (const char* v : {kSecret, kPasted, kAddress, kToken + 13}) {
            for (std::size_t at = 0; at + kRun < sizeof kSecret; at += 4) {
                std::size_t k = 0;
                while (k < kRun && p[i + k] == static_cast<unsigned char>(v[at + k])) ++k;
                if (k == kRun) return true;
            }
        }
    }
    return false;
}

std::size_t block_size(void* p) {
#if defined(__APPLE__)
    return malloc_size(p);
#elif defined(_WIN32)
    return _msize(p);
#else
    return malloc_usable_size(p);
#endif
}

void freed(void* p) {
    if (p == nullptr) return;
    if (watching && holds_value(static_cast<const unsigned char*>(p), block_size(p))) ++left_behind;
    std::free(p);
}

}  // namespace

void* operator new(std::size_t n) {
    // Zeroed, so that what an earlier block held is never read as this one's.
    if (void* p = std::calloc(1, n == 0 ? 1 : n)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { freed(p); }
void operator delete[](void* p) noexcept { freed(p); }
void operator delete(void* p, std::size_t) noexcept { freed(p); }
void operator delete[](void* p, std::size_t) noexcept { freed(p); }

namespace {

namespace fs = std::filesystem;
using namespace nexus::app::signin;

int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// One run of `job`, its programs in `dir`, watched from its start until nothing of it is left.
void watched(const char* name, LoginJob& job, LoginEnd::Kind wanted, bool pastes) {
    const fs::path dir = fs::current_path() / name;
    job.inbox = std::make_shared<LoginInbox>();
    job.device = true;      // Codex's browser login would wait for its page
    job.home = (dir / "home").string();
    job.command = [&dir](LoginJob::Step step, const std::string& stage, const std::string&, LoginCommand& out, std::string*) {
        out.argv = {"/bin/sh", (dir / (step == LoginJob::Step::SignIn ? "sign-in" : "confirm")).string()};
        out.env = {"HOME=" + stage, "PATH=" + stage + "/bin:/usr/bin:/bin"};
        return true;
    };
    job.says = [&](LoginSaid said) {
        if (pastes && (said.kind == LoginSaid::Kind::CodeWanted || said.kind == LoginSaid::Kind::Page)) {
            job.inbox->code(SecretValue(std::string_view(kPasted)));
        }
    };
    left_behind = 0;
    watching = true;
    {
        const LoginEnd end = run_login(job);
        watching = false;
        CHECK(end.kind == wanted);
        if (end.kind != wanted) std::fprintf(stderr, "  %s: %s\n", name, end.why.c_str());
        watching = true;
    }
    job.inbox.reset();
    watching = false;
    CHECK(left_behind == 0);
    if (left_behind != 0) std::fprintf(stderr, "  %s: %zu blocks were freed with a value in them\n", name, left_behind);
}

void program(const char* name, const char* file, const std::string& text) {
    const fs::path dir = fs::current_path() / name;
    fs::create_directories(dir / "home");
    fs::permissions(dir / "home", fs::perms::owner_all);
    std::ofstream(dir / file) << "umask 077\n" << text << "\n";
}

}  // namespace

int main() {
    const std::string secret = kSecret, pasted = kPasted, token = kToken;
    for (const char* d : {"codex", "agy", "token", "verified"}) fs::remove_all(fs::current_path() / d);
    program("codex", "sign-in", "printf '%s' '{\"auth_mode\":\"chatgpt\",\"tokens\":{\"id_token\":\"a." + secret +
                                    ".c\",\"access_token\":\"x\",\"refresh_token\":\"" + secret + "\"}}' > \"$HOME/.codex/auth.json\"");
    program("agy", "sign-in", "echo 'https://accounts.google.com/o?state=" + std::string(kAddress) + " '; printf 'Paste the code: '; read -r code; echo \"got $code\"\n"
                              "mkdir \"$HOME/.gemini/antigravity-cli\"; printf '%s' '{\"access_token\":\"" + secret +
                                  "\"}' > \"$HOME/.gemini/antigravity-cli/antigravity-oauth-token\"");
    program("token", "sign-in", "printf '%s\\r\\n' '" + token + "'");
    program("verified", "sign-in", "open 'https://claude.com/cai/oauth/authorize?redirect_uri=http%3A%2F%2Flocalhost%3A5%2Fc&state=" + std::string(kAddress) + "'\n"
                                   "echo 'visit: https://claude.com/cai/oauth/authorize?code=true&state=" + std::string(kAddress) + " '; read -r code\n"
                                   "printf '%s' '{\"claudeAiOauth\":{\"accessToken\":\"" + secret +
                                       "\",\"refreshToken\":\"r\",\"expiresAt\":4102444800000,\"scopes\":[\"user:inference\"]}}' > \"$HOME/.claude/.credentials.json\"");
    program("verified", "confirm", "echo '{\"loggedIn\":true,\"authMethod\":\"claude.ai\",\"apiProvider\":\"firstParty\",\"email\":\"p@example.com\"}'");

    LoginJob codex;
    codex.provider = "codex";
    codex.accept = [](std::string_view) { return 0; };
    LoginJob agy;
    agy.provider = "antigravity";
    LoginJob claude_token;
    claude_token.provider = "claude";
    claude_token.how = LoginJob::How::ClaudeToken;
    LoginJob verified;
    verified.provider = "claude";
    verified.how = LoginJob::How::ClaudeVerified;
    watched("codex", codex, LoginEnd::Kind::SignedIn, false);
    watched("agy", agy, LoginEnd::Kind::SignedIn, true);
    watched("token", claude_token, LoginEnd::Kind::Token, false);
    watched("verified", verified, LoginEnd::Kind::ClaudeLogin, true);

    // The search itself: a value freed as it was is found.
    left_behind = 0;
    watching = true;
    {
        auto* left = new std::string(kSecret);
        delete left;
    }
    watching = false;
    CHECK(left_behind != 0);
    std::printf("login_memory_test: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
