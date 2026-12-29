#include "app/engine/admin_guard_jobs.h"

#include "app/broker/json.h"
#include "app/guards/proc_table.h"

#include <cerrno>
#include <climits>
#include <cstdlib>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pwd.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

std::string quoted(const std::string& s) { return guards::json_quote(s); }

/** A JSON string result as text; nothing for any other result. */
std::optional<std::string> text_of(const std::optional<std::string>& json) {
    if (!json) return std::nullopt;
    broker::JsonValue v;
    std::string why;
    if (!broker::parse_json(*json, v, why) || !v.is_string() || v.string_val.empty()) return std::nullopt;
    return v.string_val;
}

void deliver(const AdminGuardEnv& env, const drivers::GuardCall& call, const guards::Judgement& j) {
    if (env.answer) env.answer(call, admin_guard_deny_reason(j, env));
}

void deliver_unchecked(const AdminGuardEnv& env, const drivers::GuardCall& call, std::string cause) {
    deliver(env, call, guards::Judgement{guards::Judgement::Kind::unchecked, "", std::move(cause)});
}

}  // namespace

std::optional<std::string> admin_guard_deny_reason(const guards::Judgement& j, const AdminGuardEnv& env) {
    using Kind = guards::Judgement::Kind;
    std::string fn;
    std::string args;
    std::string data;
    switch (j.kind) {
        case Kind::allow:
            return std::nullopt;
        case Kind::ssh_identity:
            fn = "ssh_identity_words";
            args = "[" + j.json + "," + quoted(env.allow_file_shown) + "]";
            data = "admin_guards ssh_identity";
            break;
        case Kind::kill:
            fn = "kill_words";
            args = "[" + j.json + "]";
            data = "admin_guards kill";
            break;
        case Kind::root:
            return j.json;  // its own words, as every shell nexus runs is told them (guards/roots.cpp)
        case Kind::later_work:
            fn = "later_work_words";
            args = "[" + quoted(j.json) + "]";
            data = "admin_guards later_work " + j.json;
            break;
        case Kind::unchecked:
            fn = "unchecked_words";
            args = "[" + quoted(j.cause) + "," + quoted(env.allow_file_shown) + "]";
            data = "admin_guards unchecked " + j.cause;
            break;
    }
    if (env.words) {
        if (auto said = text_of(env.words(fn, args))) return said;
    }
    return data;
}

drivers::GuardJudge make_admin_guard_judge(AdminGuardEnv env_in) {
    auto env = std::make_shared<const AdminGuardEnv>(std::move(env_in));
    return [env](drivers::GuardCall g) {
        auto call = std::make_shared<const drivers::GuardCall>(std::move(g));
        if (call->later_work_only) {    // two words are looked at: no job, and nothing of the seat's is read
            deliver(*env, *call, guards::is_later_work(call->call.tool_name, call->call.durable)
                                     ? guards::Judgement{guards::Judgement::Kind::later_work, call->call.tool_name, ""}
                                     : guards::Judgement{});
            return;
        }
        const auto jobs = env->jobs ? env->jobs() : nullptr;
        if (!jobs) {
            deliver_unchecked(*env, *call, "unjudged");
            return;
        }
        const std::uint64_t now = env->now_ms ? env->now_ms() : 0;
        AsyncJobSpec spec;
        spec.ai_name = call->ai_name;
        spec.session_id = call->session_id;
        spec.conn = jobs->ensure_connection(kAdminGuardConnection);
        spec.tool_name = "admin_guards";
        spec.reserved_room = true;  // other jobs that keep their workers busy never hold up a guarded call
        spec.started_at_ms = now;
        spec.deadline_ms = env->deadline_ms > 0 ? now + env->deadline_ms : 0;
        spec.work = [env, call](const std::atomic<bool>& cancel) -> std::string {
            guards::ToolCall tc{call->call.tool_name, call->call.command, call->call.cwd, call->call.paths, call->call.durable};
            guards::GuardRules rules{true, true, true, true};
            guards::JudgeReads reads;
            reads.home = env->home;
            reads.fallback_cwd = call->fallback_cwd.empty() ? env->home : call->fallback_cwd;
            reads.stop = [&cancel] { return cancel.load(); };
            reads.server = env->server_pid;
            reads.harness = call->harness_pid;
            reads.table = env->table;
            reads.allow_text = env->allow_text;
            if (env->realpath) reads.realpath = env->realpath;
            return guards::encode_judgement(guards::judge_tool_call(tc, rules, reads));
        };
        spec.on_reply = [env, call](std::string payload) { deliver(*env, *call, guards::decode_judgement(payload)); };
        spec.make_timeout_reply = []() { return std::string("unchecked\ntimeout"); };
        spec.make_cancel_reply = []() { return std::string("unchecked\ncancelled"); };
        spec.make_stop_reply = []() { return std::string("unchecked\nstopped"); };
        spec.make_error_reply = [](const std::string&) { return std::string("unchecked\njudge_failed"); };
        const bool stopped = jobs->is_ai_stopped(call->ai_name);
        if (!jobs->submit(std::move(spec)).ok()) deliver_unchecked(*env, *call, stopped ? "stopped" : "unjudged");
    };
}

bool read_allow_text(const std::string& path, std::optional<std::string>& out, std::string& why) {
    out.reset();
#if defined(_WIN32)
    (void)path;
    return true;
#else
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return true;  // no file: the default list holds
        why = "allow_list_read";
        return false;
    }
    std::string text;
    char buf[4096];
    bool ok = true;
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = false;
        if (n <= 0) break;
        text.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    if (!ok) {
        why = "allow_list_read";
        return false;
    }
    out = std::move(text);
    return true;
#endif
}

guards::RealPath os_realpath() {
    return [](const std::string& p) -> std::optional<std::string> {
#if defined(_WIN32)
        (void)p;
        return std::nullopt;
#else
        char buf[PATH_MAX];
        if (::realpath(p.c_str(), buf) == nullptr) return std::nullopt;
        return std::string(buf);
#endif
    };
}

AdminGuardEnv server_admin_guard_env(const std::string& state_dir,
                                     std::function<std::shared_ptr<AsyncJobCoordinator>()> jobs,
                                     std::function<std::uint64_t()> now_ms,
                                     std::function<std::optional<std::string>(const std::string&, const std::string&)> words,
                                     std::function<void(const drivers::GuardCall&, const std::optional<std::string>&)> answer) {
    AdminGuardEnv env;
    env.jobs = std::move(jobs);
    env.now_ms = std::move(now_ms);
    env.words = std::move(words);
    env.answer = std::move(answer);
#if !defined(_WIN32)
    if (const char* h = std::getenv("HOME"); h != nullptr && *h == '/') {
        env.home = h;
    } else if (const passwd* pw = ::getpwuid(::getuid()); pw != nullptr && pw->pw_dir != nullptr) {
        env.home = pw->pw_dir;
    }
    env.server_pid = static_cast<std::int64_t>(::getpid());
#endif
    const std::string allow_file = state_dir + "/ssh-identities.json";
    env.allow_file_shown = !env.home.empty() && allow_file.rfind(env.home + "/", 0) == 0
        ? "~" + allow_file.substr(env.home.size())
        : allow_file;
    env.table = [](std::vector<guards::ProcRow>& rows, std::string& why) { return guards::read_process_table(rows, why); };
    env.allow_text = [allow_file](std::optional<std::string>& out, std::string& why) {
        return read_allow_text(allow_file, out, why);
    };
    env.realpath = os_realpath();
    return env;
}

}  // namespace nexus::app::engine
