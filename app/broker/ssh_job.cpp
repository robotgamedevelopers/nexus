// Row 1.19: nexus_ssh's remote job script and its reading, ported from v1.0.80 (see ssh_job.h).
#include "app/broker/ssh_job.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace nexus::app::broker::ssh_job {
namespace {

// v1.0.80's JOB_SCRIPT_TEMPLATE (drivers/rpc/nexus_rpc/broker_tools.py:1249-1345), byte for byte: @OUT_CAP@ and
// @DRAIN_SECONDS@ are filled by job_script. It is POSIX sh, run by the login shell ssh starts; the command itself runs
// in that login shell ($SHELL -c), in the home directory, as a plain ssh command does. Its arguments: $1 run|wait,
// $2 the job id, $3 the seconds to wait, $4 a run's command, $5 a private process (never given here), $6 the jobs'
// directory when it is not ~/.nexus-jobs.
constexpr const char* kTemplate = R"NEXUSJOB(set -u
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
      | /bin/sh -c "$4" nexus-job-cap @OUT_CAP@ "$3/out"' \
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
while [ "$k" -lt @DRAIN_SECONDS@ ] && draining; do
  sleep 1
  k=$((k + 1))
done
: > "$d/collected"
echo "nexus-job-exit $2 $(cat "$d/exit") $(wc -c < "$d/out")$(capped)"
tail -c 131072 "$d/out"
)NEXUSJOB";

void replace_all(std::string& s, std::string_view from, std::string_view to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
        s.replace(at, from.size(), to);
    }
}

bool ascii_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// A run of decimal digits as Python's int() prints it again: no leading zeros.
std::string decimal(std::string_view digits) {
    std::size_t i = 0;
    while (i + 1 < digits.size() && digits[i] == '0') ++i;
    return std::string(digits.substr(i));
}

// Whether the decimal number `digits` is more than `n`.
bool more_than(std::string_view digits, std::size_t n) {
    const std::string d = decimal(digits);
    const std::string m = std::to_string(n);
    return d.size() != m.size() ? d.size() > m.size() : d > m;
}

std::vector<std::string_view> split_lines(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t from = 0;
    for (;;) {
        const std::size_t at = s.find('\n', from);
        if (at == std::string_view::npos) {
            out.push_back(s.substr(from));
            return out;
        }
        out.push_back(s.substr(from, at - from));
        from = at + 1;
    }
}

std::vector<std::string> split_words(std::string_view s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && ascii_space(s[i])) ++i;
        std::size_t j = i;
        while (j < s.size() && !ascii_space(s[j])) ++j;
        if (j > i) out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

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

// Python's repr of a JSON value the AI gave, for the words that say what timeoutSeconds was.
std::string python_repr(const JsonValue& v) {
    if (v.is_bool()) return v.bool_val ? "True" : "False";
    if (v.is_int()) return std::to_string(v.int_val);
    if (v.is_number()) {
        char buf[64];
        for (int precision = 1; precision <= 17; ++precision) {
            std::snprintf(buf, sizeof buf, "%.*g", precision, v.double_val);
            if (std::strtod(buf, nullptr) == v.double_val) break;
        }
        std::string s = buf;
        if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
        return s;
    }
    if (v.is_string()) {
        const std::string& t = v.string_val;
        const char q = (t.find('\'') != std::string::npos && t.find('"') == std::string::npos) ? '"' : '\'';
        std::string out(1, q);
        for (unsigned char c : t) {
            if (c == '\\') out += "\\\\";
            else if (c == static_cast<unsigned char>(q)) { out += '\\'; out += q; }
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20 || c == 0x7f) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\x%02x", c);
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
        }
        out += q;
        return out;
    }
    return dump_json(v);
}

}  // namespace

std::string job_script(std::uint64_t cap, int drain_seconds) {
    std::string s = kTemplate;
    replace_all(s, "@OUT_CAP@", std::to_string(cap));
    replace_all(s, "@DRAIN_SECONDS@", std::to_string(drain_seconds));
    return s;
}

bool valid_job_id(std::string_view id) {
    if (id.size() != 16) return false;
    for (char c : id) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string job_id_from_bytes(const std::array<std::uint8_t, 8>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(16);
    for (std::uint8_t b : bytes) {
        out += kHex[b >> 4];
        out += kHex[b & 0xf];
    }
    return out;
}

std::string shell_quote(std::string_view word) {
    if (word.empty()) return "''";
    bool safe = true;
    for (unsigned char c : word) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '@' || c == '%' || c == '+' || c == '=' || c == ':' || c == ',' || c == '.' ||
                        c == '/' || c == '-';
        if (!ok) {
            safe = false;
            break;
        }
    }
    if (safe) return std::string(word);
    std::string out = "'";
    for (char c : word) {
        if (c == '\'') out += "'\"'\"'";
        else out += c;
    }
    out += "'";
    return out;
}

bool parse_job_call(const JsonValue& arguments, std::string_view run_job, JobCall& out, std::string& why) {
    out = JobCall{};
    std::string action;
    arguments.get_string("action", action);
    out.verb = action == "wait" ? "wait" : "run";
    // v1 served.seconds: the AI's own timeoutSeconds, of any length, 0 or more; the default when it names none.
    if (const JsonValue* t = arguments.find("timeoutSeconds"); t != nullptr && !t->is_null()) {
        if (!t->is_int() || t->int_val < 0) {
            why = "timeoutSeconds is a whole number of seconds, 0 or more (any length you want; there is no upper "
                  "limit). It was " + python_repr(*t) + ".";
            return false;
        }
        out.seconds = t->int_val;
    }
    if (action == "wait") {
        const JsonValue* j = arguments.find("job");
        if (j == nullptr || !j->is_string() || !valid_job_id(j->string_val)) {
            why = "Give the job id a run returned (16 hex digits).";
            return false;
        }
        out.job = j->string_val;
        return true;
    }
    if (!valid_job_id(run_job)) {
        why = "The run has no job id.";
        return false;
    }
    out.job = std::string(run_job);
    const JsonValue* c = arguments.find("command");
    bool blank = true;
    if (c != nullptr && c->is_string()) {
        for (char ch : c->string_val) {
            if (!ascii_space(ch)) blank = false;
        }
    }
    if (blank) {
        why = "Give the command to run.";
        return false;
    }
    out.command = c->string_val;
    return true;
}

std::string job_command(std::string_view verb, std::string_view job, std::int64_t seconds, std::string_view command,
                        const std::string& script, std::optional<std::string> local_base) {
    const std::int64_t deadline = seconds < kForever ? seconds : kForever;
    std::vector<std::string> words = {"sh", "-c", script, "nexus-job", std::string(verb), std::string(job),
                                      std::to_string(deadline)};
    if (local_base.has_value()) {
        words.emplace_back(command);
        words.emplace_back("");
        words.push_back(*local_base);
    } else if (verb == "run") {
        words.emplace_back(command);
    }
    std::string out;
    for (const std::string& w : words) {
        if (!out.empty()) out += ' ';
        out += shell_quote(w);
    }
    return out;
}

std::string job_command(std::string_view verb, std::string_view job, std::int64_t seconds, std::string_view command) {
    static const std::string script = job_script();
    return job_command(verb, job, seconds, command, script);
}

std::string utf8_replace(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size());
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data());
    const std::size_t n = bytes.size();
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = p[i];
        if (c < 0x80) {
            out += static_cast<char>(c);
            ++i;
            continue;
        }
        std::size_t need = 0;
        unsigned char lo = 0x80, hi = 0xbf;  // the second byte's range (Unicode table 3-7)
        if (c >= 0xc2 && c <= 0xdf) need = 1;
        else if (c == 0xe0) { need = 2; lo = 0xa0; }
        else if (c >= 0xe1 && c <= 0xec) need = 2;
        else if (c == 0xed) { need = 2; hi = 0x9f; }
        else if (c >= 0xee && c <= 0xef) need = 2;
        else if (c == 0xf0) { need = 3; lo = 0x90; }
        else if (c >= 0xf1 && c <= 0xf3) need = 3;
        else if (c == 0xf4) { need = 3; hi = 0x8f; }
        std::size_t taken = 1;
        bool whole = need > 0;
        for (std::size_t k = 1; whole && k <= need; ++k) {
            if (i + k >= n) { whole = false; break; }
            const unsigned char b = p[i + k];
            const bool fits = k == 1 ? (b >= lo && b <= hi) : (b >= 0x80 && b <= 0xbf);
            if (!fits) { whole = false; break; }
            taken = k + 1;
        }
        if (whole) {
            out.append(bytes.substr(i, need + 1));
            i += need + 1;
        } else {
            out += "\xef\xbf\xbd";  // one U+FFFD for the maximal ill-formed subpart
            i += taken;
        }
    }
    return out;
}

std::string wait_again_words(std::string_view host, std::string_view job) {
    return "Wait for it with nexus_ssh action wait, host " + std::string(host) + ", job " + std::string(job) +
           " (timeoutSeconds 0 only looks; any length, no upper limit). Nothing was stopped.";
}

bool said_started(std::string_view output, std::string_view job) {
    const std::string want = "nexus-job-started " + std::string(job);
    for (const std::string_view line : split_lines(output)) {
        if (line == want) return true;
    }
    return false;
}

bool never_logged_in(std::string_view output) {
    for (const std::string_view line : split_lines(output)) {
        for (const std::string_view sure :
             {"ssh: connect to host ", "ssh: Could not resolve hostname ", "Host key verification failed.",
              "kex_exchange_identification: ", "Unable to negotiate with ", "Connection timed out during banner exchange"}) {
            if (starts_with(line, sure)) return true;
        }
        if (line.find(": Permission denied (") != std::string_view::npos) return true;
    }
    return false;
}

JobReply job_reply(std::string_view host, std::string_view job, std::int64_t seconds, std::optional<int> code,
                   std::string_view output, bool truncated) {
    const std::string h(host), j(job);
    const std::vector<std::string_view> lines = split_lines(output);
    // The script's own lines come before the command's output; a shell may say something first (dash, set -m).
    const std::size_t first = lines.size() < 8 ? lines.size() : 8;
    bool started = false;
    std::optional<std::size_t> head;
    for (std::size_t i = 0; i < first; ++i) {
        if (lines[i] == "nexus-job-started " + j) started = true;
        if (!head.has_value() &&
            (starts_with(lines[i], "nexus-job-exit ") || starts_with(lines[i], "nexus-job-running ") ||
             starts_with(lines[i], "nexus-job-unknown ") || starts_with(lines[i], "nexus-job-refused "))) {
            head = i;
        }
    }
    // Past the eight lines v1 reads: a login shell that says more. The job's own id tells the script's line there.
    for (std::size_t i = first; !head.has_value() && i < lines.size(); ++i) {
        if (lines[i] == "nexus-job-started " + j) started = true;
        for (const char* kind : {"nexus-job-exit ", "nexus-job-running ", "nexus-job-unknown ", "nexus-job-refused "}) {
            if (lines[i] == kind + j || starts_with(lines[i], kind + j + " ")) head = i;
        }
    }
    const std::string wait_again = wait_again_words(h, j);
    if (!head.has_value()) {
        if (!code.has_value()) {
            if (started) {
                return {"Running on " + h + " as job " + j + ": the call stopped waiting before the machine answered. " +
                            wait_again,
                        false, "running"};
            }
            return {"Timed out after " + std::to_string(seconds + kSlackSeconds) + " s (the limit): ssh to " + h +
                        " did not answer in time. The command may or may not have started there: look with nexus_ssh "
                        "action wait, host " + h + ", job " + j + ", timeoutSeconds 0.",
                    true, "timeout"};
        }
        // ssh's own failure (connection, login), before the script ran: its words, as a plain command's were.
        return {"Exit " + std::to_string(*code) + "\n" + utf8_replace(output) + (truncated ? "\n[output truncated]" : ""),
                *code != 0, "exit " + std::to_string(*code)};
    }
    std::vector<std::string> words = split_words(utf8_replace(lines[*head]));
    const std::size_t rest_at = static_cast<std::size_t>(lines[*head].data() - output.data()) + lines[*head].size();
    const std::string_view rest = rest_at < output.size() ? output.substr(rest_at + 1) : std::string_view{};
    if (words[0] == "nexus-job-unknown") {
        return {h + " has no job " + j + ": it never started there, or it finished and its exit code was returned "
                    "more than a day ago.",
                true, "refused"};
    }
    if (words[0] == "nexus-job-refused") {
        std::string because;
        for (std::size_t i = 2; i < words.size(); ++i) because += (i > 2 ? " " : "") + words[i];
        return {"The job could not start on " + h + ": " + because + ".", true, "refused"};
    }
    const bool capped = words.back() == "capped";
    if (capped) words.pop_back();
    std::string total;
    bool cut_earlier = false;
    if (!words.empty() && all_digits(words.back())) {
        total = decimal(words.back());
        cut_earlier = more_than(words.back(), rest.size());
    } else {
        total = std::to_string(rest.size());
    }
    std::string body;
    if (cut_earlier) {
        body += "[earlier output cut: " + total + " bytes in all, the whole in ~/.nexus-jobs/" + j + "/out on " + h +
                "]\n";
    }
    if (capped) {
        body += "[the out file reached its cap at " + total +
                " bytes; output past it was dropped, so one job never fills its machine's disk]\n";
    }
    body += utf8_replace(rest);
    if (words[0] == "nexus-job-running") {
        return {"Still running on " + h + " as job " + j + ": the call's timeoutSeconds of " + std::to_string(seconds) +
                    " s ran out (timed out; the command did not). " + wait_again + " Its output so far ends:\n" + body,
                false, "running"};
    }
    if (words.size() > 2 && words[2] == "killed") {
        // The wrapper died before it wrote the command's exit code: it ended, with none.
        return {"Ended on " + h + " with no exit code: job " + j + "'s process is gone (killed, or ended with its "
                    "session) without writing one.\n" + body,
                true, "exit killed", true};
    }
    std::string exit_code = "-1";
    if (words.size() > 2) {
        const std::string& w = words[2];
        const bool negative = !w.empty() && w[0] == '-';
        const std::string digits = negative ? w.substr(1) : w;
        if (all_digits(digits)) {
            exit_code = decimal(digits);
            if (negative && exit_code != "0") exit_code = "-" + exit_code;
        }
    }
    return {"Exit " + exit_code + "\n" + body, exit_code != "0", "exit " + exit_code, true};
}

std::string timed_out_words(std::string_view what, std::int64_t seconds) {
    return "Timed out after " + std::to_string(seconds) + " s (the limit), killed: " + std::string(what) +
           " was stopped when its timeoutSeconds ran out. Run it again with a higher timeoutSeconds (any length; "
           "there is no upper limit).";
}

std::string job_what(std::string_view host, std::string_view job, std::string_view command) {
    const std::string prefix = "nexus_ssh job " + std::string(job) + " on " + std::string(host);
    const std::string preview = clean_preview(command);
    return cap_printable(preview.empty() ? prefix : (prefix + ": " + preview), 180);
}

}  // namespace nexus::app::broker::ssh_job
