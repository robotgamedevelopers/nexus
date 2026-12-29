// What runs a provider's own sign-in on the server: SignInHub::Runner over app/signin/login_run.h (v1.0.80's
// SignInRunner and server.cpp :1365-1426, which started v1's helpers).
//
// The engine's loop side. A start chooses whose home the login is for, says what the page says, and hands the run to
// the job coordinator, which holds it on a thread off the loop; tick() brings back what it said and how it ended, and
// tells the hub. Nothing here waits, and nothing of a login is in a job's reply.
//
// One run per account. The desk may start the next one while the last, told to stop, is still ending: it waits here for
// that; stopped before it started, it is told to the hub as ended, as any other. models/SignInRun.tla is the model, bound
// by app/tests/sign_in_run_walk.cpp. A run belongs to no AI: an AI that is stopped does not stop its person's sign-in, and no tool of an AI's reaches
// one (v1: the sign-in card's claim alone starts one).
//
// Whose home: a login is a file in the home of one AI's driver (harness/<provider>/<AI>). It goes to the AI whose tab the
// person pressed Sign in in, when that is on the account; else to one that is held for its sign-in, the one whose driver
// was refused; else to the first on the account, or the first AI it is given to. It is made beside that home, in
// harness/<provider>/.signin-<AI>, which no AI reads. A Claude login goes to no home: it is made in
// harness/claude/.signin-<account>, and handed to the vault.
#pragma once

#include "app/drivers/protocol.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/async_jobs.h"
#include "app/engine/wall_enforcer.h"
#include "app/signin/login_run.h"
#include "app/signin/signin_hub.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

// The vendor's command that signs an account in under `stage`, its HOME (v1: each account module's login_command), and
// the environment it runs with: made from nothing but `user` (USER and LOGNAME), as v1's.
struct VendorLogin {
    std::vector<std::string> argv;
    std::map<std::string, std::string> env;
    std::vector<std::uint16_t> listen_tcp;      // a listener of its own its browser comes back to
};
std::optional<VendorLogin> vendor_login(drivers::Harness harness, signin::LoginJob::How how, signin::LoginJob::Step step,
                                        bool device, const std::string& binary, const std::string& stage,
                                        const std::string& email, const std::map<std::string, std::string>& user);

// Whether two paths are one directory, however they are spelled.
bool same_directory(const std::string& a, const std::string& b);

class SignInRunner {
public:
    struct Target {
        std::string home;           // the account's own (drivers/rooms.h harness_home)
        std::string ai;             // whose home it is
        std::string binary;         // the provider's program
        std::string refused{};      // why nothing of that AI's is started (wall/kept_out.h); empty when it may be
    };
    struct Env {
        std::shared_ptr<AsyncJobCoordinator> jobs;
        AsyncConnectionTag conn;                    // the engine's own connection, open as long as the engine is
        const PlatformWallEnforcer* wall = nullptr;
        std::string harness_root;                   // <state>/harness
        std::map<std::string, std::string> user;    // USER and LOGNAME
        std::set<std::string> providers;            // those whose program is on this machine
        std::set<std::string> personal_codex;       // the Codex accounts listed as paid personal ones (v1 profile config)
        std::function<std::vector<signin::HubAccount>()> accounts;
        std::function<void(const std::string& account, const std::string& line)> say;  // in the tab the person pressed
        // Nothing when no home can take the account's login: one that serves another account is never given it, as the two
        // would be one file (v2 has one home for an AI's provider, where v1 had one for each account).
        std::function<std::optional<Target>(const signin::HubAccount& account)> target;
        // Keeps the target's home for the account, before its program starts (not Claude's, which has none). False: no start.
        std::function<bool(const signin::HubAccount& account, const Target& target)> claim;
        // Whose home an AI's for a provider is now, for what a killed run left beside it (sweep).
        std::function<std::string(const std::string& provider, const std::string& ai)> holder;
        std::function<std::string(const std::string& part, const std::string& provider, const std::string& account)> words;
        // What puts a verified Claude login (v1's verified-claude.json) in the vault for `account`. Asked on the loop; what
        // it answers is called on the run's own thread, as it waits for a renewal of the account to end. False, with
        // why, when the login could not be kept. `stopped`: the person or the server no longer waits.
        using Keep = std::function<bool(const signin::SecretValue& record, const std::function<bool()>& stopped,
                                        std::string* why)>;
        std::function<Keep(const std::string& account)> keep_claude;
        // The account's sign-in is over, whichever way it ended (tick, the one place that hears an end): a start that waits
        // for its login asks again, as nothing else would ever let it go.
        std::function<void(const std::string& account)> over;
        // An import waits for the person's word (import_hold.h): no login is used, so none is made.
        std::function<bool()> held;
        std::function<std::uint64_t()> now_ms;
        // A test's run in place of the real one.
        std::function<signin::LoginEnd(const signin::LoginJob& job)> run;
    };

    SignInRunner(Env env, signin::SignInHub& hub);
    ~SignInRunner();
    SignInRunner(const SignInRunner&) = delete;
    SignInRunner& operator=(const SignInRunner&) = delete;

    signin::SignInHub::Runner hooks();
    // On the loop: what the runs said since the last time, told to the hub.
    void tick();
    // The provider's word on an account, while it is being told to the hub (SecretService::Env::probe).
    bool confirms(const std::string& account) const { return !confirming_.empty() && confirming_ == account; }
    // The account whose run goes into `home` now, its end included; empty for none.
    std::string running_in(const std::string& home) const;
    bool running(const std::string& account) const { return runs_.count(account) != 0; }
    // For the walk: the flow an account's run is for and the one waiting to start, 0 for none.
    std::pair<std::uint64_t, std::uint64_t> state_of(const std::string& account) const;

    static constexpr const char* kSeat = "nexus/sign-in";      // no AI's name holds a '/'
    static constexpr const char* kTool = "sign-in";

private:
    // What a run's thread leaves for the loop.
    struct Heard {
        std::mutex mu;
        std::vector<signin::LoginSaid> said;
        std::optional<signin::LoginEnd> end;
    };
    struct Run {
        std::uint64_t id = 0;
        std::string provider;
        std::string home;
        std::shared_ptr<signin::LoginInbox> inbox;
        std::shared_ptr<Heard> heard;
    };
    struct Waiting {
        std::uint64_t id = 0;
        bool device = false;
    };
    void start(std::uint64_t id, const std::string& account, bool device);
    void ended(const std::string& account, const Run& run, signin::LoginEnd end);
    void signed_in(const std::string& asked, const std::string& actual, const Run& run);
    std::optional<signin::HubAccount> account(const std::string& name) const;
    void sweep();

    Env env_;
    signin::SignInHub& hub_;
    std::map<std::string, Run> runs_;           // by account
    std::map<std::string, Waiting> waiting_;    // the next start of an account whose last run still ends
    std::vector<std::pair<std::string, std::uint64_t>> never_started_;    // stopped while they waited: told by the next tick
    std::string confirming_;
};

}  // namespace nexus::app::engine
