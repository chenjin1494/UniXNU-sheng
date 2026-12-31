/* SPDX-License-Identifier: MIT
 * UniXNUTweakLoader.m - Stealth rootless tweak loader for UniXNU iPadOS 27.3.1 (24C101).
 * Loaded via DYLD_INSERT_LIBRARIES=<UNIXNU_JB_LOADER> by kern_exec.c when jb=1.
 * Scans <UNIXNU_JB_TWEAK_DIR> (fallback <UNIXNU_JB_TWEAK_ALT>) for *.dylib + *.plist
 * and dlopen()s tweaks whose Filter matches the current process.
 */
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <mach-o/dyld.h>
#import <stdatomic.h>
#import <stdlib.h>
#import <string.h>
#import <unistd.h>

#import "jb_paths.h"

static atomic_flag g_loader_ran = ATOMIC_FLAG_INIT;

static bool is_skipped_process(const char *exec_name) {
    if (!exec_name || !exec_name[0]) return true;
    static const char *const kSkip[] = {
        "launchd", "amfid", "trustd", "securityd", "dropbear", "unixnu-dropbear",
        "sshd", "dpkg", "dpkg-deb", "dpkg-query", "apt", "apt-get", "apt-cache",
        "sh", "dash", "bash", "zsh", "unixnu-sh", "reboot-fastboot",
        "uicache", "jb-uicache", "giveMeRoot", "ldid", "sudo", "su", "launchctl",
        "ReportCrash", "osanalyticshelper", "xpcproxy",
    };
    for (size_t i = 0; i < sizeof(kSkip) / sizeof(kSkip[0]); i++) {
        if (strcmp(exec_name, kSkip[i]) == 0) return true;
    }
    return false;
}

static bool filter_matches(NSDictionary *filter, NSString *bundleID, NSString *execName) {
    if (![filter isKindOfClass:[NSDictionary class]]) return false;

    NSArray *cfVer = filter[@"CoreFoundationVersion"];
    if ([cfVer isKindOfClass:[NSArray class]] && cfVer.count >= 1) {
        double minV = [cfVer[0] doubleValue];
        if (kCFCoreFoundationVersionNumber < minV) return false;
        if (cfVer.count >= 2) {
            double maxV = [cfVer[1] doubleValue];
            if (maxV > 0 && kCFCoreFoundationVersionNumber >= maxV) return false;
        }
    }

    NSString *mode = filter[@"Mode"];
    bool requireAll = ([mode isKindOfClass:[NSString class]] &&
                       [mode caseInsensitiveCompare:@"All"] == NSOrderedSame);

    bool hasCriteria = false;
    bool anyMatch = false;
    bool allMatch = true;

    NSArray *bundles = filter[@"Bundles"];
    if ([bundles isKindOfClass:[NSArray class]] && bundles.count > 0) {
        hasCriteria = true;
        bool matched = false;
        for (id item in bundles) {
            if (![item isKindOfClass:[NSString class]]) continue;
            NSString *b = (NSString *)item;
            if (bundleID && [b isEqualToString:bundleID]) {
                matched = true;
                break;
            }
            if ([b isEqualToString:@"com.apple.UIKit"] && NSClassFromString(@"UIApplication") != Nil) {
                matched = true;
                break;
            }
            if ([b isEqualToString:@"com.apple.Foundation"] || [b isEqualToString:@"com.apple.CoreFoundation"]) {
                matched = true;
                break;
            }
        }
        anyMatch = anyMatch || matched;
        allMatch = allMatch && matched;
    }

    NSArray *execs = filter[@"Executables"];
    if ([execs isKindOfClass:[NSArray class]] && execs.count > 0) {
        hasCriteria = true;
        bool matched = false;
        for (id item in execs) {
            if ([item isKindOfClass:[NSString class]] && execName && [(NSString *)item isEqualToString:execName]) {
                matched = true;
                break;
            }
        }
        anyMatch = anyMatch || matched;
        allMatch = allMatch && matched;
    }

    NSArray *classes = filter[@"Classes"];
    if ([classes isKindOfClass:[NSArray class]] && classes.count > 0) {
        hasCriteria = true;
        bool matched = false;
        for (id item in classes) {
            if ([item isKindOfClass:[NSString class]] && NSClassFromString((NSString *)item) != Nil) {
                matched = true;
                break;
            }
        }
        anyMatch = anyMatch || matched;
        allMatch = allMatch && matched;
    }

    if (!hasCriteria) return false;
    return requireAll ? allMatch : anyMatch;
}

__attribute__((constructor))
static void unixnu_tweak_loader_init(void) {
    if (atomic_flag_test_and_set(&g_loader_ran)) return;

    /* Safe mode escape hatches */
    if (access(UNIXNU_JB_SAFE_MODE, F_OK) == 0 ||
        access(UNIXNU_JB_EK_SAFEMODE, F_OK) == 0 ||
        getenv("_MSSafeMode") != NULL ||
        getenv("DISABLE_TWEAKS") != NULL) {
        return;
    }

    char pathBuf[4096];
    uint32_t pathSize = sizeof(pathBuf);
    if (_NSGetExecutablePath(pathBuf, &pathSize) != 0) return;
    const char *slash = strrchr(pathBuf, '/');
    const char *base = slash ? slash + 1 : pathBuf;
    if (is_skipped_process(base)) return;

    @autoreleasepool {
        NSString *execName = [NSString stringWithUTF8String:base];
        NSString *bundleID = [[NSBundle mainBundle] bundleIdentifier];
        NSFileManager *fm = [NSFileManager defaultManager];

        NSString *tweakDir = @UNIXNU_JB_TWEAK_DIR;
        BOOL isDir = NO;
        if (![fm fileExistsAtPath:tweakDir isDirectory:&isDir] || !isDir) {
            tweakDir = @UNIXNU_JB_TWEAK_ALT;
            if (![fm fileExistsAtPath:tweakDir isDirectory:&isDir] || !isDir) {
                return;
            }
        }

        NSArray<NSString *> *entries = [[fm contentsOfDirectoryAtPath:tweakDir error:nil]
            sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
        if (entries.count == 0) return;

        for (NSString *entry in entries) {
            if ([entry hasPrefix:@"."] || ![entry hasSuffix:@".dylib"]) continue;
            if ([entry isEqualToString:@"UniXNUTweakLoader.dylib"]) continue;

            NSString *dylibPath = [tweakDir stringByAppendingPathComponent:entry];
            NSString *plistPath = [[dylibPath stringByDeletingPathExtension] stringByAppendingPathExtension:@"plist"];
            NSDictionary *plist = [NSDictionary dictionaryWithContentsOfFile:plistPath];
            if (![plist isKindOfClass:[NSDictionary class]]) continue;

            NSDictionary *filter = plist[@"Filter"];
            if (!filter_matches(filter, bundleID, execName)) continue;

            dlopen([dylibPath fileSystemRepresentation], RTLD_LAZY | RTLD_GLOBAL);
        }
    }
}
