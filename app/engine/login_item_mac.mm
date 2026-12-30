#include "app/engine/login_item.h"

#import <Foundation/Foundation.h>

#include <filesystem>

namespace nexus::app::engine {

bool login_item_runs(const std::string& plist, const std::string& program) {
    @autoreleasepool {
        NSString* path = [NSString stringWithUTF8String:plist.c_str()];
        NSDictionary* item = path == nil ? nil : [NSDictionary dictionaryWithContentsOfFile:path];
        id again = item[@"KeepAlive"], words = item[@"ProgramArguments"];
        if (![again isKindOfClass:NSDictionary.class] || ![((NSDictionary*)again)[@"SuccessfulExit"] isEqual:@NO]) return false;
        if (![words isKindOfClass:NSArray.class] || ((NSArray*)words).count != 1) return false;
        id first = ((NSArray*)words)[0];
        if (![first isKindOfClass:NSString.class] || ((NSString*)first).length == 0) return false;
        std::error_code error;  // the same file: a disk that knows nexus.app as Nexus.app is right
        return std::filesystem::equivalent(((NSString*)first).fileSystemRepresentation, program, error) && !error;
    }
}

}  // namespace nexus::app::engine
