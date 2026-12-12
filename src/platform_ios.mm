// The window's system part on iOS and iPadOS (platform.h). An app there has no terminal and no overlay: its error lines
// stay on stderr (the device's console, and the simulator's spawn), and a scene's window fills the scene by the system's
// own sizing, so there is nothing to cover.
#include "idiom.h"
#include "platform.h"

#include <cstdio>

#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#import <UserNotifications/UserNotifications.h>

#include "ios_notifications.h"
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
nexus::IosNotifications gNotifications;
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
    const bool active = [notification.request.content.userInfo[@"whenActive"] boolValue];
    completionHandler(active ? (UNNotificationPresentationOptionBanner |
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

static void deliverNotification(std::uint64_t session, const IosNotifications::Notice& notice) {
    UNUserNotificationCenter* center = notificationCenter();
    UNMutableNotificationContent* content = [UNMutableNotificationContent new];
    NSString* titleText = [NSString stringWithUTF8String:notice.title.c_str()];
    content.title = titleText != nil ? titleText : @"nexus";
    content.sound = notice.sound ? UNNotificationSound.defaultSound : nil;
    content.threadIdentifier = identifierOf(session);
    content.userInfo = @{@"session": @(session), @"whenActive": @(notice.whenActive)};
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:identifierOf(session) content:content
                                                                          trigger:nil];
    [center addNotificationRequest:request withCompletionHandler:^(NSError* error) {
        if (error) std::fprintf(stderr, "nexus: a notification was not shown: %s\n", error.localizedDescription.UTF8String);
    }];
}

void postNotification(std::uint64_t session, const std::string& title, const std::string& /*body*/, bool sound,
                      bool whenActive, bool /*active*/) {
    UNUserNotificationCenter* center = notificationCenter();
    if (center == nil) return;
    const auto check = gNotifications.post(session, {title, sound, whenActive});
    if (check == IosNotifications::Check::pending) return;
    if (check == IosNotifications::Check::request) {
        [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                              completionHandler:^(BOOL granted, NSError* error) {
            if (!granted || error)
                std::fprintf(stderr, "nexus: notifications unavailable. Check Settings > Notifications > nexus.\n");
            dispatch_async(dispatch_get_main_queue(), ^{
                gNotifications.complete(granted && !error, deliverNotification);
            });
        }];
        return;
    }
    // Honour changes in Settings without asking a second time.
    [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings* settings) {
        const auto status = settings.authorizationStatus;
        const bool allowed = status == UNAuthorizationStatusAuthorized ||
            status == UNAuthorizationStatusProvisional || status == UNAuthorizationStatusEphemeral;
        dispatch_async(dispatch_get_main_queue(), ^{
            gNotifications.complete(allowed, deliverNotification);
        });
    }];
}

void withdrawNotification(std::uint64_t session) {
    gNotifications.withdraw(session);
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
