/* SPDX-License-Identifier: MIT
 * jbinit.c - Native arm64e boot initializer for the stealth rootless jailbreak prefix.
 * Installed at <UNIXNU_JB_ROOT>/usr/libexec/jbinit.sh so unixnu-dropbear can execv() it
 * directly on stripped iPadOS 27.3.1 (no /bin/sh required).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "jb_paths.h"

extern char **environ;

static void ensure_dir(const char *path) {
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "jbinit: mkdir %s: %s\n", path, strerror(errno));
    }
}

static void log_line(int log_fd, const char *msg) {
    if (log_fd < 0) return;
    (void)write(log_fd, msg, strlen(msg));
    (void)write(log_fd, "\n", 1);
}

int main(void) {
    ensure_dir(UNIXNU_JB_ROOT);
    ensure_dir(UNIXNU_JB_ROOT "/Applications");
    ensure_dir(UNIXNU_JB_ROOT "/Library");
    ensure_dir(UNIXNU_JB_ROOT "/Library/LaunchDaemons");
    ensure_dir(UNIXNU_JB_ROOT "/Library/MobileSubstrate");
    ensure_dir(UNIXNU_JB_ROOT "/etc");
    ensure_dir(UNIXNU_JB_ROOT "/etc/rc.d");
    ensure_dir(UNIXNU_JB_ROOT "/usr");
    ensure_dir(UNIXNU_JB_ROOT "/usr/lib");
    ensure_dir(UNIXNU_JB_ROOT "/usr/lib/TweakInject");
    ensure_dir(UNIXNU_JB_ROOT "/usr/libexec");
    ensure_dir(UNIXNU_JB_ROOT "/usr/local");
    ensure_dir(UNIXNU_JB_ROOT "/usr/local/bin");
    ensure_dir(UNIXNU_JB_ROOT "/var");
    ensure_dir(UNIXNU_JB_ROOT "/var/log");
    ensure_dir(UNIXNU_JB_ROOT "/var/mobile");
    ensure_dir(UNIXNU_JB_ROOT "/var/root");

    struct stat st;
    if (lstat(UNIXNU_JB_TWEAK_DIR, &st) != 0) {
        (void)symlink(UNIXNU_JB_TWEAK_ALT, UNIXNU_JB_TWEAK_DIR);
    }

    int log_fd = open(UNIXNU_JB_ROOT "/var/log/jbinit.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    log_line(log_fd, "=== jbinit start ===");

    if (access(UNIXNU_JB_SAFE_MODE, F_OK) == 0) {
        log_line(log_fd, "safe mode active; skipping rc.d");
        if (log_fd >= 0) close(log_fd);
        return 0;
    }

    setenv("PATH",
           UNIXNU_JB_ROOT "/usr/local/bin:"
           UNIXNU_JB_ROOT "/usr/bin:"
           UNIXNU_JB_ROOT "/bin:"
           UNIXNU_JB_ROOT "/usr/sbin:"
           UNIXNU_JB_ROOT "/sbin:"
           "/usr/libexec:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",
           1);

    const char *rc_dir = UNIXNU_JB_ROOT "/etc/rc.d";
    DIR *dp = opendir(rc_dir);
    if (dp != NULL) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (de->d_name[0] == '.') continue;
            if (strcmp(de->d_name, "ellekit-loader") == 0) continue;
            char full[PATH_MAX];
            int n = snprintf(full, sizeof(full), "%s/%s", rc_dir, de->d_name);
            if (n <= 0 || (size_t)n >= sizeof(full)) continue;
            if (access(full, X_OK) != 0) continue;
            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            if (log_fd >= 0) {
                posix_spawn_file_actions_adddup2(&fa, log_fd, STDOUT_FILENO);
                posix_spawn_file_actions_adddup2(&fa, log_fd, STDERR_FILENO);
            }
            char *argv[] = { full, NULL };
            pid_t pid = -1;
            if (posix_spawn(&pid, full, &fa, NULL, argv, environ) == 0 && pid > 0) {
                int status = 0;
                (void)waitpid(pid, &status, 0);
            }
            posix_spawn_file_actions_destroy(&fa);
        }
        closedir(dp);
    }

    log_line(log_fd, "=== jbinit done ===");
    if (log_fd >= 0) close(log_fd);

    /* If hidden staged JB apps exist, register them asynchronously via InstallCoordination. */
    struct stat app_st;
    if (stat(UNIXNU_JB_APPS_STAGE "/Applications", &app_st) == 0 &&
        access(UNIXNU_JB_UICACHE, X_OK) == 0) {
        pid_t child = fork();
        if (child == 0) {
            setsid();
            int lfd = open(UNIXNU_JB_ROOT "/var/log/jbinit.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
            for (int i = 0; i < 15; i++) {
                sleep(i == 0 ? 4 : 3);
                posix_spawn_file_actions_t fa;
                posix_spawn_file_actions_init(&fa);
                if (lfd >= 0) {
                    posix_spawn_file_actions_adddup2(&fa, lfd, STDOUT_FILENO);
                    posix_spawn_file_actions_adddup2(&fa, lfd, STDERR_FILENO);
                }
                char *argv[] = {
                    (char *)UNIXNU_JB_UICACHE,
                    (char *)"--register-disk",
                    (char *)UNIXNU_JB_APPS_STAGE,
                    NULL
                };
                pid_t upid = -1;
                int status = 1;
                if (posix_spawn(&upid, UNIXNU_JB_UICACHE, &fa, NULL, argv, environ) == 0 && upid > 0) {
                    (void)waitpid(upid, &status, 0);
                }
                posix_spawn_file_actions_destroy(&fa);
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                    break;
                }
            }
            if (lfd >= 0) close(lfd);
            _exit(0);
        }
    }
    return 0;
}
