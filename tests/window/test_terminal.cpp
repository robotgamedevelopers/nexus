// Functional test of a terminal tab: the window's view over a Prax UI context with no window and no GPU, with the real
// terminal (terminals.h) running /bin/sh on a pseudoterminal in a directory under the test's working directory. It
// opens a tab with Command-T, types a command that prints a marker, waits for the marker on the screen, types exit,
// and waits for the tab to close by itself. Then a relaunch's round trip: a terminal saved with its shell's directory,
// to a file under the test's working directory, comes back there. Then a tab in ssh, with a stand-in ssh (fake_ssh.cpp)
// first on the PATH that connects nowhere: the tab names the fleet machine while it runs, whatever title it sets, and
// has its usual label back after it exits. Real processes, files and time (bounded waits): a functional test.

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

#include "pr/file.h"
#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/layout_tree.h"
#include "pr/raw_string.h"
#include "pr/text.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/font_select.h"
#include "pr/text_select.h"
#endif
#include "pr/ui.h"

#include "model.h"
#include "ui_compositor.h"
#include "tab_order.h"
#include "style.h"
#include "terminals.h"
#include "view.h"

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

constexpr auto kDeadline = std::chrono::seconds(20);

struct Harness {
    Model model{std::vector<AIInfo>{AIInfo{"alex", "m1"}}};
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTree* tree = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PraxTerminals* terminals = nullptr;
    Look look;
    View view;
    double time = 1000;

    Harness() {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 1};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        terminals = new PraxTerminals(kit, fonts, nullptr, nullptr);
        view.model = &model;
        view.look = &look;
        view.terminals = terminals;
        view.extent = PrVec2{1000, 780};
        frame();
    }

    ~Harness() {
        delete terminals;
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // As the app's frame: each terminal's foreground process is read at the frame's start (main.cpp beginFrame).
    void frame() {
        terminals->observe(time);
        terminals->deliver(ui);
        beginWindowFrame(view, kit, fonts);
        time += 1.0 / 60;
        PrUiFrameDesc desc{.time = time, .delta = 1.0 / 60, .extent = PrVec2{1000, 780},
            .display = prAppDisplayDefault(), .preferences = {}};
        praxUiSetMaxRounds(ui, desc, 8);
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Harness& h = *static_cast<Harness*>(context);
            buildWindow(h.view, h.kit, kPrLayoutNodeNone);
        }, this);
    }

    void push(PrAppEvent e) {
        e.time = time;
        const auto& active = model.tab(model.active());
        if (active.kind != TabKind::Terminal || !terminals->hold(active.id, e))
            prUiPushEvent(ui, kPrUiViewportMain, &e);
    }

    void key(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0) {
        const std::initializer_list<PrAppEventKind> kinds{PrAppEventKind_KeyDown, PrAppEventKind_KeyUp};
        for (PrAppEventKind kind : kinds) {
            PrAppEvent e{};
            e.kind = kind;
            e.modifiers = modifiers;
            e.keyboard.key = k;
            e.keyboard.code = code;
            push(e);
        }
        frame();
    }

    // Types `line` as text, then Enter.
    void typeLine(const std::string& line) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_Text;
        e.input.text = PrStringView{line.data(), line.size()};
        push(e);
        frame();
        key(PrAppKey_Enter, PrAppKeyCode_Enter);
    }

    // Runs frames until `done` or the deadline. Returns whether `done` became true.
    template <class F>
    bool until(F done) {
        const auto end = std::chrono::steady_clock::now() + kDeadline;
        while (!done()) {
            if (std::chrono::steady_clock::now() > end)
                return false;
            frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }
};

// The shell each case drives: the one a terminal tab runs on this platform. On macOS and Linux that is a POSIX shell on
// this machine, named here as /bin/sh; on Windows it is the window's own, bash in the default WSL2 distribution
// (terminal_launch.h kShellHost Wsl2, the empty program), never a /bin/sh that Windows does not have. Until 2026-12-03
// the cases named /bin/sh on Windows too, which could not start, and every one timed out there.
#if defined(_WIN32)
const char* const kShell = "";
#else
const char* const kShell = "/bin/sh";
#endif

// A directory of this machine as the shell names it: as it is on macOS and Linux; on Windows the same directory seen
// from WSL2, /mnt/<drive>/<path> (D:\a\b is /mnt/d/a/b), which is what a WSL2 shell starts in and reports.
std::string shellPath(const std::filesystem::path& path) {
#if defined(_WIN32)
    const std::string full = std::filesystem::absolute(path).string();
    if (full.size() < 2 || full[1] != ':') return full;
    std::string out = "/mnt/";
    out += char(std::tolower(static_cast<unsigned char>(full[0])));
    for (std::size_t i = 2; i < full.size(); ++i) out += full[i] == '\\' ? '/' : full[i];
    while (out.size() > 5 && out.back() == '/') out.pop_back();
    return out;
#else
    return path.string();
#endif
}

// The lines of a shell's screen that start with its prompt (a first word ending in '$': "$" for sh, "sh-3.2$" for
// macOS's), and in `idle` whether the last line with text is a prompt alone, the shell waiting for a command.
std::size_t promptLines(const std::string& screen, bool* idle) {
    std::size_t count = 0;
    bool last = false;
    std::size_t at = 0;
    while (at < screen.size()) {
        std::size_t end = screen.find('\n', at);
        if (end == std::string::npos)
            end = screen.size();
        std::string line = screen.substr(at, end - at);
        at = end + 1;
        line.erase(line.find_last_not_of(' ') + 1);
        if (line.empty())
            continue;
        const std::size_t word = line.find(' ');
        const std::string first = line.substr(0, word);
        const bool prompt = !first.empty() && first.back() == '$';
        count += prompt ? 1 : 0;
        last = prompt && word == std::string::npos;
    }
    if (idle != nullptr)
        *idle = last;
    return count;
}

// Waits for the shell of tab `id` (the active tab) to print its first prompt, whatever that prompt is, then gives it the
// test's own, `$ `, and waits for that: the cases read the screen by its prompts, and a person's shell keeps the prompt
// of their own profile (a bash in WSL2 started with --login reads it; captain's reads "captain [wsl2] <dir> # "). Until
// 2026-12-03 the cases waited for a `$` from the person's prompt itself.
bool ownPrompt(Harness& h, std::size_t id) {
    const bool started = h.until([&] { return h.terminals->text(id).find_first_not_of(" \n") != std::string::npos; });
    if (!started) {
        std::fprintf(stderr, "  no prompt; screen:\n%s\n", h.terminals->text(id).c_str());
        return false;
    }
    h.typeLine("PS1='$ '; echo own-prompt-$((40+2))");
    const bool own = h.until([&] {
        const std::string screen = h.terminals->text(id);
        const std::size_t at = screen.rfind("own-prompt-42");
        return at != std::string::npos && screen.find("\n$", at) != std::string::npos;
    });
    if (!own) std::fprintf(stderr, "  the test's prompt not set; screen:\n%s\n", h.terminals->text(id).c_str());
    return own;
}

void aShellRunsAndItsTabClosesWhenItExits() {
    const std::filesystem::path dir = std::filesystem::absolute("terminal-run");
    std::filesystem::create_directories(dir);
    Harness h;
    h.terminals->program = kShell;
    h.terminals->directory = shellPath(dir);
    h.key(PrAppKey('T'), PrAppKeyCode_KeyT, style::kCommand);
    CHECK(h.model.tab_count() == 2 && h.model.active() == 1);
    if (h.model.tab_count() != 2)
        return;
    const std::size_t id = h.model.tab(1).id;
    CHECK(h.model.tab(1).kind == TabKind::Terminal);
    // The shell's first prompt, then a command whose output differs from its echo.
    CHECK(ownPrompt(h, id));
    h.typeLine("echo mark-$((40+2))-$(basename \"$(pwd)\")");
    const bool printed = h.until([&] { return h.terminals->text(id).find("mark-42-terminal-run") != std::string::npos; });
    if (!printed)
        std::fprintf(stderr, "  screen:\n%s\n", h.terminals->text(id).c_str());
    CHECK(printed);
    // The shell waits at its prompt after the command's output.
    std::size_t prompts = 0;
    const bool idle = h.until([&] {
        bool last = false;
        prompts = promptLines(h.terminals->text(id), &last);
        return last;
    });
    if (!idle)
        std::fprintf(stderr, "  screen after the command:\n%s\n", h.terminals->text(id).c_str());
    CHECK(idle);
    // Escape goes to the shell, which starts a key sequence with it: Control-C then drops the line.
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    h.key(PrAppKey('C'), PrAppKeyCode_KeyC, PrAppModifierFlag_Control);
    CHECK(h.model.tab_count() == 2);
    // The shell's fresh prompt after the interrupt. A shell that reads `exit` before it takes its SIGINT drops it with
    // the interrupted line ("$ ^Cexit", then a fresh prompt) and the tab never closes, so `exit` waits for that prompt.
    const bool dropped = h.until([&] { return promptLines(h.terminals->text(id), nullptr) > prompts; });
    if (!dropped)
        std::fprintf(stderr, "  screen after Control-C:\n%s\n", h.terminals->text(id).c_str());
    CHECK(dropped);
    h.typeLine("exit");
    const bool closed = h.until([&] { return h.model.tab_count() == 1; });
    if (!closed)
        std::fprintf(stderr, "  screen:\n%s\n", h.terminals->text(id).c_str());
    CHECK(closed);
    CHECK(h.model.active() == 0 && h.model.tab(0).kind == TabKind::AI);
    CHECK(h.terminals->text(id).empty());   // destroyed
}

#ifndef _WIN32
void aPreparedPromptIsVisibleOnTheOpenFrame() {
    const auto dir = std::filesystem::absolute("terminal-warm");
    std::filesystem::create_directories(dir);
    const auto shell = dir / "test-shell";
    const auto marker = dir / "ready";
    std::filesystem::remove(marker);
    std::ofstream(shell) << "#!/bin/sh\nprintf 'ready-%s> ' $$\necho $$ > ready\nexec /bin/cat\n";
    std::filesystem::permissions(shell, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    const char* original = std::getenv("SHELL");
    const std::optional<std::string> previous = original ? std::optional<std::string>(original) : std::nullopt;
    setenv("SHELL", shell.c_str(), 1);
    {
        Harness h;
        h.terminals->directory = dir.string();
        h.terminals->keepShellReady = true;
        for (int tab = 0; tab < 2; ++tab) {
            // The prepared shell, held by the window with its prompt on its screen: Command-T before then opens a shell
            // that is still starting, or one whose prompt has not reached its screen yet, which is not this case.
            std::string pid;
            const bool prepared = h.until([&] {
                if (pid.empty() && !(std::ifstream(marker) >> pid))
                    pid.clear();
                return !pid.empty() && h.terminals->spareText().find("ready-" + pid + ">") != std::string::npos;
            });
            if (!prepared)
                std::fprintf(stderr, "Open %d, shell %s, prepared screen %.200s\n", tab, pid.c_str(),
                    h.terminals->spareText().c_str());
            CHECK(prepared);
            std::filesystem::remove(marker);
            h.key(PrAppKey('T'), PrAppKeyCode_KeyT, style::kCommand);
            const auto id = h.model.tab(h.model.active()).id;
            const auto screen = h.terminals->text(id);
            if (screen.find("ready-" + pid + ">") == std::string::npos)
                std::fprintf(stderr, "Open %d, tab %zu, expected shell %s, screen %.200s\n", tab, id, pid.c_str(), screen.c_str());
            CHECK(!pid.empty() && screen.find("ready-" + pid + ">") != std::string::npos);
        }
    }
    if (previous) setenv("SHELL", previous->c_str(), 1);
    else unsetenv("SHELL");
}
#endif

// A relaunch's round trip: a shell changes directory, its terminal is saved with the directory it is in (to a real file
// under the test's working directory), and a new terminal opened from that file starts there. A saved directory that
// is gone starts the shell in the home directory.
void aTerminalComesBackInItsDirectory() {
    const std::filesystem::path dir = std::filesystem::absolute("terminal-keep");
    std::filesystem::create_directories(dir / "sub");
    std::filesystem::remove_all(dir / "gone");
    const std::string file = (dir / "terminals.txt").string();
    std::filesystem::remove(file);
    {
        Harness h;
        h.terminals->program = kShell;
        const std::size_t id = h.model.add_terminal();
        CHECK(h.terminals->openIn(id, shellPath(dir)));
        CHECK(ownPrompt(h, id));
        h.typeLine("cd sub && echo moved-$((40+2))");
        const bool moved = h.until([&] { return h.terminals->text(id).find("moved-42") != std::string::npos; });
        if (!moved) std::fprintf(stderr, "  screen after cd: %s\n", h.terminals->text(id).c_str());
        CHECK(moved);
        const std::string sub = shellPath(std::filesystem::canonical(dir / "sub"));
        const bool there = h.until([&] {
            const std::string now = h.terminals->workingDirectory(id);
#if defined(_WIN32)
            return now == sub;      // WSL2's path, read inside WSL2
#else
            return !now.empty() && std::filesystem::exists(now) && std::filesystem::canonical(now).string() == sub;
#endif
        });
        if (!there)
            std::fprintf(stderr, "  working directory: %s\n", h.terminals->workingDirectory(id).c_str());
        CHECK(there);
        std::string error;
        CHECK(saveTerminals(fileTabOrderStore(file), terminalDirectories(h.model,
            [&](std::size_t t) { return h.terminals->workingDirectory(t); }), &error));
    }
    std::string warning;
    std::vector<std::string> saved = loadTerminals(fileTabOrderStore(file), &warning);
    CHECK(saved.size() == 1 && warning.empty());
    if (saved.size() != 1)
        return;
    saved.push_back(shellPath(dir / "gone"));
    Harness h;
    h.terminals->program = kShell;
    const std::size_t first = h.model.add_terminal();
    const std::size_t second = h.model.add_terminal();
    CHECK(h.terminals->openIn(first, saved[0]) && h.terminals->openIn(second, saved[1]));
    CHECK(h.model.select_tab(1) && ownPrompt(h, first));
    CHECK(h.model.select_tab(2) && ownPrompt(h, second));
    CHECK(h.until([&] { return !h.terminals->title(first).empty() && !h.terminals->title(second).empty(); }));
    // In the shell's own home directory, whichever machine's that is (WSL2's on Windows).
    h.typeLine("[ \"$(pwd)\" = \"$HOME\" ] && echo at-home-$((40+2))");
    const bool inHome = h.until([&] { return h.terminals->text(second).find("at-home-42") != std::string::npos; });
    if (!inHome)
        std::fprintf(stderr, "  screen:\n%s\n", h.terminals->text(second).c_str());
    CHECK(inHome);
    CHECK(h.model.select_tab(1) && h.model.tab(1).id == first);
    h.typeLine("echo at-$(basename \"$(pwd)\")");
    const bool inSub = h.until([&] { return h.terminals->text(first).find("at-sub") != std::string::npos; });
    if (!inSub)
        std::fprintf(stderr, "  screen:\n%s\n", h.terminals->text(first).c_str());
    CHECK(inSub);
}

#if defined(_WIN32)
// The stand-in ssh for a WSL2 shell. fake_ssh.cpp is a Windows program, which WSL2 runs through /init, so its arguments
// there read "/init <path> ..." and name no machine. So inside WSL2 the stand-in is bash: a script named ssh, in a
// directory of the test's own, runs it as `ssh -c <stand-in> <ssh's arguments>`. Those arguments read as ssh's, as the
// window reads them inside WSL2 (wsl_foreground.h): -c takes a value in ssh as in bash, so the machine is the first
// argument after it. The stand-in does what fake_ssh.cpp does. Returns the directory, as WSL2 names it.
std::string wslStandInSsh() {
    const auto dir = std::filesystem::absolute("wsl-ssh");
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "stand-in.sh", std::ios::binary) << R"STANDIN(
printf '\033]0;nova@remote: ~\007fake-ssh-connected'
for a in "$0" "$@"; do printf ' %s' "$a"; done
printf '\n\033]2;nova@remote: ~ (osc 2)\033\\remote$ '
while IFS= read -r line; do
    line=${line%$'\r'}
    [ "$line" = exit ] && break
    printf '\033]2;%s\007ran-%s\nremote$ ' "$line" "$line"
done
printf '\033]0;nova@remote: left behind\007Connection to remote closed.\n'
)STANDIN";
    std::ofstream(dir / "ssh", std::ios::binary) << "#!/bin/bash\nexec -a ssh /bin/bash -c \"$(cat '"
        << shellPath(dir / "stand-in.sh") << "')\" \"$@\"\n";
    return shellPath(dir);
}
#endif

// Shows the tab's label and the screen when a wait for the label failed.
void showLabel(Harness& h, std::size_t id) {
    std::fprintf(stderr, "  label %s, title %s, screen:\n%s\n", h.terminals->title(id).c_str(),
        h.terminals->programTitle(id).c_str(), h.terminals->text(id).c_str());
}

// The owner's case: Command-T, `ssh space`, and the tab reads "space" for the whole session, while the remote side sets
// titles of its own (OSC 0 and 2); after exit it has its usual label back, though the remote's last title is still set.
void aTabInSshNamesTheMachine() {
    Harness h;
    h.terminals->program = kShell;
    h.terminals->machines = {Machine{"space", "100.64.0.9"}, Machine{"host-a", ""}};
    h.key(PrAppKey('T'), PrAppKeyCode_KeyT, style::kCommand);
    CHECK(h.model.tab_count() == 2);
    if (h.model.tab_count() != 2)
        return;
    const std::size_t id = h.model.tab(1).id;
    CHECK(ownPrompt(h, id));
#if defined(_WIN32)
    // The stand-in ssh inside WSL2: the shell is Linux's, so the stand-in is a Linux process too, first on its PATH.
    h.typeLine("PATH=" + wslStandInSsh() + ":$PATH; echo path-$((40+2))");
    CHECK(h.until([&] { return h.terminals->text(id).find("path-42") != std::string::npos; }));
#endif
    const std::string usual = h.terminals->title(id);
    CHECK(!usual.empty() && usual != "space");
    h.typeLine("ssh space");
    const bool named = h.until([&] {
        return h.terminals->text(id).find("fake-ssh-connected space") != std::string::npos &&
            h.terminals->title(id) == "space";
    });
    if (!named)
        showLabel(h, id);
    CHECK(named);
    // While working in space: each line sets the remote title, and the tab still reads "space".
    for (const char* line : {"vim notes.txt", "htop"}) {
        h.typeLine(line);
        const std::string ran = std::string("ran-") + line;
        CHECK(h.until([&] {
            return h.terminals->text(id).find(ran) != std::string::npos && h.terminals->programTitle(id) == line;
        }));
        h.frame();
        CHECK(h.terminals->title(id) == "space");
    }
    h.typeLine("exit");
    // The text, the label and the program's title are read at different moments, and the title may come in a later
    // frame than the text: all three are waited for together.
    const bool back = h.until([&] {
        return h.terminals->text(id).find("Connection to remote closed.") != std::string::npos &&
            h.terminals->title(id) == usual && h.terminals->programTitle(id) == "nova@remote: left behind";
    });
    if (!back) {
        showLabel(h, id);
    }
    CHECK(back);
    // A fleet machine by its tailnet name, with options; then a host that is not one, shown as given. Each time the
    // usual label comes back.
    const std::pair<const char*, const char*> sessions[] = {
        {"ssh -p 22 nova@host-a.example.ts.net", "host-a"},
        {"ssh -o BatchMode=yes glenn@unknown.example", "unknown.example"},
        {"ssh -o BatchMode=yes nova@fast.example", "fast.example"},
    };
    for (const auto& [command, label] : sessions) {
        h.typeLine(command);
        const bool in = h.until([&] { return h.terminals->title(id) == label; });
        if (!in)
            showLabel(h, id);
        CHECK(in);
        h.typeLine("exit");
        const bool out = h.until([&] {
            return h.terminals->title(id) == usual && h.terminals->programTitle(id) == "nova@remote: left behind";
        });
        if (!out)
            showLabel(h, id);
        CHECK(out);
    }
}

} // namespace

int main(int argc, char** argv) {
    // The stand-in ssh's directory, first on the PATH that the terminals' shells inherit.
    if (argc != 2) {
        std::fprintf(stderr, "usage: nexus_terminal_tests <directory of the stand-in ssh>\n");
        return 2;
    }
    const char* path = std::getenv("PATH");
#if defined(_WIN32)
    _putenv_s("PATH", (std::string(argv[1]) + ";" + (path != nullptr ? path : "")).c_str());
#else
    setenv("PATH", (std::string(argv[1]) + ":" + (path != nullptr ? path : "/usr/bin:/bin")).c_str(), 1);
#endif
#ifndef _WIN32
    aPreparedPromptIsVisibleOnTheOpenFrame();
#endif
    aShellRunsAndItsTabClosesWhenItExits();
    aTerminalComesBackInItsDirectory();
    aTabInSshNamesTheMachine();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("terminal functional test passed\n");
    return 0;
}
