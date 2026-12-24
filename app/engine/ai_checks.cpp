#include "app/engine/ai_checks.h"

#include <cerrno>
#include <filesystem>
#include <utility>

namespace nexus::app::engine {
namespace {

using sync::AiReadiness;
using sync::AiVerdict;

const char* place_name(AiPlace p) {
    switch (p) {
        case AiPlace::Ordinary: return "";
        case AiPlace::OtherVolume: return "other";
        case AiPlace::NetworkVolume: return "network";
        case AiPlace::ProtectedFolder: return "protected";
    }
    return "";
}

AiVerdict verdict(const AiSubject& s, AiReadiness state, const char* check) {
    AiVerdict v;
    v.state = state;
    v.cause.check = check;
    v.cause.harness = s.harness;
    v.cause.account = s.account;
    v.cause.default_home = s.default_home;
    return v;
}

AiVerdict not_ready(const AiSubject& s, const char* check) { return verdict(s, AiReadiness::NotReady, check); }

AiVerdict unreadable(const AiSubject& s, const std::string& path, int err, AiFileLook& files, bool opened) {
    AiVerdict v = not_ready(s, "cwd");
    v.cause.path = path;
    v.cause.error = errno_name(err);
    v.cause.opened = opened;
    if (err == EPERM && files.mac()) v.cause.place = place_name(files.place(path));
    return v;
}

}  // namespace

std::string ai_subject_fingerprint(const AiSubject& s) {
    std::string f;
    const auto put = [&f](const std::string& word) {
        f += std::to_string(word.size());
        f += ':';
        f += word;
    };
    put(s.name);
    put(s.harness);
    put(s.needs_program ? "program" : "none");
    put(s.binary);
    put(s.account);
    put(s.signed_in ? "in" : "out");
    put(s.credits_out ? "no-credits" : "credits");
    put(s.unreachable ? "unreachable" : "");
    put(s.cwd);
    put(s.machine);
    put(s.here ? "here" : "away");
    put(s.default_home);
    for (const std::string& d : s.reads) put(d);
    return f;
}

std::string errno_name(int err) {
    switch (err) {
        case ENOENT: return "ENOENT";
        case ENOTDIR: return "ENOTDIR";
        case EACCES: return "EACCES";
        case EPERM: return "EPERM";
        case EIO: return "EIO";
        case ELOOP: return "ELOOP";
        case EMFILE: return "EMFILE";
        case ENFILE: return "ENFILE";
        default: return std::to_string(err);
    }
}

AiVerdict check_ai(const AiSubject& s, AiFileLook& files) {
    if (!s.here) {
        AiVerdict v = not_ready(s, "machine");
        v.cause.machine = s.machine;
        return v;
    }
    if (s.needs_program) {
        if (s.account.empty()) return not_ready(s, "account");
        if (s.binary.empty()) return not_ready(s, "driver");
        if (const int e = files.executable(s.binary); e != 0) {
            AiVerdict v = not_ready(s, "harness");
            v.cause.path = s.binary;
            v.cause.error = errno_name(e);
            return v;
        }
    }
    if (!std::filesystem::path(s.cwd).is_absolute()) return not_ready(s, "home_path");
    if (files.mac()) {
        // Nothing in a place macOS privacy guards is opened before the server's grant is there: the first access with
        // none would put up macOS's prompt.
        std::vector<std::string> dirs = {s.cwd};
        dirs.insert(dirs.end(), s.reads.begin(), s.reads.end());
        for (const std::string& dir : dirs) {
            const AiPlace p = files.place(dir);
            if (p != AiPlace::Ordinary && files.privacy(dir, p) != AiGrant::Granted)
                return unreadable(s, dir, EPERM, files, false);
        }
    }
    if (const int e = files.listable(s.cwd); e != 0) return unreadable(s, s.cwd, e, files, true);
    if (s.credits_out) return AiVerdict{AiReadiness::Ready, {}};
    if (s.unreachable) return not_ready(s, "network");
    if (!s.signed_in) return not_ready(s, "sign_in");
    if (!s.proven) return verdict(s, AiReadiness::Unknown, "unproven");
    return AiVerdict{AiReadiness::Ready, {}};
}

}  // namespace nexus::app::engine
