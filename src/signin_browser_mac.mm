// The browsers this Mac has, for signin_browser.h: Launch Services through NSWorkspace, which reads the system's own
// records of installed apps and of the default for https, and asks for no permission (no Apple Events, no other app's
// data, no folder walked).

#include "signin_browser.h"

#import <AppKit/AppKit.h>

namespace nexus {

namespace {

void add(std::vector<BrowserCandidate>& found, NSURL* app) {
    if (app == nil || !app.fileURL) return;
    NSBundle* bundle = [NSBundle bundleWithURL:app];
    NSString* id = bundle.bundleIdentifier;
    if (id == nil) return;
    BrowserCandidate c{id.UTF8String, app.path.UTF8String};
    for (const auto& seen : found) {
        if (seen.id == c.id) return;
    }
    found.push_back(std::move(c));
}

} // namespace

std::vector<BrowserCandidate> systemBrowserCandidates() {
    std::vector<BrowserCandidate> found;
    @autoreleasepool {
        NSWorkspace* workspace = NSWorkspace.sharedWorkspace;
        add(found, [workspace URLForApplicationToOpenURL:[NSURL URLWithString:@"https://claude.ai/"]]);
        for (NSString* id in @[ @"com.google.Chrome", @"com.microsoft.edgemac", @"com.brave.Browser",
                                @"org.chromium.Chromium", @"com.vivaldi.Vivaldi", @"org.mozilla.firefox" ]) {
            add(found, [workspace URLForApplicationWithBundleIdentifier:id]);
        }
    }
    return found;
}

} // namespace nexus
