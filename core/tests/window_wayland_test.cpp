// Run the Linux host through its client API without a display server. Observe the
// buffer the compositor would get. This does not test mapping, native input, the
// versions bound, or when the pool, buffers and surface are destroyed. Build it
// plain or with gcc's sanitizers: clang's take the wrapped dlsym for their own.
#include "check.h"
#include "window/window.h"

#include <array>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace {
using namespace nexus::core;
using namespace nexus::core::window;

struct Proxy {} display, registry, compositor, shm, surface, pool, buffer;
using Global = void (*)(void*, Proxy*, unsigned, const char*, unsigned);
Global announce = nullptr;
void* listener = nullptr;
std::string requests;
int polls = 0;
const std::array<unsigned char, 16> bgra{
    3,2,1,255, 6,5,4,255, 9,8,7,255, 12,11,10,255
};

Proxy* connect_display(const char* name) {
    CHECK(std::strcmp(name, "fixture") == 0);
    return &display;
}
void disconnect_display(Proxy* p) { CHECK(p == &display); requests += "disconnect "; }
int dispatch(Proxy*) { ++polls; return 0; }
int flush(Proxy*) { requests += "flush "; return 0; }
void destroy(Proxy*) {}

int listen_registry(Proxy* p, void (**methods)(), void* data) {
    CHECK(p == &registry);
    announce = reinterpret_cast<Global>(methods[0]);
    listener = data;
    return 0;
}
int roundtrip(Proxy*) {
    CHECK(announce != nullptr);
    if (!announce) return -1;
    announce(listener, &registry, 8, "wl_compositor", 4);
    announce(listener, &registry, 9, "wl_shm", 1);
    return 0;
}

Proxy* marshal(Proxy* p, unsigned op, const void* type, unsigned, unsigned flags, ...) {
    va_list args;
    va_start(args, flags);
    Proxy* result = nullptr;
    if (p == &display && op == 1 && type == &registry) {
        result = &registry;
    } else if (p == &registry && op == 0) {
        const auto id = va_arg(args, unsigned);
        if (id == 8 && type == &compositor) result = &compositor;
        if (id == 9 && type == &shm) result = &shm;
    } else if (p == &compositor && op == 0 && type == &surface) {
        result = &surface;
    } else if (p == &shm && op == 0 && type == &pool) {
        requests += "pool ";
        CHECK(va_arg(args, void*) == nullptr);
        const int fd = va_arg(args, int);
        CHECK(va_arg(args, int) == 16);
        std::array<unsigned char, 16> pixels{};
        CHECK(::pread(fd, pixels.data(), pixels.size(), 0) == 16);
        CHECK(pixels == bgra);
        result = &pool;
    } else if (p == &pool && op == 0 && type == &buffer) {
        requests += "buffer ";
        CHECK(va_arg(args, void*) == nullptr);
        CHECK(va_arg(args, int) == 0); // offset
        CHECK(va_arg(args, int) == 2);
        CHECK(va_arg(args, int) == 2);
        CHECK(va_arg(args, int) == 8); // dense stride
        CHECK(va_arg(args, unsigned) == 0); // ARGB8888
        result = &buffer;
    } else if (p == &surface && op == 1) {
        requests += "attach ";
        CHECK(va_arg(args, Proxy*) == &buffer);
        CHECK(va_arg(args, int) == 0);
        CHECK(va_arg(args, int) == 0);
    } else if (p == &surface && op == 2) {
        requests += "damage ";
        CHECK(va_arg(args, int) == 0);
        CHECK(va_arg(args, int) == 0);
        CHECK(va_arg(args, int) == 2);
        CHECK(va_arg(args, int) == 2);
    } else if (p == &surface && op == 6) {
        requests += "commit ";
    } else {
        CHECK(false);
    }
    va_end(args);
    return result;
}
} // namespace

extern "C" void* __wrap_dlopen(const char* path, int) {
    return std::strcmp(path, "libwayland-client.so.0") == 0 ? &display : nullptr;
}
extern "C" int __wrap_dlclose(void*) { return 0; }
extern "C" void* __wrap_dlsym(void*, const char* name) {
#define SYMBOL(symbol, object) if (std::strcmp(name, #symbol) == 0) return reinterpret_cast<void*>(&object)
    SYMBOL(wl_display_connect, connect_display);
    SYMBOL(wl_display_disconnect, disconnect_display);
    SYMBOL(wl_display_dispatch_pending, dispatch);
    SYMBOL(wl_display_flush, flush);
    SYMBOL(wl_display_roundtrip, roundtrip);
    SYMBOL(wl_proxy_destroy, destroy);
    SYMBOL(wl_proxy_marshal_flags, marshal);
    SYMBOL(wl_proxy_add_listener, listen_registry);
    SYMBOL(wl_registry_interface, registry);
    SYMBOL(wl_compositor_interface, compositor);
    SYMBOL(wl_surface_interface, surface);
    SYMBOL(wl_shm_interface, shm);
    SYMBOL(wl_shm_pool_interface, pool);
    SYMBOL(wl_buffer_interface, buffer);
#undef SYMBOL
    return nullptr;
}

int main() {
    Presenter presenter;
    WindowOptions opts;
    opts.headless = false;
    opts.initial.width_px = opts.initial.height_px = 2;
    CHECK(::unsetenv("WAYLAND_DISPLAY") == 0);
    CHECK_OK(presenter.open(opts));
    CHECK(presenter.backend() == BackendKind::linux_shm);
    CHECK(!presenter.has_native_display());
    presenter.close();

    CHECK(::setenv("WAYLAND_DISPLAY", "fixture", 1) == 0);
    CHECK_OK(presenter.open(opts));
    CHECK(presenter.backend() == BackendKind::linux_wayland);
    CHECK(presenter.has_native_display());
    CHECK_OK(presenter.activate_initial(17));
    SurfaceDesc frame;
    frame.frame_number = 1;
    frame.width_px = frame.height_px = 2;
    frame.stride = 12;
    const unsigned char rgba[] = {
        1,2,3,255, 4,5,6,255, 99,99,99,99,
        7,8,9,255, 10,11,12,255
    };
    CHECK_OK(presenter.submit_surface(17, frame, rgba));
    CHECK(requests.empty());
    interface::FrameTick tick;
    CHECK_OK(presenter.tick_frame(tick));
    CHECK(polls == 1);
    CHECK(requests == "flush pool buffer attach damage commit flush ");

    // Input at the presenter boundary while the Wayland host is active.
    WindowEvent move;
    move.kind = interface::InputKind::pointer_move;
    move.x = 1.5f;
    move.y = 0.5f;
    CHECK_OK(presenter.inject_event(move));
    interface::Message msg;
    OwnerId target = 0;
    bool toggle = false;
    CHECK(presenter.pop_input(msg, target, toggle));
    CHECK(target == 17 && !toggle);
    CHECK(msg.kind == interface::MessageKind::input && msg.input.kind == move.kind);
    CHECK(msg.input.x == move.x && msg.input.y == move.y);
    CHECK(!presenter.pop_input(msg, target, toggle));
    presenter.close();
    CHECK(requests == "flush pool buffer attach damage commit flush disconnect ");
    return check::finish("window_wayland");
}
