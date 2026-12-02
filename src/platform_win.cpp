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

#include <cstdio>
#include <string>

namespace nexus {

namespace {

std::string gErrorLog;  // the log's path in UTF-8, once startErrorLog has opened it

std::wstring wide(const std::string& text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(std::size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n);
    }
    return out;
}

// The window that had the keyboard when the overlay last showed (rememberOverlayFocusOwner), to give it back at the hide.
HWND gFocusOwner = nullptr;

HWND overlayWindowOf(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_Hwnd) return nullptr;
    const HWND window = static_cast<HWND>(surface.handle);
    return window != nullptr && IsWindow(window) != FALSE ? window : nullptr;
}

ScreenRect screenRectOf(const RECT& r) {
    return ScreenRect{r.left, r.top, r.right, r.bottom};
}

} // namespace

void rememberOverlayFocusOwner(const PrSurface& surface) {
    const HWND window = overlayWindowOf(surface);
    const HWND foreground = GetForegroundWindow();
    // A show while the overlay already has the keyboard (a fade out turned round) keeps the owner from before.
    if (window == nullptr || foreground == nullptr || foreground == window) return;
    gFocusOwner = foreground;
}

void returnOverlayFocus(const PrSurface& surface, bool giveBack) {
    const HWND window = overlayWindowOf(surface);
    const HWND owner = gFocusOwner;
    gFocusOwner = nullptr;
    if (!giveBack || window == nullptr || owner == nullptr || owner == window) return;
    if (IsWindow(owner) == FALSE || IsWindowVisible(owner) == FALSE) {
        std::fprintf(stderr, "nexus: the overlay hid and the window that had the keyboard before it is gone\n");
        return;
    }
    // nexus has the foreground while the overlay has the keyboard, so Windows lets it hand the foreground on.
    if (IsIconic(owner) != FALSE) ShowWindow(owner, SW_RESTORE);
    if (SetForegroundWindow(owner) == FALSE)
        std::fprintf(stderr, "nexus: the keyboard could not be given back to the window from before the overlay showed\n");
}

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

bool coverScreen(const PrSurface& surface) {
    const HWND window = overlayWindowOf(surface);
    if (window == nullptr) {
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
    const ScreenRect frame = overlayFrame(screenRectOf(info.rcMonitor), screenRectOf(info.rcWork));
    if (frame.empty()) {
        return false;
    }
    // At the top of the topmost windows, above the taskbar (itself topmost): a window that fills its display's frame is
    // one the shell takes for fullscreen, and it keeps the taskbar below. A borderless popup at the display's size, not
    // a change of display mode. SWP_NOACTIVATE: the keyboard is prAppWindowFocus's to give.
    return SetWindowPos(window, HWND_TOPMOST, int(frame.left), int(frame.top), int(frame.right - frame.left),
               int(frame.bottom - frame.top), SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
}

} // namespace nexus
