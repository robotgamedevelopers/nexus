// Who gets a key (app/engine/key_order.h), over every pair of what can have them: the real engines, the game's own
// scripts and the real Prax window with a page in it, by the inputs core sends. A is open and is typed into. A key goes
// down in it, B opens over it, and the key repeats, types and comes up: nobody hears that. What is then typed, pasted and
// pressed is B's alone. Return, and Escape in another round, close or answer B; their releases and what they type reach
// nobody; and A has the keys again, and what was typed in it before.
//
//   engine_desktop_key_order_test <repo root> page|prompt|find|two     the pairs over one part, or two over the prompt: each
//                                                                      draws thousands of frames, so each is a test of its own
#include "desktop_test_harness.h"

#include "app/engine/secret_service.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_host.h"
#include "app/sync/wire.h"
#include "app/window_prax/tests/page_fixture.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
using engine::KeyHolder;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

constexpr std::uint32_t kEnter = 13, kEscape = 27, kDown = 0xFF54u;
constexpr std::uint32_t kW = 1000, kH = 780;
#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super, kEnd = 0xF72Bu;
#else
constexpr std::uint32_t kCommand = ci::mod::alt, kEnd = 0xFF57u;
#endif

double g_now = 10.0;   // the window's clock, for paint and input alike

// The one page there is. Its colour counts, in green, the keys it heard, and turns red for good at one that is no "p".
constexpr const char* kPage =
    "<!doctype html><style>html,body{margin:0}</style><input id=f style='opacity:0'><script>"
    "document.getElementById('f').focus();var n=0,bad=0;function show(){var c='rgb('+(bad?128+bad%128:16)+','+(n%200+40)+',48)';"
    "document.documentElement.style.background=document.body.style.background=c;}show();"
    "['keydown','keyup','input'].forEach(function(k){addEventListener(k,function(e){"
    "var c=k=='input'?e.data:e.key;if(c!='p')bad=(''+c).charCodeAt(0);n++;show();},true);});</script>";

void run(const std::string& repo_root, const std::string& share) {
    test::Scratch state("nexus-key-order");
    (void)test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"default":"fixture","admin":true}]})");
    test::write_fixture(state.path / "config", "machine studio\ndashboard id=board http://board.example.test/ Board\n");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d9";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
    window_prax::PageFixture world(kPage);
    config.window_painter = world.make_painter();
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "a fresh server");
    Desktop desktop(server, config);
    auto& window = desktop.window();
    auto& shell = desktop.shell();
    const auto alpha = desktop.tab("alpha");
    require(desktop.pump_until([&] { return shell.tab_strip().tabs().size() == 2; }), "the board's tab and alpha's");
    const auto board = shell.tab_strip().tabs().front();
    desktop.type_and_submit(alpha, "hello there");
    test::enqueue_completion(host, "alpha", "a line, and a pin", "a line, and a pin");
    desktop.pump();
    require(shell.set_tab_sessions(alpha.tab_id, {alpha.session_id, alpha.session_id + 1000}).is_ok(), "alpha has two sessions");

    std::uint64_t frame = 100000;
    std::vector<std::uint8_t> rgba;
    const auto draw = [&](int rounds = 1) {
        for (int i = 0; i < rounds; ++i) {
            g_now += 0.02;
            world.advance_ms(20);
            server.pump_sync();
            require(window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, kW, kH,
                                               rgba, 1.0f, nullptr, true).ok(), "a frame");
        }
    };
    const auto holder = [&] { return window.window_host()->key_holder(); };
    const auto send = [&](ci::InputKind kind, std::uint32_t sym, std::uint32_t modifiers = 0, bool repeated = false) {
        ci::Input in;
        in.kind = kind;
        in.key_sym = in.key_code = sym;
        in.modifiers = modifiers;
        in.repeated = repeated;
        window.route_input(in);
    };
    const auto text = [&](const std::string& s, ci::InputKind kind = ci::InputKind::text) {
        ci::Input in;
        in.kind = kind;
        in.text = s;
        window.route_input(in);
    };
    // As core sends it: the press, its text, the release.
    const auto tap = [&](std::uint32_t sym, std::uint32_t modifiers = 0) {
        send(ci::InputKind::key_down, sym, modifiers);
        if (modifiers == 0 && sym >= 32 && sym < 127) text(std::string(1, static_cast<char>(sym)));
        send(ci::InputKind::key_up, sym, modifiers);
        draw();
    };

    // ---- What each part shows of what it was given ----
    unsigned archived = 0;
    shell.set_session_archive_handlers(
        [&](std::uint64_t, std::uint64_t) -> std::optional<window::SessionArchiveTarget> {
            return window::SessionArchiveTarget{alpha.session_id, "tidy up", true};
        },
        [&](std::uint64_t, std::uint64_t) {
            ++archived;
            return true;
        });
    std::vector<std::string> answers;
    const auto draft = [&] { return shell.draft_for_session(alpha.session_id).text; };
    const auto secret = [&] {
        return shell.secret_dialog().is_open() ? std::string(shell.secret_dialog().card().pill.secret_bytes) : std::string("-");
    };
    // The page's count, from its colour near its foot, where no card reaches.
    const auto count = [&] {
        const std::size_t at = ((kH - 4) * std::size_t{kW} + 4) * 4;
        require(rgba[at] < 128, ("the page heard a key that was not its own: " + std::to_string(rgba[at] - 128)).c_str());
        return static_cast<int>(rgba[at + 1]);
    };
    // Everything a key can change, but the page's count, as one line.
    const auto told = [&] {
        return draft() + "|" + shell.transcript_control().query + "|" + secret() + "|" + std::to_string(archived) + "|" +
               std::to_string(answers.size()) + "|" + std::to_string(shell.tab_strip().active_tab()->session_id) + "|" +
               std::to_string(window.window_sync()->command_checkpoint_range().last_sequence);
    };
    // Its own thread works on what the page is given: a moment of real time between frames, ten seconds at most.
    const auto settle = [&](const std::function<bool()>& until, int rounds) {
        for (int i = 0; i < rounds; ++i) {
            draw();
            if (until()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };

    // ---- What can have the keys ----
    struct Part {
        const char* name;
        KeyHolder holder;
        bool tab;                          // it is typed into, and stays when something opens over it
        std::function<void()> open;
        std::function<void()> close;       // by no key
        std::function<std::string()> has;  // what it holds of what was typed; null where nothing is typed into it
    };
    const auto front = [&](const window::TabState& t) {
        require(shell.select_tab(t.tab_id, g_now).is_ok(), "a tab in front");
        draw(2);
    };
    const auto act = [&](const char* actions) { (void)engine::run_window_actions({shell, g_now, window.window_sync(), &window}, actions); };
    const Part page{"the page", KeyHolder::Page, true,
                    [&] {
                        front(board);
                        const std::size_t at = ((kH - 4) * std::size_t{kW} + 4) * 4;
                        require(settle([&] { return rgba[at] == 16; }, 2000), "the page is drawn");
                    },
                    [] {}, {}};
    const Part prompt{"the prompt", KeyHolder::Prompt, true, [&] { front(alpha); }, [] {}, draft};
    // Letters past ASCII, as a Mac sends them: a key of its own, one with Option held, and one after a dead key, whose mark
    // is a composition first. The code of such a key says nothing; its text is what is typed.
    {
        prompt.open();
        require(holder() == KeyHolder::Prompt, "the prompt has the keys");
        send(ci::InputKind::key_down, 0xE9);
        text("\xc3\xa9");
        send(ci::InputKind::key_up, 0xE9);
        send(ci::InputKind::key_down, 's', ci::mod::alt);
        text("\xc3\x9f");
        send(ci::InputKind::key_up, 's', ci::mod::alt);
        ci::Input mark;
        mark.kind = ci::InputKind::text;
        mark.composing = true;
        mark.text = "\xc2\xa8";
        mark.key_sym = mark.selection_start = 2;
        window.route_input(mark);
        text("\xc3\xbc");
        send(ci::InputKind::key_up, 'u');
        draw(2);
        require(draft() == "\xc3\xa9\xc3\x9f\xc3\xbc", ("the letters are in the prompt: " + draft()).c_str());
        shell.draft_for_session(alpha.session_id) = {};
        draw(2);
    }
    const Part find{"the find bar", KeyHolder::FindBar, true,
                    [&] {
                        front(alpha);
                        if (!shell.transcript_control().find_open || holder() != KeyHolder::FindBar) tap('f', kCommand);
                        draw(2);
                        tap(kEnd);   // opened again its words are selected
                    },
                    [&] {
                        if (holder() == KeyHolder::FindBar) tap(kEscape);
                    },
                    [&] { return shell.transcript_control().query; }};
    const Part menu{"the session menu", KeyHolder::SessionMenu, false, [&] { tap(kDown, kCommand); }, [&] { shell.close_tab_menu(); draw(2); }, {}};
    const Part hand{"a menu drawn by hand", KeyHolder::HandMenu, false,
                    [&] {
                        require(shell.open_tab_menu(alpha.tab_id, window::TabMenuKind::AccountMenu).is_ok(), "a menu drawn by hand");
                    },
                    [&] { shell.close_tab_menu(); }, {}};
    const Part picker{"a picker", KeyHolder::Picker, false, [&] { act(R"([{"do":"picker_open","kind":"model"}])"); },
                      [&] { shell.close_picker(); }, {}};
    const Part question{"the archive question", KeyHolder::Card, false,
                        [&] {
                            window::KeyEvent close{window::KeyCode::CharW};
                            close.super_or_cmd = true;
                            (void)shell.key_press(close, g_now);
                            require(shell.archive_question_open(), "the question opens");
                        },
                        [] {}, {}};
    const Part help{"help", KeyHolder::Help, false, [&] { act(R"([{"do":"show_help"}])"); }, [&] { shell.set_help(false); }, {}};
    const Part ask{"the secret's card", KeyHolder::Secret, false,
                   [&] {
                       clock.advance(61'000);   // five a minute are asked, and no more
                       require(server.secrets()->ask(alpha.session_id, "fixture", "oauth-token", "to sign in",
                                                     [&](const signin::SecretReply& r) { answers.push_back(r.stored ? "stored" : r.reason); }).empty(),
                               "alpha asks");
                   },
                   [] {}, secret};
    const Part lost{"the lost server's card", KeyHolder::Lost, false,
                    [&] {
                        sync::SyncVersion newer;
                        newer.wire_major = newer.min_reader_major = 99;
                        const auto alien = sync::wire::encode_frame(newer, sync::wire::MsgType::DeltaBatch, {});
                        desktop.link().inject_server_to_window(sync::kChannelState, store::ByteSpan(alien));
                    },
                    [&] {
                        window.window_sync()->on_link_reconnected();
                        require(desktop.pump_until([&] { return !shell.disconnected_holds(); }), "the server is heard again");
                    },
                    {}};
    const Part lock{"the lock", KeyHolder::Lock, false, [&] { shell.client_lock() = window::ClientLock(600.0, true); },
                    [&] { shell.client_lock() = window::ClientLock(600.0, false); }, {}};

    int pairs = 0;
    // One key typed into a tab's part, seen there and nowhere else.
    const auto typed_into = [&](const Part& a, const std::string& where) {
        require(holder() == a.holder, (where + ": " + a.name + " has the keys, not " + engine::key_holder_name(holder())).c_str());
        if (a.has) {
            const auto had = a.has();
            tap('p');
            require(a.has() == had + "p", (where + ": what is typed is in " + a.name + ": " + a.has()).c_str());
        } else {
            draw(2);
            const int heard = count();
            const auto before = told();
            tap('p');
            require(settle([&] { return count() != heard; }, 2000), (where + ": the page hears its key").c_str());
            require(told() == before, (where + ": and nobody else does").c_str());
            (void)settle([] { return false; }, 10);
        }
    };
    const auto over = [&](const Part& a, const Part& b, std::uint32_t ends) {
        const std::string where = std::string(b.name) + " over " + a.name + (ends == kEnter ? ", Return" : ", Escape");
        const auto fine = [&](bool ok, const std::string& what) { require(ok, (where + ": " + what).c_str()); };
        ++pairs;
        a.open();
        draw(3);
        typed_into(a, where);
        if (a.holder == KeyHolder::Page) (void)settle([] { return false; }, 20);
        const int heard = a.holder == KeyHolder::Page ? count() : 0;
        // A key goes down in A and is held. Over a page in one round alone: a page may be told that a held key was let go,
        // and in the other round it must hear nothing at all.
        const bool composes = a.holder == KeyHolder::Prompt && ends == kEscape;   // and in the prompt, a word is composed
        const bool holds = a.holder == KeyHolder::Page ? ends == kEnter : !composes;
        if (holds) {
            send(ci::InputKind::key_down, 'p');
            text("p");
            draw();
            if (a.holder == KeyHolder::Page) fine(settle([&] { return count() != heard; }, 2000), "the press is the page's");
        }
        const auto compose = [&](const char* marked) {
            ci::Input in;
            in.kind = ci::InputKind::text;
            in.composing = true;
            in.text = marked;
            in.key_sym = in.selection_start = in.selection_end = static_cast<std::uint32_t>(in.text.size());
            window.route_input(in);
        };
        if (composes) compose("ni");
        const auto epoch = window.window_host()->text_epoch();
        // The page takes what it was given; from here on it is given nothing. (A card dims it: its count is read again after.)
        if (a.holder == KeyHolder::Page) (void)settle([] { return false; }, 20);
        const int quiet = a.holder == KeyHolder::Page ? count() : 0;
        b.open();
        fine(settle([&] { return holder() == b.holder; }, 200), std::string("it has the keys, not ") + engine::key_holder_name(holder()));
        draw(2);
        fine(window.window_host()->text_epoch() != epoch, "core is told that what is typed goes somewhere else");
        const auto before = told();
        if (holds) {
            send(ci::InputKind::key_down, 'p', 0, true);
            text("p");
            send(ci::InputKind::key_up, 'p');
        }
        if (composes) {   // what it came to, already on its way when the card opened
            compose("");
            text("\xE4\xBD\xA0");
        }
        draw(2);
        fine(told() == before, "what was begun before it is nobody's: " + told() + ", not " + before);
        // B is typed into, and pasted into.
        const auto under = a.has ? a.has() : std::string();
        const auto asked = window.window_host()->event_calls();
        tap('x');
        text("yz", ci::InputKind::paste);
        text("w");   // an input method's: with no key
        draw(2);
        if (b.has) fine(b.has() == "xyzw", "it has what is typed and pasted, all of it: " + b.has());
        if (b.holder == KeyHolder::Secret || b.holder == KeyHolder::Lock) {
            fine(window.window_host()->event_calls() == asked, "no script is told a key of it");
        }
        fine(!a.has || a.has() == under, "none of it is under it");
        fine(holder() == b.holder, "it still has the keys");
        // Return or Escape: B's, with its repeat and its release.
        const auto sent = window.window_sync()->command_checkpoint_range().last_sequence;
        send(ci::InputKind::key_down, ends);
        draw(2);
        const bool closed = holder() != b.holder;
        send(ci::InputKind::key_down, ends, 0, true);
        send(ci::InputKind::key_up, ends);
        draw(2);
        if (!closed) {
            b.close();
            draw(3);
        }
        fine(settle([&] { return holder() != b.holder; }, 200), "it closes");
        if (b.holder == KeyHolder::SessionMenu) {   // Return may have picked the other session
            act(("[{\"do\":\"select_session\",\"id\":\"" + std::to_string(alpha.session_id) + "\"}]").c_str());
            draw(2);
        }
        fine(!a.has || a.has() == under, "and what closed it is not typed under it: " + (a.has ? a.has() : std::string()));
        fine(!shell.archive_question_open() && !shell.help_open() && shell.transcript_control().find_open == (a.holder == KeyHolder::FindBar),
             "nor does it open or close anything else");
        if (b.holder != KeyHolder::Secret && b.holder != KeyHolder::Lost) {
            fine(window.window_sync()->command_checkpoint_range().last_sequence == sent || b.holder == KeyHolder::SessionMenu, "nor send anything");
        }
        if (a.holder == KeyHolder::Page) {
            (void)settle([] { return false; }, 40);
            // But that the key it held was let go, once, if it is told so at all.
            fine(count() == quiet || (holds && count() == quiet + 1), "the page heard nothing of it: " + std::to_string(count()) + ", not " + std::to_string(quiet));
        }
        // A session shown again has its find bar again, and its prompt the keyboard (text_field.cpp: only an ask takes it).
        if (b.holder == KeyHolder::SessionMenu && ends == kEnter && a.holder == KeyHolder::FindBar) return;
        typed_into(a, where + ", and it is gone");
    };

    // Core holds the keyboard for a secret while the window says so: from the card's coming to its going.
    front(alpha);
    require(!window.secret_input(), "no secret is typed");
    ask.open();
    require(settle([&] { return holder() == KeyHolder::Secret; }, 200) && window.secret_input(), "the secret's card says so");
    tap(kEscape);
    require(settle([&] { return holder() != KeyHolder::Secret; }, 200) && !window.secret_input(), "and not once it is answered");

    front(alpha);
    for (const auto& [name, a] : {std::pair<std::string, const Part*>{"page", &page}, {"prompt", &prompt}, {"find", &find}}) {
        if (share != name) continue;
        for (const std::uint32_t ends : {kEnter, kEscape}) {
            for (const Part* b : {&picker, &menu, &hand, &question, &help, &ask, &lost, &lock}) {
                // The session's own menus and question are of an AI's tab.
                if (a == &page && (b == &picker || b == &menu || b == &hand || b == &question)) continue;
                over(*a, *b, ends);
            }
            a->close();
            shell.draft_for_session(alpha.session_id) = {};
            draw(2);
        }
    }

    // Two over the prompt: the one before in the order has the keys, whichever came first, and the other has them after.
    front(alpha);
    const Part* const above[] = {&lock, &help, &ask, &lost, &picker, &hand, &menu};
    for (std::size_t i = 0; share == "two" && i < std::size(above); ++i) {
        for (std::size_t j = i + 1; j < std::size(above); ++j) {
            for (const bool first_first : {true, false}) {
                const Part &high = *above[i], &low = *above[j];
                const std::string where = std::string(high.name) + " and " + low.name + (first_first ? "" : ", opened last");
                const auto fine = [&](bool ok, const std::string& what) { require(ok, (where + ": " + what).c_str()); };
                // While the first is open nothing opens a menu, and a lost server asks for nothing.
                // A picker goes for a secret and for a lost server; the lock and help leave it there.
                const bool low_menu = low.holder == KeyHolder::Picker || low.holder == KeyHolder::HandMenu || low.holder == KeyHolder::SessionMenu;
                if (first_first && low_menu) continue;
                if (!first_first && low.holder == KeyHolder::Lost && high.holder == KeyHolder::Secret) continue;
                if (low.holder == KeyHolder::Help && first_first) continue;   // a locked window takes no action
                ++pairs;
                const auto had = draft();
                (first_first ? high : low).open();
                draw(3);
                (first_first ? low : high).open();
                draw(3);
                fine(settle([&] { return holder() == high.holder; }, 200), std::string("the first in the order has the keys, not ") + engine::key_holder_name(holder()));
                tap('x');
                fine(draft() == had, "the prompt under both has nothing");
                if (high.has) {
                    fine(high.has() == "x", "it has the key");
                    tap(kEscape);
                } else {
                    high.close();
                }
                draw(3);
                if (!low_menu) {
                    fine(settle([&] { return holder() == low.holder; }, 200), std::string("then the other has them, not ") + engine::key_holder_name(holder()));
                    tap('x');
                    if (low.has) fine(low.has() == "x", "and what is typed");
                    fine(draft() == had, "and the prompt still nothing");
                }
                if (low.has) tap(kEscape);
                else low.close();
                draw(3);
                fine(settle([&] { return holder() == KeyHolder::Prompt; }, 200), std::string("then the prompt, not ") + engine::key_holder_name(holder()));
                tap('p');
                fine(draft() == had + "p", "which has what is typed: " + draft());
            }
        }
    }
    std::printf("engine_desktop_key_order_test %s: %d pairs\n", share.c_str(), pairs);
    require(pairs != 0, "page, prompt, find or two");
    server.close();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "usage: engine_desktop_key_order_test <repo root> page|prompt|find|two");
        run(argv[1], argv[2]);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "engine_desktop_key_order_test: %s\n", e.what());
        return 1;
    }
    std::printf("engine_desktop_key_order_test: all checks passed\n");
    return 0;
}
