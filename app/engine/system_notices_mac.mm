#include "app/engine/system_notices.h"

#include "core/window/apple_wake.h"

#import <AppKit/AppKit.h>
#import <UserNotifications/UserNotifications.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <utility>

namespace {
std::mutex g_clicks_mutex;
std::vector<std::uint64_t> g_clicks;
std::atomic<bool> g_when_active{true};      // the latest notification's ui_flags.notification_when_active
bool g_asked = false;                       // the window's loop alone
}  // namespace

@interface NexusNoticeDelegate : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation NexusNoticeDelegate
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))completionHandler {
    (void)center;
    NSNumber* session = response.notification.request.content.userInfo[@"session"];
    if ([response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier] && [session isKindOfClass:[NSNumber class]]) {
        {
            const std::lock_guard<std::mutex> hold(g_clicks_mutex);
            g_clicks.push_back(session.unsignedLongLongValue);
        }
        dispatch_async(dispatch_get_main_queue(), ^{ nexus::core::window::post_wake(); });
    }
    completionHandler();
}

// Asked only while nexus is the active app: its window may be hidden, or on another tab. With notification_when_active off
// the centre keeps it in its list, with no banner and no sound. The sound itself is the content's.
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    (void)center;
    (void)notification;
    completionHandler(g_when_active.load() ? (UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList |
                                              UNNotificationPresentationOptionSound)
                                           : UNNotificationPresentationOptionList);
}
@end

namespace nexus::app::engine {

namespace {

NexusNoticeDelegate* g_delegate = nil;

UNUserNotificationCenter* centre() {
    if (NSBundle.mainBundle.bundleIdentifier == nil) return nil;    // the centre throws for one
    return UNUserNotificationCenter.currentNotificationCenter;
}

NSString* identifier_of(std::uint64_t session) {
    return [NSString stringWithFormat:@"nexus-session-%llu", static_cast<unsigned long long>(session)];
}

}  // namespace

void system_notices_start() {
    UNUserNotificationCenter* center = centre();
    if (center == nil) return;
    g_delegate = [NexusNoticeDelegate new];
    center.delegate = g_delegate;
}

void show_system_notice(const notice_channel::Notice& notice) {
    UNUserNotificationCenter* center = centre();
    if (center == nil) return;
    NSString* name = identifier_of(notice.session);
    if (notice.withdraw) {
        [center removeDeliveredNotificationsWithIdentifiers:@[name]];
        [center removePendingNotificationRequestsWithIdentifiers:@[name]];
        return;
    }
    g_when_active.store(notice.when_active);
    if (!std::exchange(g_asked, true)) {
        [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                              completionHandler:^(BOOL granted, NSError* error) {
            if (!granted)
                std::fprintf(stderr, "nexus: notifications are off for nexus (%s); turn them on in System Settings, "
                    "Notifications, Nexus, or set ui_flags.notifications to false\n",
                    error ? error.localizedDescription.UTF8String : "not allowed");
        }];
    }
    UNMutableNotificationContent* content = [UNMutableNotificationContent new];
    NSString* title = [NSString stringWithUTF8String:notice.title.c_str()];
    NSString* body = [NSString stringWithUTF8String:notice.body.c_str()];
    content.title = title != nil ? title : @"nexus";
    content.body = body != nil ? body : @"";
    content.sound = notice.sound ? UNNotificationSound.defaultSound : nil;
    content.threadIdentifier = name;
    content.userInfo = @{@"session" : @(notice.session)};
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:name content:content trigger:nil];
    [center addNotificationRequest:request withCompletionHandler:^(NSError* error) {
        if (error) std::fprintf(stderr, "nexus: a notification was not shown: %s\n", error.localizedDescription.UTF8String);
    }];
}

std::vector<std::uint64_t> take_notice_clicks() {
    const std::lock_guard<std::mutex> hold(g_clicks_mutex);
    return std::exchange(g_clicks, {});
}

}  // namespace nexus::app::engine
