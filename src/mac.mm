#include "platform.h"
#import <AppKit/AppKit.h>
namespace platform {
bool browse(const std::string& url) {
    @autoreleasepool {
        return [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@(url.c_str())]];
    }
}
void notify(const std::string& message) {
    @autoreleasepool {
        if (![NSThread isMainThread])
            return;
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"Last.fm Scrobbler 2";
        alert.informativeText = @(message.c_str());
        [alert runModal];
        [alert release];
    }
}
} // namespace platform
