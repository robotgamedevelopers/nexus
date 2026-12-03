// The Linux window's D-Bus: systemd's sd-bus, loaded from libsystemd.so.0 at run time. Every systemd desktop has the
// library (GNOME, KDE, sway and Hyprland sessions start under systemd's user manager), so nexus needs no development
// package to build and no new library to link, and a desktop without it (no systemd) simply has no D-Bus here: each
// user of it falls back to what it did before. One table for the whole window, so that every part that talks to the
// desktop over D-Bus through sd-bus (the GlobalShortcuts portal, hotkey_portal.h) shares it. Notifications are the
// exception: desktop_notify.h speaks the few messages they need on a socket of its own, which needs no libsystemd.
//
// The declarations are sd-bus's own (systemd's sd-bus.h, a stable ABI since libsystemd.so.0), only those the window
// uses. sd-bus objects belong to the thread that made them: each user keeps its bus on one thread.

#pragma once

#include <cstdint>
#include <string>

namespace nexus {

struct SdBus;
struct SdBusMessage;
struct SdBusSlot;

// sd_bus_error.
struct SdBusError {
    const char* name = nullptr;
    const char* message = nullptr;
    int needFree = 0;
};

using SdBusHandler = int (*)(SdBusMessage* m, void* userdata, SdBusError* error);

struct SdBusApi {
    int (*openUser)(SdBus** bus);
    SdBus* (*flushCloseUnref)(SdBus* bus);
    int (*getUniqueName)(SdBus* bus, const char** name);
    int (*requestName)(SdBus* bus, const char* name, std::uint64_t flags);
    int (*getFd)(SdBus* bus);
    int (*getEvents)(SdBus* bus);
    int (*getTimeout)(SdBus* bus, std::uint64_t* usec);
    int (*process)(SdBus* bus, SdBusMessage** r);
    int (*flush)(SdBus* bus);
    int (*newMethodCall)(SdBus* bus, SdBusMessage** m, const char* destination, const char* path,
        const char* interface, const char* member);
    int (*call)(SdBus* bus, SdBusMessage* m, std::uint64_t usec, SdBusError* error, SdBusMessage** reply);
    int (*getPropertyTrivial)(SdBus* bus, const char* destination, const char* path, const char* interface,
        const char* member, SdBusError* error, char type, void* ptr);
    int (*matchSignal)(SdBus* bus, SdBusSlot** slot, const char* sender, const char* path, const char* interface,
        const char* member, SdBusHandler callback, void* userdata);
    int (*addObject)(SdBus* bus, SdBusSlot** slot, const char* path, SdBusHandler callback, void* userdata);
    int (*emitSignal)(SdBus* bus, const char* path, const char* interface, const char* member, const char* types, ...);
    int (*replyMethodReturn)(SdBusMessage* call, const char* types, ...);
    int (*append)(SdBusMessage* m, const char* types, ...);
    int (*read)(SdBusMessage* m, const char* types, ...);
    int (*skip)(SdBusMessage* m, const char* types);
    int (*enterContainer)(SdBusMessage* m, char type, const char* contents);
    int (*exitContainer)(SdBusMessage* m);
    int (*peekType)(SdBusMessage* m, char* type, const char** contents);
    const char* (*getMember)(SdBusMessage* m);
    const char* (*getInterface)(SdBusMessage* m);
    const char* (*getSender)(SdBusMessage* m);
    int (*isMethodCall)(SdBusMessage* m, const char* interface, const char* member);
    SdBusMessage* (*messageUnref)(SdBusMessage* m);
    SdBusSlot* (*slotUnref)(SdBusSlot* slot);
    void (*errorFree)(SdBusError* e);
};

// The table, loaded on the first call; null, with why, when libsystemd.so.0 or one of its functions is missing.
const SdBusApi* sdBus(std::string* why);

} // namespace nexus
