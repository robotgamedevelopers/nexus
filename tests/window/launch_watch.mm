// Launch shows nothing (AGENTS.md, "Launch and the overlay": "At launch and relaunch nothing shows: no window, no
// single frame, and no change of focus"; the owner 2026-11-10: "I want nothing visible no change, no input focus change
// ... until the hotkey"; and the toggle's zoom and fade never runs at launch, Glenn 2026-12-04). Starts the real nexus,
// as its login item does (no argument), with HOME at a fixture home whose client profile binds the overlay to a key
// nobody presses and silences its startup sound, so the test touches nothing of a desktop it runs on. Then for
// SECONDS reads the window server's record of every window of that process every 5 ms (CGWindowListCopyWindowInfo,
// which asks no permission) and fails if one is ever on the screen, or if nexus becomes the frontmost app. It also fails
// if nexus has not made its overlay window by the end (hidden), or has exited: a launch that made nothing proves
// nothing.
//
//   nexus_launch_watch <nexus executable> <home> <seconds>

#import <AppKit/AppKit.h>
#include "display_guard.h"
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

extern char** environ;

int main(int argc, char** argv) {
    if (const int refused = nexus_test::refuseWithoutTestDisplay("nexus_launch_watch")) return refused;
    @autoreleasepool {
        if (argc != 4) {
            std::fprintf(stderr, "usage: nexus_launch_watch <nexus executable> <home> <seconds>\n");
            return 2;
        }
        const double seconds = std::atof(argv[3]);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
        std::vector<std::string> env;
        for (char** e = environ; *e != nullptr; ++e)
            if (std::strncmp(*e, "HOME=", 5) != 0) env.emplace_back(*e);
        env.push_back(std::string("HOME=") + argv[2]);
        std::vector<char*> envp;
        for (auto& e : env) envp.push_back(e.data());
        envp.push_back(nullptr);
        char* args[] = {argv[1], nullptr};
        pid_t pid = 0;
        if (posix_spawn(&pid, argv[1], nullptr, nullptr, args, envp.data()) != 0) {
            std::fprintf(stderr, "nexus_launch_watch: could not start %s\n", argv[1]);
            return 1;
        }
        int shown = 0, frontmost = 0, overlays = 0;
        const NSDate* until = [NSDate dateWithTimeIntervalSinceNow:seconds];
        while ([until timeIntervalSinceNow] > 0) {
            CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID);
            int found = 0;
            for (NSDictionary* d in (__bridge NSArray*)list) {
                if ([d[(id)kCGWindowOwnerPID] intValue] != pid) continue;
                CGRect b{};
                CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)d[(id)kCGWindowBounds], &b);
                if (b.size.width >= 400) ++found;
                if ([d[(id)kCGWindowIsOnscreen] boolValue] && [d[(id)kCGWindowAlpha] doubleValue] > 0) {
                    if (shown++ == 0)
                        std::fprintf(stderr, "FAIL: nexus put a window on the screen at launch: %.0fx%.0f at %.0f,%.0f\n",
                            b.size.width, b.size.height, b.origin.x, b.origin.y);
                }
            }
            CFRelease(list);
            overlays = found > overlays ? found : overlays;
            const pid_t now = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
            if (now == pid && frontmost++ == 0) std::fprintf(stderr, "FAIL: nexus took the front at launch\n");
            [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
        }
        int status = 0;
        const bool exited = waitpid(pid, &status, WNOHANG) == pid;
        if (!exited) {
            kill(pid, SIGTERM);
            waitpid(pid, &status, 0);
        }
        if (exited) std::fprintf(stderr, "FAIL: nexus exited during the launch (status %d)\n", status);
        if (overlays == 0) std::fprintf(stderr, "FAIL: nexus made no overlay window in %.1f s\n", seconds);
        if (shown != 0 || frontmost != 0 || exited || overlays == 0) return 1;
        std::printf("nexus_launch_watch: nexus made its overlay hidden and showed nothing for %.1f s; the front stayed "
            "with pid %d\n", seconds, int(front));
        return 0;
    }
}
