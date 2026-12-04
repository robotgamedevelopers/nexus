// The window's system part on iOS and iPadOS (platform.h). An app there has no terminal and no overlay: its error lines
// stay on stderr (the device's console, and the simulator's spawn), and a scene's window fills the scene by the system's
// own sizing, so there is nothing to cover.
#include "idiom.h"
#include "platform.h"

#include <cstdio>

#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#import <UserNotifications/UserNotifications.h>

#include <atomic>
#include <mutex>

namespace nexus {

std::string startErrorLog(const std::string&) {
    return {};
}

void showLaunchError(const std::string&) {}

bool coverScreen(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_UiView || surface.handle == nullptr)
        return false;
    UIView* view = (__bridge UIView*)surface.handle;
    return view.window != nil;
}

void mixSoundsWithOthers() {
    NSError* error = nil;
    if (![[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryAmbient error:&error])
        std::fprintf(stderr, "nexus: ui audio: the audio session would not mix with other apps (%s); a sound may pause "
            "what another app plays\n", error.localizedDescription.UTF8String);
}

bool regularWidth(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_UiView || surface.handle == nullptr)
        return false;
    UIView* view = (__bridge UIView*)surface.handle;
    return view.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassRegular;
}

void releaseFirstResponder(const PrSurface& surface) {
    if (surface.kind != PrSurfaceKind_UiView || surface.handle == nullptr)
        return;
    UIView* view = (__bridge UIView*)surface.handle;
    if (view.isFirstResponder)
        [view resignFirstResponder];
}

std::string deviceIdiom() {
    switch (UIDevice.currentDevice.userInterfaceIdiom) {
        case UIUserInterfaceIdiomPhone: return "phone";
        case UIUserInterfaceIdiomPad: return "pad";
        default: return "desktop";
    }
}

} // namespace nexus

// ---- System notifications (platform.h) ----

namespace {
std::mutex gNotifyMutex;
std::vector<std::uint64_t> gNotifyClicks;
std::function<void()> gNotifyWake;
bool gNotifyAsked = false;
std::atomic<bool> gNotifyWhenActive{true};     // the latest post's ui_flags.notification_when_active
}

@interface NexusNotificationDelegate : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation NexusNotificationDelegate
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))completionHandler {
    (void)center;
    NSNumber* session = response.notification.request.content.userInfo[@"session"];
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> hold(gNotifyMutex);
        if ([session isKindOfClass:[NSNumber class]]) gNotifyClicks.push_back(session.unsignedLongLongValue);
        wake = gNotifyWake;
    }
    if (wake) wake();
    completionHandler();
}

// Shown even while nexus is the active app: its window may be hidden, or on another tab (ui_flags
// notification_when_active, on by default; off, the centre keeps it in its list without a banner or a sound).
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    (void)center;
    (void)notification;
    completionHandler(gNotifyWhenActive.load() ? (UNNotificationPresentationOptionBanner |
                          UNNotificationPresentationOptionList | UNNotificationPresentationOptionSound)
                      : UNNotificationPresentationOptionList);
}
@end

namespace nexus {

namespace {
NexusNotificationDelegate* gNotifyDelegate = nil;

UNUserNotificationCenter* notificationCenter() {
    // The centre refuses a process with no bundle (it throws): a test binary has none.
    if (NSBundle.mainBundle.bundleIdentifier == nil) return nil;
    return UNUserNotificationCenter.currentNotificationCenter;
}

NSString* identifierOf(std::uint64_t session) {
    return [NSString stringWithFormat:@"nexus-session-%llu", static_cast<unsigned long long>(session)];
}
}

void notificationsStart(std::function<void()> wake) {
    {
        std::lock_guard<std::mutex> hold(gNotifyMutex);
        gNotifyWake = std::move(wake);
    }
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    gNotifyDelegate = [NexusNotificationDelegate new];
    center.delegate = gNotifyDelegate;
}

void postNotification(std::uint64_t session, const std::string& title, const std::string& body, bool sound,
                      bool whenActive, bool /*active*/) {
    // As on macOS, the centre knows whether the app is active (the delegate's willPresent), so `active` is not read.
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    gNotifyWhenActive.store(whenActive);
    if (!gNotifyAsked) {
        gNotifyAsked = true;
        [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                              completionHandler:^(BOOL granted, NSError* error) {
            if (!granted)
                std::fprintf(stderr, "nexus: notifications are off for nexus (%s); turn them on in Settings, "
                    "Notifications, nexus, or set ui_flags.notifications to false\n",
                    error ? error.localizedDescription.UTF8String : "not allowed");
        }];
    }
    UNMutableNotificationContent* content = [UNMutableNotificationContent new];
    NSString* titleText = [NSString stringWithUTF8String:title.c_str()];
    NSString* bodyText = [NSString stringWithUTF8String:body.c_str()];
    content.title = titleText != nil ? titleText : @"nexus";
    content.body = bodyText != nil ? bodyText : @"";
    content.sound = sound ? UNNotificationSound.defaultSound : nil;
    content.threadIdentifier = identifierOf(session);
    content.userInfo = @{@"session": @(session)};
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:identifierOf(session) content:content
                                                                          trigger:nil];
    [center addNotificationRequest:request withCompletionHandler:^(NSError* error) {
        if (error) std::fprintf(stderr, "nexus: a notification was not shown: %s\n", error.localizedDescription.UTF8String);
    }];
}

void withdrawNotification(std::uint64_t session) {
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    [center removeDeliveredNotificationsWithIdentifiers:@[identifierOf(session)]];
    [center removePendingNotificationRequestsWithIdentifiers:@[identifierOf(session)]];
}

std::vector<std::uint64_t> takeNotificationClicks() {
    std::lock_guard<std::mutex> hold(gNotifyMutex);
    return std::exchange(gNotifyClicks, {});
}

} // namespace nexus
