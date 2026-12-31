/* SPDX-License-Identifier: MIT
 * Single source of truth for the stealth rootless jailbreak prefix on sheng (iPadOS 27.3.1 / 24C101).
 * Must match UniXNU-sheng/patches/xnu-12377/sheng-rootless-jb.patch and UniXNU/scripts/ssh-debug/.
 */
#ifndef UNIXNU_JB_PATHS_H
#define UNIXNU_JB_PATHS_H

#define UNIXNU_JB_ROOT        "/private/var/db/.sysdata.9c4e7a2b"
#define UNIXNU_JB_ROOT_SHORT  "/var/db/.sysdata.9c4e7a2b"
#define UNIXNU_JB_DIR_NAME    ".sysdata.9c4e7a2b"
#define UNIXNU_JB_SAFE_MODE   UNIXNU_JB_ROOT "/.safe_mode"
#define UNIXNU_JB_EK_SAFEMODE UNIXNU_JB_ROOT "/var/mobile/.eksafemode"
#define UNIXNU_JB_TWEAK_DIR   UNIXNU_JB_ROOT "/Library/MobileSubstrate/DynamicLibraries"
#define UNIXNU_JB_TWEAK_ALT   UNIXNU_JB_ROOT "/usr/lib/TweakInject"
#define UNIXNU_JB_LOADER      UNIXNU_JB_ROOT "/usr/lib/UniXNUTweakLoader.dylib"
#define UNIXNU_JB_INIT        UNIXNU_JB_ROOT "/usr/libexec/jbinit.sh"
#define UNIXNU_JB_UICACHE     UNIXNU_JB_ROOT "/usr/local/bin/jb-uicache"
#define UNIXNU_JB_APPS_STAGE  "/private/var/containers/Bundle/Application/.sysdata-apps"

#endif /* UNIXNU_JB_PATHS_H */
