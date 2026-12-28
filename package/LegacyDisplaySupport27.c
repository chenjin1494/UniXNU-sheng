/* Non-macOS kernel-link stubs for optional macOS-only hooks on arm64e static links. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef XNU_TARGET_OS_OSX
#define XNU_TARGET_OS_OSX 0
#endif

#if !XNU_TARGET_OS_OSX

bool sheng_devauth_ready(void);
bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],
                          void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]),
                          void *ctx);
int sheng_devauth_rpmb_registered(void);
int sheng_devauth_handle_rpmb_request(void);
int sheng_devauth_map_rpmb_region(uint32_t memObj, uint64_t *paOut, uint64_t *lenOut, uint32_t *mapObjOut);
void sheng_external_display_static_init(void) __asm__("__GLOBAL__sub_I_ShengExternalDisplay.cpp");
void *sheng_external_display_allocate(void);
void sheng_ext_display_stats(uint32_t out[12]);
extern volatile int32_t native_als_hid_stats[8];
int sheng_als_hid_active(void);
void sheng_als_hid_report_lux(uint32_t mlux);

bool sheng_devauth_ready(void) {
    return false;
}

bool sheng_devauth_submit(uint32_t gen, const uint8_t uid[16], const uint8_t challenge[16],
                          void (*done)(void *ctx, uint32_t gen, int status, const uint8_t token[16]),
                          void *ctx) {
    (void)gen;
    (void)uid;
    (void)challenge;
    (void)done;
    (void)ctx;
    return false;
}

int sheng_devauth_rpmb_registered(void) {
    return 0;
}

int sheng_devauth_handle_rpmb_request(void) {
    return -1;
}

int sheng_devauth_map_rpmb_region(uint32_t memObj, uint64_t *paOut, uint64_t *lenOut, uint32_t *mapObjOut) {
    (void)memObj;
    (void)paOut;
    (void)lenOut;
    (void)mapObjOut;
    return -1;
}

void sheng_external_display_static_init(void) {}

void *sheng_external_display_allocate(void) {
    return NULL;
}

void sheng_ext_display_stats(uint32_t out[12]) {
    if (!out) return;
    for (unsigned i = 0; i < 12; ++i) out[i] = 0;
}

volatile int32_t native_als_hid_stats[8] = {0};

int sheng_als_hid_active(void) {
    return 0;
}

void sheng_als_hid_report_lux(uint32_t mlux) {
    (void)mlux;
}

#endif
