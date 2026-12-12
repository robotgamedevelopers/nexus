#include "record.h"
#include "capabilities.h"
#include "path_util.h"

#include <algorithm>

namespace nexus::nova {
namespace {

constexpr std::string_view kStarted = "SECRETS EXEC STARTING ";
constexpr std::size_t kHintLineLimit = 64u << 10;

}  // namespace

bool readsRecord(const Command& cmd) {
    if (cmd.program != "nova-fleet" || cmd.args.empty()) {
        return false;
    }
    const std::string& verb = cmd.args[0];
    return verb != "plays" && verb != "show" && verb != "help" && verb != "commit-guard" && verb != "check";
}

bool fleetServer(const std::vector<std::string>& context, std::string& server, std::string& ai) {
    server.clear();
    ai.clear();
    std::size_t start = 0;
    if (!context.empty() && context[0] == "--admin") {
        start = 1;
    }
    if (context.size() - start != 2) {
        return false;
    }
    const std::string& cfg = context[start];
    const std::string& name = context[start + 1];
    if (!isAbs(cfg) || baseName(cfg) != "fleet-config" || name.empty()) {
        return false;
    }
    server = dirName(cfg);
    ai = name;
    return true;
}

bool withRegistry(const std::string& server, const std::string& ai, const std::string& self, const std::string& fleet,
                  const std::vector<std::string>& args, const std::vector<std::string>& env, std::string& outPath,
                  std::vector<std::string>& outArgs, std::vector<std::string>& outEnv, std::string& errOut) {
    Registry reg;
    if (!readRegistry(server, reg, errOut)) {
        return false;
    }
    if (self.empty()) {
        errOut = "the record needs the server's packaged nexus-secrets, and this helper's own path is unknown";
        return false;
    }
    const std::string dir = dirName(self);
    const std::string secrets = joinPath(dir, "nexus-secrets");
    if (!executableFile(secrets)) {
        errOut = "the record needs the server's packaged nexus-secrets beside nexus-nova, and there is none";
        return false;
    }
    outArgs.clear();
    outArgs.push_back("exec");
    outArgs.push_back("--only");
    outArgs.push_back(reg.passwordSecret);
    const std::string sops = joinPath(dir, "nexus-sops");
    if (executableFile(sops)) {
        outArgs.push_back("--sops");
        outArgs.push_back(sops);
    }
    outArgs.push_back("--");
    outArgs.push_back("/bin/sh");
    outArgs.push_back("-c");
    outArgs.push_back(reg.passwordScript());
    outArgs.push_back("sh");
    outArgs.push_back(fleet);
    outArgs.insert(outArgs.end(), args.begin(), args.end());

    outEnv = env;
    outEnv.push_back("NOVA_PG_DSN=" + reg.dsn);
    outEnv.push_back("NOVA_ACTOR=" + ai);
    outPath = secrets;
    return true;
}

void StartedFilter::write(std::string_view p) {
    if (decided_) {
        to_(p);
        return;
    }
    head_.append(p);
    const std::size_t n = std::min(head_.size(), kStarted.size());
    if (std::string_view(head_).substr(0, n) != kStarted.substr(0, n)) {
        decided_ = true;
        to_(head_);
        head_.clear();
        return;
    }
    const std::size_t nl = head_.find('\n');
    if (nl == std::string::npos) {
        return;
    }
    decided_ = true;
    to_(std::string_view(head_).substr(nl + 1));
    head_.clear();
}

void StartedFilter::flush() {
    if (!decided_ && !head_.empty()) {
        decided_ = true;
        to_(head_);
        head_.clear();
    }
}

void HintFilter::write(std::string_view p) {
    line_.append(p);
    std::size_t pos = 0;
    while (true) {
        const std::size_t nl = line_.find('\n', pos);
        if (nl == std::string::npos) {
            break;
        }
        const std::string mapped = nexusHints(std::string_view(line_).substr(pos, nl - pos + 1));
        to_(mapped);
        pos = nl + 1;
    }
    if (pos > 0) {
        line_.erase(0, pos);
    }
    if (line_.size() > kHintLineLimit) {
        to_(line_);
        line_.clear();
    }
}

void HintFilter::flush() {
    if (!line_.empty()) {
        const std::string mapped = nexusHints(line_);
        to_(mapped);
        line_.clear();
    }
}

}  // namespace nexus::nova
