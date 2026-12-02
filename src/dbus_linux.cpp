#include "dbus_linux.h"

#include <mutex>

#include <dlfcn.h>

namespace nexus {

namespace {

struct Loaded {
    SdBusApi api{};
    bool ok = false;
    std::string why;
};

template <typename F>
bool bind(void* library, const char* name, F* out, std::string* why) {
    *out = reinterpret_cast<F>(::dlsym(library, name));
    if (*out == nullptr && why->empty()) *why = std::string("libsystemd.so.0 has no ") + name;
    return *out != nullptr;
}

Loaded load() {
    Loaded l;
    void* library = ::dlopen("libsystemd.so.0", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        const char* error = ::dlerror();
        l.why = std::string("no D-Bus: libsystemd.so.0 could not be loaded (") + (error ? error : "unknown") + ")";
        return l;
    }
    SdBusApi& a = l.api;
    std::string* why = &l.why;
    const bool all[] = {bind(library, "sd_bus_open_user", &a.openUser, why),
        bind(library, "sd_bus_flush_close_unref", &a.flushCloseUnref, why),
        bind(library, "sd_bus_get_unique_name", &a.getUniqueName, why),
        bind(library, "sd_bus_request_name", &a.requestName, why),
        bind(library, "sd_bus_get_fd", &a.getFd, why),
        bind(library, "sd_bus_get_events", &a.getEvents, why),
        bind(library, "sd_bus_get_timeout", &a.getTimeout, why),
        bind(library, "sd_bus_process", &a.process, why),
        bind(library, "sd_bus_flush", &a.flush, why),
        bind(library, "sd_bus_message_new_method_call", &a.newMethodCall, why),
        bind(library, "sd_bus_call", &a.call, why),
        bind(library, "sd_bus_get_property_trivial", &a.getPropertyTrivial, why),
        bind(library, "sd_bus_match_signal", &a.matchSignal, why),
        bind(library, "sd_bus_add_object", &a.addObject, why),
        bind(library, "sd_bus_emit_signal", &a.emitSignal, why),
        bind(library, "sd_bus_reply_method_return", &a.replyMethodReturn, why),
        bind(library, "sd_bus_message_append", &a.append, why),
        bind(library, "sd_bus_message_read", &a.read, why),
        bind(library, "sd_bus_message_skip", &a.skip, why),
        bind(library, "sd_bus_message_enter_container", &a.enterContainer, why),
        bind(library, "sd_bus_message_exit_container", &a.exitContainer, why),
        bind(library, "sd_bus_message_peek_type", &a.peekType, why),
        bind(library, "sd_bus_message_get_member", &a.getMember, why),
        bind(library, "sd_bus_message_get_interface", &a.getInterface, why),
        bind(library, "sd_bus_message_get_sender", &a.getSender, why),
        bind(library, "sd_bus_message_is_method_call", &a.isMethodCall, why),
        bind(library, "sd_bus_message_unref", &a.messageUnref, why),
        bind(library, "sd_bus_slot_unref", &a.slotUnref, why),
        bind(library, "sd_bus_error_free", &a.errorFree, why)};
    l.ok = true;
    for (const bool one : all) l.ok = l.ok && one;
    // The library stays loaded for the life of the process, as its table does.
    return l;
}

} // namespace

const SdBusApi* sdBus(std::string* why) {
    static std::once_flag once;
    static Loaded loaded;
    std::call_once(once, [] { loaded = load(); });
    if (!loaded.ok) {
        if (why) *why = loaded.why;
        return nullptr;
    }
    return &loaded.api;
}

} // namespace nexus
