// nexus_ssh jobs on the fleet machine (row 1.12 part 6): see ssh_job.h.
#include "app/broker/ssh_job.h"

#include <cctype>
#include <random>
#include <vector>

namespace nexus::app::broker {

const char* const kSshJobScript = R"NEXUSJOB(set -u
base=${6:-"$HOME/.nexus-jobs"}
d="$base/$2"
umask 077
case $1 in
run)
  # The remote job inherits its login shell's soft limit (often 256 on macOS and 1024 on Linux).
  # Keep its hard limit and any higher soft limit. This also applies to a named private process.
  soft=$(ulimit -Sn)
  hard=$(ulimit -Hn)
  target=262144
  if [ "$hard" != unlimited ] && [ "$hard" -lt "$target" ]; then target=$hard; fi
  if [ "$(uname -s)" = Darwin ]; then
    kernel=$(/usr/sbin/sysctl -n kern.maxfilesperproc) && [ "$kernel" -lt "$target" ] && target=$kernel
  fi
  if [ "$soft" != unlimited ] && [ "$soft" -lt "$target" ]; then ulimit -Sn "$target"; fi
  mkdir -p "$base" && ( set -C; : > "$d.claim" ) 2>/dev/null && mkdir -p "$d" \
    || { echo "nexus-job-refused $2 could not make $d"; exit 0; }
  find "$base" -mindepth 2 -maxdepth 2 -name collected -mtime +0 2>/dev/null | while IFS= read -r f; do
    rm -rf "${f%/collected}" "${f%/collected}.claim"
  done
  printf '%s\n' "$4" > "$d/command"
  : > "$d/out"
  if [ -n "${5-}" ]; then
    : > "$d/out.done"
    /usr/bin/python3 -I -c "$5" "$d" ${6:+"local"} 2>/dev/null || {
      echo 125 > "$d/exit"
      echo "nexus-job-refused $2 private process could not start"
      exit 0
    }
  else
    if command -v setsid >/dev/null 2>&1; then s=setsid
    elif command -v perl >/dev/null 2>&1; then s="perl -MPOSIX -e POSIX::setsid();exec(@ARGV)||exit(127)"
    else s=; fi
    # The capper: one read of the pipe at a time (dd, which writes each at once; head -c holds a buffer back on macOS;
    # conv=notrunc, or GNU dd truncates the file it appends to at a read of nothing),
    # appended to the out file, until it holds the cap; then the mark, and the rest read away. out.done once the pipe
    # has closed and all of it is written.
    cap='n=0; while dd bs=65536 count=1 conv=notrunc 2>/dev/null >> "$2"; do m=$(wc -c < "$2"); [ $m -eq $n ] && break; n=$m
      if [ $n -ge "$1" ]; then : > "$2.capped"; cat > /dev/null; break; fi; done; : > "$2.done"'
    set -m 2>/dev/null
    $s nohup /bin/sh -c '{ "$1" -c "$2" 2>&1 < /dev/null; echo $? > "$3/exit.tmp"; mv -f "$3/exit.tmp" "$3/exit"; } \
      | /bin/sh -c "$4" nexus-job-cap 1073741824 "$3/out"' \
      nexus-job "${SHELL:-/bin/sh}" "$4" "$d" "$cap" > /dev/null 2>&1 < /dev/null &
    echo $! > "$d/pid"
    set +m 2>/dev/null
  fi
  echo "nexus-job-started $2"
  ;;
*)
  [ -d "$d" ] || { echo "nexus-job-unknown $2"; exit 0; }
  ;;
esac
# A wait finds the job ended though no exit was written when no process names its directory (the wrapper, and a
# private process, each carry it in their arguments): killed, or ended with its session, before it wrote one. A pid
# reused by another process is no sign of life; a ps that does not run, or lists nothing, keeps it running.
gone() {
  command -v ps >/dev/null 2>&1 || return 1
  t=$(ps -A -ww -o args= 2>/dev/null) || return 1
  [ -n "$t" ] || return 1
  case "$t" in *"$d"*) return 1 ;; esac
  return 0
}
# The capper of this job's output has not yet written all of it (its out.done mark).
draining() {
  [ ! -e "$d/out.done" ]
}
# " capped" when the out file reached its cap and the output past it was dropped.
capped() {
  [ -e "$d/out.capped" ] && printf ' capped'
  return 0
}
i=0
while [ ! -e "$d/exit" ]; do
  if [ "$1" = wait ] && [ -e "$d/command" ] && gone; then
    [ -e "$d/exit" ] || echo killed > "$d/exit"
    break
  fi
  if [ "$i" -ge "$3" ]; then
    echo "nexus-job-running $2 $(wc -c < "$d/out" 2>/dev/null || echo 0)$(capped)"
    tail -c 131072 "$d/out" 2>/dev/null
    exit 0
  fi
  sleep 1
  i=$((i + 1))
done
# The exit is written when the command ends; its last output may still be in the pipe to the capper: a few seconds for
# its out.done (a daemon the command left holding the pipe keeps it from ending, so never longer).
k=0
while [ "$k" -lt 5 ] && draining; do
  sleep 1
  k=$((k + 1))
done
: > "$d/collected"
echo "nexus-job-exit $2 $(cat "$d/exit") $(wc -c < "$d/out")$(capped)"
tail -c 131072 "$d/out"
)NEXUSJOB";

namespace {

constexpr std::int64_t kForever = 2147483647;

bool safe_shell_char(unsigned char c) {
    return std::isalnum(c) || c == '@' || c == '%' || c == '+' || c == '=' || c == ':' || c == ',' || c == '.' ||
           c == '/' || c == '-' || c == '_';
}

bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }

std::vector<std::string_view> split_lines(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    for (;;) {
        const std::size_t nl = s.find('\n', pos);
        if (nl == std::string_view::npos) {
            out.push_back(s.substr(pos));
            break;
        }
        out.push_back(s.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return out;
}

std::vector<std::string> split_words(std::string_view s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        std::size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        if (j > i) out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// The UTF-8 characters of s (a stray byte counts as one).
std::vector<std::string_view> utf8_chars(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xe ? 3 : (c >> 3) == 0x1e ? 4 : 1;
        if (i + n > s.size()) n = 1;
        out.push_back(s.substr(i, n));
        i += n;
    }
    return out;
}

// v1 _clean_preview: control characters (C0, DEL, C1, U+2028, U+2029) as spaces, whitespace runs as one space.
std::string clean_preview(std::string_view text) {
    std::string spaced;
    for (const std::string_view ch : utf8_chars(text)) {
        const unsigned char c0 = static_cast<unsigned char>(ch[0]);
        bool control = false;
        if (ch.size() == 1) control = c0 < 0x20 || c0 == 0x7f;
        else if (ch.size() == 2) control = c0 == 0xc2 && static_cast<unsigned char>(ch[1]) >= 0x80 &&
                                           static_cast<unsigned char>(ch[1]) <= 0x9f;
        else if (ch == "\xe2\x80\xa8" || ch == "\xe2\x80\xa9") control = true;
        if (control) spaced.push_back(' ');
        else spaced.append(ch);
    }
    std::string out;
    for (const std::string& w : split_words(spaced)) {
        if (!out.empty()) out.push_back(' ');
        out += w;
    }
    return out;
}

// v1 _cap_printable: at most `limit` characters and `limit` UTF-8 bytes, "..." on the end when cut.
std::string cap_printable(const std::string& text, std::size_t limit) {
    const std::vector<std::string_view> chars = utf8_chars(text);
    if (chars.size() <= limit && text.size() <= limit) return text;
    const std::string suffix = limit > 3 ? "..." : "";
    const std::size_t budget = limit - suffix.size();
    std::string kept;
    std::size_t count = 0;
    for (const std::string_view ch : chars) {
        if (count >= budget || kept.size() + ch.size() > budget) break;
        kept.append(ch);
        ++count;
    }
    return kept + suffix;
}

std::string join_lines_from(const std::vector<std::string_view>& lines, std::size_t from) {
    std::string out;
    for (std::size_t i = from; i < lines.size(); ++i) {
        if (i > from) out.push_back('\n');
        out.append(lines[i]);
    }
    return out;
}

}  // namespace

std::string shell_quote(std::string_view word) {
    if (word.empty()) return "''";
    bool safe = true;
    for (const char c : word) safe = safe && safe_shell_char(static_cast<unsigned char>(c));
    if (safe) return std::string(word);
    std::string out = "'";
    for (const char c : word) {
        if (c == '\'') out += "'\"'\"'";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

std::string new_ssh_job_id() {
    static const char* const kHex = "0123456789abcdef";
    std::random_device rd;
    std::string id;
    for (int i = 0; i < 4; ++i) {
        const unsigned int v = rd();
        for (int k = 0; k < 4; ++k) id.push_back(kHex[(v >> (k * 4)) & 0xf]);
    }
    return id;
}

bool valid_ssh_job_id(std::string_view job) {
    if (job.size() != 16) return false;
    for (const char c : job) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string ssh_job_command(std::string_view verb, std::string_view job, std::int64_t seconds,
                            std::string_view command) {
    const std::int64_t s = seconds > kForever ? kForever : seconds;
    std::vector<std::string> words = {"sh", "-c", kSshJobScript, "nexus-job", std::string(verb), std::string(job),
                                      std::to_string(s)};
    if (verb == "run") words.emplace_back(command);
    std::string out;
    for (const std::string& w : words) {
        if (!out.empty()) out.push_back(' ');
        out += shell_quote(w);
    }
    return out;
}

std::string ssh_job_wait_again(std::string_view host, std::string_view job) {
    return "Wait for it with nexus_ssh action wait, host " + std::string(host) + ", job " + std::string(job) +
           " (timeoutSeconds 0 only looks; any length, no upper limit). Nothing was stopped.";
}

SshJobReply ssh_job_reply(std::string_view host_v, std::string_view job_v, std::int64_t seconds, bool cut, int code,
                          std::string_view output) {
    const std::string host(host_v), job(job_v);
    const std::vector<std::string_view> lines = split_lines(output);
    const std::size_t first = lines.size() < 8 ? lines.size() : 8;
    bool started = false;
    std::size_t head = lines.size();
    for (std::size_t i = 0; i < first; ++i) {
        if (lines[i] == "nexus-job-started " + job) started = true;
        if (head == lines.size() &&
            (starts_with(lines[i], "nexus-job-exit ") || starts_with(lines[i], "nexus-job-running ") ||
             starts_with(lines[i], "nexus-job-unknown ") || starts_with(lines[i], "nexus-job-refused "))) {
            head = i;
        }
    }
    const std::string wait_again = ssh_job_wait_again(host, job);
    SshJobReply r;
    if (head == lines.size()) {
        if (cut) {
            if (started) {
                r.text = "Running on " + host + " as job " + job +
                         ": the call stopped waiting before the machine answered. " + wait_again;
                r.state = "running";
                return r;
            }
            r.is_error = true;
            r.text = "Timed out after " + std::to_string(seconds + 60) + " s (the limit): ssh to " + host +
                     " did not answer in time. The command may or may not have started there: look with nexus_ssh "
                     "action wait, host " + host + ", job " + job + ", timeoutSeconds 0.";
            r.state = "timeout";
            return r;
        }
        // ssh's own failure (connection, login), before the script ran: its words, as a plain command's were.
        r.is_error = code != 0;
        r.text = "Exit " + std::to_string(code) + "\n" + std::string(output);
        r.state = "ssh";
        return r;
    }
    std::vector<std::string> words = split_words(lines[head]);
    const std::string rest = join_lines_from(lines, head + 1);
    if (words[0] == "nexus-job-unknown") {
        r.is_error = true;
        r.text = host + " has no job " + job +
                 ": it never started there, or it finished and its exit code was returned more than a day ago.";
        r.state = "unknown";
        return r;
    }
    if (words[0] == "nexus-job-refused") {
        std::string why;
        for (std::size_t i = 2; i < words.size(); ++i) {
            if (!why.empty()) why.push_back(' ');
            why += words[i];
        }
        r.is_error = true;
        r.text = "The job could not start on " + host + ": " + why + ".";
        r.state = "refused";
        return r;
    }
    const bool capped = words.back() == "capped";
    if (capped) words.pop_back();
    const std::uint64_t total =
        all_digits(words.back()) && words.back().size() <= 19 ? std::stoull(words.back()) : rest.size();
    std::string cutline;
    if (total > rest.size()) {
        cutline = "[earlier output cut: " + std::to_string(total) + " bytes in all, the whole in ~/.nexus-jobs/" + job +
                  "/out on " + host + "]\n";
    }
    if (capped) {
        cutline += "[the out file reached its cap at " + std::to_string(total) +
                   " bytes; output past it was dropped, so one job never fills its machine's disk]\n";
    }
    const std::string body = cutline + rest;
    if (words[0] == "nexus-job-running") {
        r.text = "Still running on " + host + " as job " + job + ": the call's timeoutSeconds of " +
                 std::to_string(seconds) + " s ran out (timed out; the command did not). " + wait_again +
                 " Its output so far ends:\n" + body;
        r.state = "running";
        return r;
    }
    r.completed = true;
    r.state = "exit";
    if (words.size() > 2 && words[2] == "killed") {
        r.is_error = true;
        r.text = "Ended on " + host + " with no exit code: job " + job +
                 "'s process is gone (killed, or ended with its session) without writing one.\n" + body;
        return r;
    }
    int exit_code = -1;
    if (words.size() > 2) {
        const std::string& w = words[2];
        const std::string digits = (!w.empty() && w[0] == '-') ? w.substr(1) : w;
        if (all_digits(digits) && digits.size() < 10) exit_code = std::stoi(w);
    }
    r.is_error = exit_code != 0;
    r.text = "Exit " + std::to_string(exit_code) + "\n" + body;
    return r;
}

std::string ssh_job_what(std::string_view host, std::string_view job, std::string_view command) {
    const std::string prefix = "nexus_ssh job " + std::string(job) + " on " + std::string(host);
    const std::string preview = clean_preview(command);
    return cap_printable(preview.empty() ? prefix : (prefix + ": " + preview), 180);
}

}  // namespace nexus::app::broker
