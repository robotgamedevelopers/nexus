// nexus_ssh and nexus_github through the walled runner (row 1.12): see broker_walled_run.h.
#include "app/engine/broker_walled_run.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/broker/confined_io.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

// A regular file of this login's that no one else may read, never a link. What is not there is the read's to say.
bool login_alone_reads(const std::string& path, std::string& why) {
#if !defined(_WIN32)
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return true;
    if (S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 0077) == 0) return true;
    why = "it is not a file that this login alone may read (mode 0600)";
    return false;
#else
    (void)path;
    (void)why;
    return true;
#endif
}

}  // namespace

WalledRunRequest broker_run_request(const broker::CallerContext& caller, AsyncConnectionTag conn,
                                    const broker::BrokerRunPlan& plan) {
    WalledRunRequest req;
    req.caller_ai = caller.ai_name;
    req.conn = conn;
    req.tool_name = plan.tool;
    // The broker's own run, as v1 runs gh and ssh outside the AI's sandbox: none of the seat's roots, under a wall
    // of its own that grants a scratch directory (its HOME and working directory) and the plan's broker grant.
    // The seat is still the server's record for this connection: who asked, never the plan.
    req.mode = WalledRunMode::BrokerOwned;
    req.argv = plan.spec.argv;
    if (req.argv.empty()) req.argv.push_back(plan.spec.program);
    else req.argv[0] = plan.spec.program;
    req.server_env = plan.spec.env;
    if (plan.as_admin) {
        // The runner checks the admin mark itself, on the seat of this connection.
        req.mode = WalledRunMode::AdminUnwalled;
        req.working_directory = plan.spec.cwd;
        req.output_cap_override = OutputCapSpec{1024 * 1024, 0, false, false};  // v1's storeExecOutput, here for each stream
    }
    req.broker_grant.read_dirs = plan.grant_read_dirs;
    req.broker_grant.net_tcp = plan.grant_net_tcp;
    if (plan.copy_in_scratch && plan.action == "copy_to") {
        req.broker_before = [plan](const std::string& scratch, const std::atomic<bool>& cancel) -> core::platform::Status {
            std::string why;
            if (broker::stage_copy_into(plan, scratch, why, &cancel)) return {};
            return core::platform::Status{core::platform::Code::invalid, 0, why};
        };
    } else if (plan.copy_in_scratch && plan.action == "copy_from") {
        req.broker_after = [plan](const std::string& scratch, const WalledBackendOutcome& out,
                                   const std::atomic<bool>& cancel) -> core::platform::Status {
            if (out.signaled || out.exit_code != 0) return {};  // scp failed: nothing to commit, its words answer
            std::string why;
            if (broker::commit_copy_from(plan, scratch, why, &cancel)) return {};
            return core::platform::Status{core::platform::Code::invalid, 0, why};
        };
    }
    if (plan.before_run) {
        req.broker_before = [plan](const std::string& scratch, const std::atomic<bool>& cancel) -> core::platform::Status {
            if (plan.before_run(scratch, cancel)) return {};
            return core::platform::Status{core::platform::Code::invalid, 0,
                                          plan.refused_before ? *plan.refused_before : std::string("the run was refused")};
        };
    }
    if (!plan.login_key_name.empty()) {
        // Part 5 (and row 1.19's deploy key for action login): the caller's v1 login key, read here on the runner's worker (never on the loop), from beneath its
        // directory with no link followed, and given to ssh only as the run's key file
        // (WalledRunRequest::broker_key_secret). Its name is the connection's caller's (plan_ssh); nothing in the
        // call's arguments names it.
        req.broker_key_secret = [root = plan.login_key_root, rel = plan.login_key_name,
                                 second = plan.login_key_else_root](vault::SecretBytes& out) {
            std::string bytes;
            bool too_large = false;
            std::string why;
            std::string at = root;
            std::error_code there;
            if (!second.empty() &&
                std::filesystem::symlink_status(std::filesystem::path(root) / rel, there).type() == std::filesystem::file_type::not_found) {
                at = second;
            }
            // The admin's own lies among the login's other keys: only one the login alone may read is taken for it.
            const bool own = at == root || login_alone_reads(at + "/" + rel, why);
            const bool ok = own && broker::confined_read_bytes(at, rel, std::numeric_limits<std::uint64_t>::max(), bytes,
                                                               too_large, why);
            if (ok) out.assign_utf8(bytes);
            if (!bytes.empty()) vault::wipe_memory(bytes.data(), bytes.size());
            if (ok) return core::platform::Status{};
            return core::platform::Status{core::platform::Code::invalid, 0,
                                          "SSH REFUSED: this AI's login key (" + at + "/" + rel + ") could not be read: " + why};
        };
    }
    req.timeout_ms = plan.timeout_ms;
    req.command_hint = plan.what.empty() ? plan.tool : plan.what;
    return req;
}

broker::CommandOutput broker_output_from(const WalledRunResult& r) {
    broker::CommandOutput out;
    out.stdout_text = r.stdout_text;
    out.stderr_text = r.stderr_text;
    if (r.timed_out) {
        out.timed_out = true;
        out.exit_code = -1;
        return out;
    }
    if (!r.launched || r.cancelled || r.stopped || !r.error.empty()) {
        out.spawn_error = r.error.empty() ? std::string("the program did not start") : r.error;
        out.interrupted = r.launched && (r.cancelled || r.stopped);
        out.call_ended = r.cancelled && !r.stopped;
        out.exit_code = -1;
        return out;
    }
    out.exit_code = r.signaled ? 128 + r.exit_code : r.exit_code;
    return out;
}

bool submit_broker_run(WalledProcessRunner& runner, AsyncConnectionTag conn, const broker::CallerContext& caller,
                       const broker::BrokerRunPlan& plan, const BrokerSecretLookup& secrets,
                       broker::BrokerRunDone done, std::string& why, LiveCalls* live) {
    why.clear();
    if (!plan.ready) {
        why = "the call was not planned";
        return false;
    }
    if (!done) {
        why = "no one to answer the call";
        return false;
    }
    if (plan.tool != "nexus_ssh" && plan.tool != "nexus_github") live = nullptr;
    if (live != nullptr && live->message_waits(caller)) {
        broker::CommandOutput ended;
        ended.call_ended = ended.by_message = true;
        done(ended);
        return true;
    }
    WalledRunRequest req = broker_run_request(caller, conn, plan);
    const auto from_vault = [&](const std::string& vault_name, vault::SecretBytes& value) {
        std::string lookup_why;
        if (secrets && secrets(vault_name, value, lookup_why) && !value.empty()) return true;
        value.clear();
        why = "the secret " + vault_name + " for " + plan.tool + " is not in the server's vault" +
              (lookup_why.empty() ? std::string() : (": " + lookup_why));
        if (plan.tool == "nexus_github") {
            why += ". A GitHub token must be in the server's vault under that name (" + vault_name +
                   "), or the admin names another secret in nexus-config/credentials.json: a login under \"logins\" with its "
                   "\"secret\", and that login as \"github\" under \"default\"";
        }
        return false;
    };
    // Read here, on the loop: the vault is the loop's alone, and a missing secret is this call's answer. The run's start
    // takes them (WalledRunRequest::fetch_secrets); a run that never starts wipes them with its request.
    auto held = std::make_shared<std::vector<std::pair<std::string, vault::SecretBytes>>>();
    for (const auto& [env_name, vault_name] : plan.secret_env) {
        vault::SecretBytes value;
        if (!from_vault(vault_name, value)) return false;
        req.secret_names.push_back(env_name);
        held->emplace_back(env_name, std::move(value));
    }
    if (!held->empty()) {
        req.fetch_secrets = [held](std::vector<std::pair<std::string, vault::SecretBytes>>& out) {
            out = std::move(*held);
            held->clear();
            return core::platform::Status{};
        };
    }
    for (const auto& f : plan.secret_files) {
        WalledRunRequest::BrokerSecretFile out{f.file, f.name, f.before, f.after, {}};
        if (!f.vault_name.empty()) {
            if (!from_vault(f.vault_name, out.value)) return false;
            // As every value handed over: one the redactor could not hide is not given out.
            if (out.value.size() < vault::RedactorConfig{}.min_secret_len) {
                why = "the secret " + f.vault_name + " for " + plan.tool + " is too short to be one";
                return false;
            }
            // It stands between quotes there.
            for (const char c : out.value.view_utf8()) {
                if (c <= ' ' || c > '~' || c == '"' || c == '\\') {
                    why = "the secret " + f.vault_name + " for " + plan.tool + " is not a token: it has a space, a quote or "
                          "another character no token has";
                    return false;
                }
            }
        }
        req.broker_secret_files.push_back(std::move(out));
    }
    const std::shared_ptr<LiveCalls::Listed> listed = live != nullptr ? live->put(caller) : nullptr;
    const auto may_run = std::make_shared<std::atomic<bool>>(false);
    req.may_have_run = may_run;
    std::function<void()> keep;
    if (listed && plan.keep_job) keep = listed->keeps(may_run, plan.keep_job, "nexus_ssh job " + plan.ssh_job + " on " + plan.target);
    std::uint64_t job = 0;
    const core::platform::Status st = runner.submit(
        std::move(req),
        [done = std::move(done), listed, ssh_job = plan.ssh_job, keep = std::move(keep)](WalledRunResult r) {
            broker::CommandOutput out = broker_output_from(r);
            out.keep_job = keep;
            if (listed) {
                out.by_message = out.call_ended && listed->by_message();
                out.unread = listed->unread();
            }
            done(out);
            if (!listed) return;
            // The machine said that it is over, or never was: nothing is left to know of.
            const auto said = [&](const char* what) { return out.stdout_text.find(what + ssh_job) != std::string::npos; };
            listed->answered(said("nexus-job-exit ") || said("nexus-job-refused "));
        },
        &job);
    if (!st.ok()) {
        why = st.what.empty() ? std::string("the walled runner refused the run") : st.what;
        return false;
    }
    if (listed) listed->set_job(job);
    return true;
}

namespace {

// libpq's and pgx's password file (PGPASSFILE), for one run of nova-config: 0600, in a directory only the server reaches,
// gone when this is. nova-config takes it when NOVA_PG_PASSWORD is not set; the environment of a program is every other
// program's of this login to read on macOS.
class PasswordFile {
public:
    ~PasswordFile() { remove(); }
    void remove() {
        std::error_code ec;
        if (!path_.empty()) std::filesystem::remove(path_, ec);
        path_.clear();
    }
    const std::string& path() const { return path_; }
    bool make(const std::string& dir, std::string_view password, std::string& why) {
        if (dir.empty()) {
            why = "there is no private place for its password";
            return false;
        }
#if !defined(_WIN32)
        struct stat st {};
        (void)::mkdir(dir.c_str(), 0700);
        if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 0077) != 0) {
            why = "the place for its password is not the server's alone";
            return false;
        }
        std::string made = dir + "/pg-XXXXXX";
        const int fd = ::mkostemp(made.data(), O_CLOEXEC);  // 0600
        if (fd < 0) {
            why = "its password file could not be made";
            return false;
        }
        path_ = made;
        core::platform::Handle h(fd);
        std::string text;
        text.reserve(2 * password.size() + 16);  // it never grows, so no part of it is left behind in freed memory
        text = "*:*:*:*:";
        for (const char c : password) {
            if (c == ':' || c == '\\') text.push_back('\\');
            text.push_back(c);
        }
        text.push_back('\n');
        const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
        vault::wipe_memory(text.data(), text.size());
        if (!ok) why = "its password file could not be written";
        return ok;
#else
        (void)password;
        why = "a password file is not made on this platform";
        return false;
#endif
    }

private:
    std::string path_;
};

}  // namespace

broker::CommandOutput run_registry_read(broker::ProcessRunner& runner, broker::CommandSpec spec, int seconds,
                                        const vault::SecretBytes* password, const std::string& private_dir) {
    PasswordFile file;
    if (password != nullptr && !password->empty()) {
        broker::CommandOutput out;
        if (!file.make(private_dir, password->view_utf8(), out.spawn_error)) return out;
        spec.env.push_back("PGPASSFILE=" + file.path());
    }
    return runner.run(spec, seconds, {});
}

bool submit_fleet_read(AsyncJobCoordinator& jobs, AsyncConnectionTag conn, const broker::CallerContext& caller,
                       const std::string& host, const broker::BrokerDirectory& dir,
                       const std::vector<std::string>& inherited_env, const BrokerFleetRead& with,
                       std::function<void(broker::FleetSnapshot)> done, std::string& why, LiveCalls* live) {
    why.clear();
    if (!done) {
        why = "no one to answer the call";
        return false;
    }
    if (!with.registry_runner) {
        why = "no registry runner";
        return false;
    }
    if (live != nullptr && live->message_waits(caller)) {
        broker::FleetSnapshot ended;
        ended.host = host;
        ended.call_ended = true;
        done(std::move(ended));
        return true;
    }
    const std::shared_ptr<LiveCalls::Listed> listed = live != nullptr ? live->put(caller) : nullptr;
    // The registry's password is in its environment: wiped when the read is over, and when it never ran (a refused
    // submit, a cancel in the queue).
    const std::shared_ptr<broker::CommandSpec> spec(new broker::CommandSpec, [](broker::CommandSpec* s) {
        for (std::string& kv : s->env) vault::wipe_memory(kv.data(), kv.size());
        delete s;
    });
    int registry_seconds = 0;
    if (!broker::fleet_registry_read_spec(caller, dir, inherited_env, *spec, registry_seconds, why)) return false;

    auto slot = std::make_shared<broker::FleetSnapshot>();
    const std::uint64_t now = with.now_ms ? with.now_ms() : 0ULL;
    AsyncJobSpec job;
    job.ai_name = caller.ai_name;
    job.session_id = caller.session_id;
    job.conn = conn;
    job.tool_name = "nexus_ssh";
    job.started_at_ms = now;
    // The registry's own time, the ssh -Q probe's 5 s, and a margin for the name lookups and the copy.
    job.deadline_ms = now + (static_cast<std::uint64_t>(registry_seconds) + 5ULL + 60ULL) * 1000ULL;
    job.work = [slot, host, spec, registry_seconds, with, source = dir.fleet_known_hosts_source,
                dest = dir.known_hosts_path](const std::atomic<bool>&) -> std::string {
        bool want_types = false;
        if (with.key_types && with.key_types_mu) {
            std::lock_guard<std::mutex> lock(*with.key_types_mu);
            want_types = with.key_types->empty();
        }
        PasswordFile password;
        if (with.password && !with.password->empty()) {
            std::string said;
            if (!password.make(with.private_dir, with.password->view_utf8(), said)) {
                slot->host = host;
                slot->why = "The fleet's registry could not be read: " + said;
                return "ok";
            }
            spec->env.push_back("PGPASSFILE=" + password.path());
        }
        *slot = broker::read_fleet_for(host, *spec, registry_seconds, *with.registry_runner, with.probe, source, dest,
                                       want_types, with.password ? with.password->view_utf8() : std::string_view(),
                                       [&password] { password.remove(); });
        for (std::string& kv : spec->env) vault::wipe_memory(kv.data(), kv.size());
        if (want_types && !slot->key_types.empty()) {
            std::lock_guard<std::mutex> lock(*with.key_types_mu);
            if (with.key_types->empty()) *with.key_types = slot->key_types;
        } else if (with.key_types && with.key_types_mu) {
            std::lock_guard<std::mutex> lock(*with.key_types_mu);
            slot->key_types = *with.key_types;
        }
        return "ok";
    };
    static constexpr const char* kCancelled = "CANCELLED: nexus_ssh was cancelled while it read the fleet";
    job.more_follows = true;
    job.on_reply = [slot, done = std::move(done), host, listed](std::string kind) {
        if (kind == "ok") {
            done(std::move(*slot));
            return;
        }
        broker::FleetSnapshot failed;
        failed.host = host;
        failed.why = kind.empty() ? std::string("The fleet's registry could not be read.") : kind;
        failed.call_ended = kind == kCancelled;
        done(std::move(failed));
    };
    job.make_timeout_reply = [] { return std::string("The fleet's registry could not be read: it did not answer in time."); };
    job.make_cancel_reply = [] { return std::string(kCancelled); };
    job.make_stop_reply = [] { return std::string("STOPPED: AI seat stopped while nexus_ssh read the fleet"); };
    job.make_error_reply = [](const std::string& err) {
        return "The fleet's registry could not be read: " + err;
    };
    std::uint64_t id = 0;
    const core::platform::Status st = jobs.submit(std::move(job), &id);
    if (!st.ok()) {
        why = st.what.empty() ? std::string("the fleet read was refused") : st.what;
        return false;
    }
    if (listed) listed->set_job(id);
    return true;
}

}  // namespace nexus::app::engine
