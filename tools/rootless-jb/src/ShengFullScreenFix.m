/* SPDX-License-Identifier: MIT
 * ShengFullScreenFix.m - Disable iPad Classic Mode 4:3 letterboxing for native iPad apps
 * on Xiaomi Pad 6S Pro 12.4 (sheng, 3048x2032 3:2 native display).
 *
 * Adapted from sheng-patches-refactor-20261224/07-userspace-jb-and-config/src/ShengFullScreenFix.m
 * for stealth rootless JB on iPadOS 27.3.1 (24C101) with UniXNU-uke native display-rotation=270.
 * Loaded ONLY into com.apple.springboard via UniXNUTweakLoader.dylib; zero file logging.
 */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <objc/message.h>

static BOOL info_supports_ipad(id info) {
    if (!info) return NO;
    SEL dfSel = sel_registerName("deviceFamilies");
    if ([info respondsToSelector:dfSel]) {
        id fams = ((id (*)(id, SEL))objc_msgSend)(info, dfSel);
        if ([fams isKindOfClass:[NSArray class]]) {
            for (id n in (NSArray *)fams) {
                if ([n isKindOfClass:[NSNumber class]] && [(NSNumber *)n integerValue] == 2) {
                    return YES;
                }
            }
            return NO;
        }
    }
    return NO;
}

static BOOL app_supports_ipad(id app) {
    if (!app) return NO;
    SEL infoSel = sel_registerName("info");
    if ([app respondsToSelector:infoSel]) {
        id info = ((id (*)(id, SEL))objc_msgSend)(app, infoSel);
        return info_supports_ipad(info);
    }
    return NO;
}

static int swizzle_inst(const char *clsName, const char *selName, IMP newImp, IMP *outOrig) {
    Class c = objc_getClass(clsName);
    if (!c) return 0;
    SEL s = sel_registerName(selName);
    Method m = class_getInstanceMethod(clsName ? c : Nil, s);
    if (!m) return 0;
    IMP orig = method_getImplementation(m);
    if (orig == newImp) return 0;
    *outOrig = orig;
    method_setImplementation(m, newImp);
    return 1;
}

static IMP orig_info_disablesClassicMode = NULL;
static BOOL hook_info_disablesClassicMode(id self, SEL _cmd) {
    if (info_supports_ipad(self)) return YES;
    return orig_info_disablesClassicMode ? ((BOOL (*)(id, SEL))orig_info_disablesClassicMode)(self, _cmd) : NO;
}

static IMP orig_app_isClassic = NULL;
static BOOL hook_app_isClassic(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return NO;
    return orig_app_isClassic ? ((BOOL (*)(id, SEL))orig_app_isClassic)(self, _cmd) : NO;
}

static IMP orig_app_classicMode = NULL;
static long hook_app_classicMode(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return 0;
    return orig_app_classicMode ? ((long (*)(id, SEL))orig_app_classicMode)(self, _cmd) : 0;
}

static IMP orig_app_defaultClassicMode = NULL;
static long hook_app_defaultClassicMode(id self, SEL _cmd) {
    if (app_supports_ipad(self)) return 0;
    return orig_app_defaultClassicMode ? ((long (*)(id, SEL))orig_app_defaultClassicMode)(self, _cmd) : 0;
}

__attribute__((constructor))
static void sheng_fullscreen_fix_init(void) {
    @autoreleasepool {
        NSString *bid = [[NSBundle mainBundle] bundleIdentifier];
        if (![bid isEqualToString:@"com.apple.springboard"]) return;
        int n = 0;
        n += swizzle_inst("SBApplicationInfo", "disablesClassicMode", (IMP)hook_info_disablesClassicMode, &orig_info_disablesClassicMode);
        n += swizzle_inst("SBApplication", "isClassic", (IMP)hook_app_isClassic, &orig_app_isClassic);
        n += swizzle_inst("SBApplication", "_classicMode", (IMP)hook_app_classicMode, &orig_app_classicMode);
        n += swizzle_inst("SBApplication", "_defaultClassicMode", (IMP)hook_app_defaultClassicMode, &orig_app_defaultClassicMode);
        (void)n;
    }
}
