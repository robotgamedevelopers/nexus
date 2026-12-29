// A sign-in from start to end against made-up vendors (login_run.h): small shell programs that print what v1 recorded
// of the real ones and write the file a real one writes. Functional: it starts processes, on a terminal and on this
// machine's loopback, in its own directory. No wall (app/tests/engine_sign_in_test.cpp has it), no real vendor, no
// network, no browser. Every value is made up, and looked for afterwards in all that was said and left.
#include "leak_scan.h"
#include "login_home.h"
#include "login_run.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>

namespace {

namespace fs = std::filesystem;
using namespace nexus::app::signin;
using Kind = LoginEnd::Kind;

int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

const std::string kSecret = "fakeRt8vQmTrXw4kGdHbN2pL7cJ9sZ1";
const std::string kPasted = "4/0AfakePqZ8wX3cV6bN9mA2sD5fG7hJ1kL4pO";
const std::string kToken = "sk-ant-oat01-fakeTkZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iU" + std::string(55, 'q') + "AA";
const std::string kCodex = R"({"auth_mode":"chatgpt","tokens":{"id_token":"a.b.c","access_token":"x","refresh_token":")" + kSecret + "\"}}";
const std::string kMuse = R"({"providers":{"meta":{"mechanism":"oauth","access_token":")" + kSecret + "\"}}}";
const std::string kGoogle = R"({"token":{"access_token":")" + kSecret + "\"}}";
const std::string kCallback = "https://claude.com/cai/oauth/authorize?redirect_uri=http%3A%2F%2Flocalhost%3A54545%2Fcallback&state=fakeState";
const std::string kPastePage = "https://claude.com/cai/oauth/authorize?code=true&state=fakeState";

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// Removes a test's directory, with those in it that nobody may enter (way-directory, and what it is moved aside to).
void clear(const std::filesystem::path& base) {
    std::error_code ec;
    std::filesystem::permissions(base / ".signin-home", std::filesystem::perms::owner_all, ec);
    std::filesystem::permissions(base / "home/.gemini", std::filesystem::perms::owner_all, ec);
    for (std::filesystem::directory_iterator it(base / "home/.gemini", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        if (it->is_directory(one)) std::filesystem::permissions(it->path(), std::filesystem::perms::owner_all, one);
    }
    std::filesystem::remove_all(base);
}

// One sign-in on a thread of its own, as the engine runs it.
struct Rig {
    fs::path base;
    fs::path home;
    LoginJob job;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<LoginSaid> said;
    LoginEnd end;
    std::thread thread;

    explicit Rig(const std::string& name, const std::string& provider, const std::string& signs_in,
                 const std::string& confirms = "exit 1") {
        base = fs::canonical(fs::current_path()) / ("login-run-" + name);
        clear(base);
        home = base / "home";
        fs::create_directories(home);
        fs::permissions(home, fs::perms::owner_all);
        script("sign-in", signs_in);
        script("confirm", confirms);
        job.provider = provider;
        job.device = provider != "codex";
        job.home = home.string();
        job.kill_grace_ms = 300;
        job.inbox = std::make_shared<LoginInbox>();
        job.command = [this](LoginJob::Step step, const std::string& stage, const std::string&, LoginCommand& out, std::string*) {
            out.argv = {"/bin/sh", (base / (step == LoginJob::Step::SignIn ? "sign-in" : "confirm")).string()};
            out.env = {"HOME=" + stage, "PATH=" + stage + "/bin:/usr/bin:/bin", "BROWSER=" + stage + "/bin/open"};
            return true;
        };
        job.says = [this](LoginSaid s) {
            const std::lock_guard<std::mutex> lock(mu);
            said.push_back(std::move(s));
            cv.notify_all();
        };
    }
    ~Rig() {
        if (thread.joinable()) {
            job.inbox->stop();
            thread.join();
        }
        clear(base);
    }
    void script(const std::string& name, const std::string& text) { std::ofstream(base / name) << "umask 077\n" << text << "\n"; }
    void go() { thread = std::thread([this] { end = run_login(job); }); }
    // What it said of `kind`, waited for; empty when it never did.
    std::string heard(LoginSaid::Kind kind, int wait_s = 20) {
        std::unique_lock<std::mutex> lock(mu);
        std::string out;
        cv.wait_for(lock, std::chrono::seconds(wait_s), [&] {
            for (const LoginSaid& s : said) {
                if (s.kind == kind) {
                    out = kind == LoginSaid::Kind::CodeWanted ? "wanted" : s.value.bytes();
                    return true;
                }
            }
            return false;
        });
        return out;
    }
    LoginEnd& finish() {
        if (!thread.joinable()) go();
        thread.join();
        // Nothing secret was said to the log, and nothing of the sign-in is left behind but its login.
        const nexus::test::LeakScan scans[] = {nexus::test::LeakScan(kSecret), nexus::test::LeakScan(kPasted), nexus::test::LeakScan(kToken)};
        for (const LoginSaid& s : said) {
            for (const auto& scan : scans) CHECK(!scan.in(s.line));
        }
        for (const auto& scan : scans) CHECK(!scan.in(end.why));
        // Beside the home: its lock, and nothing else. In it: nothing of the sign-in's at all.
        for (const auto& e : fs::directory_iterator(base / ".signin-home")) CHECK(e.path().filename() == "lock");
        for (const auto& e : fs::directory_iterator(home)) CHECK(e.path().filename().string().rfind("stage-", 0) != 0);
        return end;
    }
};

// One request to the page, as a browser makes it.
std::string fetch(const std::string& url, const std::string& more = {}, const std::string& suffix = {}) {
    const std::size_t slash = url.find('/', 7);
    const std::string host = url.substr(7, slash - 7);
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    at.sin_port = htons(static_cast<std::uint16_t>(std::stoi(host.substr(host.find(':') + 1))));
    std::string out;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0) {
        const std::string request = "GET " + url.substr(slash) + suffix + " HTTP/1.1\r\nHost: " + host + "\r\n" + more + "\r\n";
        (void)!::write(fd, request.data(), request.size());
        char buf[4096];
        for (ssize_t n = 0; (n = ::read(fd, buf, sizeof buf)) > 0;) out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
}

std::string cookie_of(const std::string& response) {
    const std::size_t at = response.find("nexus_signin=");
    return at == std::string::npos ? std::string() : "Cookie: " + response.substr(at, 13 + 64) + "\r\n";
}

const std::string kGrokSays = "echo 'Visit https://accounts.x.ai/device and enter FXTR-0001 there'\n";

void codex_device() {
    Rig r("codex-device", "codex",
          "printf 'Open \\033[94mhttps://auth.openai.com/codex/device\\033[0m\\r\\nEnter this one-time code (soon)\\r\\n  QX7P-4JK2N\\r\\n'\n"
          "while [ ! -e '" + (fs::canonical(fs::current_path()) / "login-run-codex-device/approved").string() + "' ]; do sleep 0.05; done\n"
          "[ -t 0 ] || exit 9\nprintf '%s' '" + kCodex + "' > \"$HOME/.codex/auth.json\"\n");
    r.job.device = true;
    std::ofstream(r.home / "keep") << "x";
    fs::create_directories(r.home / ".codex");
    std::ofstream(r.home / ".codex/auth.json") << "old";
    r.go();
    const std::string url = r.heard(LoginSaid::Kind::Url);
    CHECK(isLocalSignInPage(url));
    CHECK(r.heard(LoginSaid::Kind::Page) == "https://auth.openai.com/codex/device?user_code=QX7P-4JK2N");
    CHECK(read(r.home / ".codex/auth.json") == "old");      // the login that is there is not touched meanwhile
    // The page itself, for a window on this machine.
    const std::string page = fetch(url);
    const std::string cookie = cookie_of(page);
    CHECK(page.find("200 OK") != std::string::npos && !cookie.empty());
    CHECK(fetch(url, cookie, "/status").find("\"code\":\"QX7P-4JK2N\"") != std::string::npos);
    CHECK(fetch(url).find(" 403 ") != std::string::npos);
    std::ofstream(r.base / "approved") << "x";
    std::string last;
    for (int i = 0; i < 400 && last.find("\"done\"") == std::string::npos; ++i) {
        last = fetch(url, cookie, "/status");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(last.find("\"says\":\"done\"") != std::string::npos);
    CHECK(r.finish().kind == Kind::SignedIn);
    CHECK(read(r.home / ".codex/auth.json") == kCodex && fs::exists(r.home / "keep"));
    CHECK((fs::status(r.home / ".codex/auth.json").permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
}

void codex_browser() {
    // Codex's browser login starts when its page is opened, and the page goes on by itself.
    Rig r("codex-browser", "codex",
          ": > \"" + (fs::canonical(fs::current_path()) / "login-run-codex-browser/started").string() + "\"\n"
          "echo 'https://auth.openai.com/oauth/authorize?client_id=fake&redirect_uri=http%3A%2F%2Flocalhost%3A1455%2Fauth%2Fcallback'\n"
          "sleep 0.5\nprintf '%s' '" + kCodex + "' > \"$HOME/.codex/auth.json\"\n");
    r.go();
    const std::string url = r.heard(LoginSaid::Kind::Url);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!fs::exists(r.base / "started"));
    const std::string page = fetch(url);
    CHECK(page.find("follows = true") != std::string::npos);
    CHECK(r.finish().kind == Kind::SignedIn && read(r.home / ".codex/auth.json") == kCodex);
    CHECK(r.heard(LoginSaid::Kind::Page, 0).empty());
}

void codex_refusals() {
    {
        Rig r("codex-off", "codex", "echo 'Error: device code login is not enabled for this server.'; exit 1");
        r.job.device = true;
        CHECK(r.finish().kind == Kind::Ended && r.end.why == "it exited 24");
    }
    {   // Exit 0 and no login, or half a one, or an API key, is no sign-in: the login that was there stays.
        for (const std::string& left : {std::string(), kCodex.substr(0, 40), std::string(R"({"OPENAI_API_KEY":"sk-made-up"})")}) {
            Rig r("codex-half", "codex", left.empty() ? "exit 0" : "printf '%s' '" + left + "' > \"$HOME/.codex/auth.json\"");
            r.job.device = true;
            fs::create_directories(r.home / ".codex");
            std::ofstream(r.home / ".codex/auth.json") << "old";
            CHECK(r.finish().kind == Kind::Ended && r.end.why == "it exited 23" && read(r.home / ".codex/auth.json") == "old");
        }
    }
    {   // Another identity's login, for an account that is listed as a personal one.
        Rig r("codex-other", "codex", "printf '%s' '" + kCodex + "' > \"$HOME/.codex/auth.json\"");
        r.job.device = true;
        r.job.accept = [](std::string_view) { return 11; };
        CHECK(r.finish().kind == Kind::Ended && r.end.why == "it exited 11" && !fs::exists(r.home / ".codex/auth.json"));
        sweep_login(r.home.string(), "codex", "");       // and no later start, which knows of no such rule, takes it up
        CHECK(!fs::exists(r.home / ".codex/auth.json"));
    }
    {   // Its login is a link to somewhere else: never followed.
        Rig r("codex-link", "codex", "printf '%s' '" + kCodex + "' > \"$HOME/real\"; ln -s ../real \"$HOME/.codex/auth.json\"");
        r.job.device = true;
        CHECK(r.finish().kind == Kind::Ended && !fs::exists(fs::symlink_status(r.home / ".codex/auth.json")));
    }
}

// The vendor's word is on one login. What a killed run left is asked about, and given up as the account's own login was
// renewed meanwhile; the login made next is asked about itself, and refused.
void confirmed_once_each() {
    const fs::path base = fs::canonical(fs::current_path()) / "login-run-confirmed";
    clear(base);
    const fs::path home = base / "home";
    const auto login = [](const std::string& key) {
        return R"({"providers":{"meta":{"mechanism":"oauth","access_token":")" + key + "\"}}}";
    };
    const auto put = [](const fs::path& under, const std::string& text) {
        fs::create_directories(under / ".config/muse");
        fs::permissions(under / ".config", fs::perms::owner_all);
        fs::permissions(under / ".config/muse", fs::perms::owner_all);
        std::ofstream(under / ".config/muse/auth.json") << text;
        fs::permissions(under / ".config/muse/auth.json", fs::perms::owner_read | fs::perms::owner_write);
    };
    fs::create_directories(home);
    fs::permissions(home, fs::perms::owner_all);
    put(home, login("first"));
    std::string why;
    {
        LoginHome::Env env;
        env.confirm = [](const std::string&) { return LoginHome::Confirmed::Unreachable; };
        const auto run = LoginHome::open(home.string(), "muse", std::move(env), &why);
        CHECK(run != nullptr);
        put(run->make_stage(&why), login("second"));
        CHECK(run->commit() == login_status::kUnconfirmed);     // it stays for the next run
    }
    std::vector<std::string> asked;
    LoginHome::Env env;
    env.confirm = [&](const std::string& stage) {
        asked.push_back(read(fs::path(stage) / ".config/muse/auth.json"));
        if (asked.size() > 1) return LoginHome::Confirmed::No;
        put(home, login("renewed"));
        return LoginHome::Confirmed::Yes;
    };
    const auto run = LoginHome::open(home.string(), "muse", std::move(env), &why);
    CHECK(run != nullptr && run->settle() == login_status::kFailed);
    put(run->make_stage(&why), login("third"));
    CHECK(run->commit() == login_status::kFailed);
    CHECK(asked.size() == 2 && asked[1] == login("third"));
    CHECK(read(home / ".config/muse/auth.json") == login("renewed"));
    clear(base);
}

// A login lands for the account it was made for, or not at all: one that a run of ada's left, still to be asked about, is
// given up by pat's sign-in into the same home and by a start of the server that has the home as pat's.
void never_anothers() {
    const fs::path base = fs::canonical(fs::current_path()) / "login-run-anothers";
    const std::string made = R"({"providers":{"meta":{"mechanism":"oauth","access_token":"made-up"}}})";
    for (const bool sweeps : {false, true}) {
        clear(base);
        const fs::path home = base / "home";
        fs::create_directories(home);
        fs::permissions(home, fs::perms::owner_all);
        std::string why;
        const auto open = [&](const std::string& account, LoginHome::Confirmed says) {
            LoginHome::Env env;
            env.account = account;
            env.confirm = [says](const std::string&) { return says; };
            // One that is killed before the move leaves a login that only has to be moved.
            env.step = [=](const char* change) {
                if (sweeps && account == "ada" && std::string(change) == "promote") throw 1;
            };
            return LoginHome::open(home.string(), "muse", std::move(env), &why);
        };
        {
            const auto run = open("ada", sweeps ? LoginHome::Confirmed::Yes : LoginHome::Confirmed::Unreachable);
            const fs::path file = fs::path(run->make_stage(&why)) / ".config/muse/auth.json";
            fs::create_directories(file.parent_path());
            fs::permissions(file.parent_path().parent_path(), fs::perms::owner_all);
            fs::permissions(file.parent_path(), fs::perms::owner_all);
            std::ofstream(file) << made;
            fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
            int out = login_status::kUnconfirmed;
            try {
                out = run->commit();
            } catch (int) {
                run->killed();
            }
            CHECK(out == login_status::kUnconfirmed && run->journalled() && login_pending(home.string()));
        }
        if (sweeps) sweep_login(home.string(), "muse", "pat");
        const auto run = open("pat", LoginHome::Confirmed::Yes);
        CHECK(run != nullptr && run->journalled() != sweeps && run->settle() == login_status::kFailed);
        CHECK(!run->journalled() && !fs::exists(home / ".config/muse/auth.json"));
    }
    clear(base);
}

// A run was killed before its move, and the disk cannot say for a moment what it left: the record and the login in its
// stage stay, and the next look finishes it. Nobody signs in again.
void unread_for_a_moment() {
    const fs::path base = fs::canonical(fs::current_path()) / "login-run-unread";
    const std::string made = R"({"providers":{"meta":{"mechanism":"oauth","access_token":"made-up"}}})";
    for (const std::string which : {"record", "journal", "stage"}) {
        clear(base);
        const fs::path home = base / "home";
        fs::create_directories(home);
        fs::permissions(home, fs::perms::owner_all);
        std::string why, bad;
        const auto open = [&](bool killed) {
            LoginHome::Env env;
            env.step = [killed](const char* change) {
                if (killed && std::string(change) == "promote") throw 1;
            };
            env.look = [&bad](const char* look) { return bad == look ? EIO : 0; };
            return LoginHome::open(home.string(), "muse", std::move(env), &why);
        };
        {
            const auto run = open(true);
            const fs::path file = fs::path(run->make_stage(&why)) / ".config/muse/auth.json";
            fs::create_directories(file.parent_path());
            fs::permissions(file.parent_path().parent_path(), fs::perms::owner_all);
            fs::permissions(file.parent_path(), fs::perms::owner_all);
            std::ofstream(file) << made;
            fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
            if (which == "journal") {       // nothing is written over a record that could not be looked for
                bad = which;
                CHECK(run->commit() == LoginHome::kAgain && fs::exists(file));
                bad.clear();
            }
            try {
                (void)run->commit();
                CHECK(false);
            } catch (int) {
                run->killed();
            }
        }
        bad = which;
        {
            const auto run = open(false);
            CHECK(run->settle() == (which == "journal" ? login_status::kOk : LoginHome::kAgain));
        }
        bad.clear();
        const auto run = open(false);
        CHECK(run->settle() == (which == "journal" ? login_status::kFailed : login_status::kOk));     // kFailed: none was left
        CHECK(read(home / ".config/muse/auth.json") == made && !run->journalled());
    }
    clear(base);
}

// As above, for each look at the login itself and the directories on the way to it, one at a time: whichever of them the
// disk cannot answer, nothing of the sign-in is thrown away, and the look after it finishes it.
void unread_on_the_way() {
    const fs::path base = fs::canonical(fs::current_path()) / "login-run-unread-way";
    const std::string made = R"({"providers":{"meta":{"mechanism":"oauth","access_token":"made-up"}}})";
    for (const std::string which : {"directory", "login", "login read"}) {
        int failed = 0;
        for (int nth = 1; nth <= 32; ++nth) {
            clear(base);
            const fs::path home = base / "home";
            fs::create_directories(home);
            fs::permissions(home, fs::perms::owner_all);
            std::string why;
            int at = 0;     // of the looks at `which`, the one the disk does not answer; 0: it answers all
            int seen = 0;
            const auto open = [&](bool killed) {
                LoginHome::Env env;
                env.step = [killed](const char* change) {
                    if (killed && std::string(change) == "promote") throw 1;
                };
                env.look = [&](const char* look) { return which == look && ++seen == at ? EIO : 0; };
                return LoginHome::open(home.string(), "muse", std::move(env), &why);
            };
            {
                const auto run = open(true);
                const fs::path file = fs::path(run->make_stage(&why)) / ".config/muse/auth.json";
                fs::create_directories(file.parent_path());
                fs::permissions(file.parent_path().parent_path(), fs::perms::owner_all);
                fs::permissions(file.parent_path(), fs::perms::owner_all);
                std::ofstream(file) << made;
                fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
                try {
                    (void)run->commit();
                    CHECK(false);
                } catch (int) {
                    run->killed();
                }
            }
            seen = 0;
            at = nth;
            const int first = open(false)->settle();
            const bool reached = seen >= nth;
            at = 0;
            if (!reached) {
                CHECK(first == login_status::kOk);
                break;
            }
            ++failed;
            CHECK(first == LoginHome::kAgain);
            const auto run = open(false);
            CHECK(run->settle() == login_status::kOk);
            CHECK(read(home / ".config/muse/auth.json") == made && !run->journalled());
        }
        CHECK(failed != 0 && failed < 32);
    }
    clear(base);
}

// The home is an AI's: whatever it left where the login goes is moved out of the way, and never followed.
void obstructed() {
    const std::string saves = "mkdir \"$HOME/.gemini/antigravity-cli\"; printf '%s' '" + kGoogle +
                              "' > \"$HOME/.gemini/antigravity-cli/antigravity-oauth-token\"\n";
    const auto placed = [](const Rig& r) { return read(r.home / ".gemini/antigravity-cli/antigravity-oauth-token") == kGoogle; };
    {
        Rig r("way-link", "antigravity", saves);
        fs::create_directories(r.home / ".gemini");
        fs::create_directories(r.base / "elsewhere");
        fs::create_directory_symlink(r.base / "elsewhere", r.home / ".gemini/antigravity-cli");
        CHECK(r.finish().kind == Kind::SignedIn && placed(r) && fs::is_empty(r.base / "elsewhere"));
    }
    {
        Rig r("way-file", "antigravity", saves);
        fs::create_directories(r.home / ".gemini");
        std::ofstream(r.home / ".gemini/antigravity-cli") << "x";
        CHECK(r.finish().kind == Kind::SignedIn && placed(r));
    }
    {
        Rig r("way-directory", "antigravity", saves);
        fs::create_directories(r.home / ".gemini/antigravity-cli/antigravity-oauth-token/deep");
        fs::permissions(r.home / ".gemini", fs::perms::all);
        fs::permissions(r.home / ".gemini/antigravity-cli", fs::perms::none);
        CHECK(r.finish().kind == Kind::SignedIn && placed(r));
    }
    for (const bool file : {false, true}) {     // Shut to its own user: a login nobody can use is none, and the new one takes its place.
        Rig r(file ? "way-shut-file" : "way-shut", "codex", "printf '%s' '" + kCodex + "' > \"$HOME/.codex/auth.json\"");
        r.job.device = true;
        fs::create_directories(r.home / ".codex");
        fs::permissions(r.home / ".codex", fs::perms::owner_all);
        std::ofstream(r.home / ".codex/auth.json") << "old";
        fs::permissions(file ? r.home / ".codex/auth.json" : r.home / ".codex", fs::perms::none);
        CHECK(r.finish().kind == Kind::SignedIn && read(r.home / ".codex/auth.json") == kCodex);
        for (const auto& left : fs::directory_iterator(r.home)) fs::permissions(left.path(), fs::perms::owner_all);
    }
    {   // Its own login renewed while the person signs in: the person's is the newer word.
        Rig r("way-renewed", "codex", "printf '%s' '" + kCodex + "' > \"$HOME/../../home/.codex/auth.json\"; chmod 600 \"$HOME/../../home/.codex/auth.json\"\n"
                                      "sed 's/a.b.c/d.e.f/' \"$HOME/../../home/.codex/auth.json\" > \"$HOME/.codex/auth.json\"");
        r.job.device = true;
        fs::create_directories(r.home / ".codex");
        fs::permissions(r.home / ".codex", fs::perms::owner_all);
        std::ofstream(r.home / ".codex/auth.json") << "old";
        CHECK(r.finish().kind == Kind::SignedIn && read(r.home / ".codex/auth.json").find("d.e.f") != std::string::npos);
    }
    {   // Another AI shut the sign-in's own directory and its lock: opened again.
        Rig r("way-work", "codex", "printf '%s' '" + kCodex + "' > \"$HOME/.codex/auth.json\"");
        r.job.device = true;
        CHECK(r.finish().kind == Kind::SignedIn);
        fs::permissions(r.base / ".signin-home/lock", fs::perms::none);
        fs::permissions(r.base / ".signin-home", fs::perms::none);
        fs::permissions(r.home, fs::perms::none);
        std::string why;
        CHECK(LoginHome::open(r.home.string(), "codex", {}, &why) != nullptr);
        std::ofstream(r.base / ".signin-home/record") << "not one";
        fs::permissions(r.base / ".signin-home/record", fs::perms::none);
        fs::permissions(r.home, fs::perms::all);
        const auto again = LoginHome::open(r.home.string(), "codex", {}, &why);
        CHECK(again != nullptr && again->settle() == login_status::kFailed);    // read, and given up as no record of ours
    }
    {   // The home's own lock is no lock of ours: an AI that holds one there keeps nobody out.
        Rig r("way-lock", "codex", "printf '%s' '" + kCodex + "' > \"$HOME/.codex/auth.json\"");
        r.job.device = true;
        for (const char* name : {"lock", ".nexus-sign-in.lock"}) std::ofstream(r.home / name) << "x";
        CHECK(r.finish().kind == Kind::SignedIn);
    }
}

void antigravity() {
    const std::string asks = "echo 'Go to https://accounts.google.com/o/oauth2/auth?x=1'\nprintf 'Paste the code: '\nread -r code\n";
    const std::string saves = "mkdir \"$HOME/.gemini/antigravity-cli\"; printf '%s' '" + kGoogle +
                              "' > \"$HOME/.gemini/antigravity-cli/antigravity-oauth-token\"\n";
    {
        Rig r("agy", "antigravity", asks + "[ \"$code\" = '" + kPasted + "' ] || exit 1\n" + saves);
        r.go();
        CHECK(r.heard(LoginSaid::Kind::Url) == "https://accounts.google.com/o/oauth2/auth?x=1");
        CHECK(r.heard(LoginSaid::Kind::CodeWanted) == "wanted");
        r.job.inbox->code(SecretValue("two words"));    // no code: dropped, and the next is still taken
        r.job.inbox->code(SecretValue(kPasted));
        r.job.inbox->code(SecretValue("another"));      // one alone
        CHECK(r.finish().kind == Kind::SignedIn);
        CHECK(read(r.home / ".gemini/antigravity-cli/antigravity-oauth-token") == kGoogle);
    }
    {
        Rig r("agy-refused", "antigravity", asks + "echo 'invalid_grant'; exit 1");
        r.go();
        CHECK(r.heard(LoginSaid::Kind::CodeWanted) == "wanted");
        r.job.inbox->code(SecretValue(kPasted));
        CHECK(r.finish().why == "it exited 21");
    }
    {   // A second question is a refusal of the first answer: the run ends itself.
        Rig r("agy-again", "antigravity", asks + "echo; printf 'Enter the code: '; read -r code; sleep 60");
        r.go();
        CHECK(r.heard(LoginSaid::Kind::CodeWanted) == "wanted");
        r.job.inbox->code(SecretValue(kPasted));
        CHECK(r.finish().why == "it exited 24");
    }
}

void muse() {
    const std::string signs = "echo 'https://auth.meta.com/device code ABCD-1234 '\nmkdir -p \"$HOME/.config/muse\"\nprintf '%s' '" + kMuse +
                              "' > \"$HOME/.config/muse/auth.json\"\n";
    const auto server = [](const std::string& account, const std::string& usage) {
        return "while read -r l; do case \"$l\" in\n"
               "*'\"initialize\"'*) echo '{\"method\":\"noise\"}'; echo '{\"id\":1,\"result\":{}}' ;;\n"
               "*account/read*) echo '{\"id\":2," + account + "}' ;;\n*usage/refresh*) echo '{\"id\":3," + usage + "}' ;;\nesac; done";
    };
    const std::string in = "\"result\":{\"state\":\"accountLogin\",\"credentialRequired\":true}";
    {
        Rig r("muse", "muse", signs + "exit 3", server(in, "\"result\":{\"subscriptionActive\":true}"));    // its own exit says little
        CHECK(r.finish().kind == Kind::SignedIn && read(r.home / ".config/muse/auth.json") == kMuse);
        CHECK(r.heard(LoginSaid::Kind::Page, 0) == "https://auth.meta.com/device?user_code=ABCD-1234");
    }
    for (const std::string& no : {server("\"result\":{\"state\":\"loggedOut\"}", ""), server(in, "\"result\":{\"subscriptionActive\":false}")}) {
        Rig r("muse-no", "muse", signs, no);
        CHECK(r.finish().kind == Kind::Ended && !fs::exists(r.home / ".config/muse/auth.json"));
        CHECK(r.end.why != "it exited 25");     // Muse said no: it was not merely out of reach
    }
    {
        // Not to be reached: no sign-in now. The next one asks again first, and has it without a browser.
        Rig r("muse-later", "muse", signs, "exit 1");
        r.thread = std::thread([&] { r.end = run_login(r.job); });
        r.thread.join();
        CHECK(r.end.kind == Kind::Ended && r.end.why == "it exited 25" && fs::exists(r.base / ".signin-home/record"));
        r.script("confirm", server(in, "\"result\":{\"subscriptionActive\":true}"));
        r.script("sign-in", "exit 1");
        CHECK(r.finish().kind == Kind::SignedIn && read(r.home / ".config/muse/auth.json") == kMuse);
    }
}

void claude() {
    const std::string opens = "open '" + kCallback + "' || exit 8\n";
    {
        Rig r("claude-token", "claude", opens + "printf 'example sk-ant-oat01-short\\r\\n%s\\r\\n' '" + kToken + "'");
        r.job.how = LoginJob::How::ClaudeToken;
        r.job.device = false;
        CHECK(r.finish().kind == Kind::Token && r.end.value.bytes() == kToken);
        CHECK(r.heard(LoginSaid::Kind::Url, 0) == kCallback);
    }
    const std::string verified = opens + "echo 'If it did not open, visit: " + kPastePage + " '\nprintf 'Paste code here if prompted > '\nread -r code\n"
                                 "[ \"$code\" = '" + kPasted + "' ] || exit 7\nprintf '%s' '{\"claudeAiOauth\":{\"accessToken\":\"" + kSecret +
                                 "\",\"refreshToken\":\"r\",\"expiresAt\":4102444800000,\"scopes\":[\"user:inference\"]}}' > \"$HOME/.claude/.credentials.json\"\n";
    const std::string status = "echo '{\"loggedIn\":true,\"authMethod\":\"claude.ai\",\"apiProvider\":\"firstParty\",\"email\":\"pat@example.com\"}'";
    {
        Rig r("claude-verified", "claude", verified, status);
        r.job.how = LoginJob::How::ClaudeVerified;
        r.job.device = false;
        r.go();
        CHECK(r.heard(LoginSaid::Kind::Url) == kCallback && r.heard(LoginSaid::Kind::Page) == kPastePage);
        r.job.inbox->code(SecretValue(kPasted));
        CHECK(r.finish().kind == Kind::ClaudeLogin && r.end.email == "pat@example.com");
        CHECK(r.end.value.bytes().find("\"version\":1,\"email\":\"pat@example.com\",\"credential\":{\"accessToken\":\"" + kSecret) != std::string::npos);
    }
    {   // It says who signed in, or there is no sign-in.
        Rig r("claude-nobody", "claude", "printf x > \"$HOME/.claude/.credentials.json\"", "echo '{\"loggedIn\":false}'");
        r.job.how = LoginJob::How::ClaudeVerified;
        CHECK(r.finish().kind == Kind::Ended && r.end.why == "it exited 12");
    }
    {   // A browser on another machine: its redirect is replayed to the program's own listener here, once.
        Rig r("claude-redirect", "claude", opens + "sleep 60");
        r.job.how = LoginJob::How::ClaudeToken;
        const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof at;
        CHECK(::bind(listener, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0 && ::listen(listener, 4) == 0 &&
              ::getsockname(listener, reinterpret_cast<sockaddr*>(&at), &size) == 0);
        r.go();
        CHECK(r.heard(LoginSaid::Kind::Url) == kCallback);
        SignInTarget target;
        target.port = ntohs(at.sin_port);
        target.path = "/callback";
        target.host = "localhost";
        r.job.inbox->redirect(target, SecretValue("code=" + kPasted + "&state=fakeState"));
        const int got = ::accept(listener, nullptr, nullptr);
        char buf[1024] = {};
        (void)!::read(got, buf, sizeof buf - 1);
        CHECK(std::string(buf).rfind("GET /callback?code=" + kPasted + "&state=fakeState HTTP/1.1\r\nHost: localhost:", 0) == 0);
        ::close(got);
        ::close(listener);
        r.job.inbox->stop();
        CHECK(r.finish().why == "it was ended");
    }
}

void endings() {
    {   // Cancelled: the program and what it started go, one that will not hear it too, and the old login stays.
        Rig r("stop", "grok", "trap '' TERM HUP\n" + kGrokSays + "sh -c 'trap \"\" TERM HUP; echo $$ > \"$HOME/../../child\"; sleep 60' &\nsleep 60");
        r.go();
        CHECK(!r.heard(LoginSaid::Kind::Page).empty());
        for (int i = 0; i < 400 && read(r.base / "child").empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const pid_t child = static_cast<pid_t>(std::stol(read(r.base / "child")));
        r.job.inbox->stop();
        CHECK(r.finish().kind == Kind::Ended && r.end.why == "it was ended");
        bool gone = false;
        for (int i = 0; i < 400 && !(gone = ::kill(child, 0) != 0); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(gone);
    }
    {
        Rig r("deadline", "grok", kGrokSays + "sleep 60");
        r.job.deadline_ms = 300;
        CHECK(r.finish().why == "it was ended");
    }
    for (const bool cancels : {true, false}) {  // One that prints without end hears a cancel, and the deadline, all the same.
        Rig r("flood", "grok", "trap '' TERM\nwhile :; do echo 'https://accounts.x.ai/device FXTR-0001 xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx'; done");
        if (!cancels) r.job.deadline_ms = 500;
        const auto from = std::chrono::steady_clock::now();
        r.go();
        CHECK(!r.heard(LoginSaid::Kind::Page).empty());
        if (cancels) r.job.inbox->stop();
        CHECK(r.finish().why == "it was ended");
        CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(20));
    }
    {   // Two sign-ins into one home: the second is told, and touches nothing.
        Rig r("two", "grok", kGrokSays + "sleep 60");
        r.go();
        CHECK(!r.heard(LoginSaid::Kind::Page).empty());
        LoginJob other = r.job;
        other.inbox = std::make_shared<LoginInbox>();
        other.says = nullptr;
        CHECK(run_login(other).why == "another sign-in of this account is still ending");
        r.job.inbox->stop();
        (void)r.finish();
    }
    {   // What a killed server left is swept by the next, whatever it holds.
        Rig r("swept", "claude", "exit 1");
        r.job.how = LoginJob::How::ClaudeToken;
        fs::create_directories(r.base / ".signin-home/stage-0123456789abcdef/.claude");
        fs::permissions(r.base / ".signin-home", fs::perms::owner_all);
        std::ofstream(r.base / ".signin-home/stage-0123456789abcdef/.claude/.credentials.json") << kSecret;
        sweep_login(r.home.string(), "claude", "");
        CHECK(!fs::exists(r.base / ".signin-home/stage-0123456789abcdef"));
        CHECK(r.finish().why == "it exited 1");
    }
    {
        Rig r("nothing", "grok", "exit 0");
        r.job.command = [](LoginJob::Step, const std::string&, const std::string&, LoginCommand&, std::string* why) {
            *why = "the wall refused";
            return false;
        };
        CHECK(r.finish().why == "its process did not start: the wall refused");
    }
}

}  // namespace

int main() {
    codex_device();
    codex_browser();
    codex_refusals();
    obstructed();
    confirmed_once_each();
    never_anothers();
    unread_for_a_moment();
    unread_on_the_way();
    antigravity();
    muse();
    claude();
    endings();
    std::printf("login_run_test: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
