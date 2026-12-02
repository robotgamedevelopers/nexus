#include "platform.h"
#include "overlay.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>

namespace nexus {

namespace {

std::string gErrorLog;  // the log's path in UTF-8, once startErrorLog has opened it

// The overlay's window, what to call when another program comes to the front while it shows, and whom the keyboard
// goes back to (watchOtherPrograms, returnOverlayFocus). One overlay per process, on the window's thread.
HWND gOverlay = nullptr;
std::function<void()> gOtherProgram;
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
    if (shown && gOtherProgram) gOtherProgram();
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
    gErrorLog = path;
    return gErrorLog;
}

bool appendStderrTo(const std::string& path) {
    // Opened sharing reading, writing and deleting, so the log can be read (type, Get-Content -Wait, an editor) while
    // the window runs; _wfreopen_s would open it shared with nobody.
    const HANDLE log = CreateFileW(wide(path).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        return false;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(log), _O_WRONLY | _O_APPEND | _O_TEXT);
    if (fd == -1) {
        CloseHandle(log);
        return false;
    }
    // A GUI program's stderr has no descriptor: give the stream one (NUL), then point that descriptor at the log.
    FILE* file = nullptr;
    const bool ok = _wfreopen_s(&file, L"NUL", L"w", stderr) == 0 && file != nullptr && _dup2(fd, _fileno(stderr)) == 0;
    _close(fd);
    if (!ok) {
        return false;
    }
    setvbuf(stderr, nullptr, _IONBF, 0);
    return true;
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

} // namespace nexus
