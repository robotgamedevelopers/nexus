// A driver that speaks the protocol (src/driver/protocol.h) from a script instead of a harness. Two programs run it
// (scripted.h): the stand-in the server's functional tests start as an AI's driver (tests/driver nexus-fake-driver,
// with --script), and the Mock provider's driver, `nexus server mock-driver` (docs/mock.md, "The Mock
// provider"), which plays only its built-in script (mockScript) and takes no --script: none of the steps below that
// read or write files is reachable from it, and it reads no login, starts nothing and reaches no network.
//
// The Mock's driver also takes --ai <name>, the AI it speaks as; in its script's stream steps {ai} is that name and
// {prompt} the prompt being answered.
//
//   nexus-fake-driver --cwd <dir> [--resume <session id>] [--account <name>] [--limit cwd] [--model <model>]
//                     [--effort <level>] [--check] --script <file>
//
// The script is lines of text; blank lines and lines starting with # are skipped. The lines before the first `send`
// or `prompt` run at start (they write the hello, so a script can also write a wrong one). Each `send` line starts the
// block that answers the next send the driver accepts, in order. A `prompt <text>` line starts a block that answers
// every send whose prompt is exactly <text>, as often as it comes, ahead of the send blocks and without using one up
// (the mock's seeded conversations: tests/mock/mock.cpp); friend notes riding after <text> (sync::kNotesHeading) do not
// change which block answers. The steps:
//
//   emit <json>          write this message, given as one JSON object. Inside a send block, an object with no "turn"
//                        member gets the send's turn. It must decode as a driver message; use raw for one that
//                        does not.
//   raw <text>           write <text> as a line exactly (a malformed line)
//   tail <text>          write <text> with no newline after it (a last line cut short)
//   flood <count> <json> emit the message <count> times, as fast as the pipe takes them
//   await-stop           read until a stop of this send's turn arrives, then go on with the block
//   await-secret <path>  read until a secret's answer arrives (or a stop of this send's turn), appending each line
//                        read to <path> as it came, then go on with the block
//   hang                 write nothing more and ignore what arrives, until standard input ends
//   exit <code>          exit at once with that status, mid-turn if a turn is open
//   signal <number>      end by that signal, sent to itself
//   stderr <text>        write <text> and a newline to standard error
//   stream <ms> <json string>
//                        write the string as one text block: a text delta for each word (with the white space after
//                        it), <ms> milliseconds apart, then its text-end. A stop of this send's turn that arrives
//                        meanwhile ends the turn as the protocol says (sequence rule 7): the text-end, done outcome
//                        stopped, and nothing more of the block. <ms> 0 writes the deltas at once.
//   pause <ms>           wait <ms> milliseconds with no text block open; a stop of this send's turn ends the turn with
//                        done outcome stopped, and nothing more of the block
//   await-file <path>    wait, with no text block open, until <path> exists (the test holds the turn open until it
//                        has seen what it must see mid-turn); a stop of this send's turn ends it as pause does
//   record <path> [VAR ...]
//                        append to <path> the arguments it was started with and the directory it works in, as
//                        `cwd=<--cwd>`, `dir=<working directory>` and `resume=<id>` (empty when not given), then
//                        `account=<name>`, `limit=<value>`, `memory=<--memory-dir>` and `sandbox=none` (--no-sandbox)
//                        (each only when given), and each named environment variable as `VAR=<value>` or
//                        `VAR unset`
//   record-env <path>    append to <path> its whole environment, one `NAME=value` a line, as it was started with it
//   record-login <path>  append to <path> `login <account>=<token>`: the login the Claude driver would use for
//                        --account, the one line of HOME's .nexus/server/accounts/<account>/oauth-token, or for a
//                        verified account (--account-email, --verified-helper, --auth-claude) what the helper's
//                        `access` prints (`login <account> unset` when there is none)
//   record-send <path>   in a send block: append to <path> `send <turn>:`, a newline, the send's prompt and a newline
//   count-starts <path>  count this start in the file <path> (which holds the count of earlier starts, or is absent)
//   on-start <n> <step>  run <step> only on the <n>th start, as counted by an earlier count-starts
//   if-file <path> <step>      run <step> only when <path> exists as the step comes (the test switches what the AI
//                              does from outside: tests/server/merge_functional.py)
//   unless-file <path> <step>  run <step> only when <path> does not exist
//   job <path>           start a background job as a harness's shell starts one: a child in a process group of its own,
//                        its parent this driver, which runs `sleep 600`, and write its pid to <path> (a server's
//                        driver jobs follow it: server/driver_jobs.h)
//   await-steer          in a send block: read until a steer or follow-up of this turn is taken (its queue written),
//                        or a stop of this turn arrives (settled, aborted, written), then go on with the block
//   boundary             in a send block: a tool-call boundary: every steer pending goes in (the queue written)
//   settle               in a send block: the turn's model runs end: the steers pending go in, then each follow-up,
//                        one per run (the queue written after each), then settled (to a driver that names it)
//   option <name>        anywhere in the script, for the whole run:
//                          ignore-eof          when standard input ends, wait to be killed instead of exiting
//                          ignore-sigterm      ignore SIGTERM, so that only a stronger signal ends it
//                          stop-any-turn       act on any stop while a turn is open (breaks: a stop names its turn)
//                          accept-bad-input    report a line it refuses, or a send whose turn does not follow or that
//                                              arrives while a turn is open, and go on (a send while a turn is open is
//                                              dropped; one out of order is answered) (breaks: the driver exits)
//                          done-without-cause  answer a send the script has no block for with done outcome error
//                                              alone (breaks: an error states the cause first)
//                          echo-input          write each line read from standard input to standard error, as a
//                                              harness that logs what it reads would
//                          cycle               once the send blocks are used up, answer the next send with the first
//                                              again, and so on, so that the driver answers any number of prompts
//
// Steering (docs/driver-protocol.md, "Steering a turn") is src/driver/steering.h, named by the hello the script emits:
// a steer or follow-up is taken (and the queue written) wherever the fake reads the server's lines, ignored when it is
// not for the open turn, and refused as any line it cannot accept when the hello did not name its kind, its turn was
// never opened or its id does not go up. A done the script emits for the open turn, from a driver that names settled,
// is preceded by the settle step when the script wrote none, so a reply script keeps the protocol unchanged.
//
// By default it keeps the protocol's rules: it acts on a stop only for the open turn; it refuses any line it cannot
// accept (malformed, a known kind with a bad or missing field, a send whose turn is not above the last it saw or that
// arrives while a turn is open) with one error of code protocol, carrying the line's turn when it has a readable one,
// then exits 3; it answers a send the script has no block for with an error and a done whose outcome is error; it skips
// messages of unknown kinds; and it exits 0 when its standard input ends. A script that cannot be read or that writes a
// message which does not decode is a bug in the test: the fake says why on standard error and exits 2.

#include <fcntl.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "driver/scripted.h"
#include "driver/protocol.h"
#include "driver/steering.h"
#include "sync/friend_notes.h"
#include "pr/json.h"

// The process's environment, for record-env (POSIX declares it; not every header does).
extern char** environ;

namespace {

using namespace nexus::driver;

constexpr int kRefusedSend = 3;

[[noreturn]] void scriptBug(const std::string& why) {
    std::fprintf(stderr, "nexus-fake-driver: %s\n", why.c_str());
    std::exit(2);
}

void writeOut(std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(STDOUT_FILENO, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            std::exit(1);   // the server closed our output: nothing is left to say
        bytes.remove_prefix(std::size_t(n));
    }
}

void emit(const DriverMessage& message) {
    const Encoded e = encode(message);
    if (!e.error.empty())
        scriptBug(e.error);
    writeOut(e.line);
}

// The arguments the driver was started with.
struct Arguments {
    std::string cwd;
    std::optional<std::string> resume;
    std::optional<std::string> account;
    std::optional<std::string> limit;
    bool noSandbox = false;     // --no-sandbox, the admin's: recorded, and not used
    std::string script;
    // A verified Claude account's (the server passes all three, as to the Claude driver): its login is read through
    // the helper's `access`, as drivers/claude/src/verified.ts reads it.
    std::optional<std::string> accountEmail;
    std::optional<std::string> verifiedHelper;
    std::optional<std::string> authClaude;
    // The AI's memory directory, as the server gives the Claude driver (--memory-dir): recorded, and not used.
    std::optional<std::string> memoryDir;
    // The Mock provider's (mockDriverMain): the built-in script, and the AI it speaks as (--ai).
    bool mock = false;
    std::string ai;
};

struct Step {
    std::string op;
    std::string arg;
    int lineNumber = 0;
    int onStart = 0;            // run only on this start; 0 for every start
    std::string ifFile{};       // run only when this path exists (if-file) or does not (unless-file); empty: always
    bool unless = false;
};

struct Script {
    std::vector<Step> start;
    std::vector<std::vector<Step>> sends;
    std::map<std::string, std::vector<Step>> prompts;   // by the prompt each block answers
    std::set<std::string> options;
};

const std::set<std::string> kSteps = {"emit", "raw", "tail", "flood", "await-stop", "await-secret", "hang", "exit",
    "signal", "stderr", "record", "record-env", "record-send", "record-login", "count-starts", "stream", "pause",
    "await-file", "await-steer", "boundary", "settle", "job"};
const std::set<std::string> kOptions = {"ignore-eof", "ignore-sigterm", "stop-any-turn", "accept-bad-input",
    "done-without-cause", "echo-input", "cycle"};

// The first word of `s`, and the rest after one space.
std::pair<std::string, std::string> split(const std::string& s) {
    const std::size_t space = s.find(' ');
    return {s.substr(0, space), space == std::string::npos ? "" : s.substr(space + 1)};
}

// The string the JSON string literal `text` holds, or nothing when it is not one.
std::optional<std::string> jsonString(const std::string& text) {
    const std::string wrapped = "{\"s\":" + text + "}";
    PrJson* doc = prJsonCreate();
    std::optional<std::string> out;
    if (prJsonParse(doc, PrStringView{wrapped.data(), wrapped.size()}, nullptr)) {
        const PrJsonValueIndex v = prJsonMember(doc, 0, PrStringView{"s", 1});
        if (prJsonKind(doc, v) == PrJsonKind_String) {
            const PrStringView sv = prJsonString(doc, v);
            out = std::string(sv.data, sv.size);
        }
    }
    prJsonDestroy(doc);
    return out;
}

Script parseScript(std::istream& in, const std::string& path) {
    Script script;
    std::vector<Step>* block = &script.start;
    std::string line;
    for (int number = 1; std::getline(in, line); ++number) {
        if (line.empty() || line[0] == '#')
            continue;
        const std::string where = path + ":" + std::to_string(number) + ": ";
        auto [op, arg] = split(line);
        if (op == "send") {
            block = &script.sends.emplace_back();
            continue;
        }
        if (op == "prompt") {
            if (arg.empty())
                scriptBug(where + "prompt takes the text of the prompt its block answers");
            if (script.prompts.contains(arg))
                scriptBug(where + "a second block for the prompt \"" + arg + "\"");
            block = &script.prompts[arg];
            continue;
        }
        if (op == "option") {
            if (!kOptions.contains(arg))
                scriptBug(where + "unknown option \"" + arg + "\"");
            script.options.insert(arg);
            continue;
        }
        Step step{op, arg, number, 0};
        if (op == "on-start") {
            auto [n, rest] = split(arg);
            step.onStart = std::atoi(n.c_str());
            std::tie(step.op, step.arg) = split(rest);
            if (step.onStart < 1)
                scriptBug(where + "on-start takes a start number from 1 and a step");
        }
        if (step.op == "if-file" || step.op == "unless-file") {
            auto [path, rest] = split(step.arg);
            step.unless = step.op == "unless-file";
            step.ifFile = path;
            std::tie(step.op, step.arg) = split(rest);
            if (path.empty())
                scriptBug(where + "if-file and unless-file take a path and a step");
        }
        if (!kSteps.contains(step.op))
            scriptBug(where + "unknown step \"" + step.op + "\"; see the steps at the top of src/driver/scripted.cpp");
        if (step.op == "await-file" && step.arg.empty())
            scriptBug(where + "await-file takes the path it waits for");
        if (step.op == "stream" || step.op == "pause") {
            auto [ms, text] = split(step.arg);
            if (ms.empty() || ms.find_first_not_of("0123456789") != std::string::npos || ms.size() > 6)
                scriptBug(where + step.op + " takes a whole number of milliseconds first, up to 999999");
            if (step.op == "stream" && jsonString(text).value_or("").empty())
                scriptBug(where + "stream takes a non-empty JSON string after its milliseconds");
            if (step.op == "pause" && !text.empty())
                scriptBug(where + "pause takes only its milliseconds");
        }
        block->push_back(std::move(step));
    }
    return script;
}

Script readScript(const std::string& path) {
    std::ifstream in(path);
    if (!in)
        scriptBug("cannot read the script " + path + ": " + std::strerror(errno));
    return parseScript(in, path);
}

} // namespace

namespace nexus::driver {

std::string mockFillIn(std::string text, const std::string& ai, const std::string& prompt) {
    for (const auto& [key, value] : {std::pair<std::string_view, const std::string&>{"{ai}", ai}, {"{prompt}", prompt}}) {
        for (std::size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
            text.replace(at, key.size(), value);
    }
    return text;
}

} // namespace nexus::driver

namespace {

// The turn a line names, if it is JSON with a "turn" that is a valid turn number, even though the line was refused.
std::optional<std::uint64_t> readableTurn(const std::string& line) {
    PrJson* doc = prJsonCreate();
    std::optional<std::uint64_t> turn;
    if (prJsonParse(doc, PrStringView{line.data(), line.size()}, nullptr)) {
        const PrJsonValueIndex v = prJsonMember(doc, 0, PrStringView{"turn", 4});
        const double d = prJsonNumber(doc, v, 0);
        if (prJsonKind(doc, v) == PrJsonKind_Number && d >= 1 && d <= double(kMaxTurn) && d == double(std::uint64_t(d)))
            turn = std::uint64_t(d);
    }
    prJsonDestroy(doc);
    return turn;
}

// A line from the server: a message, or why it was refused and the turn it named if that was readable.
struct Input {
    std::optional<ServerMessage> message;
    std::string error;
    std::optional<std::uint64_t> turn;
    std::string line;           // the line as it came, when it was one
};

// The server's lines, read from standard input as they are needed.
class Reader {
public:
    Reader(bool ignoreEof, bool echo) : ignoreEof_(ignoreEof), echo_(echo) {}

    // The next line, or nothing once standard input has ended.
    std::optional<Input> next() {
        while (pending_.empty()) {
            if (ended_) {
                while (ignoreEof_)
                    ::pause();
                return std::nullopt;
            }
            readOnce();
        }
        Input input = std::move(pending_.front());
        pending_.pop_front();
        return input;
    }

    // The next line if one arrives by the deadline; nothing when none has by then, or when standard input has ended
    // (ended says which).
    std::optional<Input> nextBy(std::chrono::steady_clock::time_point deadline) {
        while (pending_.empty() && !ended_) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0)
                return std::nullopt;
            pollfd p{STDIN_FILENO, POLLIN, 0};
            const int ready = ::poll(&p, 1, int(left));
            if (ready < 0 && errno != EINTR)
                std::exit(1);   // standard input cannot be watched: nothing more can be read
            if (ready > 0)
                readOnce();
        }
        if (pending_.empty())
            return std::nullopt;
        Input input = std::move(pending_.front());
        pending_.pop_front();
        return input;
    }

    bool ended() const { return ended_ && pending_.empty(); }

private:
    // One read of standard input, its whole lines (and its end) queued.
    void readOnce() {
        char buffer[4096];
        const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR)
            return;
        lines_.clear();
        if (n <= 0) {
            ended_ = true;
            reader_.finish(lines_);
        } else {
            reader_.feed(std::string_view(buffer, std::size_t(n)), lines_);
        }
        for (const LineReader::Line& line : lines_) {
            if (echo_) {
                std::fprintf(stderr, "fake driver read: %s\n", line.text.c_str());
            }
            if (!line.error.empty()) {
                pending_.push_back(Input{std::nullopt, line.error, std::nullopt, std::string()});
                continue;
            }
            Decoded<ServerMessage> d = decodeServerMessage(line.text);
            if (d.message)
                pending_.push_back(Input{std::move(d.message), {}, std::nullopt, line.text});
            else
                pending_.push_back(Input{std::nullopt, "line " + std::to_string(line.number) + ": " + d.error,
                    readableTurn(line.text), line.text});
        }
    }

    bool ignoreEof_;
    bool echo_;
    LineReader reader_;
    std::vector<LineReader::Line> lines_;
    std::deque<Input> pending_;
    bool ended_ = false;
};

// Whether the JSON object `json` has a "turn" member.
bool hasTurn(const std::string& json) {
    PrJson* doc = prJsonCreate();
    const bool has = prJsonParse(doc, PrStringView{json.data(), json.size()}, nullptr) &&
        prJsonMember(doc, 0, PrStringView{"turn", 4}) != kPrJsonMissing;
    prJsonDestroy(doc);
    return has;
}

class Fake {
public:
    Fake(Script script, Arguments arguments)
        : script_(std::move(script)), arguments_(std::move(arguments)), in_(option("ignore-eof"), option("echo-input")) {}

    int run() {
        play(script_.start, 0);
        while (std::optional<Input> input = in_.next()) {
            if (!input->message) {
                badLine(*input);
                continue;
            }
            if (const Send* send = std::get_if<Send>(&*input->message))
                answer(*send);
            else
                steeringLine(*input->message);
            // a stop with no turn open, and any unknown kind: nothing
        }
        return 0;
    }

private:
    bool option(const char* name) const { return script_.options.contains(name); }

    // A line the driver refused: one error with the line's turn if it was readable, then the end.
    void badLine(const Input& input) {
        refuse(Error{"the server sent a line the driver refused: " + input.error, "the server must write one "
            "protocol message per line (docs/driver-protocol.md)", input.turn, ErrorCode::Protocol});
    }

    // A send the driver cannot accept: the same, with its turn.
    void badSend(const Send& send, const std::string& why) {
        refuse(Error{"send of turn " + std::to_string(send.turn) + " " + why, "the server must send turns in order, "
            "each after the last one's done (docs/driver-protocol.md)", send.turn, ErrorCode::Protocol});
    }

    void refuse(const Error& error) {
        emit(error);
        if (!option("accept-bad-input"))
            std::exit(kRefusedSend);
    }

    void answer(const Send& send) {
        if (send.turn <= lastTurn_)
            badSend(send, "does not follow turn " + std::to_string(lastTurn_));
        lastTurn_ = send.turn;
        lastPrompt_ = send.prompt;
        steering_.send(send);       // its checks are the fake's own above (accept-bad-input answers past them)
        // A prompt block answers its prompt with friend notes riding after it too (Hub::notesBlock): the notes are the
        // server's, and when they ride depends on what the other AIs did, so the person's prompt is what is keyed.
        const std::string_view asked = std::string_view(send.prompt).substr(0, send.prompt.find(nexus::sync::kNotesHeading));
        if (const auto keyed = script_.prompts.find(std::string(asked)); keyed != script_.prompts.end()) {
            play(keyed->second, send.turn);
            return;
        }
        if (nextBlock_ == script_.sends.size() && option("cycle") && !script_.sends.empty())
            nextBlock_ = 0;
        if (nextBlock_ == script_.sends.size()) {
            if (!option("done-without-cause"))
                emit(Error{"the script has no reply for send " + std::to_string(nextBlock_ + 1), "add a send block "
                    "to the fake driver's script", send.turn, ErrorCode::Other});
            beforeDone(send.turn);
            emit(Done{send.turn, Outcome::Error, std::nullopt, std::nullopt});
            steering_.done();
            return;
        }
        play(script_.sends[nextBlock_++], send.turn);
    }

    void play(const std::vector<Step>& steps, std::uint64_t turn) {
        stopped_ = false;
        for (const Step& step : steps) {
            if (stopped_)
                return;     // a stop ended the turn: nothing more of its block
            if (!step.ifFile.empty() && std::filesystem::exists(step.ifFile) == step.unless)
                continue;
            if (step.onStart != 0) {
                if (start_ == 0)
                    scriptBug("script line " + std::to_string(step.lineNumber) + ": on-start needs a count-starts "
                        "before it");
                if (step.onStart != start_)
                    continue;
            }
            run(step, turn);
        }
    }

    void run(const Step& step, std::uint64_t turn) {
        if (step.op == "emit") {
            const std::string line = withTurn(step, step.arg, turn);
            const Decoded<DriverMessage> d = decodeDriverMessage(std::string_view(line).substr(0, line.size() - 1));
            const Done* done = std::get_if<Done>(&*d.message);
            if (const Hello* hello = std::get_if<Hello>(&*d.message)) {
                steering_.name(hello->features);
            } else if (done != nullptr && done->turn == steering_.turn()) {
                beforeDone(done->turn);
            }
            writeOut(line);
            if (done != nullptr && done->turn == steering_.turn()) {
                steering_.done();
            }
        } else if (step.op == "await-steer") {
            awaitSteer(turn);
        } else if (step.op == "boundary") {
            const Steering::Given g = steering_.boundary();
            if (g.report) {
                emit(*g.report);
            }
        } else if (step.op == "settle") {
            settle();
        } else if (step.op == "raw") {
            writeOut(step.arg + "\n");
        } else if (step.op == "tail") {
            writeOut(step.arg);
        } else if (step.op == "flood") {
            auto [count, json] = split(step.arg);
            const std::string line = withTurn(step, json, turn);
            for (long i = std::atol(count.c_str()); i > 0; --i)
                writeOut(line);
        } else if (step.op == "await-stop") {
            awaitStop(turn);
        } else if (step.op == "stream") {
            auto [ms, text] = split(step.arg);
            const std::string said = *jsonString(text);
            stream(std::atoi(ms.c_str()), arguments_.mock ? mockFillIn(said, arguments_.ai, lastPrompt_) : said, turn);
        } else if (step.op == "pause") {
            if (waitOrStop(std::atoi(step.arg.c_str()), turn))
                endStopped(turn, false);
        } else if (step.op == "await-file") {
            while (!std::filesystem::exists(step.arg)) {
                if (waitOrStop(20, turn)) {
                    endStopped(turn, false);
                    break;
                }
            }
        } else if (step.op == "await-secret") {
            awaitSecret(step.arg, turn);
        } else if (step.op == "hang") {
            while (in_.next()) {
            }
            std::exit(0);
        } else if (step.op == "exit") {
            std::exit(std::atoi(step.arg.c_str()));
        } else if (step.op == "signal") {
            std::raise(std::atoi(step.arg.c_str()));
        } else if (step.op == "stderr") {
            std::fprintf(stderr, "%s\n", step.arg.c_str());
        } else if (step.op == "record") {
            record(step.arg);
        } else if (step.op == "record-env") {
            recordEnv(step.arg);
        } else if (step.op == "record-login") {
            recordLogin(step.arg);
        } else if (step.op == "job") {
            const pid_t child = ::fork();
            if (child == 0) {
                ::setpgid(0, 0);
                ::execl("/bin/sleep", "sleep", "600", static_cast<char*>(nullptr));
                ::_exit(127);
            }
            if (child < 0)
                scriptBug("job: cannot fork: " + std::string(std::strerror(errno)));
            ::setpgid(child, child);
            std::ofstream out(step.arg);
            out << child << "\n";
        } else if (step.op == "record-send") {
            std::ofstream out(step.arg, std::ios::app);
            out << "send " << turn << ":\n" << lastPrompt_ << "\n";
            if (!out) {
                scriptBug("cannot record to " + step.arg);
            }
        } else {
            countStarts(step.arg);
        }
    }

    // `json` as a line, given `turn` if it is in a send block and has none.
    std::string withTurn(const Step& step, std::string json, std::uint64_t turn) const {
        if (turn != 0 && !hasTurn(json)) {
            const std::size_t brace = json.find('{');
            if (brace != std::string::npos)
                json.insert(brace + 1, "\"turn\":" + std::to_string(turn) + ",");
        }
        const Decoded<DriverMessage> d = decodeDriverMessage(json);
        if (!d.message)
            scriptBug("script line " + std::to_string(step.lineNumber) + ": " + d.error + " (write a malformed line "
                "with raw)");
        return json + "\n";
    }

    // Writes `text` as one text block of turn `turn`, a word a delta, `ms` apart; a stop of the turn meanwhile ends it.
    void stream(int ms, const std::string& text, std::uint64_t turn) {
        std::size_t at = 0;
        bool first = true;
        while (at < text.size()) {
            std::size_t end = text.find_first_of(" \n", at);
            end = end == std::string::npos ? text.size() : text.find_first_not_of(" \n", end);
            end = end == std::string::npos ? text.size() : end;
            if (!first && waitOrStop(ms, turn)) {
                endStopped(turn, true);
                return;
            }
            first = false;
            emit(Text{turn, text.substr(at, end - at)});
            at = end;
        }
        emit(TextEnd{turn});
    }

    // Waits `ms` milliseconds for a stop of `turn`, acting on what else arrives as await-stop does: true when the stop came.
    bool waitOrStop(int ms, std::uint64_t turn) {
        if (ms <= 0)
            return false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            std::optional<Input> item = in_.nextBy(deadline);
            if (!item) {
                if (in_.ended()) {
                    in_.next();     // waits for good under ignore-eof
                    std::exit(0);   // the server closed our input: owe no done (sequence rule 9)
                }
                return false;
            }
            if (!item->message) {
                badLine(*item);
                continue;
            }
            if (const Stop* stop = std::get_if<Stop>(&*item->message)) {
                if (stop->turn == turn || option("stop-any-turn")) {
                    stopped(Stop{turn});
                    return true;
                }
            } else if (const Send* send = std::get_if<Send>(&*item->message)) {
                badSend(*send, "arrived while turn " + std::to_string(turn) + " is open");
            } else {
                steeringLine(*item->message);
            }
        }
    }

    // A stopped turn's end: its open text block's text-end, if one is open, then done outcome stopped (rule 7). The
    // stop already settled the turn (waitOrStop), so steering closes it with the done.
    void endStopped(std::uint64_t turn, bool blockOpen) {
        if (blockOpen)
            emit(TextEnd{turn});
        emit(Done{turn, Outcome::Stopped, std::nullopt, std::nullopt});
        if (turn == steering_.turn()) {
            steering_.done();
        }
        stopped_ = true;
    }

    void awaitStop(std::uint64_t turn) {
        while (std::optional<Input> item = in_.next()) {
            if (!item->message) {
                badLine(*item);
                continue;
            }
            if (const Stop* stop = std::get_if<Stop>(&*item->message)) {
                if (stop->turn == turn || option("stop-any-turn")) {
                    stopped(Stop{turn});
                    return;
                }
            } else if (const Send* send = std::get_if<Send>(&*item->message)) {
                badSend(*send, "arrived while turn " + std::to_string(turn) + " is open");
            } else {
                steeringLine(*item->message);
            }
        }
        std::exit(0);
    }

    // Reads until a steer or follow-up of `turn` is taken, or a stop of `turn` arrives.
    void awaitSteer(std::uint64_t turn) {
        while (std::optional<Input> item = in_.next()) {
            if (!item->message) {
                badLine(*item);
                continue;
            }
            if (const Stop* stop = std::get_if<Stop>(&*item->message)) {
                if (stop->turn == turn) {
                    stopped(*stop);
                    return;
                }
            } else if (const Send* send = std::get_if<Send>(&*item->message)) {
                badSend(*send, "arrived while turn " + std::to_string(turn) + " is open");
            } else if (steeringLine(*item->message)) {
                return;
            }
        }
        std::exit(0);
    }

    // A steer or follow-up from the server: taken (its queue written), ignored, or refused. True when it was taken.
    bool steeringLine(const ServerMessage& message) {
        Steering::Took took;
        std::uint64_t turn = 0;     // the line's turn, which a refusal carries (rule 4)
        if (const Steer* steer = std::get_if<Steer>(&message)) {
            took = steering_.take(*steer);
            turn = steer->turn;
        } else if (const FollowUp* follow = std::get_if<FollowUp>(&message)) {
            took = steering_.take(*follow);
            turn = follow->turn;
        } else {
            return false;
        }
        if (took.what == Steering::Took::What::Refused) {
            refuse(Error{"the server sent a line the driver refused: " + took.why, "the server must write a steer or "
                "follow-up only into the open turn of a driver that names it (docs/driver-protocol.md, \"Steering a "
                "turn\")", turn != 0 ? std::optional<std::uint64_t>(turn) : std::nullopt, ErrorCode::Protocol});
            return false;
        }
        if (took.report) {
            emit(*took.report);
        }
        return took.what == Steering::Took::What::Taken;
    }

    // A stop of the open turn: settled, aborted, to a driver that names it; the script writes the done.
    void stopped(const Stop& stop) {
        const Steering::Took took = steering_.stop(stop);
        if (took.settled) {
            emit(*took.settled);
        }
    }

    // The turn's model runs end: what is pending goes in, then settled.
    void settle() {
        for (Steering::Given g = steering_.runEnd(); !g.items.empty(); g = steering_.runEnd()) {
            if (g.report) {
                emit(*g.report);
            }
        }
        if (const std::optional<Settled> settled = steering_.settle()) {
            emit(*settled);
        }
    }

    // Before the open turn's done: settle, if the script has not, so that settled comes first.
    void beforeDone(std::uint64_t turn) {
        if (turn == steering_.turn() && steering_.phase() == Steering::Phase::Running) {
            settle();
        }
    }

    // Each line read written to `path` as it came, until a secret's answer, or a stop of `turn`, arrives.
    void awaitSecret(const std::string& path, std::uint64_t turn) {
        std::ofstream out(path, std::ios::app);
        while (std::optional<Input> item = in_.next()) {
            out << item->line << "\n";
            out.flush();
            if (!out) {
                scriptBug("cannot record to " + path);
            }
            if (!item->message) {
                badLine(*item);
                continue;
            }
            if (std::holds_alternative<SecretAnswer>(*item->message)) {
                return;
            }
            steeringLine(*item->message);
            if (const Stop* stop = std::get_if<Stop>(&*item->message)) {
                if (stop->turn == turn || option("stop-any-turn")) {
                    stopped(Stop{turn});
                    return;
                }
            } else if (const Send* send = std::get_if<Send>(&*item->message)) {
                badSend(*send, "arrived while turn " + std::to_string(turn) + " is open");
            }
        }
        std::exit(0);
    }

    // Where the Claude driver reads its login (drivers/claude/src/account.ts readAccount): HOME's
    // .nexus/server/accounts/<--account>/oauth-token. Appends `login <account>=<its one line>`, or `login <account> unset`.
    // The login the account's driver would use: a verified account's from its helper's `access` (its stdout, one token
    // line), any other's from its oauth-token file.
    std::string loginOf(const std::string& home, const std::string& account) {
        const std::string dir = home + "/.nexus/server/accounts/" + account;
        if (!arguments_.verifiedHelper) {
            std::string token;
            std::ifstream(dir + "/oauth-token") >> token;
            return token;
        }
        int out[2];
        if (::pipe(out) != 0) return std::string();
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::dup2(out[1], 1);
            ::close(out[0]);
            ::close(out[1]);
            const int null = ::open("/dev/null", O_RDWR);
            ::dup2(null, 0);
            ::dup2(null, 2);
            const std::string helper = *arguments_.verifiedHelper;
            const std::string email = arguments_.accountEmail.value_or("");
            const std::string claude = arguments_.authClaude.value_or("");
            ::execl(helper.c_str(), helper.c_str(), "access", "--account-dir", dir.c_str(), "--email", email.c_str(),
                    "--claude", claude.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(out[1]);
        std::string text;
        char buf[512];
        ssize_t n = 0;
        while (pid > 0 && (n = ::read(out[0], buf, sizeof buf)) > 0) text.append(buf, static_cast<std::size_t>(n));
        ::close(out[0]);
        int status = 0;
        if (pid <= 0 || ::waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            return std::string();
        }
        return text.substr(0, text.find('\n'));
    }

    void recordLogin(const std::string& path) {
        const char* home = std::getenv("HOME");
        const std::string account = arguments_.account.value_or("");
        const std::string token = home != nullptr && !account.empty() ? loginOf(home, account) : std::string();
        std::ofstream out(path, std::ios::app);
        out << "login " << account << (!token.empty() ? "=" + token : std::string(" unset")) << "\n";
        if (!out) {
            scriptBug("cannot record to " + path);
        }
    }

    void recordEnv(const std::string& path) {
        std::ofstream out(path, std::ios::app);
        for (char** e = environ; *e != nullptr; ++e) {
            out << *e << "\n";
        }
        if (!out) {
            scriptBug("cannot record to " + path);
        }
    }

    void record(const std::string& arg) {
        auto [path, names] = split(arg);
        std::ofstream out(path, std::ios::app);
        const std::string dir = std::filesystem::current_path().string();
        out << "cwd=" << arguments_.cwd << "\ndir=" << dir << "\nresume=" << arguments_.resume.value_or("") << "\n";
        if (arguments_.account) {
            out << "account=" << *arguments_.account << "\n";
        }
        if (arguments_.limit) {
            out << "limit=" << *arguments_.limit << "\n";
        }
        if (arguments_.memoryDir) {
            out << "memory=" << *arguments_.memoryDir << "\n";
        }
        if (arguments_.noSandbox) {
            out << "sandbox=none\n";
        }
        while (!names.empty()) {
            auto [name, rest] = split(names);
            const char* value = std::getenv(name.c_str());
            out << name << (value != nullptr ? "=" + std::string(value) : std::string(" unset")) << "\n";
            names = rest;
        }
        if (!out)
            scriptBug("cannot record to " + path);
    }

    void countStarts(const std::string& path) {
        int earlier = 0;
        std::ifstream(path) >> earlier;
        start_ = earlier + 1;
        if (!(std::ofstream(path) << start_ << "\n"))
            scriptBug("cannot count starts in " + path);
    }

    Script script_;
    Arguments arguments_;
    Reader in_;
    Steering steering_;
    std::uint64_t lastTurn_ = 0;
    std::string lastPrompt_;    // the prompt of the send being answered, for record-send
    std::size_t nextBlock_ = 0;
    int start_ = 0;             // which start this is, once count-starts has run
    bool stopped_ = false;      // a stop ended the turn being played (stream, pause)
};

// The arguments both programs take; --script is the fake's alone, --ai the Mock's.
Arguments readArguments(int argc, char** argv, bool mock, bool* check) {
    Arguments arguments;
    arguments.mock = mock;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--check" || a == "--no-sandbox") {
            *check = *check || a == "--check";
            arguments.noSandbox = arguments.noSandbox || a == "--no-sandbox";
            continue;
        }
        if ((a == "--cwd" || a == "--resume" || (a == "--script" && !mock) || (a == "--ai" && mock) ||
                a == "--account" || a == "--limit" || a == "--account-email" || a == "--verified-helper" ||
                a == "--auth-claude" || a == "--model" || a == "--effort" || a == "--memory-dir" ||
                a == "--max-subagents" || ((a == "--keep-out" || a == "--startup-context-fd") && mock)) && i + 1 < argc) {
            const char* value = argv[++i];
            if (a == "--model" || a == "--effort" || a == "--keep-out" || a == "--max-subagents") {
                // the session's model and effort at its start, what a limited AI is kept out of, and how many
                // sub-agents it runs at once (src/server/home.h addMaxSubagents): a script plays the same whatever they are
            } else if (a == "--startup-context-fd") {
                ::close(std::atoi(value));      // the AI launcher's standing instructions: a script has no use for them
            } else if (a == "--memory-dir") {
                arguments.memoryDir = value;
            } else if (a == "--account-email") {
                arguments.accountEmail = value;
            } else if (a == "--verified-helper") {
                arguments.verifiedHelper = value;
            } else if (a == "--auth-claude") {
                arguments.authClaude = value;
            } else if (a == "--cwd") {
                arguments.cwd = value;
            } else if (a == "--resume") {
                arguments.resume = value;
            } else if (a == "--account") {
                arguments.account = value;
            } else if (a == "--limit") {
                arguments.limit = value;
            } else if (a == "--ai") {
                arguments.ai = value;
            } else {
                arguments.script = value;
            }
        } else {
            scriptBug("unknown or incomplete argument " + std::string(a) + "; the arguments are --cwd <dir>, "
                "--resume <session id>, --account <name>, --limit cwd, --keep-out <dir>, --model <model>, --effort "
                "<level>, " + (mock ? "--ai <name>" : "--script <file>") + ", --memory-dir <dir>, --max-subagents <n>, "
                "--startup-context-fd <fd>, --no-sandbox, and --account-email, --verified-helper and --auth-claude "
                "together, and --check");
        }
    }
    if (arguments.cwd.empty() || (!mock && arguments.script.empty()))
        scriptBug(mock ? "--cwd <dir> is required" : "--cwd <dir> and --script <file> are required");
    if (mock && arguments.ai.empty())
        arguments.ai = "Mock";
    return arguments;
}

int runDriver(Script script, Arguments arguments, bool check) {
    const std::string harness = arguments.mock ? "mock" : "fake";
    if (::chdir(arguments.cwd.c_str()) != 0) {
        emit(Hello{kProtocolVersion, harness});
        emit(Error{"cannot work in " + arguments.cwd + ": " + std::strerror(errno), "start the driver with --cwd "
            "naming a directory that exists", std::nullopt, ErrorCode::Other});
        return 2;
    }
    // --check (docs/driver-protocol.md, "Checking that a driver can start"): the server's health check starts each
    // AI's driver with it before any prompt. A script starts nothing, so it is ready once its script reads and its
    // directory is there, as a real driver says ready after its own checks; it plays no turn of the script.
    if (check) {
        emit(Hello{kProtocolVersion, harness, {"limit", "check"}});
        writeOut(std::string("{\"kind\":\"") + kReadyKind + "\"}\n");
        return 0;
    }
    if (script.options.contains("ignore-sigterm"))
        std::signal(SIGTERM, SIG_IGN);
    return Fake(std::move(script), std::move(arguments)).run();
}

} // namespace

namespace nexus::driver {

std::string mockScript() {
    // Each reply streams a word at a time, 20 ms apart, after a short pause, so that a stop lands mid-reply; a prompt
    // sent meanwhile is queued by the server and answered in its own turn.
    return R"(# The Mock provider's driver (src/driver/scripted.cpp mockScript): no model, no account, no network.
emit {"kind":"hello","protocol":1,"harness":"mock","features":["limit"]}
emit {"kind":"credential","billing":"subscription","plan":"mock"}
option cycle

prompt /mock out-of-credits
emit {"kind":"error","cause":"This Mock account is out of credits (a scripted state: the Mock provider is not a real AI).","fix":"Send any other prompt to get the credits back, or switch to another Mock account with /account.","code":"usage-limit"}
emit {"kind":"done","outcome":"error"}

send
pause 300
stream 20 "**{ai}** (Mock) heard: {prompt}\n\nThis is the **Mock** provider: a scripted reply, not a real AI. Nothing you send here reaches a model, an account or the network, and every reply is the same apart from the name and your prompt, so that a test can check it.\n\n## What this reply shows\n\n- a heading, a list, **bold**, *italic* and `inline code`;\n- a paragraph long enough to wrap at any width the window has, which is what this sentence is for: it goes on for a while, saying nothing in particular, so that the line breaks can be seen where they fall;\n- a quote and a code block, below.\n\n> A quote, as an AI might give one.\n\n```\nmock --reply --deterministic\n```\n\nSend `/mock out-of-credits` to see the out-of-credits state; any other prompt brings the credits back."
emit {"kind":"done","outcome":"ok"}
)";
}

int scriptedDriverMain(int argc, char** argv) {
    bool check = false;
    Arguments arguments = readArguments(argc, argv, false, &check);
    Script script = readScript(arguments.script);
    return runDriver(std::move(script), std::move(arguments), check);
}

int mockDriverMain(int argc, char** argv) {
    bool check = false;
    Arguments arguments = readArguments(argc, argv, true, &check);
    std::istringstream text(mockScript());
    Script script = parseScript(text, "the Mock's script");
    return runDriver(std::move(script), std::move(arguments), check);
}

} // namespace nexus::driver
