#include "sandbox.hpp"

#include <algorithm>
#include <map>
#include <sys/stat.h>

namespace sandbox {

#include "darwin_sb.inc"

namespace {

const char kMetalGrants[] = R"SB(
(allow iokit-open (iokit-user-client-class "AGXDeviceUserClient" "IOSurfaceRootUserClient"))
(allow mach-lookup (xpc-service-name "com.apple.MTLCompilerService" "com.apple.coremedia.videoencoder" "com.apple.coremedia.videodecoder"))
)SB";

void push_unique(std::vector<std::string>& v, const std::string& item) {
    if (std::find(v.begin(), v.end(), item) == v.end()) {
        v.push_back(item);
    }
}

std::string parent_dir(const std::string& p) {
    const std::size_t slash = p.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return p.substr(0, slash);
}

std::string join_lines(const std::vector<std::string>& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += v[i];
    }
    return out;
}

}  // namespace

const std::vector<std::string>& darwin_roots() {
    static const std::vector<std::string> kRoots = {
        "/usr",
        "/bin",
        "/sbin",
        "/opt/homebrew",
        "/opt/local",
        "/System/Library",
        "/System/Cryptexes",
        "/System/Volumes/Preboot/Cryptexes",
        "/System/iOSSupport",
        "/System/DriverKit",
        "/Library/Developer",
        "/Library/Frameworks",
        "/Library/Apple",
        "/Library/Java",
        "/Library/Preferences/com.apple.dt.Xcode.plist",
        "/private/etc",
        "/private/var/select",
        "/private/var/db/timezone",
        "/dev",
    };
    return kRoots;
}

std::string darwin_sb_template() {
    return std::string(k_darwin_sb_0) + k_darwin_sb_1;
}

std::vector<std::string> ancestors(const std::vector<std::string>& paths) {
    std::vector<std::string> out;
    for (const auto& p : paths) {
        for (std::string d = parent_dir(clean_path(p)); parent_dir(d) != d; d = parent_dir(d)) {
            push_unique(out, d);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> link_literals(const std::vector<std::string>& spellings) {
    std::vector<std::string> out;
    for (const auto& s : spellings) {
        for (std::string d = parent_dir(s); parent_dir(d) != d; d = parent_dir(d)) {
            struct stat st {};
            if (::lstat(d.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
                push_unique(out, d);
            }
        }
        push_unique(out, s);
    }
    return out;
}

bool darwin_profile(const Wall& w, std::string& text, std::vector<std::string>& params, std::string& err) {
    text.clear();
    params.clear();
    err.clear();

    std::vector<std::string> sys_roots, opt_roots, anc, reads, writes, net_lines, denies;
    for (const auto& r : darwin_roots()) {
        sys_roots.push_back("(allow file-read* (subpath \"" + r + "\"))");
    }
    for (const auto& r : w.opt_roots) {
        opt_roots.push_back("(allow file-read* (subpath \"" + r + "\"))");
    }
    std::vector<std::string> all_granted;
    all_granted.insert(all_granted.end(), w.reads.begin(), w.reads.end());
    all_granted.insert(all_granted.end(), w.writes.begin(), w.writes.end());
    all_granted.insert(all_granted.end(), w.opt_roots.begin(), w.opt_roots.end());
    for (const auto& d : ancestors(all_granted)) {
        anc.push_back("(allow file-read-metadata (literal \"" + d + "\"))");
    }
    for (std::size_t i = 0; i < w.reads.size(); ++i) {
        const std::string idx = std::to_string(i);
        reads.push_back("(allow file-read* (subpath (param \"READ" + idx + "\")))");
        params.push_back("READ" + idx + "=" + w.reads[i]);
    }
    for (const auto& l : link_literals(w.link_spellings)) {
        reads.push_back("(allow file-read* (literal \"" + l + "\"))");
    }
    for (std::size_t i = 0; i < w.writes.size(); ++i) {
        const std::string idx = std::to_string(i);
        writes.push_back("(allow file-read* file-write* (subpath (param \"WRITE" + idx + "\")))");
        if (!w.no_unix) {
            writes.push_back("(allow network-outbound (subpath (param \"WRITE" + idx + "\")))");
        }
        params.push_back("WRITE" + idx + "=" + w.writes[i]);
    }
    if (!w.net_deny) {
        net_lines.push_back("(allow network-outbound (remote ip) (literal \"/private/var/run/mDNSResponder\"))");
    }
    for (std::uint16_t port : w.net_ports) {
        net_lines.push_back("(allow network-outbound (remote ip \"localhost:" + std::to_string(port) + "\"))");
    }
    for (std::size_t i = 0; i < w.denies.size(); ++i) {
        const std::string idx = std::to_string(i);
        denies.push_back("(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY" + idx + "\")))");
        params.push_back("DENY" + idx + "=" + w.denies[i]);
    }
    for (std::size_t i = 0; i < w.deny_sockets.size(); ++i) {
        const std::string idx = std::to_string(i);
        denies.push_back("(deny network-outbound (subpath (param \"NOSOCK" + idx + "\")))");
        params.push_back("NOSOCK" + idx + "=" + w.deny_sockets[i]);
    }

    const std::map<std::string, std::string> fill = {
        {"@@SYSTEMROOTS@@", join_lines(sys_roots)},
        {"@@OPTROOTS@@", join_lines(opt_roots)},
        {"@@ANCESTORS@@", join_lines(anc)},
        {"@@READS@@", join_lines(reads)},
        {"@@WRITES@@", join_lines(writes)},
        {"@@NET@@", join_lines(net_lines)},
        {"@@DENIES@@", join_lines(denies)},
    };

    const std::string tmpl = darwin_sb_template();
    std::size_t used = 0;
    std::size_t start = 0;
    while (true) {
        const std::size_t nl = tmpl.find('\n', start);
        const std::string line = (nl == std::string::npos) ? tmpl.substr(start) : tmpl.substr(start, nl - start);
        const auto it = fill.find(line);
        if (it == fill.end()) {
            text += line;
            text.push_back('\n');
        } else {
            ++used;
            if (!it->second.empty()) {
                text += it->second;
                text.push_back('\n');
            }
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    if (used != fill.size()) {
        err = "darwin.sb.tmpl and the generator have diverged: " + std::to_string(used) +
              " of " + std::to_string(fill.size()) + " markers found";
        return false;
    }
    if (w.gpu) {
        text += kMetalGrants;
    }
    return true;
}

}  // namespace sandbox
