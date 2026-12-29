// v1.0.80's src/remote.cpp, less the reading of the machine list.
#include "remote_label.h"

#include <cctype>
#include <cstddef>

namespace nexus::app::terminals {

namespace {

std::string_view file_name(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

// OpenSSH's options that take a value (ssh.c, its getopt string): the value is the rest of the argument, or the next one.
bool takes_value(char c) {
    return std::string_view("bceilmopBDEFIJLOPQRSwW").find(c) != std::string_view::npos;
}

// Options after which ssh prints something and connects nowhere.
bool prints_only(char c) {
    return c == 'G' || c == 'Q' || c == 'V';
}

std::string normalized(std::string_view host) {
    std::string s(host);
    while (!s.empty() && s.back() == '.')
        s.pop_back();
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// True if `host` is `<name>.<tailnet>.ts.net` with a tailnet of one label.
bool is_tailnet_name(const std::string& host, const std::string& name) {
    const std::string suffix = ".ts.net";
    if (host.size() <= name.size() + 1 + suffix.size() || host.compare(0, name.size(), name) != 0 ||
            host[name.size()] != '.' || host.compare(host.size() - suffix.size(), suffix.size(), suffix) != 0)
        return false;
    const std::string_view tailnet =
        std::string_view(host).substr(name.size() + 1, host.size() - name.size() - 1 - suffix.size());
    return !tailnet.empty() && tailnet.find('.') == std::string_view::npos;
}

}  // namespace

std::string ssh_destination(const std::vector<std::string>& argv) {
    if (argv.empty() || file_name(argv[0]) != "ssh")
        return {};
    for (std::size_t i = 1; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (a == "--") {
            if (i + 1 < argv.size())
                return argv[i + 1];
            return {};
        }
        if (a.size() < 2 || a[0] != '-')
            return a;
        // A group of options: flags, until one that takes a value, which is the rest of the argument or the next.
        for (std::size_t j = 1; j < a.size(); ++j) {
            if (prints_only(a[j]))
                return {};
            if (takes_value(a[j])) {
                if (j + 1 == a.size())
                    ++i;
                break;
            }
        }
    }
    return {};
}

std::string ssh_host(std::string_view destination) {
    std::string_view d = destination;
    const bool uri = d.substr(0, 6) == "ssh://";
    if (uri)
        d.remove_prefix(6);
    const std::size_t at = d.rfind('@');
    if (at != std::string_view::npos)
        d.remove_prefix(at + 1);
    if (uri) {
        if (!d.empty() && d.front() == '[') {
            const std::size_t close = d.find(']');
            return std::string(close == std::string_view::npos ? d.substr(1) : d.substr(1, close - 1));
        }
        const std::size_t colon = d.find(':');
        if (colon != std::string_view::npos)
            d = d.substr(0, colon);
    }
    return std::string(d);
}

std::string remote_label(std::string_view destination, const std::vector<Machine>& machines) {
    const std::string given = ssh_host(destination);
    if (given.empty())
        return {};
    const std::string host = normalized(given);
    for (const Machine& m : machines) {
        const std::string name = normalized(m.name);
        if (host == name || is_tailnet_name(host, name) || (!m.address.empty() && host == normalized(m.address)))
            return m.name;
    }
    std::string shown;
    for (const char c : given) {
        if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f && shown.size() < 255)
            shown += c;
    }
    return shown;
}

bool foreground_unsettled(int before, int group, int shell, const std::string& remote) {
    return group != before || (group != shell && group >= 0 && remote.empty());
}

void TabLabel::observe(const std::string& remote, const std::string& title, double time) {
    if (!remote.empty()) {
        remote_ = remote;
        return;
    }
    if (!remote_.empty()) {
        // The session ended: the title now, and any that arrives in its tail, is the session's, not the tab's.
        remote_.clear();
        masking_ = true;
        tail_ = true;
        tail_ends_ = time + kSessionTailSeconds;
        after_ = title;
        return;
    }
    if (masking_) {
        if (tail_ && time < tail_ends_) {
            after_ = title;
        } else {
            tail_ = false;
            if (title != after_) {
                masking_ = false;
                after_.clear();
            }
        }
    }
    // Outside a session, the title is the tab's own, unless a session left it. The title at the session's first
    // observation is not used: ssh may have set its own by then.
    if (!masking_)
        before_ = title;
}

std::string TabLabel::label(const std::string& title) const {
    if (!remote_.empty())
        return remote_;
    if (masking_ && (tail_ || title == after_))
        return before_;
    return title;
}

}  // namespace nexus::app::terminals
