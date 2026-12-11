// nexus core, layer 8: Windows DXGI + DirectComposition (LoadLibrary) + GDI DIBSection presenter.
#if defined(_WIN32)
#include "window/internal.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#include <windows.h>
#include <objbase.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#ifdef interface
#undef interface
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include <algorithm>
#include <cstring>

namespace nexus::core::window {
namespace {

template <typename Fn>
bool load_win32_sym(HMODULE mod, const char* name, Fn& out) noexcept {
    if (!mod) return false;
    FARPROC p = GetProcAddress(mod, name);
    if (!p) return false;
    std::memcpy(&out, &p, sizeof(out));
    return true;
}

struct Win32Backing final : public SurfaceBacking {
    HBITMAP dib = nullptr; std::uint8_t* dib_bits = nullptr; HDC mem_dc = nullptr;
    std::uint32_t width_px = 0, height_px = 0, stride = 0;
    interface::SurfaceKind kind = interface::SurfaceKind::shm;
    platform::Handle external_handle; IUnknown* dcomp_surface = nullptr;
    ~Win32Backing() override { release_resources(); }
    void release_resources() noexcept {
        if (dcomp_surface) { dcomp_surface->Release(); dcomp_surface = nullptr; }
        if (dib) { DeleteObject(dib); dib = nullptr; dib_bits = nullptr; }
        if (mem_dc) { DeleteDC(mem_dc); mem_dc = nullptr; }
    }
};

std::uint32_t current_win32_mods() noexcept {
    std::uint32_t m = 0;
    if (GetKeyState(VK_SHIFT) < 0) m |= interface::mod::shift;
    if (GetKeyState(VK_CONTROL) < 0) m |= interface::mod::control;
    if (GetKeyState(VK_MENU) < 0) m |= interface::mod::alt;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= interface::mod::super;
    if ((GetKeyState(VK_CAPITAL) & 1) != 0) m |= interface::mod::caps_lock;
    return m;
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

class Win32Host final : public BackendHost {
public: ~Win32Host() override { close(); }
    BackendKind kind() const noexcept override { return dcomp_dev_ ? BackendKind::win32_dxgi : BackendKind::win32_gdi; }
    bool has_native_display() const noexcept override { return hwnd_ != nullptr; }
    void queue_from_wndproc(const WindowEvent& ev) noexcept { if (staged_count_ < staged_.size()) staged_[staged_count_++] = ev; }

    Status open(const WindowOptions& opts, WindowGeometry& in_out_geom) override {
        in_out_geom = opts.initial; has_presented_ = false; staged_count_ = 0;
        if (!opts.headless) {
            WNDCLASSEXW wc{}; wc.cbSize = static_cast<UINT>(sizeof(wc)); wc.lpfnWndProc = wnd_proc;
            wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"NexusCoreWindowClass";
            RegisterClassExW(&wc);
            const DWORD style = opts.overlay ? WS_POPUP : WS_OVERLAPPEDWINDOW;
            const DWORD ex = opts.overlay ? (WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) : 0;
            hwnd_ = CreateWindowExW(ex, wc.lpszClassName, L"nexus", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                    static_cast<int>(opts.initial.width_px), static_cast<int>(opts.initial.height_px),
                                    nullptr, nullptr, wc.hInstance, this);
            if (hwnd_) {
                using CreateDxgiFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
                using DCompCreateDeviceFn = HRESULT(STDAPICALLTYPE*)(IDXGIDevice*, REFIID, void**);
                dxgi_dll_ = LoadLibraryW(L"dxgi.dll");
                CreateDxgiFactory1Fn create_dxgi = nullptr;
                if (load_win32_sym(dxgi_dll_, "CreateDXGIFactory1", create_dxgi) && create_dxgi) {
                    IDXGIFactory1* factory = nullptr;
                    if (SUCCEEDED(create_dxgi(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) factory->Release();
                }
                dcomp_dll_ = LoadLibraryW(L"dcomp.dll");
                DCompCreateDeviceFn create_dcomp = nullptr;
                if (load_win32_sym(dcomp_dll_, "DCompositionCreateDevice", create_dcomp) && create_dcomp) {
                    IDCompositionDevice* dev = nullptr;
                    if (SUCCEEDED(create_dcomp(nullptr, __uuidof(IDCompositionDevice), reinterpret_cast<void**>(&dev))) && dev) {
                        dcomp_dev_ = dev;
                        (void)dcomp_dev_->CreateTargetForHwnd(hwnd_, TRUE, &dcomp_target_);
                        (void)dcomp_dev_->CreateVisual(&dcomp_visual_);
                        if (dcomp_target_ && dcomp_visual_) (void)dcomp_target_->SetRoot(dcomp_visual_);
                    }
                }
                ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            }
        }
        return Status{};
    }

    void close() override {
        if (dcomp_visual_) { dcomp_visual_->Release(); dcomp_visual_ = nullptr; }
        if (dcomp_target_) { dcomp_target_->Release(); dcomp_target_ = nullptr; }
        if (dcomp_dev_) { dcomp_dev_->Release(); dcomp_dev_ = nullptr; }
        if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
        if (dcomp_dll_) { FreeLibrary(dcomp_dll_); dcomp_dll_ = nullptr; }
        if (dxgi_dll_) { FreeLibrary(dxgi_dll_); dxgi_dll_ = nullptr; }
        has_presented_ = false;
    }

    Status upload_surface(std::unique_ptr<SurfaceBacking>& backing, const SurfaceDesc& desc,
                          const std::uint8_t* rgba_pixels, platform::Handle native_handle) override {
        std::uint32_t row_bytes = 0; std::size_t need = 0;
        if (Status vs = validate_surface_upload(desc, rgba_pixels != nullptr, row_bytes, need); !vs.ok()) return vs;
        auto* b = static_cast<Win32Backing*>(backing.get());
        if (!b) { auto c = std::make_unique<Win32Backing>(); b = c.get(); backing = std::move(c); }
        if (b->width_px != desc.width_px || b->height_px != desc.height_px || b->kind != desc.kind || !b->dib) {
            BITMAPINFO bmi{}; bmi.bmiHeader.biSize = static_cast<DWORD>(sizeof(BITMAPINFOHEADER));
            bmi.bmiHeader.biWidth = static_cast<LONG>(desc.width_px); bmi.bmiHeader.biHeight = -static_cast<LONG>(desc.height_px);
            bmi.bmiHeader.biPlanes = 1; bmi.bmiHeader.biBitCount = 32; bmi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr; HDC next_dc = CreateCompatibleDC(nullptr);
            HBITMAP next_dib = next_dc ? CreateDIBSection(next_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
            if (!next_dib || !bits) { if (next_dib) DeleteObject(next_dib); if (next_dc) DeleteDC(next_dc); return Status{Code::os, 0, "CreateDIBSection failed"}; }
            SelectObject(next_dc, next_dib);
            b->release_resources(); b->mem_dc = next_dc; b->dib = next_dib; b->dib_bits = static_cast<std::uint8_t*>(bits);
            b->width_px = desc.width_px; b->height_px = desc.height_px; b->stride = row_bytes; b->kind = desc.kind;
        }
        if (dcomp_dev_ && desc.kind == interface::SurfaceKind::dxgi && native_handle.valid() && !b->dcomp_surface) {
            IUnknown* surf = nullptr;
            if (SUCCEEDED(dcomp_dev_->CreateSurfaceFromHandle(reinterpret_cast<HANDLE>(native_handle.get()), &surf))) b->dcomp_surface = surf;
        }
        b->external_handle = std::move(native_handle);
        if (rgba_pixels) {
            if (desc.format == PixelFormat::bgra8) copy_rows_rgba(rgba_pixels, desc.stride, b->dib_bits, row_bytes, desc.width_px, desc.height_px);
            else swizzle_rgba_bgra(rgba_pixels, desc.stride, b->dib_bits, row_bytes, desc.width_px, desc.height_px);
        }
        return Status{};
    }

    Status present_surface(const SurfaceBacking* backing, const SurfaceDesc& desc, const WindowGeometry& geom, bool stretch) override {
        const auto* b = static_cast<const Win32Backing*>(backing);
        if (!b || !b->dib_bits || desc.width_px == 0 || desc.height_px == 0) return Status{Code::invalid, 0, "win32 present: invalid backing"};
        has_presented_ = true;
        if (dcomp_dev_ && dcomp_visual_ && b->dcomp_surface) {
            (void)dcomp_visual_->SetContent(b->dcomp_surface); (void)dcomp_dev_->Commit();
        } else if (hwnd_) {
            if (HDC hdc = GetDC(hwnd_)) {
                if (stretch) StretchBlt(hdc, 0, 0, static_cast<int>(geom.width_px), static_cast<int>(geom.height_px), b->mem_dc, 0, 0, static_cast<int>(b->width_px), static_cast<int>(b->height_px), SRCCOPY);
                else BitBlt(hdc, 0, 0, static_cast<int>(b->width_px), static_cast<int>(b->height_px), b->mem_dc, 0, 0, SRCCOPY);
                ReleaseDC(hwnd_, hdc);
            }
        }
        return Status{};
    }

    void clear_surface() noexcept override {
        has_presented_ = false;
        if (dcomp_dev_ && dcomp_visual_) { (void)dcomp_visual_->SetContent(nullptr); (void)dcomp_dev_->Commit(); }
    }

    Status poll_events(WindowEvent* out, std::size_t cap, std::size_t& out_count, WindowGeometry& in_out_geom) override {
        out_count = 0;
        if (!hwnd_) return Status{};
        MSG msg{};
        while (PeekMessageW(&msg, hwnd_, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        RECT rc{};
        if (GetClientRect(hwnd_, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
            in_out_geom.width_px = static_cast<std::uint32_t>(rc.right - rc.left);
            in_out_geom.height_px = static_cast<std::uint32_t>(rc.bottom - rc.top);
        }
        const std::size_t take = (std::min)(cap, staged_count_);
        for (std::size_t i = 0; i < take; ++i) out[i] = staged_[i];
        const std::size_t rem = staged_count_ - take;
        for (std::size_t i = 0; i < rem; ++i) staged_[i] = staged_[take + i];
        staged_count_ = rem; out_count = take;
        return Status{};
    }

    Status readback(const SurfaceBacking* backing, const SurfaceDesc& desc, std::uint32_t& out_w, std::uint32_t& out_h, std::vector<std::uint8_t>& out_rgba) override {
        const auto* b = static_cast<const Win32Backing*>(backing);
        if (!has_presented_ || !b || !b->dib_bits) return Status{Code::not_found, 0, "win32 readback: nothing presented"};
        out_w = desc.width_px; out_h = desc.height_px;
        out_rgba.resize(static_cast<std::size_t>(out_w) * out_h * 4u);
        swizzle_rgba_bgra(b->dib_bits, b->stride, out_rgba.data(), out_w * 4u, out_w, out_h);
        return Status{};
    }

private: HWND hwnd_ = nullptr;
    HMODULE dxgi_dll_ = nullptr; HMODULE dcomp_dll_ = nullptr;
    IDCompositionDevice* dcomp_dev_ = nullptr; IDCompositionTarget* dcomp_target_ = nullptr; IDCompositionVisual* dcomp_visual_ = nullptr;
    bool has_presented_ = false;
    std::array<WindowEvent, 64> staged_{}; std::size_t staged_count_ = 0;
};

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<Win32Host*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (self && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP)) {
        WindowEvent we{};
        we.kind = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) ? interface::InputKind::key_down : interface::InputKind::key_up;
        we.modifiers = current_win32_mods();
        we.key_code = static_cast<std::uint32_t>(wp);
        // core.md M11: map Win32 virtual-key codes to X11 keysyms (VK_LEFT=0x25..VK_DOWN=0x28 would otherwise
        // collide with ASCII '%','&','\'','(' in rescue) and normalize unshifted A..Z to lowercase.
        std::uint32_t sym = 0;
        switch (wp) {
            case VK_RETURN: sym = 0xFF0Du; break;
            case VK_TAB: sym = 0xFF09u; break;
            case VK_BACK: sym = 0xFF08u; break;
            case VK_ESCAPE: sym = 0xFF1Bu; break;
            case VK_LEFT: sym = 0xFF51u; break;
            case VK_UP: sym = 0xFF52u; break;
            case VK_RIGHT: sym = 0xFF53u; break;
            case VK_DOWN: sym = 0xFF54u; break;
            case VK_HOME: sym = 0xFF50u; break;
            case VK_END: sym = 0xFF57u; break;
            case VK_PRIOR: sym = 0xFF55u; break;
            case VK_NEXT: sym = 0xFF56u; break;
            case VK_INSERT: sym = 0xFF63u; break;
            case VK_DELETE: sym = 0xFFFFu; break;
            default:
                if (wp >= VK_F1 && wp <= VK_F12) {
                    sym = 0xFFBEu + static_cast<std::uint32_t>(wp - VK_F1);
                } else if (wp >= 'A' && wp <= 'Z') {
                    sym = ((we.modifiers & interface::mod::shift) != 0)
                              ? static_cast<std::uint32_t>(wp)
                              : static_cast<std::uint32_t>(wp + ('a' - 'A'));
                } else {
                    sym = static_cast<std::uint32_t>(wp);
                }
                break;
        }
        we.key_sym = sym;
        if (we.kind == interface::InputKind::key_down) we.repeated = (lp & (static_cast<LPARAM>(1) << 30)) != 0;
        self->queue_from_wndproc(we);
    } else if (self && msg == WM_CHAR && wp >= 0x20u && wp != 0x7Fu && (wp < 0xD800u || wp > 0xDFFFu) && wp <= 0xFFFFu) {
        WindowEvent we{}; we.kind = interface::InputKind::text; we.modifiers = current_win32_mods();
        const std::uint32_t cp = static_cast<std::uint32_t>(wp);
        if (cp < 0x80u) {
            we.text[0] = static_cast<char>(cp);
            we.text_len = 1;
        } else if (cp < 0x800u) {
            we.text[0] = static_cast<char>(0xC0u | (cp >> 6));
            we.text[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
            we.text_len = 2;
        } else {
            we.text[0] = static_cast<char>(0xE0u | (cp >> 12));
            we.text[1] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
            we.text[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
            we.text_len = 3;
        }
        self->queue_from_wndproc(we);
    } else if (self && (msg == WM_SETFOCUS || msg == WM_KILLFOCUS)) {
        WindowEvent we{}; we.kind = interface::InputKind::focus; we.focused = (msg == WM_SETFOCUS); self->queue_from_wndproc(we);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

std::unique_ptr<BackendHost> make_backend_host() { return std::make_unique<Win32Host>(); }

}  // namespace nexus::core::window
#endif
