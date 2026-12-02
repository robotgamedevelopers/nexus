#include "wsl_foreground.h"

#include <algorithm>

namespace nexus {

std::string wslShellMark(unsigned long process, int shell) {
    return std::to_string(process) + "-" + std::to_string(shell);
}

// Bash, read from the helper's standard input: bash reads a script from a pipe one byte at a time, so the requests after
// it are left for its own `read`. LC_ALL=C makes ${#s} a count of bytes. Nothing in it starts a process.
const char* const kWslForegroundScript = R"SH(export LC_ALL=C
declare -A shell
marked() {
    local v e=()
    mapfile -d '' -t e 2>/dev/null < "/proc/$1/environ" || return 1
    for v in "${e[@]}"; do [ "$v" = "NEXUS_TERMINAL=$2" ] && return 0; done
    return 1
}
find_shell() {
    local d st f c
    local -A parent=()
    found=
    for d in /proc/[0-9]*; do
        marked "${d#/proc/}" "$1" || continue
        st=
        IFS= read -r st 2>/dev/null < "$d/stat" || continue
        f=(${st##*) })
        parent[${d#/proc/}]=${f[1]}
    done
    for c in "${!parent[@]}"; do
        [ -z "${parent[${parent[$c]}]}" ] && { found=$c; return 0; }
    done
    return 1
}
printf 'ready\n'
while IFS=' ' read -r op arg; do
    case $op in
    fg)
        p=${shell[$arg]}
        if [ -z "$p" ] || ! marked "$p" "$arg"; then
            if find_shell "$arg"; then p=$found; shell[$arg]=$p; else unset "shell[$arg]"; p=; fi
        fi
        st=
        if [ -n "$p" ] && IFS= read -r st 2>/dev/null < "/proc/$p/stat"; then
            printf '%d\n%s' "${#st}" "$st"
        else
            printf -- '-1\n'
        fi
        ;;
    args)
        a=()
        if [ -n "$arg" ] && mapfile -d '' -t a 2>/dev/null < "/proc/$arg/cmdline"; then
            n=0
            for v in "${a[@]}"; do n=$((n + ${#v} + 1)); done
            printf '%d\n' "$n"
            [ "$n" -gt 0 ] && printf '%s\0' "${a[@]}"
        else
            printf -- '-1\n'
        fi
        ;;
    *)
        printf -- '-1\n'
        ;;
    esac
done
)SH";

namespace {

constexpr std::string_view kReady = "ready\n";

} // namespace

void WslForeground::launched(double now) {
    state_ = State::Starting;
    asking_ = false;
    garbled_ = false;
    deadline_ = now + kStartSeconds;
    buffer_.clear();
}

void WslForeground::launchFailed(double now) {
    state_ = State::Off;
    asking_ = false;
    garbled_ = false;
    retryAt_ = now + kRetrySeconds;
    buffer_.clear();
}

void WslForeground::received(std::string_view bytes) {
    if (state_ == State::Off) {
        return;
    }
    buffer_.append(bytes);
    if (state_ == State::Starting) {
        const std::size_t n = std::min(buffer_.size(), kReady.size());
        if (std::string_view(buffer_).substr(0, n) != kReady.substr(0, n)) {
            garbled_ = true;
        } else if (n == kReady.size()) {
            buffer_.erase(0, kReady.size());
            state_ = State::Ready;
        }
    }
    // An answer nobody asked for is not one.
    if (state_ == State::Ready && !asking_ && !buffer_.empty()) {
        garbled_ = true;
    }
}

std::string WslForeground::ask(std::string_view op, std::string_view arg, double now) {
    if (state_ != State::Ready || asking_ || garbled_) {
        return {};
    }
    asking_ = true;
    deadline_ = now + kReplySeconds;
    std::string line(op);
    line += ' ';
    line += arg;
    line += '\n';
    return line;
}

WslForeground::Answer WslForeground::take(std::string* bytes) {
    bytes->clear();
    if (state_ != State::Ready || !asking_ || garbled_) {
        return Answer::Waiting;
    }
    const std::size_t newline = buffer_.find('\n');
    if (newline == std::string::npos) {
        // The length is at most 7 digits (kWslMaxAnswer) or "-1": a longer line is not an answer.
        if (buffer_.size() > 8) {
            garbled_ = true;
        }
        return Answer::Waiting;
    }
    const std::string_view head = std::string_view(buffer_).substr(0, newline);
    if (head == "-1") {
        buffer_.erase(0, newline + 1);
        asking_ = false;
        garbled_ = !buffer_.empty();
        return Answer::None;
    }
    if (head.empty() || head.size() > 8 || head.find_first_not_of("0123456789") != std::string_view::npos) {
        garbled_ = true;
        return Answer::Waiting;
    }
    const std::size_t length = std::stoul(std::string(head));
    if (length > kWslMaxAnswer) {
        garbled_ = true;
        return Answer::Waiting;
    }
    if (buffer_.size() - (newline + 1) < length) {
        return Answer::Waiting;
    }
    bytes->assign(buffer_, newline + 1, length);
    buffer_.erase(0, newline + 1 + length);
    asking_ = false;
    // One request at a time: what follows an answer is not one.
    garbled_ = !buffer_.empty();
    return Answer::Value;
}

bool WslForeground::overdue(double now) const {
    if (garbled_) {
        return true;
    }
    return (state_ == State::Starting || (state_ == State::Ready && asking_)) && now > deadline_;
}

void WslForeground::ended(double now) {
    state_ = State::Off;
    asking_ = false;
    garbled_ = false;
    retryAt_ = now + kRetrySeconds;
    buffer_.clear();
}

} // namespace nexus
