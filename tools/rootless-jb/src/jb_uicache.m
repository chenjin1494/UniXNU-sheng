/* SPDX-License-Identifier: MIT
 * jb_uicache.m - Register rootless app bundles via InstallCoordination on iPadOS 27.3.1 (24C101).
 */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <dlfcn.h>

@interface NSObject (IXDiskImage)
+ (BOOL)registerContentsForDiskImageAtURL:(NSURL *)url options:(NSDictionary *)options withError:(NSError **)error;
+ (BOOL)unregisterContentsForDiskImageAtURL:(NSURL *)url options:(NSDictionary *)options withError:(NSError **)error;
+ (BOOL)registerRootContentForBundles:(NSArray<NSURL *> *)urls options:(NSDictionary *)options error:(NSError **)error;
@end

static void dump_methods(const char *clsName, const char *filter) {
    Class cls = objc_getClass(clsName);
    if (!cls) {
        printf("Class %s: NOT FOUND\n", clsName);
        return;
    }
    printf("Class %s:\n", clsName);
    unsigned int count = 0;
    Method *methods = class_copyMethodList(object_getClass(cls), &count);
    for (unsigned int i = 0; i < count; i++) {
        const char *sel = sel_getName(method_getName(methods[i]));
        if (!filter || strcasestr(sel, filter)) {
            printf("  +%s\n", sel);
        }
    }
    free(methods);
    methods = class_copyMethodList(cls, &count);
    for (unsigned int i = 0; i < count; i++) {
        const char *sel = sel_getName(method_getName(methods[i]));
        if (!filter || strcasestr(sel, filter)) {
            printf("  -%s\n", sel);
        }
    }
    free(methods);
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        void *mi = dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
        void *ix = dlopen("/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination", RTLD_NOW);
        void *cs = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
        printf("dlopen: mi=%p ix=%p cs=%p\n", mi, ix, cs);

        const char *syms[] = {
            "MobileInstallationRegisterContentsForDiskImageAtURL",
            "MobileInstallationUnregisterContentsForDiskImageAtURL",
            "MobileInstallationInstallForInstallCoordinationWithError",
            "MobileInstallationInstallApplicationWithError",
            "MobileInstallationLookup",
            "MobileInstallationCopyInstalledDeveloperAppsForLaunchServicesWithError",
            "MobileInstallationRegisterSafeHarborForContainerClassWithIdentity",
            "MobileInstallationUpdateSystemAppState",
            "MobileInstallationSetSystemAppMigrationComplete",
            NULL
        };
        for (int i = 0; syms[i]; i++) {
            void *p = mi ? dlsym(mi, syms[i]) : NULL;
            printf("  MI sym %s = %p\n", syms[i], p);
        }
        const char *ixsyms[] = {
            "IXRegisterContentsForDiskImageAtURL",
            "IXUnregisterContentsForDiskImageAtURL",
            "IXRegisterAppInPlace",
            NULL
        };
        for (int i = 0; ixsyms[i]; i++) {
            void *p = ix ? dlsym(ix, ixsyms[i]) : NULL;
            printf("  IX sym %s = %p\n", ixsyms[i], p);
        }

        if (argc >= 2 && strcmp(argv[1], "--probe") == 0) {
            dump_methods("IXAppInstallCoordinator", "DiskImage");
            dump_methods("IXAppInstallCoordinator", "register");
            dump_methods("IXAppInstallCoordinator", "coordinator");
            dump_methods("IXAppInstallCoordinator", "appAsset");
            dump_methods("IXServerConnection", "DiskImage");
            dump_methods("IXServerConnection", "register");
            return 0;
        }

        if (argc >= 3 && strcmp(argv[1], "--register-disk") == 0) {
            Class ixCls = objc_getClass("IXAppInstallCoordinator");
            if (!ixCls) {
                fprintf(stderr, "Missing IXAppInstallCoordinator\n");
                return 2;
            }
            NSURL *u = [NSURL fileURLWithPath:@(argv[2])];
            NSError *err = nil;
            BOOL ok = [ixCls registerContentsForDiskImageAtURL:u options:nil withError:&err];
            printf("IXAppInstallCoordinator registerContentsForDiskImageAtURL(%s) -> %d, err=%s\n",
                   argv[2], ok, err ? err.description.UTF8String : "(nil)");
            return ok ? 0 : 1;
        }

        if (argc >= 3 && strcmp(argv[1], "--register-root") == 0) {
            Class ixCls = objc_getClass("IXAppInstallCoordinator");
            if (!ixCls) return 2;
            NSMutableArray *urls = [NSMutableArray array];
            for (int i = 2; i < argc; i++) {
                [urls addObject:[NSURL fileURLWithPath:@(argv[i])]];
            }
            NSError *err = nil;
            BOOL ok = [ixCls registerRootContentForBundles:urls options:@{} error:&err];
            printf("IXAppInstallCoordinator registerRootContentForBundles -> %d, err=%s\n",
                   ok, err ? err.description.UTF8String : "(nil)");
            return ok ? 0 : 1;
        }

        if (argc >= 3 && strcmp(argv[1], "--unregister-disk") == 0) {
            Class ixCls = objc_getClass("IXAppInstallCoordinator");
            if (!ixCls) return 2;
            NSURL *u = [NSURL fileURLWithPath:@(argv[2])];
            NSError *err = nil;
            BOOL ok = [ixCls unregisterContentsForDiskImageAtURL:u options:nil withError:&err];
            printf("IXAppInstallCoordinator unregisterContentsForDiskImageAtURL(%s) -> %d, err=%s\n",
                   argv[2], ok, err ? err.description.UTF8String : "(nil)");
            return ok ? 0 : 1;
        }

        if (argc >= 3 && strcmp(argv[1], "--lookup") == 0) {
            typedef CFDictionaryRef (*lookup_fn)(CFDictionaryRef options);
            lookup_fn fn = mi ? (lookup_fn)dlsym(mi, "MobileInstallationLookup") : NULL;
            if (!fn) return 2;
            NSDictionary *opts = @{@"BundleIDs": @[@(argv[2])]};
            NSDictionary *res = (__bridge_transfer NSDictionary *)fn((__bridge CFDictionaryRef)opts);
            printf("Lookup %s -> %s\n", argv[2], res ? res.description.UTF8String : "(nil)");
            return 0;
        }

        fprintf(stderr, "Usage: %s [--probe | --register-disk DIR | --unregister-disk DIR | --register-root APP... | --lookup BUNDLEID]\n", argv[0]);
        return 1;
    }
}
