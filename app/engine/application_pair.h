// The program with the window, as the parent of the application's two children: it starts them, passes on what they say to
// each other, gives the window its input and its ticks and shows its frames, and carries out what AppKeeper decides when
// one of them ends, or the person restarts or quits the window, or quits nexus (app_keeper.h has the rules).
//
// Nothing here waits for a child, but for a hello it has begun (kGreetingMs): the loop that owns this goes on, so
// the window goes on being drawn while another is started, and the person's keys are never held up.
//
// It holds no word of the application's: a child's failure is shown by core's rescue view, and is over by itself once
// the child is back.
#pragma once

#include "app/engine/app_keeper.h"
#include "app/engine/awake_clock.h"
#include "app/engine/notice_channel.h"
#include "app/engine/window_link.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"
#include "core/rescue/rescue.h"
#include "core/window/frame_pacer.h"
#include "core/window/overlay_launch.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::engine {

class ApplicationPair {
public:
    struct Options {
        // How a child is started: the whole command line. `handover`: it is told to expect one, and waits for it.
        std::function<std::vector<std::string>(core::interface::Side side, bool handover)> command;
        core::interface::SurfaceKind surface = core::interface::SurfaceKind::iosurface;
        bool overlay = false;   // the window is one with a hotkey, whose settings are the application's
    };

    ApplicationPair(Options options, core::rescue::DisplayRuntime& display);
    // Ends what still runs at once; quit() first, and turns until done(), for an end that loses nothing.
    ~ApplicationPair();
    ApplicationPair(const ApplicationPair&) = delete;
    ApplicationPair& operator=(const ApplicationPair&) = delete;

    void begin();

    // ---- A turn of the window's loop, in this order ----

    // What the loop waits on beside its own events. They change as children come and go: ask each turn.
    std::vector<core::platform::native_handle> connections() const;
    void display_ticked(std::uint64_t present_at_ns);
    // Reads what the children said, and does what is due. A finished frame goes to the presenter, which shows it at its
    // next tick_frame. Not ok: the window itself cannot go on.
    core::platform::Status receive();
    // Sends the person's input, at once, and then asks for a frame if the display is ready for one.
    core::platform::Status step(const core::interface::FrameTick& tick);

    // ---- What the person asked ----

    void restart_window();
    // Both ends wait, a few seconds at most, for what was typed while one window followed another to reach the new one.
    void quit_window();
    void open_window();     // nexus opened again: a window where there is none, else the one there is shown
    void quit();
    // Quits without the window's loop, for the system's own request, which is not left before this returns.
    void quit_and_wait();

    bool done() const { return keeper_.done(); }
    // Asked to quit, and not taken back: nothing opens a window here any more.
    // A window of nexus's is on the screen, or may be hidden and shown: its process is up and an overlay has its settings.
    bool window_ready() const {
        return keeper_.life(AppKeeper::Child::window) == AppKeeper::Life::up && (!options_.overlay || overlay_configured_);
    }
    bool quitting() const { return leave_ == AppKeeper::Goal::quit || keeper_.goal() == AppKeeper::Goal::quit; }
    const AppKeeper& keeper() const { return keeper_; }
    // Called before a connection of connections() is closed (Presenter::unwatch).
    std::function<void()> before_close;
    // The window ended, or is to be there again: the native one goes from the screen with its hotkey, and comes back.
    std::function<void(bool there)> native_window;
    // The window wants a system notification posted, or one taken away.
    std::function<void(const notice_channel::Notice& notice)> notice;
    // The person clicked one: nexus shows, on that session.
    void notice_clicked(std::uint64_t session);

    // For a check of the launch: each side's sync has reached the other.
    bool exchanged_sync() const { return window_synced_ && server_synced_; }
    core::window::OwnerId window_owner() const { return owner_; }
    // For a check in a build that draws no card: as the window's last frame says when what is typed goes into a secret.
    void secret_input_for_test() { secret_input_ = true; }
    // Why the last lost child was, for a check.
    const std::string& last_failure() const { return why_; }
    core::platform::Process* process_for_test(AppKeeper::Child child);
    // As if the window had sent it.
    void from_server_for_test(core::interface::Message m);
    void from_window_for_test(core::interface::Message message);

private:
    struct Process;
    using Child = AppKeeper::Child;

    std::unique_ptr<Process>& at(Child child);
    void start(Child child, bool handover);
    void lose(Child child, const std::string& why);
    void close(Child child);
    void carry_out();
    void poll_exits();
    core::platform::Status read(Child child);
    core::platform::Status from_server(core::interface::Message& message);
    core::platform::Status from_window(core::interface::Message& message);
    core::platform::Status frame(core::interface::Message& message);
    core::platform::Status greet(Child child);
    void to_server(core::interface::Message message);
    void send_to_server();
    void pass_click();
    bool focus_told_ = false;       // the window was told whether it has the keyboard
    std::uint64_t clicked_ = 0;     // the session of a notification that was clicked, for the window that can show it
    void to_window(core::interface::Channel said);
    void beat_server();
    void beat_window(std::uint64_t round);
    void new_window();
    void take_input();
    void send_held_input();
    void leave_when_due();
    void leave_now();
    void show_failure(Child child);
    void draw_rescue(const std::string& message);

    Options options_;
    core::rescue::DisplayRuntime& display_;
    AppKeeper keeper_;
    std::unique_ptr<Process> server_, window_, next_, old_;
    // What waits to go to the server, in order: until it has come up, and while it has enough to read.
    std::deque<core::interface::Message> held_;
    std::size_t held_bytes_ = 0;
    std::vector<std::uint8_t> handover_;            // the window's, for the one that follows it
    core::platform::Status display_status_;         // the first failure of the window itself
    std::string why_;
    void unknown_channel(Child from, const core::interface::Message& m);
    std::set<std::string> unknown_;                 // the channels that were said to be nobody's
    std::string refused_;                           // the server's own words for why it cannot open, until it is lost

    bool server_synced_ = false, window_synced_ = false;
    WindowLink link_;
    // What the person did while there was no window to take it, in order: the pointer's moves are one, the last.
    std::deque<core::interface::Message> held_input_;
    bool secret_input_ = false;     // the last frame said that what is typed goes into a secret
    bool drop_typed_ = false;       // a window was lost so: what is typed is for nobody until the next one shows
    AppKeeper::Goal leave_ = AppKeeper::Goal::run;  // what was asked, and waits for them
    double leave_by_ = 0;
    std::string restart_why_;                       // window_words.star RESTART_FAILED_WHY's name for it
    // The window's frames.
    core::window::OwnerId owner_ = 0, owners_ = 0;
    bool recovering_ = false;                       // the rescue view shows for a lost child, until a frame is there
    core::window::TextCaret caret_{};
    core::window::FramePacer pacer_;
    bool window_beat_due_ = false;
    std::uint64_t window_beat_ = 0, server_beat_ = 0;   // the heartbeat not answered yet; 0 for none
    std::uint64_t server_round_ = 0;
    double window_beat_deadline_ = 0, server_beat_deadline_ = 0, next_server_beat_ = 0;
    core::window::OverlaySettingsWait overlay_wait_;
    bool overlay_configured_ = false;
    bool show_when_configured_ = false;  // opened again with no window: an overlay comes hidden, and is shown once it can be
};

// The command line's word for a child that is given a handover.
inline constexpr char kHandoverArgument[] = "--expect-handover";

}  // namespace nexus::app::engine
