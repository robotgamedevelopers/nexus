// v1 parity acceptance test, PORTS row 43 (v1.0.72, PR #1750, main 1b3f8284c).
// Commands run independently of staged files and uploads; mutations and goals wait behind an uploading prompt,
// queries pass; a stop cancels the stopped AI's in-flight sends. Fixture: tests/fixtures/v1-parity/row-43/*.case
// (format in its README). v2 home: app/window/window_shell.cpp.
//
// The test drives nexus::app::window::WindowShell through the seam below. At 2542e007f WindowShell has no prompt
// submission, attachment staging, upload or action outbox at all, so the seam is detected at compile time: the test
// builds on v2 today and fails every case, naming what is missing. When a port adds the seam (names may be adapted
// here, the behaviour may not), the cases run and compare.
//
// Seam (members of WindowShell):
//   void set_upload_receiver(std::function<std::tuple<int, std::string, std::string>(
//                                const std::string& ai, const std::string& file, const std::string& bytes)>);
//        the nexus-receive call: returns {exit code, stdout, stderr}
//   void stage_attachment(std::uint64_t tab_id, const std::string& file, const std::string& bytes);  // loading
//   void attachment_loaded(std::uint64_t tab_id, const std::string& file);                          // ready
//   void submit_prompt(std::uint64_t tab_id, const std::string& text, bool full);  // Enter / Command-Enter
//   void stop_ai(std::uint64_t tab_id, bool all);                                    // /stop, Command-Escape; /stop all
//   void run_upload_worker();   // the worker runs to its end; the result waits for the frame
//   void finish_upload();       // the frame consumes a finished upload and drains the queue
//   std::vector<S> take_sent(); // actions sent to the server since the last call; S has .kind (convertible to
//                               // std::string: "Send", "Queue", "TakeQueue", "Stop"), .session, .text
//   bool upload_pending() const;
//   std::vector<std::string> ready_attachments(std::uint64_t tab_id) const;
//   std::vector<std::string> loading_attachments(std::uint64_t tab_id) const;
//   std::size_t staged_attachments() const;
//   std::size_t sending_bubbles(std::uint64_t tab_id) const;
//   std::string held_text(std::uint64_t tab_id) const;
//   std::string problem_line() const;
//   std::size_t send_chirps() const;
// plus what WindowShell has today: open_tab, select_tab, draft_for_session.
#include "window.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace win = nexus::app::window;
namespace fs = std::filesystem;

namespace {

struct Step {
    int line = 0;
    std::vector<std::string> words;
    std::string rest(std::size_t from) const {
        std::string out;
        for (std::size_t i = from; i < words.size(); ++i) out += (i > from ? " " : "") + words[i];
        return out;
    }
};

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'n') {
            out += '\n';
            ++i;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<Step> load_case(const fs::path& path) {
    std::vector<Step> steps;
    std::ifstream in(path);
    std::string line;
    for (int n = 1; std::getline(in, line); ++n) {
        if (line.empty() || line[0] == '#') continue;
        Step s;
        s.line = n;
        std::istringstream words(line);
        for (std::string w; words >> w;) s.words.push_back(w);
        if (!s.words.empty()) steps.push_back(std::move(s));
    }
    return steps;
}

// ---- seam detection --------------------------------------------------------------------------------------------
template <class T, class = void>
struct has_seam : std::false_type {};
template <class T>
struct has_seam<T, std::void_t<
    decltype(std::declval<T&>().submit_prompt(std::uint64_t{}, std::string{}, bool{})),
    decltype(std::declval<T&>().stage_attachment(std::uint64_t{}, std::string{}, std::string{})),
    decltype(std::declval<T&>().attachment_loaded(std::uint64_t{}, std::string{})),
    decltype(std::declval<T&>().stop_ai(std::uint64_t{}, bool{})),
    decltype(std::declval<T&>().run_upload_worker()),
    decltype(std::declval<T&>().finish_upload()),
    decltype(std::declval<T&>().take_sent()),
    decltype(std::declval<T&>().set_upload_receiver(
        std::function<std::tuple<int, std::string, std::string>(const std::string&, const std::string&,
                                                               const std::string&)>{})),
    decltype(std::declval<const T&>().upload_pending()),
    decltype(std::declval<const T&>().ready_attachments(std::uint64_t{})),
    decltype(std::declval<const T&>().loading_attachments(std::uint64_t{})),
    decltype(std::declval<const T&>().staged_attachments()),
    decltype(std::declval<const T&>().sending_bubbles(std::uint64_t{})),
    decltype(std::declval<const T&>().held_text(std::uint64_t{})),
    decltype(std::declval<const T&>().problem_line()),
    decltype(std::declval<const T&>().send_chirps())>> : std::true_type {};

const char* kMissing =
    "v2 lacks it: WindowShell has no prompt submission, attachment staging, upload queue or action outbox "
    "(submit_prompt/stage_attachment/run_upload_worker/finish_upload/stop_ai/take_sent...), so commands cannot be "
    "ordered against uploads and a stop has no in-flight send to cancel";

struct Sent {
    std::string kind;
    std::uint64_t session = 0;
    std::string text;
};

std::string join(const std::vector<std::string>& v) {
    std::string out;
    for (const auto& s : v) out += (out.empty() ? "" : " ") + s;
    return out.empty() ? "none" : out;
}

template <class Shell>
std::string run_case(const std::vector<Step>& steps) {
    if constexpr (!has_seam<Shell>::value) {
        (void)steps;
        return kMissing;
    } else {
        Shell shell;
        std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> tabs;  // ai -> {tab id, session}
        std::uint64_t active = 0;
        bool receiver_ok = true;
        std::string receiver_err;
        int calls = 0;
        shell.set_upload_receiver([&](const std::string&, const std::string& file, const std::string&) {
            ++calls;
            if (!receiver_ok) return std::tuple<int, std::string, std::string>{1, "", receiver_err};
            return std::tuple<int, std::string, std::string>{
                0, "incoming/u" + std::to_string(calls) + "/" + file + "\n", ""};
        });
        std::vector<Sent> sent;
        std::size_t seen = 0;
        auto collect = [&] {
            for (auto& a : shell.take_sent()) sent.push_back({std::string(a.kind), a.session, a.text});
        };
        auto where = [](const Step& s, const std::string& what) {
            return "line " + std::to_string(s.line) + ": " + what;
        };
        for (const auto& s : steps) {
            const auto& w = s.words;
            const std::string& verb = w[0];
            if (verb == "ai") {
                win::TabState tab;
                tab.tab_id = tabs.size() + 1;
                tab.session_id = std::stoull(w[2]);
                tab.title = w[1];
                tabs[w[1]] = {tab.tab_id, tab.session_id};
                SETUP(shell.open_tab(tab).is_ok(), where(s, "open_tab refused"));
            } else if (verb == "tab") {
                active = tabs.at(w[1]).first;
                SETUP(shell.select_tab(active, 0.0).is_ok(), where(s, "select_tab refused"));
            } else if (verb == "receiver") {
                receiver_ok = w[1] == "ok";
                receiver_err = s.rest(2);
            } else if (verb == "stage") {
                shell.stage_attachment(active, w[1], s.rest(2));
            } else if (verb == "load") {
                shell.attachment_loaded(active, w[1]);
            } else if (verb == "enter" || verb == "enter-full") {
                const std::string text = unescape(s.rest(1));
                if (text == "/stop" || text == "/stop all")
                    shell.stop_ai(active, text == "/stop all");
                else
                    shell.submit_prompt(active, text, verb == "enter-full");
            } else if (verb == "escape-full") {
                shell.stop_ai(active, false);
            } else if (verb == "worker") {
                shell.run_upload_worker();
            } else if (verb == "frame") {
                shell.finish_upload();
            } else if (verb == "expect") {
                collect();
                const std::string& what = w[1];
                if (what == "sent") {
                    if (seen >= sent.size()) return where(s, "expected a sent action, none came");
                    const Sent& got = sent[seen++];
                    const std::string text = unescape(s.rest(4));
                    if ((w[2] != "*" && got.kind != w[2]) ||
                        (w[3] != "*" && got.session != std::stoull(w[3])) || (text != "*" && got.text != text))
                        return where(s, "sent " + got.kind + " " + std::to_string(got.session) + " '" + got.text +
                                            "', expected " + w[2] + " " + w[3] + " '" + text + "'");
                } else if (what == "sent-all-stop") {
                    if (seen >= sent.size()) return where(s, "expected a Stop, nothing sent");
                    for (; seen < sent.size(); ++seen)
                        if (sent[seen].kind != "Stop") return where(s, "sent " + sent[seen].kind + ", not Stop");
                } else if (what == "no-more-sent") {
                    if (seen < sent.size())
                        return where(s, "unexpected send " + sent[seen].kind + " '" + sent[seen].text + "'");
                } else if (what == "upload-pending") {
                    if (shell.upload_pending() != (w[2] == "yes")) return where(s, "upload pending is not " + w[2]);
                } else if (what == "receiver-calls") {
                    if (calls != std::stoi(w[2]))
                        return where(s, "receiver called " + std::to_string(calls) + " times, expected " + w[2]);
                } else if (what == "ready" || what == "loading") {
                    auto got = what == "ready" ? shell.ready_attachments(active) : shell.loading_attachments(active);
                    std::vector<std::string> want(w.begin() + 2, w.end());
                    if (want == std::vector<std::string>{"none"}) want.clear();
                    std::vector<std::string> have(got.begin(), got.end());
                    std::sort(have.begin(), have.end());
                    std::sort(want.begin(), want.end());
                    if (have != want) return where(s, what + " is " + join(have) + ", expected " + join(want));
                } else if (what == "staged") {
                    if (shell.staged_attachments() != std::stoull(w[2])) return where(s, "staged count differs");
                } else if (what == "sending-bubbles") {
                    if ((shell.sending_bubbles(active) == 0) != (w[2] == "none"))
                        return where(s, "sending bubbles not " + w[2]);
                } else if (what == "send-chirps") {
                    if (shell.send_chirps() != std::stoull(w[2])) return where(s, "send chirps differ");
                } else if (what == "draft-empty") {
                    std::uint64_t session = 0;
                    for (const auto& [name, ids] : tabs)
                        if (ids.first == active) session = ids.second;
                    if (!shell.draft_for_session(session).text.empty()) return where(s, "draft not empty");
                } else if (what == "held") {
                    if (std::string(shell.held_text(active)) != unescape(s.rest(2)))
                        return where(s, "held is '" + std::string(shell.held_text(active)) + "'");
                } else if (what == "problem") {
                    if (std::string(shell.problem_line()) != s.rest(2))
                        return where(s, "problem is '" + std::string(shell.problem_line()) + "'");
                } else {
                    SETUP(false, where(s, "unknown expectation " + what));
                }
            } else {
                SETUP(false, where(s, "unknown step " + verb));
            }
        }
        return {};
    }
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row_43");
    // Commands against uploads are not v1s (row 4.4).
    v1p::expected_fail({
        {"01-queries-pass-mutations-wait.case", "commands against uploads are not v1s"},
        {"02-first-upload-fails-queue-still-drains.case", "commands against uploads are not v1s"},
        {"03-stop-escape-before-worker.case", "commands against uploads are not v1s"},
        {"04-stop-other-ai-keeps-upload.case", "commands against uploads are not v1s"},
        {"05-stop-after-worker-returned.case", "commands against uploads are not v1s"},
        {"06-stop-all-cancels-queued-setting.case", "commands against uploads are not v1s"},
        {"07-stop-before-worker.case", "commands against uploads are not v1s"},
        {"08-command-leaves-ready-file.case", "commands against uploads are not v1s"},
        {"09-unknown-slash-line-is-a-prompt.case", "commands against uploads are not v1s"},
    });
    const fs::path dir = argc > 1 ? fs::path(argv[1]) : fs::path("tests/fixtures/v1-parity/row-43");
    std::vector<fs::path> cases;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".case") cases.push_back(e.path());
    std::sort(cases.begin(), cases.end());
    SETUP(!cases.empty(), "no .case files in " + dir.string());
    // Each .case file is a case of its own (its file name); its shell is torn down inside run_case.
    for (const auto& c : cases) {
        const std::string why = run_case<win::WindowShell>(load_case(c));
        v1p::Case kase(c.filename().string());
        if (CHECK_V1(why.empty(), why)) std::printf("PASS %s\n", c.filename().string().c_str());
    }
    return v1p::finish();
}
