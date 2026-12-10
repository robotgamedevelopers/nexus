// A FAKE vendor CLI for the end-to-end sign-in tests of the harnesses whose login nexus runs through its sign-in helper
// (drivers/rpc/nexus_rpc/enroll.py): Codex, Grok and Muse (a local sign-in page) and Antigravity (a pasted code). It
// stands in for the vendor's own program, invoked exactly as that harness's module invokes the real one, and touches
// no real login, page or network: it prints a made-up vendor URL and never fetches it.
//
// The helper starts it with an environment made from scratch (account_runtime.process_env), so the provider is read
// from the variable only that provider's environment has: CODEX_HOME (codex), GROK_HOME (grok), TBH_CREDENTIAL_BACKEND
// (muse) or AGY_CLI_FORCE_FILE_TOKEN_STORAGE (antigravity), exactly one. Then its words must be the module's
// login_command exactly (codex_account, grok_account, muse_account, antigravity_account), with HOME, BROWSER and the
// provider's own directories as process_env sets them; anything else exits 2 and writes nothing (the sign-in's catalog
// refresh after a login asks it for more, and is told no).
//
// - Codex, Grok, Muse (a device or browser flow the vendor approves on its own site): it makes the directory its
//   grant goes in, leaves `fake-vendor-waiting` there, prints the vendor's URL (and Grok its device code), then waits
//   for `fake-vendor-approved` beside it, which the test's page fixture (tests/link/private_signin.py) leaves once the
//   local page has offered that URL: the vendor's approval. Then it writes the grant the module's grant_stamp takes,
//   0600, removes both markers and exits 0.
// - Antigravity: it prints Google's URL and asks for the authorization code, reads one line from its terminal (the
//   window's paste, through the server's runner and enroll.run_paste), and, when it is the fixture's code, writes the
//   file-backed token the module's grant_stamp takes and exits 0; a wrong code exits 1 with Google's `invalid_grant`.
// - Muse `serve` (the helper's subscription check, muse_account.check_grant): JSON-RPC lines on its standard input;
//   it answers initialize, account/read (signed in only when its HOME holds the grant) and usage/refresh (an active
//   subscription), and refuses every other method.
// - With no approval or code in 60 s it exits 4, so that no test hangs.
//
// The values are made up, named fixture, and found in nothing else.

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

// The grants' values, repeated in tests/link/link_e2e.cpp (privateSignIn, pastedSignIn), which searches for them.
const char* const kCodexAccess = "fixture-codex-access-Tq4m";
const char* const kGrokKey = "fixture-grok-key-Wd7p";
const char* const kMuseAccess = "fixture-muse-access-Hn2v";
const char* const kAgyAccess = "fixture-agy-access-Lc9x";
const char* const kAgyCode = "fixture-paste-code-Rb3k";
constexpr int kWaitSeconds = 60;

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v == nullptr ? std::string() : std::string(v);
}

std::string real(const std::string& path) {
    char buf[PATH_MAX];
    return ::realpath(path.c_str(), buf) == nullptr ? std::string() : std::string(buf);
}

int refuse(const std::string& why) {
    std::fprintf(stderr, "fake vendor: %s\n", why.c_str());
    return 2;
}

bool makeDir(const std::string& path) {
    return ::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST;
}

bool exists(const std::string& path) {
    struct stat st {};
    return ::lstat(path.c_str(), &st) == 0;
}

bool writePrivate(const std::string& path, const std::string& text) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && ::fsync(fd) == 0;
    return ::close(fd) == 0 && ok;
}

void say(const std::string& text) {
    std::fputs(text.c_str(), stdout);
    std::fflush(stdout);
}

// The vendor's approval, as the test's page fixture gives it: `fake-vendor-approved` in `dir`, polled.
bool approvedIn(const std::string& dir) {
    for (int i = 0; i < kWaitSeconds * 100; ++i) {
        if (exists(dir + "/fake-vendor-approved")) {
            ::unlink((dir + "/fake-vendor-approved").c_str());
            ::unlink((dir + "/fake-vendor-waiting").c_str());
            return true;
        }
        ::poll(nullptr, 0, 10);
    }
    return false;
}

// A device or browser flow: the markers and grant in `dir`, the URL printed, the approval waited for.
int approvedFlow(const std::string& dir, const std::string& prompt, const std::string& file, const std::string& grant) {
    if (!writePrivate(dir + "/fake-vendor-waiting", "")) return refuse("cannot write in " + dir);
    say(prompt);
    if (!approvedIn(dir)) {
        say("Timed out waiting for approval.\n");
        return 4;
    }
    if (!writePrivate(dir + "/" + file, grant)) return refuse("cannot write the grant in " + dir);
    say("Successfully logged in.\n");
    return 0;
}

bool words(int argc, char** argv, const std::vector<std::string>& expected) {
    if (argc - 1 != static_cast<int>(expected.size())) return false;
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (expected[i] != argv[i + 1]) return false;
    return true;
}

int codex(int argc, char** argv, const std::string& home) {
    if (!words(argc, argv, {"login", "-c", "forced_login_method=\"chatgpt\"", "-c",
                            "cli_auth_credentials_store=\"file\""}))
        return refuse("codex: not the login command of codex_account.login_command");
    const std::string state = env("CODEX_HOME");
    if (state != home + "/.codex") return refuse("codex: CODEX_HOME is not $HOME/.codex");
    if (!makeDir(state)) return refuse("codex: no CODEX_HOME");
    return approvedFlow(state,
        "Starting local login server on http://localhost:1455.\nIf your browser did not open, navigate to this URL to "
        "authenticate:\n\nhttps://auth.openai.com/oauth/authorize?response_type=code&client_id=fixture-client"
        "&redirect_uri=http%3A%2F%2Flocalhost%3A1455%2Fauth%2Fcallback&state=fixtureStateCodex\n\n",
        "auth.json",
        std::string("{\"auth_mode\":\"chatgpt\",\"tokens\":{\"id_token\":\"fixture-codex-id\",\"access_token\":\"") +
            kCodexAccess + "\",\"refresh_token\":\"fixture-codex-refresh\"}}\n");
}

int grok(int argc, char** argv, const std::string& home) {
    if (!words(argc, argv, {"login", "--device-auth"}))
        return refuse("grok: not the login command of grok_account.login_command");
    const std::string state = env("GROK_HOME");
    if (state != home + "/.grok" || env("TMPDIR") != state + "/tmp")
        return refuse("grok: GROK_HOME or TMPDIR is not where process_env puts them");
    return approvedFlow(state,
        "To sign in, open https://accounts.x.ai/device on any device\nand enter the code FXTR-0001\n",
        "auth.json",
        std::string("{\"https://auth.x.ai::b1a00492-073a-47ea-816f-4c329264a828\":{\"auth_mode\":\"oidc\","
                    "\"oidc_issuer\":\"https://auth.x.ai\",\"oidc_client_id\":\"b1a00492-073a-47ea-816f-4c329264a828\","
                    "\"user_id\":\"fixture-user\",\"key\":\"") + kGrokKey +
            "\",\"create_time\":\"2026-01-01T00:00:00+00:00\",\"expires_at\":null,"
            "\"refresh_token\":\"fixture-grok-refresh\"}}\n");
}

// The `"name": value` of a JSON-RPC line, as Python's json.dumps writes it: a number or a string, unescaped.
std::string field(const std::string& line, const std::string& name) {
    std::size_t at = line.find("\"" + name + "\"");
    if (at == std::string::npos) return {};
    at = line.find(':', at);
    if (at == std::string::npos) return {};
    ++at;
    while (at < line.size() && line[at] == ' ') ++at;
    if (at < line.size() && line[at] == '"') {
        const std::size_t end = line.find('"', at + 1);
        return end == std::string::npos ? std::string() : line.substr(at + 1, end - at - 1);
    }
    std::size_t end = at;
    while (end < line.size() && line[end] >= '0' && line[end] <= '9') ++end;
    return line.substr(at, end - at);
}

int museServe(int argc, char** argv, const std::string& home) {
    bool meta = false;
    for (int i = 1; i + 1 < argc; ++i)
        meta = meta || (std::strcmp(argv[i], "--provider") == 0 && std::strcmp(argv[i + 1], "meta") == 0);
    if (!meta) return refuse("muse: serve without --provider meta");
    const bool signedIn = exists(home + "/.config/muse/auth.json");
    std::string line;
    while (std::getline(std::cin, line)) {
        const std::string id = field(line, "id");
        const std::string method = field(line, "method");
        if (id.empty()) continue;   // a notification (initialized)
        std::string body;
        if (method == "initialize") {
            body = "\"result\":{}";
        } else if (method == "account/read") {
            body = signedIn ? "\"result\":{\"state\":\"accountLogin\",\"credentialRequired\":true}"
                            : "\"result\":{\"state\":\"loggedOut\"}";
        } else if (method == "usage/refresh" && signedIn) {
            body = "\"result\":{\"subscriptionActive\":true,\"tierName\":\"fixture\"}";
        } else {
            body = "\"error\":{\"code\":-32601,\"message\":\"not in the fixture\"}";
        }
        say("{\"jsonrpc\":\"2.0\",\"id\":" + id + "," + body + "}\n");
    }
    return 0;
}

int muse(int argc, char** argv, const std::string& home) {
    if (argc >= 2 && std::strcmp(argv[1], "serve") == 0) return museServe(argc, argv, home);
    if (!words(argc, argv, {"login"})) return refuse("muse: not the login command of muse_account.login_command");
    if (env("TBH_CREDENTIAL_BACKEND") != "file") return refuse("muse: credentials not file-backed");
    const std::string state = home + "/.config/muse";
    if (!makeDir(home + "/.config") || !makeDir(state)) return refuse("muse: cannot make " + state);
    return approvedFlow(state,
        "Opening your browser to sign in to Meta.\nIf it does not open, visit:\n"
        "https://auth.meta.com/fixture/authorize?client_id=fixture-client&state=fixtureStateMuse\n",
        "auth.json",
        std::string("{\"providers\":{\"meta\":{\"mechanism\":\"oauth\",\"access_token\":\"") + kMuseAccess +
            "\",\"refresh_token\":\"fixture-muse-refresh\"}}}\n");
}

int antigravity(int argc, char** argv, const std::string& home) {
    if (argc != 7 || !words(argc, argv, {"acp", "--disable-telemetry", "--gemini-dir", argv[4], "--cli_dir_name=.",
                                         "--login"}))
        return refuse("antigravity: not the login command of antigravity_account.login_command");
    const std::string data = argv[4];
    if (real(data) != real(home + "/.gemini") || env("TMPDIR") != home + "/tmp")
        return refuse("antigravity: --gemini-dir or TMPDIR is not under HOME as the module puts them");
    const std::string vendor = data + "/antigravity-cli";
    if (!makeDir(vendor)) return refuse("antigravity: cannot make " + vendor);
    say("Sign in with Google:\nhttps://accounts.google.com/o/oauth2/v2/auth?client_id=fixture-client.example.test"
        "&redirect_uri=https%3A%2F%2Fcodeassist.example.test%2Fauthcode&state=fixtureStateAgy\n\n"
        "Enter the authorization code: ");
    pollfd in{0, POLLIN, 0};
    std::string code;
    char c = 0;
    while (::poll(&in, 1, kWaitSeconds * 1000) == 1 && ::read(0, &c, 1) == 1 && c != '\n') {
        if (c != '\r') code += c;
        if (code.size() > 4096) break;
    }
    if (code.empty()) {
        say("\nTimed out waiting for the authorization code.\n");
        return 4;
    }
    if (code != kAgyCode) {
        say("\nError: invalid_grant\n");
        return 1;
    }
    if (!writePrivate(vendor + "/antigravity-oauth-token",
                      std::string("{\"token\":{\"access_token\":\"") + kAgyAccess +
                          "\",\"refresh_token\":\"fixture-agy-refresh\",\"token_type\":\"Bearer\"}}\n"))
        return refuse("antigravity: cannot write the token");
    say("\nSigned in.\n");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string home = env("HOME");
    if (home.empty() || home.front() != '/') return refuse("no absolute HOME");
    if (env("BROWSER") != "/usr/bin/false") return refuse("BROWSER is not /usr/bin/false: a login could open one");
    const bool isCodex = !env("CODEX_HOME").empty();
    const bool isGrok = !env("GROK_HOME").empty();
    const bool isMuse = !env("TBH_CREDENTIAL_BACKEND").empty();
    const bool isAgy = !env("AGY_CLI_FORCE_FILE_TOKEN_STORAGE").empty();
    if (isCodex + isGrok + isMuse + isAgy != 1) return refuse("not exactly one provider's environment");
    if (isCodex) return codex(argc, argv, home);
    if (isGrok) return grok(argc, argv, home);
    if (isMuse) return muse(argc, argv, home);
    return antigravity(argc, argv, home);
}
