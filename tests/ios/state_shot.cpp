// `nexus --screenshot --state` on iOS: draws a server's state file through the window's offscreen frame (offscreen.h),
// the same render the desktop's screenshot uses, and writes a PNG. Run on a simulator device by tests/ios (its ctest
// emulator), with nothing from the app's home: the state file and the frame's size are its only inputs.
//
// With --compare, the shot is then compared with a golden image (matches below), and the exit says whether it matched.
//
//   nexus_ios_shot STATE OUT.png WIDTH HEIGHT RATIO [--lost] [--tab N] [--status TEXT] [--text-steps N]
//                  [--ask-server TEXT] [--accounts menu|dialog] [--code-block] [--idiom desktop|pad|phone] [--conversation] [--compare GOLDEN.png]
//
// STATE `-` is none: the window before the server has sent anything, with no tab. --status sets the link's line (what
// FrameHost::pollLink writes, sync::linkStatus). The text scale is the one an iOS window starts at
// (style.h kDefaultTextSteps), or --text-steps. --ask-server shows the server dialog (server_choice.h) as at first
// launch, with TEXT typed in its field and, when TEXT is not an address, the reason under it. --accounts gives every AI
// of the state three accounts (two signed in, the first current, and one that needs signing in) and shows the account
// menu (docs/accounts.md, "Switching accounts"): menu, a finger pressed on the active AI's tab and slid straight down
// onto the second account (routeAccountMenu, as the window feeds it the pointer); dialog, the signed-in accounts dialog.
// --code-block adds an AI reply to the selected tab holding a code block of indented lines, some too long for a
// phone's width (docs/ios.md): each keeps its indent and hangs its next line.
// --idiom selects the actual form independently of the frame size. --conversation appends long messages and a warning.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "pr/compress_select.h"
#include "pr/font_set.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/font_select.h"
#endif
#include "pr/png.h"
#include "pr/layout_query.h"
#include "pr/text_font.h"
#include "pr/ui.h"

#include "account_menu.h"
#include "frame_host.h"
#include "model.h"
#include "offscreen.h"
#include "server_choice.h"
#include "state_window.h"
#include "style.h"
#include "view.h"

namespace {

// The state with three accounts for every AI it shows, the first current in each session: the menu's rows.
nexus::sync::Sessions withAccounts(const nexus::sync::Sessions& held) {
    using nexus::sync::AccountChoice;
    const std::vector<AccountChoice> accounts{
        {"home", "Home", false, "person@home.example"},
        {"work", "Work", false, "a.person.with.a.long.work.address@robotgamedevelopers.example"},
        {"spare", "Spare", true, "spare@example.test"},
    };
    std::vector<nexus::sync::SessionRef> sessions;
    std::vector<std::string> names;
    for (const auto& s : held.sessions()) {
        auto copy = std::make_shared<nexus::sync::SessionView>(*s);
        copy->info.account = "home";
        sessions.push_back(copy);
        if (std::find(names.begin(), names.end(), s->info.aiName) == names.end()) names.push_back(s->info.aiName);
    }
    nexus::sync::Sessions out = held;
    out.replaceSessions(std::move(sessions));
    std::vector<nexus::sync::ServerAI> ais;
    if (held.aisKnown()) {
        for (const auto& f : held.ais()) ais.push_back({f.name, accounts});
    } else {
        for (const auto& name : names) ais.push_back({name, accounts});
    }
    out.setAIs(std::move(ais));
    return out;
}

PrAppEvent pointer(PrAppEventKind kind, PrVec2 at, int clicks = 1) {
    PrAppEvent e{};
    e.kind = kind;
    e.pointer.position = at;
    e.pointer.clicks = clicks;
    e.pointer.primary = true;
    e.pointer.type = PrAppPointerType_Touch;
    return e;
}

// The RGBA8 pixels of the PNG at `path`, as the shot writes them (4 channels of 8 bits). False, with why, if not.
bool readPng(const char* path, std::vector<uint8_t>* pixels, PrUVec2* extent, std::string* why) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *why = std::string("could not read ") + path;
        return false;
    }
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrPngDecoder* decoder = nullptr;
    PrStatus status = prPngDecoderCreate(PrByteView{reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()},
        compress, nullptr, bytes.size(), &decoder);     // held: the input, which this function holds for the decoder
    bool ok = false;
    if (status != PrStatus_Ok) {
        *why = std::string(path) + " is not a PNG (status " + std::to_string(int(status)) + ")";
    } else if (const PrPngInfo* info = prPngDecoderInfo(decoder); info->channels != 4 || info->sampleBytes != 1) {
        *why = std::string(path) + " is not 8-bit RGBA";
    } else {
        *extent = info->extent;
        pixels->assign(size_t(extent->x) * extent->y * 4, 0);
        status = prPngDecoderRead(decoder, 0, PrPixels{pixels->data(), size_t(extent->x) * 4, *extent});
        ok = status == PrStatus_Ok;
        if (!ok) *why = std::string(path) + " did not decode (status " + std::to_string(int(status)) + ")";
    }
    prPngDecoderDestroy(decoder);
    prCompressCodecSetDestroy(compress);
    return ok;
}

// The shot against the golden image: the same size, and at most 1 pixel in 2000 differing by more than 24 in a channel
// (antialiasing and text rasterization may move a little between simulator runtimes; a changed layout, a missing tab
// or a different state moves far more: a missing line of small text on an iPad is about 1 in 700). Prints what it found.
bool matches(const char* shot, const char* golden) {
    std::vector<uint8_t> a, b;
    PrUVec2 ea{}, eb{};
    std::string why;
    if (!readPng(shot, &a, &ea, &why) || !readPng(golden, &b, &eb, &why)) {
        std::fprintf(stderr, "nexus_ios_shot: %s\n", why.c_str());
        return false;
    }
    if (ea.x != eb.x || ea.y != eb.y) {
        std::fprintf(stderr, "nexus_ios_shot: the shot is %ux%u and the golden %ux%u\n", ea.x, ea.y, eb.x, eb.y);
        return false;
    }
    std::size_t differing = 0;
    for (std::size_t i = 0; i < a.size(); i += 4) {
        for (std::size_t c = 0; c < 4; ++c) {
            if (std::abs(int(a[i + c]) - int(b[i + c])) > 24) {
                ++differing;
                break;
            }
        }
    }
    const std::size_t total = a.size() / 4;
    const std::size_t allowed = total / 2000;
    std::printf("nexus_ios_shot: %zu of %zu pixels differ from %s (at most %zu may)\n", differing, total, golden,
        allowed);
    return differing <= allowed;
}

} // namespace

// The server dialog as at first launch: no server kept, TEXT typed, and Enter pressed once if TEXT is not empty.
struct FirstLaunch : nexus::ServerChoice {
    std::string field;
    std::string why;
    bool asking() override { return true; }
    std::string_view current() override { return {}; }
    std::string_view typed() override { return field; }
    std::string_view problem() override { return why; }
    void type(std::string_view text) override { field = std::string(text); }
    void submit() override {}
    void change() override {}
    void cancel() override {}
};

int main(int argc, char** argv) {
    if (argc < 6) {
        std::fprintf(stderr, "usage: nexus_ios_shot STATE|- OUT.png WIDTH HEIGHT RATIO [--lost] [--tab N] [--status TEXT] "
            "[--text-steps N] [--ask-server TEXT] [--accounts menu|dialog] [--code-block] [--idiom desktop|pad|phone] [--conversation] [--compare GOLDEN.png]\n");
        return 2;
    }
    const std::string state = argv[1];
    const char* out = argv[2];
    const float width = std::strtof(argv[3], nullptr);
    constexpr float kRegularFromPoints = 700;
    const float height = std::strtof(argv[4], nullptr);
    const float ratio = std::strtof(argv[5], nullptr);
    bool lost = false;
    std::size_t tab = 0;
    const char* golden = nullptr;
    const char* status = nullptr;
    const char* askServer = nullptr;
    const char* accounts = nullptr;
    bool codeBlock = false;
    bool conversation = false;
    const char* idiom = width >= kRegularFromPoints ? "pad" : "desktop";
    int textSteps = nexus::style::kDefaultTextSteps;
    for (int i = 6; i < argc; ++i) {
        if (std::strcmp(argv[i], "--lost") == 0) {
            lost = true;
        } else if (std::strcmp(argv[i], "--status") == 0 && i + 1 < argc) {
            status = argv[++i];
        } else if (std::strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            tab = std::size_t(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--text-steps") == 0 && i + 1 < argc) {
            textSteps = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--ask-server") == 0 && i + 1 < argc) {
            askServer = argv[++i];
        } else if (std::strcmp(argv[i], "--accounts") == 0 && i + 1 < argc &&
                   (std::strcmp(argv[i + 1], "menu") == 0 || std::strcmp(argv[i + 1], "dialog") == 0)) {
            accounts = argv[++i];
        } else if (std::strcmp(argv[i], "--idiom") == 0 && i + 1 < argc &&
                   (std::strcmp(argv[i + 1], "desktop") == 0 || std::strcmp(argv[i + 1], "pad") == 0 ||
                    std::strcmp(argv[i + 1], "phone") == 0)) {
            idiom = argv[++i];
        } else if (std::strcmp(argv[i], "--conversation") == 0) {
            conversation = true;
        } else if (std::strcmp(argv[i], "--code-block") == 0) {
            codeBlock = true;
        } else if (std::strcmp(argv[i], "--compare") == 0 && i + 1 < argc) {
            golden = argv[++i];
        } else {
            std::fprintf(stderr, "nexus_ios_shot: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    if (!(width > 0 && height > 0 && ratio > 0)) {
        std::fprintf(stderr, "nexus_ios_shot: the width, height and ratio must be positive\n");
        return 2;
    }
    nexus::sync::Sessions held;
    std::string why;
    if (state != "-" && !nexus::readStateAt(state, &held, &why)) {
        std::fprintf(stderr, "nexus_ios_shot: %s\n", why.c_str());
        return 2;
    }
    if (accounts != nullptr) {
        if (state == "-") {
            std::fprintf(stderr, "nexus_ios_shot: --accounts needs a state\n");
            return 2;
        }
        held = withAccounts(held);
    }
    // No sprint tab on iOS (platform.h NEXUS_PROCESSES).
    nexus::Model model({});
    nexus::Look look;
    nexus::View view;
    view.model = &model;
    view.look = &look;
    nexus::FrameHost host;
    host.model = &model;
    host.view = &view;
    if (state != "-" && !nexus::showHeldState(held, lost, tab, model, view, host, &why)) {
        std::fprintf(stderr, "nexus_ios_shot: %s\n", why.c_str());
        return 2;
    }
    if (status != nullptr) view.status = status;
    if (codeBlock) {
        if (state == "-" || model.tab_count() == 0) {
            std::fprintf(stderr, "nexus_ios_shot: --code-block needs a state with a tab\n");
            return 2;
        }
        model.append(model.active(), nexus::Entry{nexus::EntryKind::AI,
            "A deeply indented line, as a phone shows it:\n\n```\nvoid f() {\n    if (ready) {\n        for (auto& chunk : chunks) {\n"
            "            pending_.append(chunk.substr(0, newline_position_in_the_chunk));\n        }\n    }\n}\n```"});
    }
    if (conversation) {
        if (model.tab_count() == 0) {
            std::fprintf(stderr, "nexus_ios_shot: --conversation needs a state with a tab\n");
            return 2;
        }
        model.append(model.active(), {nexus::EntryKind::Person,
            "Can you check whether the same test failed on the previous build and tell me what changed?"});
        model.append(model.active(), {nexus::EntryKind::AI,
            "The previous build passed. I checked the logs and found that the failing run lost a connection just before the last update."});
        model.append(model.active(), {nexus::EntryKind::Notice,
            "Warning: the connection closed before the last update arrived. The results shown here may be incomplete."});
    }
    view.askedTextSteps = textSteps;
    view.dialogsAtTop = true;   // as the app places a typed dialog (main_ios.cpp, View::dialogsAtTop)
    view.idiom = idiom;
    if (view.idiom == "phone") view.phoneMenu = false;   // show the selected conversation
    // The legacy compact shots use a tab strip with full-width text. Seed the offscreen theme
    // and reapply the fixture widths before beginWindowFrame reads each refreshed policy.
    const auto compactWidths = [&](auto& transcript, auto& ui) {
        if (view.idiom != "desktop" || width >= kRegularFromPoints) return;
        transcript.replyWidth = 100;
        ui.person_bubble_max_percent = 100;
    };
    compactWidths(look.transcriptStyle, look.ui);
    const auto beforeFrame = [&](double, const PrAppDisplay&) {
        compactWidths(view.windowApp.transcriptStyle, view.windowApp.surface.ui);
    };
    view.touchScreen = true;    // an iPad's or an iPhone's: the double-tap account menu under the tab
    FirstLaunch asked;
    if (askServer != nullptr) {
        asked.field = askServer;
        std::string address;
        if (!asked.field.empty()) nexus::parseServerAddress(asked.field, true, &address, &asked.why);
        view.serverChoice = &asked;
    }
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    prFontSetSetSystem(fonts, system);
    prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    int code = 1;
    {
        nexus::OffscreenFrame off(view, fonts, PrVec2{width, height}, ratio, false);
        // Enough frames for every query to read a layout, as the desktop's screenshot draws.
        for (int i = 0; i < 4; ++i)
            off.frame(beforeFrame);
        if (accounts != nullptr && std::strcmp(accounts, "dialog") == 0) {
            if (!nexus::openAccountDialog(view, nexus::AccountMenuView::Dialog::Account))
                std::fprintf(stderr, "nexus_ios_shot: the signed-in accounts dialog did not open\n");
        } else if (accounts != nullptr) {
            PrLayoutTree* tree = prUiTree(off.ui());
            if (view.menuAnchor == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, view.menuAnchor)) {
                std::fprintf(stderr, "nexus_ios_shot: the active tab is not an AI's\n");
                return 1;
            }
            const PrRect tab = prLayoutRectToPx(prLayoutNodeBounds(tree, view.menuAnchor, PrLayoutCoordinates_Viewport));
            const PrVec2 press{(tab.left + tab.right) / 2, (tab.top + tab.bottom) / 2};
            // The menu opens on a double tap and hold on the tab (routeAccountMenu: clicks == 2; docs/accounts.md).
            nexus::routeAccountMenu(view, off.ui(), pointer(PrAppEventKind_PointerDown, press, 2));
            off.frame(beforeFrame);
            const auto& rows = view.accounts.layout.rows;
            if (rows.size() < 2) {
                std::fprintf(stderr, "nexus_ios_shot: the account menu did not open\n");
                return 1;
            }
            nexus::routeAccountMenu(view, off.ui(),
                                    pointer(PrAppEventKind_PointerMove, PrVec2{press.x, (rows[1].top + rows[1].bottom) / 2}));
        }
        for (int i = 0; accounts != nullptr && i < 4; ++i)
            off.frame(beforeFrame);
        code = off.write(out, false) ? 0 : 1;
    }
    prFontSetDestroy(fonts);
    prFontSystemDestroy(system);
    if (code == 0 && golden != nullptr && !matches(out, golden))
        code = 1;
    return code;
}
