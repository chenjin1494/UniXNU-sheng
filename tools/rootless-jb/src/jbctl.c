/* SPDX-License-Identifier: MIT
 * jbctl.c - Native arm64e control utility for stealth rootless JB (no /bin/sh required).
 * Commands:
 *   jbctl safemode [on|off|status]
 *   jbctl respring
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "jb_paths.h"

static int do_respring(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
    size_t len = 0;
    if (sysctl(mib, 3, NULL, &len, NULL, 0) != 0 || len == 0) {
        perror("sysctl size");
        return 1;
    }
    len += len / 4;
    struct kinfo_proc *procs = malloc(len);
    if (!procs) return 1;
    if (sysctl(mib, 3, procs, &len, NULL, 0) != 0) {
        perror("sysctl procs");
        free(procs);
        return 1;
    }
    int count = (int)(len / sizeof(struct kinfo_proc));
    int killed = 0;
    for (int i = 0; i < count; i++) {
        if (strcmp(procs[i].kp_proc.p_comm, "SpringBoard") == 0 &&
            procs[i].kp_proc.p_pid > 1) {
            if (kill(procs[i].kp_proc.p_pid, SIGKILL) == 0) {
                killed++;
            }
        }
    }
    free(procs);
    if (killed == 0) {
        fprintf(stderr, "jbctl: SpringBoard not found\n");
        return 1;
    }
    printf("jbctl: sent SIGKILL to SpringBoard (%d)\n", killed);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "respring") == 0) {
        return do_respring();
    }
    if (argc >= 2 && strcmp(argv[1], "safemode") == 0) {
        const char *sub = (argc >= 3) ? argv[2] : "status";
        if (strcmp(sub, "on") == 0 || strcmp(sub, "enable") == 0) {
            int fd = open(UNIXNU_JB_SAFE_MODE, O_WRONLY | O_CREAT, 0644);
            if (fd < 0) {
                perror(UNIXNU_JB_SAFE_MODE);
                return 1;
            }
            close(fd);
            puts("Safe mode: ON");
            return 0;
        }
        if (strcmp(sub, "off") == 0 || strcmp(sub, "disable") == 0) {
            if (unlink(UNIXNU_JB_SAFE_MODE) != 0 && errno != ENOENT) {
                perror(UNIXNU_JB_SAFE_MODE);
                return 1;
            }
            puts("Safe mode: OFF");
            return 0;
        }
        printf("Safe mode: %s\n", access(UNIXNU_JB_SAFE_MODE, F_OK) == 0 ? "ON" : "OFF");
        return 0;
    }
    fprintf(stderr, "Usage: %s {safemode [on|off|status] | respring}\n", argv[0]);
    return 1;
}
