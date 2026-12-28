/* SPDX-License-Identifier: MIT
 * ShengOrientationFix.m - Lock-screen orientation persistence (FIX-16) and live 4-way
 * hardware IMU auto-rotation engine for Xiaomi Pad 6S Pro 12.4 (sheng, iPadOS 27.3.1 / 24C101).
 *
 * Scope & Stealth:
 *   - Loaded ONLY into com.apple.springboard via UniXNUTweakLoader.dylib.
 *   - Zero file logging, zero /var/jb references, zero private framework linkage.
 *   - Default upright natural landscape enum under ADT display-rotation=270 is 3
 *     (UIInterfaceOrientationLandscapeRight == 3, UIDeviceOrientationLandscapeLeft == 3).
 *
 * Architecture:
 *   1. Lock-screen / CoverSheet persistence (sensorless + IMU):
 *      - Hooks _bootOrientation (SpringBoard & SBTraitsEmbeddedDisplayPipelineManager),
 *        _orientationInputsForDeviceOrientation:, SBTraitsInputsAllUnknownOrientationValidator
 *        validateInputs:withContext:, _noteCoverSheetWillPresent, and SBOrientationLockManager
 *        lock:/unlock.
 *      - Distinguishes real 1..4 hardware orientations, FaceUp/FaceDown (5/6), and Unknown (0).
 *      - Respects Control Center Rotation Lock (all 4 orientations) and prevents temporary
 *        portrait-only foreground apps from poisoning Lock/Home Screen orientation when unlocked.
 *   2. Live 4-way hardware auto-rotation (auto-activates when kernel exposes kern.unixnu_imu):
 *      - Polls sysctlbyname("kern.unixnu_imu") every 200 ms on the main queue while display
 *        backlight is ON; automatically suspends via backlightController:didTransitionToBacklightState:source:
 *        when backlight turns OFF (zero sleep wakeups).
 *      - If kern.unixnu_imu returns ENOENT (pre-IMU kernel), permanently cancels the timer
 *        after the first probe (zero CPU overhead, 100% FIX-16 lock-screen behavior intact).
 *      - Processes raw mm/s^2 gravity via pure-integer sheng_orient_math.h (0.7g..1.3g gate,
 *        flat-zone filter, 1.6x cross-axis hysteresis, 300 ms debounce) and delivers transitions
 *        to SBFDevicePoseProvider -accelerometer:didChangeDeviceOrientation: (with fallback to
 *        _updateDeviceOrientationAnimated:forReason:), flowing natively through TraitsArbiter,
 *        Control Center Rotation Lock, smooth animation, backboardd, and FIX-14 touch mapping.
 */
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <errno.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <stdatomic.h>
#import <sys/sysctl.h>
#import <time.h>

#import "sheng_orient_math.h"

/* Verified upright horizontal landscape enum on sheng (display-rotation=270, 24C101). */
static const NSInteger kShengDefaultOrientation = SHENG_ORIENT_LANDSCAPE_UPRIGHT;

/* Atomic orientation state shared across hooks. */
static _Atomic(NSInteger) gLastNonFlatOrientation = SHENG_ORIENT_LANDSCAPE_UPRIGHT;
static _Atomic(BOOL)      gImuHasLiveSample       = NO;
static _Atomic(NSInteger) gImuPhysicalOrientation = SHENG_ORIENT_LANDSCAPE_UPRIGHT;
static _Atomic(BOOL)      gImuUnavailable         = NO;

/* Main-queue-only live IMU polling & pipeline manager state. */
static __weak id               gPipelineManager     = nil;
static dispatch_source_t       gImuTimer            = nil;
static BOOL                    gImuTimerRunning     = NO;
static BOOL                    gBacklightOn         = YES;
static BOOL                    gOrientFilterInited  = NO;
static sheng_orient_filter_t   gOrientFilter;
static uint32_t                gIdleDisabledTicks   = 0;

/* Minimal protocol declarations for ARC-safe runtime messaging without private framework linkage. */
@protocol ShengTRADeviceOrientationInputsProto <NSObject>
- (instancetype)initWithCurrentDeviceOrientation:(NSInteger)current
                        nonFlatDeviceOrientation:(NSInteger)nonFlat;
- (NSInteger)currentDeviceOrientation;
- (NSInteger)nonFlatDeviceOrientation;
@end

@protocol ShengTRAArbitrationInputsProto <NSObject>
- (instancetype)initWithInterfaceIdiomInputs:(id)idiom
                    userInterfaceStyleInputs:(id)style
                     deviceOrientationInputs:(id)deviceOrientation
                              keyboardInputs:(id)keyboard
                   ambientPresentationInputs:(id)ambient;
- (id)interfaceIdiomInputs;
- (id)userInterfaceStyleInputs;
- (id)deviceOrientationInputs;
- (id)keyboardInputs;
- (id)ambientPresentationInputs;
@end

static inline BOOL is_non_flat(NSInteger o) {
    return o >= SHENG_ORIENT_PORTRAIT && o <= SHENG_ORIENT_LANDSCAPE_INVERTED;
}

static inline BOOL is_flat(NSInteger o) {
    return o == SHENG_ORIENT_FACE_UP || o == SHENG_ORIENT_FACE_DOWN;
}

static inline BOOL is_landscape(NSInteger o) {
    return o == SHENG_ORIENT_LANDSCAPE_UPRIGHT || o == SHENG_ORIENT_LANDSCAPE_INVERTED;
}

static inline NSInteger load_last_non_flat(void) {
    NSInteger v = atomic_load_explicit(&gLastNonFlatOrientation, memory_order_relaxed);
    return is_non_flat(v) ? v : kShengDefaultOrientation;
}

static inline void store_last_non_flat(NSInteger o) {
    if (is_non_flat(o)) {
        atomic_store_explicit(&gLastNonFlatOrientation, o, memory_order_relaxed);
    }
}

/* Query SBOrientationLockManager defensively with per-thread re-entrancy guard. */
static NSInteger query_user_locked_orientation(void) {
    static _Thread_local BOOL tInLockQuery = NO;
    if (tInLockQuery) return 0;
    tInLockQuery = YES;

    NSInteger result = 0;
    Class cls = objc_getClass("SBOrientationLockManager");
    if (cls) {
        SEL sharedSel = sel_registerName("sharedInstance");
        if ([(id)cls respondsToSelector:sharedSel]) {
            id mgr = ((id (*)(id, SEL))objc_msgSend)((id)cls, sharedSel);
            if (mgr) {
                SEL lockedSel = sel_registerName("isUserLocked");
                SEL orientSel = sel_registerName("userLockOrientation");
                if ([mgr respondsToSelector:lockedSel] && [mgr respondsToSelector:orientSel]) {
                    BOOL locked = ((BOOL (*)(id, SEL))objc_msgSend)(mgr, lockedSel);
                    if (locked) {
                        NSInteger o = ((NSInteger (*)(id, SEL))objc_msgSend)(mgr, orientSel);
                        if (is_non_flat(o)) {
                            result = o;
                        }
                    }
                }
            }
        }
    }

    tInLockQuery = NO;
    return result;
}

/* Read current active interface orientation from pipeline manager or UIApplication. */
static NSInteger read_active_orientation(id pipelineManager) {
    if (pipelineManager) {
        Class cls = object_getClass(pipelineManager);
        Ivar ivar = cls ? class_getInstanceVariable(cls, "_activeOrientationParticipant") : NULL;
        if (ivar) {
            id participant = object_getIvar(pipelineManager, ivar);
            SEL curSel = sel_registerName("currentOrientation");
            if (participant && [participant respondsToSelector:curSel]) {
                NSInteger o = ((NSInteger (*)(id, SEL))objc_msgSend)(participant, curSel);
                if (is_non_flat(o)) return o;
            }
        }
    }

    Class appCls = objc_getClass("UIApplication");
    if (appCls) {
        SEL sharedSel = sel_registerName("sharedApplication");
        if ([(id)appCls respondsToSelector:sharedSel]) {
            id app = ((id (*)(id, SEL))objc_msgSend)((id)appCls, sharedSel);
            SEL actSel = sel_registerName("activeInterfaceOrientation");
            if (app && [app respondsToSelector:actSel]) {
                NSInteger o = ((NSInteger (*)(id, SEL))objc_msgSend)(app, actSel);
                if (is_non_flat(o)) return o;
            }
        }
    }
    return 0;
}

static uint64_t monotonic_uptime_ms(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL;
}

/* Deliver a non-flat orientation (1..4) to SpringBoard's live TraitsArbiter pipeline on main queue. */
static void deliver_orientation_main(NSInteger orient) {
    if (!is_non_flat(orient)) return;
    store_last_non_flat(orient);

    id pm = gPipelineManager;
    if (!pm) return;

    /* Primary 24C101 path: SBFDevicePoseProvider -accelerometer:didChangeDeviceOrientation:
     * Flows natively through SBDeviceOrientationUpdateDeferralManager,
     * SBTraitsInputsOrientationLockValidator, smooth rotation animation, backboardd,
     * and FIX-14 touch coordinates.
     */
    Class pmCls = object_getClass(pm);
    Ivar poseIvar = pmCls ? class_getInstanceVariable(pmCls, "_devicePoseProvider") : NULL;
    if (poseIvar) {
        id poseProvider = object_getIvar(pm, poseIvar);
        SEL accSel = sel_registerName("accelerometer:didChangeDeviceOrientation:");
        if (poseProvider && [poseProvider respondsToSelector:accSel]) {
            id accel = nil;
            Class ppCls = object_getClass(poseProvider);
            Ivar accIvar = ppCls ? class_getInstanceVariable(ppCls, "_accelerometer") : NULL;
            if (accIvar) {
                accel = object_getIvar(poseProvider, accIvar);
            }
            ((void (*)(id, SEL, id, NSInteger))objc_msgSend)(poseProvider, accSel, accel, orient);
            return;
        }
    }

    /* Fallback path directly on SBTraitsEmbeddedDisplayPipelineManager. */
    SEL updSel = sel_registerName("_updateDeviceOrientationAnimated:forReason:");
    if ([pm respondsToSelector:updSel]) {
        ((void (*)(id, SEL, BOOL, id))objc_msgSend)(pm, updSel, YES, @"ShengIMU");
    }
}

static void imu_timer_pause_main(void) {
    if (gImuTimer && gImuTimerRunning) {
        dispatch_suspend(gImuTimer);
        gImuTimerRunning = NO;
    }
}

static void imu_timer_resume_main(void) {
    if (atomic_load_explicit(&gImuUnavailable, memory_order_relaxed)) return;
    if (gImuTimer && !gImuTimerRunning) {
        dispatch_source_set_timer(gImuTimer,
                                  dispatch_time(DISPATCH_TIME_NOW, 0),
                                  200ULL * NSEC_PER_MSEC,
                                  50ULL * NSEC_PER_MSEC);
        dispatch_resume(gImuTimer);
        gImuTimerRunning = YES;
    }
}

static void imu_timer_cancel_forever_main(void) {
    atomic_store_explicit(&gImuUnavailable, YES, memory_order_relaxed);
    if (gImuTimer) {
        dispatch_source_t t = gImuTimer;
        gImuTimer = nil;
        dispatch_source_cancel(t);
        if (!gImuTimerRunning) {
            dispatch_resume(t);
        }
        gImuTimerRunning = NO;
    }
}

static void imu_timer_tick_main(void) {
    if (atomic_load_explicit(&gImuUnavailable, memory_order_relaxed) || !gBacklightOn) {
        imu_timer_pause_main();
        return;
    }

    char buf[256];
    size_t len = sizeof(buf) - 1;
    if (sysctlbyname("kern.unixnu_imu", buf, &len, NULL, 0) != 0) {
        if (errno == ENOENT) {
            /* Kernel does not expose kern.unixnu_imu yet: stop polling with zero CPU cost. */
            imu_timer_cancel_forever_main();
        }
        return;
    }
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    buf[len] = '\0';

    sheng_imu_sample_t sample;
    if (!sheng_imu_parse_diag(buf, &sample)) return;

    if (sample.on == 0 || sample.st < 5 || sample.seq == 0) {
        if (sample.st == 0 && sample.on == 0 && sample.rx == 0) {
            if (++gIdleDisabledTicks >= 150u) {
                /* IMU explicitly disabled (e.g. imu=0): suspend until next backlight-on. */
                imu_timer_pause_main();
            }
        }
        return;
    }
    gIdleDisabledTicks = 0;

    if (!gOrientFilterInited) {
        sheng_orient_filter_init(&gOrientFilter,
                                 (int32_t)load_last_non_flat(),
                                 NULL,
                                 SHENG_IMU_DEBOUNCE_MS);
        gOrientFilterInited = YES;
    }

    sheng_orient_result_t res = sheng_orient_filter_feed(&gOrientFilter, &sample, monotonic_uptime_ms());
    if (!res.accepted) return;

    if (is_non_flat(res.committed_orient)) {
        atomic_store_explicit(&gImuHasLiveSample, YES, memory_order_relaxed);
        atomic_store_explicit(&gImuPhysicalOrientation, res.committed_orient, memory_order_relaxed);
    }

    if (res.changed && is_non_flat(res.committed_orient)) {
        NSInteger locked = query_user_locked_orientation();
        if (!is_non_flat(locked)) {
            deliver_orientation_main(res.committed_orient);
        }
    }
}

static void register_pipeline_manager_main(id pm) {
    if (!pm) return;
    gPipelineManager = pm;

    if (atomic_load_explicit(&gImuUnavailable, memory_order_relaxed)) return;

    if (!gImuTimer) {
        SEL blSel = sel_registerName("_isBacklightOn");
        if ([pm respondsToSelector:blSel]) {
            gBacklightOn = ((BOOL (*)(id, SEL))objc_msgSend)(pm, blSel);
        } else {
            gBacklightOn = YES;
        }

        gImuTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        if (gImuTimer) {
            dispatch_source_set_event_handler(gImuTimer, ^{
                imu_timer_tick_main();
            });
            if (gBacklightOn) {
                imu_timer_resume_main();
            }
        }
    }
}

static void register_pipeline_manager(id pm) {
    if (!pm) return;
    if ([NSThread isMainThread]) {
        register_pipeline_manager_main(pm);
    } else {
        __weak id weakPm = pm;
        dispatch_async(dispatch_get_main_queue(), ^{
            id strongPm = weakPm;
            if (strongPm) register_pipeline_manager_main(strongPm);
        });
    }
}

static int swizzle_inst(const char *clsName, const char *selName, IMP newImp, IMP *outOrig) {
    Class c = objc_getClass(clsName);
    if (!c) return 0;
    SEL s = sel_registerName(selName);
    Method m = class_getInstanceMethod(c, s);
    if (!m) return 0;
    IMP orig = method_getImplementation(m);
    if (orig == newImp) return 0;
    *outOrig = orig;
    method_setImplementation(m, newImp);
    return 1;
}

/* 1. -[SBTraitsEmbeddedDisplayPipelineManager _orientationInputsForDeviceOrientation:]
 *    - Real non-flat (1..4): remember & pass through unmodified.
 *    - Flat (5 FaceUp / 6 FaceDown): preserve current=5/6 while keeping nonFlat=target (1..4).
 *    - Unknown (0): pass target (locked or gLastNonFlatOrientation) to orig so internal
 *      _lastNonFlatOrientation and TRAArbitrationDeviceOrientationInputs stay upright.
 */
static IMP orig_pm_orientationInputs = NULL;
static id hook_pm_orientationInputs(id self, SEL _cmd, NSInteger devOrient) {
    register_pipeline_manager(self);

    if (is_non_flat(devOrient)) {
        store_last_non_flat(devOrient);
        return orig_pm_orientationInputs
            ? ((id (*)(id, SEL, NSInteger))orig_pm_orientationInputs)(self, _cmd, devOrient)
            : nil;
    }

    NSInteger locked = query_user_locked_orientation();
    NSInteger target = is_non_flat(locked) ? locked : load_last_non_flat();

    if (is_flat(devOrient)) {
        Class devCls = objc_getClass("TRAArbitrationDeviceOrientationInputs");
        SEL initSel = @selector(initWithCurrentDeviceOrientation:nonFlatDeviceOrientation:);
        if (devCls && [devCls instancesRespondToSelector:initSel]) {
            id flatInputs = [(id<ShengTRADeviceOrientationInputsProto>)[devCls alloc]
                             initWithCurrentDeviceOrientation:devOrient
                                     nonFlatDeviceOrientation:target];
            if (flatInputs) return flatInputs;
        }
    }

    if (!orig_pm_orientationInputs) return nil;
    return ((id (*)(id, SEL, NSInteger))orig_pm_orientationInputs)(self, _cmd, target);
}

/* 2. -[SBTraitsInputsAllUnknownOrientationValidator validateInputs:withContext:]
 *    Safety net: if incoming (or post-super) deviceOrientationInputs are (0, 0),
 *    substitute (target, target) instead of hardcoded Portrait (1, 1) while preserving
 *    all other TRAArbitrationInputs fields.
 */
static IMP orig_allUnknown_validate = NULL;
static id hook_allUnknown_validate(id self, SEL _cmd, id inputs, id context) {
    SEL devInSel = sel_registerName("deviceOrientationInputs");
    SEL curSel   = sel_registerName("currentDeviceOrientation");
    SEL nfSel    = sel_registerName("nonFlatDeviceOrientation");

    BOOL incomingAllUnknown = NO;
    if (inputs && [inputs respondsToSelector:devInSel]) {
        id devIn = ((id (*)(id, SEL))objc_msgSend)(inputs, devInSel);
        if (devIn && [devIn respondsToSelector:curSel] && [devIn respondsToSelector:nfSel]) {
            NSInteger cur = ((NSInteger (*)(id, SEL))objc_msgSend)(devIn, curSel);
            NSInteger nf  = ((NSInteger (*)(id, SEL))objc_msgSend)(devIn, nfSel);
            if (cur == 0 && nf == 0) {
                incomingAllUnknown = YES;
            }
        }
    }

    id validated = orig_allUnknown_validate
        ? ((id (*)(id, SEL, id, id))orig_allUnknown_validate)(self, _cmd, inputs, context)
        : inputs;
    if (!validated) return nil;

    BOOL outputAllUnknown = NO;
    if ([validated respondsToSelector:devInSel]) {
        id outDev = ((id (*)(id, SEL))objc_msgSend)(validated, devInSel);
        if (outDev && [outDev respondsToSelector:curSel] && [outDev respondsToSelector:nfSel]) {
            NSInteger cur = ((NSInteger (*)(id, SEL))objc_msgSend)(outDev, curSel);
            NSInteger nf  = ((NSInteger (*)(id, SEL))objc_msgSend)(outDev, nfSel);
            if (cur == 0 && nf == 0) {
                outputAllUnknown = YES;
            }
        }
    }

    if (!incomingAllUnknown && !outputAllUnknown) {
        return validated;
    }

    Class devCls = objc_getClass("TRAArbitrationDeviceOrientationInputs");
    Class inpCls = objc_getClass("TRAArbitrationInputs");
    SEL devInitSel = @selector(initWithCurrentDeviceOrientation:nonFlatDeviceOrientation:);
    SEL inpInitSel = @selector(initWithInterfaceIdiomInputs:userInterfaceStyleInputs:deviceOrientationInputs:keyboardInputs:ambientPresentationInputs:);
    if (!devCls || !inpCls ||
        ![devCls instancesRespondToSelector:devInitSel] ||
        ![inpCls instancesRespondToSelector:inpInitSel]) {
        return validated;
    }

    NSInteger locked = query_user_locked_orientation();
    NSInteger target = is_non_flat(locked) ? locked : load_last_non_flat();

    id newDev = [(id<ShengTRADeviceOrientationInputsProto>)[devCls alloc]
                 initWithCurrentDeviceOrientation:target
                         nonFlatDeviceOrientation:target];
    if (!newDev) return validated;

    SEL idiomSel   = sel_registerName("interfaceIdiomInputs");
    SEL styleSel   = sel_registerName("userInterfaceStyleInputs");
    SEL kbdSel     = sel_registerName("keyboardInputs");
    SEL ambientSel = sel_registerName("ambientPresentationInputs");

    id idiom   = [validated respondsToSelector:idiomSel]   ? ((id (*)(id, SEL))objc_msgSend)(validated, idiomSel)   : nil;
    id style   = [validated respondsToSelector:styleSel]   ? ((id (*)(id, SEL))objc_msgSend)(validated, styleSel)   : nil;
    id kbd     = [validated respondsToSelector:kbdSel]     ? ((id (*)(id, SEL))objc_msgSend)(validated, kbdSel)     : nil;
    id ambient = [validated respondsToSelector:ambientSel] ? ((id (*)(id, SEL))objc_msgSend)(validated, ambientSel) : nil;

    id rebuilt = [(id<ShengTRAArbitrationInputsProto>)[inpCls alloc]
                  initWithInterfaceIdiomInputs:idiom
                      userInterfaceStyleInputs:style
                       deviceOrientationInputs:newDev
                                keyboardInputs:kbd
                     ambientPresentationInputs:ambient];
    return rebuilt ?: validated;
}

/* 3. -[SBTraitsEmbeddedDisplayPipelineManager _noteCoverSheetWillPresent]
 *    Capture orientation before CoverSheet tears down NonFlatOverrideValidator:
 *      - Rotation Lock ON: respect userLockOrientation (1..4).
 *      - Live IMU active: preserve real debounced physical orientation (1..4).
 *      - Sensorless unlocked: update only for landscape (3/4) so a temporary
 *        portrait-only foreground app does not poison Lock/Home Screen.
 */
static IMP orig_pm_noteCoverSheetWillPresent = NULL;
static void hook_pm_noteCoverSheetWillPresent(id self, SEL _cmd) {
    register_pipeline_manager(self);
    NSInteger locked = query_user_locked_orientation();
    if (is_non_flat(locked)) {
        store_last_non_flat(locked);
    } else if (atomic_load_explicit(&gImuHasLiveSample, memory_order_relaxed)) {
        NSInteger phys = atomic_load_explicit(&gImuPhysicalOrientation, memory_order_relaxed);
        if (is_non_flat(phys)) {
            store_last_non_flat(phys);
        }
    } else {
        NSInteger active = read_active_orientation(self);
        if (is_landscape(active)) {
            store_last_non_flat(active);
        }
    }
    if (orig_pm_noteCoverSheetWillPresent) {
        ((void (*)(id, SEL))orig_pm_noteCoverSheetWillPresent)(self, _cmd);
    }
}

/* 4. -[SBTraitsEmbeddedDisplayPipelineManager backlightController:didTransitionToBacklightState:source:]
 *    Suspend IMU polling on screen-off (0 sleep wakeups) and resume on backlight-on.
 */
static IMP orig_pm_backlightDidTransition = NULL;
static void hook_pm_backlightDidTransition(id self, SEL _cmd, id controller, NSInteger state, NSInteger source) {
    if (orig_pm_backlightDidTransition) {
        ((void (*)(id, SEL, id, NSInteger, NSInteger))orig_pm_backlightDidTransition)(self, _cmd, controller, state, source);
    }
    if (!self) return;

    BOOL isOn = YES;
    SEL blSel = sel_registerName("_isBacklightOn");
    if ([self respondsToSelector:blSel]) {
        isOn = ((BOOL (*)(id, SEL))objc_msgSend)(self, blSel);
    }

    __weak id weakSelf = self;
    dispatch_block_t apply = ^{
        id strongSelf = weakSelf;
        if (strongSelf) register_pipeline_manager_main(strongSelf);
        gBacklightOn = isOn;
        if (isOn) {
            gIdleDisabledTicks = 0;
            imu_timer_resume_main();
        } else {
            imu_timer_pause_main();
        }
    };

    if ([NSThread isMainThread]) {
        apply();
    } else {
        dispatch_async(dispatch_get_main_queue(), apply);
    }
}

/* 5. -[SBOrientationLockManager lock:] and -[SBOrientationLockManager unlock]
 *    - lock: remembers explicit user-locked orientations (1..4).
 *    - unlock: if live IMU is active, re-applies the latest real physical orientation
 *      so the screen smoothly rotates to match how the tablet is currently held;
 *      if sensorless, preserves the user's previously locked orientation without snapping.
 */
static IMP orig_lockMgr_lockOrient = NULL;
static void hook_lockMgr_lockOrient(id self, SEL _cmd, NSInteger orientation) {
    if (is_non_flat(orientation)) {
        store_last_non_flat(orientation);
    }
    if (orig_lockMgr_lockOrient) {
        ((void (*)(id, SEL, NSInteger))orig_lockMgr_lockOrient)(self, _cmd, orientation);
    }
}

static IMP orig_lockMgr_unlock = NULL;
static void hook_lockMgr_unlock(id self, SEL _cmd) {
    BOOL hasLiveImu = atomic_load_explicit(&gImuHasLiveSample, memory_order_relaxed);
    NSInteger postUnlockTarget = 0;

    if (hasLiveImu) {
        NSInteger phys = atomic_load_explicit(&gImuPhysicalOrientation, memory_order_relaxed);
        if (is_non_flat(phys)) {
            store_last_non_flat(phys);
            postUnlockTarget = phys;
        }
    } else if (self) {
        SEL lockedSel = sel_registerName("isUserLocked");
        SEL orientSel = sel_registerName("userLockOrientation");
        if ([self respondsToSelector:lockedSel] && [self respondsToSelector:orientSel]) {
            BOOL locked = ((BOOL (*)(id, SEL))objc_msgSend)(self, lockedSel);
            if (locked) {
                NSInteger o = ((NSInteger (*)(id, SEL))objc_msgSend)(self, orientSel);
                if (is_non_flat(o)) {
                    store_last_non_flat(o);
                }
            }
        }
    }

    if (orig_lockMgr_unlock) {
        ((void (*)(id, SEL))orig_lockMgr_unlock)(self, _cmd);
    }

    if (hasLiveImu && is_non_flat(postUnlockTarget)) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!is_non_flat(query_user_locked_orientation())) {
                NSInteger latest = atomic_load_explicit(&gImuPhysicalOrientation, memory_order_relaxed);
                deliver_orientation_main(is_non_flat(latest) ? latest : postUnlockTarget);
            }
        });
    }
}

/* 6. -[SpringBoard _bootOrientation] and -[SBTraitsEmbeddedDisplayPipelineManager _bootOrientation]
 *    When DisplayBootRotation is missing (orig returns 0), return userLockOrientation
 *    if user-locked, else gLastNonFlatOrientation (default 3).
 */
static NSInteger resolve_boot_orientation(NSInteger origVal) {
    if (origVal != 0) return origVal;
    NSInteger locked = query_user_locked_orientation();
    if (is_non_flat(locked)) {
        store_last_non_flat(locked);
        return locked;
    }
    return load_last_non_flat();
}

static IMP orig_sb_bootOrientation = NULL;
static NSInteger hook_sb_bootOrientation(id self, SEL _cmd) {
    NSInteger r = orig_sb_bootOrientation
        ? ((NSInteger (*)(id, SEL))orig_sb_bootOrientation)(self, _cmd)
        : 0;
    return resolve_boot_orientation(r);
}

static IMP orig_pm_bootOrientation = NULL;
static NSInteger hook_pm_bootOrientation(id self, SEL _cmd) {
    register_pipeline_manager(self);
    NSInteger r = orig_pm_bootOrientation
        ? ((NSInteger (*)(id, SEL))orig_pm_bootOrientation)(self, _cmd)
        : 0;
    return resolve_boot_orientation(r);
}

__attribute__((constructor))
static void sheng_orientation_fix_init(void) {
    @autoreleasepool {
        NSString *bid = [[NSBundle mainBundle] bundleIdentifier];
        if (![bid isEqualToString:@"com.apple.springboard"]) return;

        int n = 0;
        n += swizzle_inst("SBTraitsEmbeddedDisplayPipelineManager",
                          "_orientationInputsForDeviceOrientation:",
                          (IMP)hook_pm_orientationInputs,
                          &orig_pm_orientationInputs);
        n += swizzle_inst("SBTraitsInputsAllUnknownOrientationValidator",
                          "validateInputs:withContext:",
                          (IMP)hook_allUnknown_validate,
                          &orig_allUnknown_validate);
        n += swizzle_inst("SBTraitsEmbeddedDisplayPipelineManager",
                          "_noteCoverSheetWillPresent",
                          (IMP)hook_pm_noteCoverSheetWillPresent,
                          &orig_pm_noteCoverSheetWillPresent);
        n += swizzle_inst("SBTraitsEmbeddedDisplayPipelineManager",
                          "backlightController:didTransitionToBacklightState:source:",
                          (IMP)hook_pm_backlightDidTransition,
                          &orig_pm_backlightDidTransition);
        n += swizzle_inst("SBOrientationLockManager",
                          "lock:",
                          (IMP)hook_lockMgr_lockOrient,
                          &orig_lockMgr_lockOrient);
        n += swizzle_inst("SBOrientationLockManager",
                          "unlock",
                          (IMP)hook_lockMgr_unlock,
                          &orig_lockMgr_unlock);
        n += swizzle_inst("SpringBoard",
                          "_bootOrientation",
                          (IMP)hook_sb_bootOrientation,
                          &orig_sb_bootOrientation);
        n += swizzle_inst("SBTraitsEmbeddedDisplayPipelineManager",
                          "_bootOrientation",
                          (IMP)hook_pm_bootOrientation,
                          &orig_pm_bootOrientation);
        (void)n;
    }
}
