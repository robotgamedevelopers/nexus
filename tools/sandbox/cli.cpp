#include "sandbox.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace sandbox {

namespace {

#include "cli_text.inc"

std::string full_usage() {
    return std::string(k_usage_head) + k_run_flags + k_usage_tail;
}

bool is_help(const std::string& a) {
    return a == "-h" || a == "--help";
}

std::string verb_usage_for(const std::string& v) {
    if (v == "check") return k_check_usage;
    if (v == "probe") return k_probe_usage;
    return "";
}

int malformed(const std::function<void(const std::string&)>& write_err, const std::string& verb,
              const std::vector<std::string>& what) {
    const std::string tool = verb.empty() ? "nova-sandbox" : ("nova-sandbox " + verb);
    std::string joined;
    for (std::size_t i = 0; i < what.size(); ++i) {
        if (i > 0) joined += ". ";
        joined += what[i];
    }
    write_err(tool + ": " + replace_newlines(std::move(joined)) + "; run: " + tool + " -h\n");
    return 2;
}

bool malformed_use(const std::vector<Refusal>& bad) {
    for (const auto& r : bad) {
        if (r.reason == "bad_flag" || r.reason == "bad_value" || r.reason == "no_command" ||
            r.reason == "bad_read" || r.reason == "bad_write" || r.reason == "bad_net" ||
            r.reason == "bad_gpu" || r.reason == "bad_env" || r.reason == "bad_deny") {
            return true;
        }
    }
    return false;
}

std::vector<Refusal> cwd_refusal(const Wall& w) {
    char buf[4096];
    if (::getcwd(buf, sizeof(buf)) == nullptr) {
        return {refuse("cwd", std::string("the working directory could not be read: ") + std::strerror(errno))};
    }
    std::string cwd(buf);
    if (auto resolved = eval_symlinks(cwd)) {
        cwd = *resolved;
    }
    if (auto r = outside_cwd(cwd, w, host_os())) {
        return {*r};
    }
    return {};
}

int check_cmd(const std::function<void(const std::string&)>& write_out) {
    const CheckResult cr = wall_check();
    if (!cr.ok) {
        write_out(std::string("CHECK FAILED backend=") + backend_name() + " abi=" + cr.abi +
                  " reason=" + replace_newlines(cr.err) + "\n");
        return 1;
    }
    const std::string net = cr.net_ok ? "enforceable" : "unavailable";
    write_out(std::string("CHECK OK backend=") + backend_name() + " abi=" + cr.abi +
              " net=" + net + " note=" + cr.note + "\nnext: nova-sandbox probe\n");
    return 0;
}

int launch(const std::vector<std::string>& args,
           const std::function<void(const std::string&)>& write_err,
           const std::vector<std::string>& env, bool wait) {
    std::vector<std::string> pass;
    std::vector<Refusal> bad;
    auto w = parse_and_build(args, env, pass, bad);
    const auto miss = missing_env(env, pass);
    bad.insert(bad.end(), miss.begin(), miss.end());
    if (w) {
        const auto cr = cwd_refusal(*w);
        bad.insert(bad.end(), cr.begin(), cr.end());
    }
    const bool bad_use = malformed_use(bad);
    if (wait && w && !bad_use) {
        write_err(wall_line(*w) + "\n");
    }
    if (!bad.empty()) {
        return report(write_err, "", bad);
    }
    const auto kept = passed_env(env, pass);
    if (!wait) {
        return report(write_err, "", exec_wall(*w, kept));
    }
    std::vector<std::string> child_env = kept;
    const auto oenv = outer_env(env);
    child_env.insert(child_env.end(), oenv.begin(), oenv.end());
    return supervise(args, child_env, write_err);
}

}  // namespace

int report(const std::function<void(const std::string&)>& write_err, const std::string& verb,
           const std::vector<Refusal>& bad) {
    if (malformed_use(bad)) {
        std::vector<std::string> what;
        what.reserve(bad.size());
        for (const auto& r : bad) {
            what.push_back(r.reason + ": " + r.text);
        }
        return malformed(write_err, verb, what);
    }
    bool wall_refused = false;
    bool not_exec = false;
    for (const auto& r : bad) {
        write_err("SANDBOX REFUSED reason=" + r.reason + ": " + replace_newlines(r.text) + "\n");
        if (r.reason == "not_found") {
        } else if (r.reason == "not_executable") {
            not_exec = true;
        } else {
            wall_refused = true;
        }
    }
    if (wall_refused) return 125;
    if (not_exec) return 126;
    return 127;
}

int sandbox_run(const std::vector<std::string>& args,
                const std::function<void(const std::string&)>& write_out,
                const std::function<void(const std::string&)>& write_err,
                const std::vector<std::string>& env) {
    if (args.empty()) {
        write_out(full_usage());
        return 0;
    }
    const std::string& v = args[0];
    if (v == "help") {
        if (args.size() == 1 || (args.size() == 2 && is_help(args[1]))) {
            write_out(full_usage());
            return 0;
        }
        if (args.size() == 2) {
            const std::string vu = verb_usage_for(args[1]);
            if (!vu.empty()) {
                write_out(vu);
                return 0;
            }
        }
        std::string joined;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (i > 1) joined.push_back(' ');
            joined += args[i];
        }
        return malformed(write_err, "help", {"no help for " + go_quote(joined) + "; the verbs are check probe"});
    }
    if (is_help(v)) {
        write_out(full_usage());
        return 0;
    }
    if (v == "check" || v == "probe") {
        if (args.size() > 1) {
            if (args.size() == 2 && is_help(args[1])) {
                write_out(verb_usage_for(v));
                return 0;
            }
            return malformed(write_err, v, {v + " takes no flags or arguments and got " + args[1]});
        }
        if (v == "check") return check_cmd(write_out);
        return probe(write_out, passed_env(env, {}));
    }
    if (v == kClientVerb) {
        std::vector<std::string> rest(args.begin() + 1, args.end());
        const int rc = probe_client(rest);
#if defined(__SANITIZE_ADDRESS__)
        std::fflush(nullptr);
        ::_exit(rc);
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        std::fflush(nullptr);
        ::_exit(rc);
#endif
#endif
        return rc;
    }
    if (v == kApplyVerb) {
        std::vector<std::string> rest(args.begin() + 1, args.end());
        return launch(rest, write_err, env, false);
    }
    if (v.empty() || v[0] != '-') {
        return malformed(write_err, "",
                         {"unknown verb " + v + "; the verbs are check probe help (see nova-sandbox help), or flags then -- <cmd>"});
    }
    for (const auto& a : args) {
        if (a == "--") break;
        if (is_help(a)) {
            write_out(full_usage());
            return 0;
        }
    }
    return launch(args, write_err, env, true);
}

}  // namespace sandbox
