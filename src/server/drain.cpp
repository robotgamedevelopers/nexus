// Drain (server/drain.h): quiet-point drain decisions and `status` second-line formatting/parsing.

#include "server/drain.h"

#include "server/build_manifest.h"

namespace nexus::server {

DrainVerdict drainVerdict(bool draining, bool busy, bool late) {
    if (!draining) {
        return DrainVerdict::Serve;
    }
    if (!busy) {
        return DrainVerdict::Exit;
    }
    return late ? DrainVerdict::Withdraw : DrainVerdict::Serve;
}

void Drain::request(std::uint64_t now_ms) {
    if (!draining_) {
        draining_ = true;
        deadline_ms_ = now_ms + limit_ms_;
    }
}

DrainVerdict Drain::step(bool busy, std::uint64_t now_ms) {
    const DrainVerdict v = drainVerdict(draining_, busy, late(now_ms));
    if (v == DrainVerdict::Withdraw) {
        draining_ = false;
    }
    return v;
}

std::optional<std::uint64_t> Drain::untilDeadline(std::uint64_t now_ms) const {
    if (!draining_) {
        return std::nullopt;
    }
    return now_ms >= deadline_ms_ ? 0 : deadline_ms_ - now_ms;
}

std::string statusBuildLine(const std::string& build, bool draining) {
    return "build " + (build.empty() ? std::string("none") : build) + (draining ? " draining" : "");
}

bool parseStatusLines(const std::string& first, const std::string& second, bool hasSecond, ServerSeen* out) {
    *out = ServerSeen{};
    if (first != "SERVING") {
        return false;
    }
    if (!hasSecond) {
        out->serving = true;
        out->legacy = true;
        return true;
    }
    if (second.rfind("build ", 0) != 0) {
        return false;
    }
    const std::string rest = second.substr(6);
    const std::size_t space = rest.find(' ');
    const std::string token = space == std::string::npos ? rest : rest.substr(0, space);
    const std::string tail = space == std::string::npos ? std::string() : rest.substr(space + 1);
    if (!tail.empty() && tail != "draining") {
        return false;
    }
    if (token != "none" && !builds::isHash(token)) {
        return false;
    }
    out->serving = true;
    out->legacy = false;
    out->build = token == "none" ? std::string() : token;
    out->draining = (tail == "draining");
    return true;
}

std::string statusPidLine(pid_t pid, const std::string& swapping) {
    return "pid " + std::to_string(pid) + (swapping.empty() ? std::string() : " swapping " + swapping);
}

bool parseStatusPid(const std::string& third, ServerSeen* out) {
    if (third.rfind("pid ", 0) != 0) {
        return false;
    }
    const std::string rest = third.substr(4);
    const std::size_t space = rest.find(' ');
    const std::string number = space == std::string::npos ? rest : rest.substr(0, space);
    if (number.empty() || number.size() > 10 || number[0] == '0' ||
        number.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    const unsigned long long n = std::stoull(number);
    if (n > 0x7fffffffULL) {
        return false;
    }
    std::string swapping;
    if (space != std::string::npos) {
        const std::string tail = rest.substr(space + 1);
        if (tail.rfind("swapping ", 0) != 0 || !builds::isHash(tail.substr(9))) {
            return false;
        }
        swapping = tail.substr(9);
    }
    out->pid = static_cast<pid_t>(n);
    out->swapping = swapping;
    return true;
}

} // namespace nexus::server
