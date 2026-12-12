#include "platform.h"
#include "notice_look.h"
#include "notice_tray.h"
#include "overlay.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <fcntl.h>
#include <io.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace nexus {

namespace {

std::string gErrorLog;  // the log's path in UTF-8, once startErrorLog has opened it

// The overlay's window, what to call when another program comes to the front while it shows, and whom the keyboard
// goes back to (watchOtherPrograms, returnOverlayFocus). One overlay per process, on the window's thread.
HWND gOverlay = nullptr;
std::function<void()> gOtherProgram;
std::function<void()> gAppSwitched;   // watchAppSwitcher
HWINEVENTHOOK gForegroundHook = nullptr;
OverlayFocusOwner gFocusOwner;

bool ownWindow(HWND window) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return process == GetCurrentProcessId();
}

// The window in front, if it is another program's; else 0.
std::uintptr_t otherFront() {
    const HWND front = GetForegroundWindow();
    return front != nullptr && !ownWindow(front) ? reinterpret_cast<std::uintptr_t>(front) : 0;
}

// Out of context, so called on the thread that set the hook as its messages are read; never for nexus's own windows
// (WINEVENT_SKIPOWNPROCESS).
void CALLBACK foregroundChanged(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG, DWORD, DWORD) {
    if (event != EVENT_SYSTEM_FOREGROUND || window == nullptr || object != OBJID_WINDOW || ownWindow(window)) return;
    const bool shown = gOverlay != nullptr && IsWindowVisible(gOverlay) != FALSE;
    gFocusOwner.otherActivated(reinterpret_cast<std::uintptr_t>(window), shown);
    if (!shown) return;
    // Alt-Tab and Win-Tab: the switcher's own window takes the front at the press, with Alt or Win still held
    // (overlay.h appSwitcherHeld, SwitcherOs::Windows). Then it is the switch that hides the overlay.
    HeldKeys held;
    held.alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    held.super = (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 || (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
    held.tab = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
    if (gAppSwitched && appSwitcherHeld(SwitcherOs::Windows, held)) {
        gAppSwitched();
        return;
    }
    if (gOtherProgram) gOtherProgram();
}

std::wstring wide(const std::string& text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(std::size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n);
    }
    return out;
}

} // namespace

std::string startErrorLog(const std::string& home) {
    // A redirected stderr (nexus.exe 2> file, or a test harness's pipe) is kept.
    const HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
        return {};
    }
    if (home.empty()) {
        return {};
    }
    const std::string path = home + "\\nexus.log";
    if (!appendStderrTo(path)) {
        return {};
    }
    setvbuf(stderr, nullptr, _IONBF, 0);
    gErrorLog = path;
    return gErrorLog;
}

bool clientLogSize(const std::string& path, std::uintmax_t* size) {
    const HANDLE current = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stderr)));
    BY_HANDLE_FILE_INFORMATION held{}, named{};
    if (!GetFileInformationByHandle(current, &held)) return false;
    const HANDLE file = CreateFileW(wide(path).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const bool same = GetFileInformationByHandle(file, &named) &&
        !(named.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        held.dwVolumeSerialNumber == named.dwVolumeSerialNumber &&
        held.nFileIndexHigh == named.nFileIndexHigh && held.nFileIndexLow == named.nFileIndexLow;
    CloseHandle(file);
    if (same) *size = (std::uintmax_t(held.nFileSizeHigh) << 32) | held.nFileSizeLow;
    return same;
}

bool appendStderrTo(const std::string& path) {
    // Opened sharing reading, writing and deleting, so the log can be read (type, Get-Content -Wait, an editor) while
    // the window runs; _wfreopen_s would open it shared with nobody.
    const HANDLE log = CreateFileW(wide(path).c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (log == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(log, &info) || info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(log);
        return false;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(log), _O_WRONLY | _O_APPEND | _O_TEXT);
    if (fd == -1) {
        CloseHandle(log);
        return false;
    }
    // Only a GUI launch needs the placeholder. During rotation keep the stream open for other writers.
    FILE* file = nullptr;
    const bool ready = _fileno(stderr) >= 0 || (_wfreopen_s(&file, L"NUL", L"w", stderr) == 0 && file != nullptr);
    const bool ok = ready && _dup2(fd, _fileno(stderr)) == 0;
    _close(fd);
    return ok;
}

void showLaunchError(const std::string& text) {
    std::string shown = text;
    if (!gErrorLog.empty()) {
        shown += "\n\nnexus writes its errors to " + gErrorLog + ".";
    }
    MessageBoxW(nullptr, wide(shown).c_str(), L"nexus", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}

void protectOverlayFocus(const PrSurface& surface, bool enabled, bool restore) {
    (void)restore; // Windows blocks the request before focus changes; deliberate OS switching remains available.
    static HWND locked = nullptr;
    if (surface.kind != PrSurfaceKind_Hwnd) return;
    const HWND window = static_cast<HWND>(surface.handle);
    const bool foreground = window && IsWindowVisible(window) && GetForegroundWindow() == window;
    const bool switching = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if ((!enabled || !foreground || switching) && locked) {
        LockSetForegroundWindow(LSFW_UNLOCK);
        locked = nullptr;
    }
    if (enabled && foreground && !switching && locked != window && LockSetForegroundWindow(LSFW_LOCK))
        locked = window;
}

void watchOtherPrograms(const PrSurface& surface, std::function<void()> activated) {
    if (surface.kind != PrSurfaceKind_Hwnd || surface.handle == nullptr) return;
    gOverlay = static_cast<HWND>(surface.handle);
    gOtherProgram = std::move(activated);
    if (gForegroundHook == nullptr) {
        gForegroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foregroundChanged, 0,
            0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (gForegroundHook == nullptr)
            std::fprintf(stderr, "nexus: the overlay cannot watch for other programs coming to the front (SetWinEventHook "
                "error %lu), so it hides only when it loses the keyboard\n", GetLastError());
    }
    gFocusOwner.otherActivated(otherFront(), false);
}

void watchAppSwitcher(const PrSurface& surface, std::function<void()> switched) {
    if (surface.kind != PrSurfaceKind_Hwnd || surface.handle == nullptr) return;
    gAppSwitched = std::move(switched);
}

void rememberOverlayFocusOwner(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_Hwnd) return;
    gFocusOwner.shown(otherFront());
}

void returnOverlayFocus(const PrSurface& surface, bool giveBack) {
    if (surface.kind != PrSurfaceKind_Hwnd) return;
    const std::uintptr_t to = gFocusOwner.hidden(giveBack, otherFront(), [](std::uintptr_t each) {
        const HWND window = reinterpret_cast<HWND>(each);
        return IsWindow(window) != FALSE && IsWindowVisible(window) != FALSE && !ownWindow(window);
    });
    if (!giveBack) return;
    if (to == 0) {
        std::fprintf(stderr, "nexus: the overlay hid with no other window to give the keyboard back to\n");
        return;
    }
    // Windows lets the process that took the last input (the dismissing key, or the hotkey) set the foreground window;
    // protectOverlayFocus has already released its lock (LockSetForegroundWindow) for the hide.
    if (SetForegroundWindow(reinterpret_cast<HWND>(to)) == FALSE)
        std::fprintf(stderr, "nexus: the keyboard could not be given back to the previous window after the overlay hid; "
            "click its window to type\n");
}

bool coverScreen(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_Hwnd) {
        return false;
    }
    HWND window = static_cast<HWND>(surface.handle);
    if (window == nullptr || IsWindow(window) == FALSE) {
        return false;
    }
    POINT pointer{};
    HMONITOR monitor = GetCursorPos(&pointer) != FALSE ? MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY)
                                                       : MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor == nullptr || GetMonitorInfoW(monitor, &info) == FALSE) {
        return false;
    }
    // rcMonitor is the display's whole frame, taskbar included (rcWork is the area Prax holds an overlay to).
    const RECT& frame = info.rcMonitor;
    return SetWindowPos(window, nullptr, frame.left, frame.top, frame.right - frame.left, frame.bottom - frame.top,
               SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
}

// ---- System notifications (platform.h) ----
//
// A balloon on a notification-area icon (Shell_NotifyIcon, NIF_INFO), which Windows 10 and 11 show as a toast with the
// program's name, and keep in the notification centre while the icon stands. The WinRT toast (ToastNotificationManager)
// was not taken: a desktop program's toast needs an AppUserModelID that the shell knows, from a Start menu shortcut
// carrying it or a COM activator registered in HKEY_CURRENT_USER, which only an installer should write; nexus built from
// source has neither, and its toasts would be refused or, clicked from the notification centre, start nothing. The
// balloon needs no registration and its click comes to this process as a message. NoticeTray (notice_tray.h) keeps
// which session each balloon and click is.

namespace {

constexpr UINT kTrayMessage = WM_APP + 0x4e;    // the icon's callback (NOTIFYICON_VERSION_4: the event in LOWORD)
constexpr UINT kTrayId = 1;
constexpr wchar_t kTrayClass[] = L"nexus-notifications";

std::mutex gNotifyMutex;
std::vector<std::uint64_t> gNotifyClicks;
std::function<void()> gNotifyWake;
NoticeTray gTray;               // on the window's thread, as are the posts, withdrawals and the icon's messages
HWND gTrayWindow = nullptr;
HICON gTrayIcon = nullptr;     // the program's own small icon, else the system's application icon
HICON gBalloonIcon = nullptr;   // and its large one, for the balloon
UINT gTaskbarCreated = 0;
bool gTraySaid = false;         // a failure is said once on stderr

void clicked(std::uint64_t session) {
    if (session == 0) return;
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> hold(gNotifyMutex);
        gNotifyClicks.push_back(session);
        wake = gNotifyWake;
    }
    if (wake) wake();
}

// `text` into `out`, cut to fit (the shell's fields are fixed: 64 characters of title, 256 of body), never inside a
// surrogate pair.
template <std::size_t N>
void fill(wchar_t (&out)[N], const std::string& text) {
    std::wstring w = wide(text);
    if (w.size() >= N) {
        w.resize(N - 1);
        if (!w.empty() && w.back() >= 0xD800 && w.back() <= 0xDBFF) w.pop_back();
    }
    std::wmemcpy(out, w.c_str(), w.size() + 1);
}

NOTIFYICONDATAW trayData() {
    NOTIFYICONDATAW d{};
    d.cbSize = sizeof(d);
    d.hWnd = gTrayWindow;
    d.uID = kTrayId;
    return d;
}

void say(const char* what) {
    if (gTraySaid) return;
    gTraySaid = true;
    std::fprintf(stderr, "nexus: notifications cannot be shown: %s (error %lu); set ui_flags.notifications to false to "
        "stop trying\n", what, GetLastError());
}

void addIcon() {
    NOTIFYICONDATAW d = trayData();
    d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    d.uCallbackMessage = kTrayMessage;
    d.hIcon = gTrayIcon;
    fill(d.szTip, "nexus: an AI needs you");
    if (!Shell_NotifyIconW(NIM_ADD, &d)) {
        say("the notification area refused nexus's icon");
        return;
    }
    d.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &d);
}

static_assert(kBalloonUser == NIIF_USER && kBalloonNoSound == NIIF_NOSOUND && kBalloonLargeIcon == NIIF_LARGE_ICON);

void apply(const NoticeTray::Change& c, const std::string& title, const std::string& body, NoticeLook look) {
    if (gTrayWindow == nullptr) return;
    if (c.addIcon) addIcon();
    if (c.showBalloon || c.clearBalloon) {
        NOTIFYICONDATAW d = trayData();
        d.uFlags = NIF_INFO;
        if (c.showBalloon) {
            fill(d.szInfoTitle, title.empty() ? std::string("nexus") : title);
            fill(d.szInfo, body.empty() ? std::string(" ") : body);   // an empty body takes the balloon down
            d.dwInfoFlags = balloonFlags(look.sound);
            d.hBalloonIcon = gBalloonIcon;
        }
        if (!Shell_NotifyIconW(NIM_MODIFY, &d) && c.showBalloon) say("the notification area refused a balloon");
    }
    if (c.removeIcon) {
        NOTIFYICONDATAW d = trayData();
        Shell_NotifyIconW(NIM_DELETE, &d);
    }
}

LRESULT CALLBACK trayProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == kTrayMessage && HIWORD(lParam) == kTrayId) {
        switch (LOWORD(lParam)) {
        case NIN_BALLOONUSERCLICK: clicked(gTray.balloonClicked()); return 0;
        case NIN_BALLOONTIMEOUT:
        case NIN_BALLOONHIDE: gTray.balloonGone(); return 0;
        case NIN_SELECT:
        case NIN_KEYSELECT: clicked(gTray.iconClicked()); return 0;
        default: return 0;
        }
    }
    // Explorer started again: the icons it held are gone; the one still wanted goes back, without its balloon.
    if (gTaskbarCreated != 0 && message == gTaskbarCreated) {
        gTray.balloonGone();
        if (gTray.iconShown()) addIcon();
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

// The icon goes with nexus: a notification-area icon outlives its window until the pointer passes over it.
void removeTrayAtExit() {
    if (gTrayWindow == nullptr || !gTray.iconShown()) return;
    NOTIFYICONDATAW d = trayData();
    Shell_NotifyIconW(NIM_DELETE, &d);
}

// The hidden window that owns the icon and hears its clicks, made on the first post, on the window's thread. A
// top-level window, not a message-only one, which would not hear TaskbarCreated (a broadcast).
bool trayWindow() {
    if (gTrayWindow != nullptr) return true;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = trayProc;
    wc.hInstance = instance;
    wc.lpszClassName = kTrayClass;
    RegisterClassW(&wc);    // a second registration fails harmlessly: the class is the same
    gTrayWindow = CreateWindowExW(0, kTrayClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (gTrayWindow == nullptr) {
        say("its window could not be made");
        return false;
    }
    gTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    wchar_t path[MAX_PATH];
    HICON large = nullptr, little = nullptr;
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) != 0) ExtractIconExW(path, 0, &large, &little, 1);
    // 32512 is IDI_APPLICATION, named as UTF-16: nexus builds without UNICODE, where IDI_APPLICATION is narrow.
    gTrayIcon = little != nullptr ? little : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    gBalloonIcon = large != nullptr ? large : gTrayIcon;
    std::atexit(removeTrayAtExit);
    return true;
}

} // namespace

void notificationsStart(std::function<void()> wake) {
    std::lock_guard<std::mutex> hold(gNotifyMutex);
    gNotifyWake = std::move(wake);
}

void postNotification(std::uint64_t session, const std::string& title, const std::string& body, bool sound,
                      bool whenActive, bool active) {
    if (!trayWindow()) return;
    const NoticeLook look = noticeLook(sound, whenActive, active);
    apply(withoutBalloon(gTray.post(session), look.banner), title, body, look);
    // No balloon went up: the tray hears it gone at once, as the shell's timeout would say (notice_tray.h).
    if (!look.banner) gTray.balloonGone();
}

void withdrawNotification(std::uint64_t session) {
    if (gTrayWindow == nullptr) return;
    apply(gTray.withdraw(session), {}, {}, NoticeLook{});
}

std::vector<std::uint64_t> takeNotificationClicks() {
    std::lock_guard<std::mutex> hold(gNotifyMutex);
    return std::exchange(gNotifyClicks, {});
}

} // namespace nexus
