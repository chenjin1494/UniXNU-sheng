/* SPDX-License-Identifier: MIT
 * ShengLandscapeLayout.m - Native-landscape Home Screen layout tweak for sheng (3048x2032, rot0).
 *
 * Scope:
 *   Loaded ONLY into com.apple.springboard via UniXNUTweakLoader.dylib.
 *   Does NOT rotate any UIWindow, UIWindowScene, FBSDisplay, or CALayer.
 *
 * Why needed alongside board.toml text_fixups (dyld_shared_cache_arm64e.11/.17):
 *   Even with libMobileGestalt reporting native landscape (3048x2032) and SpringBoardHome's
 *   unmatched iPad screenType fallback changed from J310 (0x68) to J720 (0x74, iPad Pro 13"),
 *   SpringBoard still reports rot0 as UIInterfaceOrientationPortrait (1) without screen rotation.
 *   Without this tweak, SBRootFolderView/SBIconListView lay out the J720 portrait grid (1032x1376,
 *   centered at y=-180) on the 1524x1016 landscape panel.
 *
 *   Setting SBRootFolderView and SBIconLocationRoot SBIconListView orientation/layoutOrientation
 *   to UIInterfaceOrientationLandscapeRight (3) switches the Home Screen grid to native 6x4
 *   landscape (1376x1032 centered at x=74, y=-8) while leaving SBIconLocationFloatingDock
 *   horizontal (orientation=1) and leaving all windows/scenes unrotated (identity transform).
 */
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <stdio.h>

static BOOL swizzle_inst(const char *clsName, const char *selName, IMP newImp, IMP *origOut) {
    Class c = objc_getClass(clsName);
    if (!c) return NO;
    SEL s = sel_registerName(selName);
    Method m = class_getInstanceMethod(c, s);
    if (!m) return NO;
    IMP orig = method_getImplementation(m);
    if (orig == newImp) return NO;
    if (origOut) *origOut = orig;
    method_setImplementation(m, newImp);
    return YES;
}

static BOOL is_root_list(id lv) {
    if (!lv) return NO;
    SEL locSel = sel_registerName("iconLocation");
    if (![lv respondsToSelector:locSel]) return NO;
    NSString *loc = ((id (*)(id, SEL))objc_msgSend)(lv, locSel);
    return [loc isKindOfClass:[NSString class]] && [loc isEqualToString:@"SBIconLocationRoot"];
}

/* Fallback if running without the dyld_shared_cache_arm64e.17 +0x6985578 text_fixup. */
static IMP orig_prov_init = NULL;
static id hook_prov_init(id self, SEL _cmd, NSUInteger screenType) {
    if (screenType == 0x68) {
        screenType = 0x74; /* J310 (744x1133) -> J720 (iPad Pro 13") */
    }
    return orig_prov_init ? ((id (*)(id, SEL, NSUInteger))orig_prov_init)(self, _cmd, screenType) : nil;
}

/* Switch ONLY SBIconLocationRoot SBIconListView + SBRootFolderView to landscape layout (3).
 * Do NOT touch SBIconLocationFloatingDock (orientation=1 is horizontal on the floating dock). */
static IMP orig_lv_orient = NULL;
static NSInteger hook_lv_orient(id self, SEL _cmd) {
    NSInteger r = orig_lv_orient ? ((NSInteger (*)(id, SEL))orig_lv_orient)(self, _cmd) : 1;
    return (r == 1 && is_root_list(self)) ? 3 : r;
}

static IMP orig_lv_layout_orient = NULL;
static NSInteger hook_lv_layout_orient(id self, SEL _cmd) {
    NSInteger r = orig_lv_layout_orient ? ((NSInteger (*)(id, SEL))orig_lv_layout_orient)(self, _cmd) : 1;
    return (r == 1 && is_root_list(self)) ? 3 : r;
}

static IMP orig_lv_set_orient = NULL;
static void hook_lv_set_orient(id self, SEL _cmd, NSInteger o) {
    if (o == 1 && is_root_list(self)) o = 3;
    if (orig_lv_set_orient) ((void (*)(id, SEL, NSInteger))orig_lv_set_orient)(self, _cmd, o);
}

static IMP orig_rfv_orient = NULL;
static NSInteger hook_rfv_orient(id self, SEL _cmd) {
    NSInteger r = orig_rfv_orient ? ((NSInteger (*)(id, SEL))orig_rfv_orient)(self, _cmd) : 1;
    return (r == 1) ? 3 : r;
}

static IMP orig_rfv_set_orient = NULL;
static void hook_rfv_set_orient(id self, SEL _cmd, NSInteger o) {
    if (o == 1) o = 3;
    if (orig_rfv_set_orient) ((void (*)(id, SEL, NSInteger))orig_rfv_set_orient)(self, _cmd, o);
}

__attribute__((constructor))
static void sheng_landscape_layout_init(void) {
    @autoreleasepool {
        NSString *bid = [[NSBundle mainBundle] bundleIdentifier];
        if (![bid isEqualToString:@"com.apple.springboard"]) return;
        swizzle_inst("SBHDefaultIconListLayoutProvider", "initWithScreenType:", (IMP)hook_prov_init, &orig_prov_init);
        swizzle_inst("SBIconListView", "orientation", (IMP)hook_lv_orient, &orig_lv_orient);
        swizzle_inst("SBIconListView", "layoutOrientation", (IMP)hook_lv_layout_orient, &orig_lv_layout_orient);
        swizzle_inst("SBIconListView", "setOrientation:", (IMP)hook_lv_set_orient, &orig_lv_set_orient);
        swizzle_inst("SBRootFolderView", "orientation", (IMP)hook_rfv_orient, &orig_rfv_orient);
        swizzle_inst("SBRootFolderView", "setOrientation:", (IMP)hook_rfv_set_orient, &orig_rfv_set_orient);
    }
}
