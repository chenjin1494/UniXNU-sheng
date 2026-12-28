// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for package/KvmCore.h under ASan/UBSan.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../KvmCore.h"

int main(void) {
    // 1. BGRX -> RGB565 conversion and exact downsampling.
    assert(kvm_bgrx_to_rgb565(0x00FF0000u) == 0xF800u);  // pure red
    assert(kvm_bgrx_to_rgb565(0x0000FF00u) == 0x07E0u);  // pure green
    assert(kvm_bgrx_to_rgb565(0x000000FFu) == 0x001Fu);  // pure blue
    assert(kvm_bgrx_to_rgb565(0xFFFFFFFFu) == 0xFFFFu);  // white
    assert(kvm_bgrx_to_rgb565(0x00000000u) == 0x0000u);  // black

    uint8_t src[8 * 8 * 4];
    memset(src, 0, sizeof src);
    // Top-left quadrant red, top-right green, bottom-left blue, bottom-right white.
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
            uint8_t *p = src + (y * 8 + x) * 4;
            if (y < 4 && x < 4) { p[2] = 0xFF; }
            else if (y < 4) { p[1] = 0xFF; }
            else if (x < 4) { p[0] = 0xFF; }
            else { p[0] = p[1] = p[2] = 0xFF; }
        }
    }
    uint16_t dst[2 * 2];
    assert(kvm_downsample_bgrx_to_rgb565(src, 8, 8, 8 * 4, dst, 2, 2) == 0);
    assert(dst[0] == 0xF800u && dst[1] == 0x07E0u && dst[2] == 0x001Fu && dst[3] == 0xFFFFu);
    assert(kvm_downsample_bgrx_to_rgb565(src, 8, 8, 16, dst, 2, 2) == -1);

    // 2. Frame decision logic (rate limit + unchanged header + 2s keyframe).
    int do_snap = -1, unchanged = -1;
    kvm_fb_decide(0, 0, 0, 1000, 0, 0, &do_snap, &unchanged);
    assert(do_snap == 1 && unchanged == 0);

    kvm_fb_decide(10, 10, 1, 500000000ull, 1000, 1000, &do_snap, &unchanged);
    assert(do_snap == 0 && unchanged == 1);

    kvm_fb_decide(10, 10, 1, 2500000000ull, 1000, 1000, &do_snap, &unchanged);
    assert(do_snap == 0 && unchanged == 0);  // forced keyframe after 2 s

    kvm_fb_decide(11, 10, 1, 50000000ull, 10000000ull, 10000000ull, &do_snap, &unchanged);
    assert(do_snap == 0 && unchanged == 0);  // rate-limited < 100 ms

    kvm_fb_decide(11, 10, 1, 200000000ull, 50000000ull, 50000000ull, &do_snap, &unchanged);
    assert(do_snap == 1 && unchanged == 0);  // allowed >= 100 ms

    // 3. Touch validation, Y mirroring, clamping, and 3 s auto-release.
    struct kvm_touch_state st;
    memset(&st, 0, sizeof st);
    struct kvm_touch_event ev = {KVM_TOUCH_ACTION_DOWN, 0, 100, 100};
    assert(kvm_touch_apply(&st, &ev, 1000) == -1);  // id 0 forbidden
    ev.id = 9;
    assert(kvm_touch_apply(&st, &ev, 1000) == -1);  // id 9 forbidden
    ev.id = 1; ev.x = KVM_TOUCH_MAX_X + 1;
    assert(kvm_touch_apply(&st, &ev, 1000) == -1);  // x OOB
    ev.x = KVM_TOUCH_MAX_X; ev.y = KVM_TOUCH_MAX_Y;
    assert(kvm_touch_apply(&st, &ev, 1000) == 0);
    assert(st.active_count == 1);
    assert(st.slots[0].x == KVM_TOUCH_PUB_MAX_X);
    assert(st.slots[0].raw_y == 0u);  // 20319 - 20319

    ev.action = KVM_TOUCH_ACTION_MOVE; ev.id = 1; ev.x = 15240; ev.y = 0;
    assert(kvm_touch_apply(&st, &ev, 2000) == 0);
    assert(st.slots[0].raw_y == KVM_TOUCH_PUB_MAX_Y);  // top edge -> raw_y 20319

    assert(kvm_touch_expire(&st, 2000 + KVM_TOUCH_TIMEOUT_NS - 1) == 0);
    assert(kvm_touch_expire(&st, 2000 + KVM_TOUCH_TIMEOUT_NS) == 1);
    assert(st.active_count == 0 && st.auto_releases == 1);

    // 4. Touch ASCII parser.
    assert(kvm_touch_parse_ascii("down,2,15240,10160", 18, &ev) == 0);
    assert(ev.action == KVM_TOUCH_ACTION_DOWN && ev.id == 2 && ev.x == 15240 && ev.y == 10160);
    assert(kvm_touch_parse_ascii("up,2", 4, &ev) == 0);
    assert(ev.action == KVM_TOUCH_ACTION_UP && ev.id == 2);
    assert(kvm_touch_parse_ascii("rel", 3, &ev) == 0);
    assert(ev.action == KVM_TOUCH_ACTION_RELEASE_ALL);
    assert(kvm_touch_parse_ascii("down,9,0,0", 10, &ev) == 0 && kvm_touch_validate(&ev) == -1);
    assert(kvm_touch_parse_ascii("bogus", 5, &ev) == -1);

    // 5. Button validation and ASCII parser.
    struct kvm_button_event bev;
    assert(kvm_button_parse_ascii("power,420", 9, &bev) == 0 && bev.mask == KVM_BTN_POWER && bev.ms == 420);
    assert(kvm_button_parse_ascii("volup", 5, &bev) == 0 && bev.mask == KVM_BTN_VOL_UP && bev.ms == KVM_BTN_DEFAULT_MS);
    assert(kvm_button_parse_ascii("voldown,80", 10, &bev) == 0 && bev.mask == KVM_BTN_VOL_DOWN && bev.ms == 80);
    assert(kvm_button_parse_ascii("8,200", 5, &bev) == 0 && bev.mask == 8 && bev.ms == 200);
    assert(kvm_button_parse_ascii("1,100", 5, &bev) == -1);   // bit 0 disallowed
    assert(kvm_button_parse_ascii("2,10", 4, &bev) == -1);    // ms too short
    assert(kvm_button_parse_ascii("2,9999", 6, &bev) == -1);  // ms too long

    // 6. Regression: exact 16-byte ASCII touch & 8-byte/4-byte ASCII button strings must not be misread as binary.
    const char *ascii16 = "down,1,7183,1104";
    assert(strlen(ascii16) == sizeof(struct kvm_touch_event));
    assert(kvm_touch_decode_input(ascii16, strlen(ascii16), &ev) == 0);
    assert(ev.action == KVM_TOUCH_ACTION_DOWN && ev.id == 1 && ev.x == 7183 && ev.y == 1104);

    struct kvm_touch_event bin_ev = {KVM_TOUCH_ACTION_MOVE, 2, 12345, 6789};
    assert(kvm_touch_decode_input(&bin_ev, sizeof bin_ev, &ev) == 0);
    assert(ev.action == KVM_TOUCH_ACTION_MOVE && ev.id == 2 && ev.x == 12345 && ev.y == 6789);

    const char *btn8 = "volup,20";
    assert(strlen(btn8) == sizeof(struct kvm_button_event));
    assert(kvm_button_decode_input(btn8, strlen(btn8), &bev) == 0);
    assert(bev.mask == KVM_BTN_VOL_UP && bev.ms == 20);

    const char *btn4 = "2,50";
    assert(strlen(btn4) == sizeof(uint32_t));
    assert(kvm_button_decode_input(btn4, strlen(btn4), &bev) == 0);
    assert(bev.mask == KVM_BTN_POWER && bev.ms == 50);

    struct kvm_button_event bin_bev = {KVM_BTN_VOL_DOWN, 300};
    assert(kvm_button_decode_input(&bin_bev, sizeof bin_bev, &bev) == 0);
    assert(bev.mask == KVM_BTN_VOL_DOWN && bev.ms == 300);

    uint32_t bin_mask = KVM_BTN_POWER;
    assert(kvm_button_decode_input(&bin_mask, sizeof bin_mask, &bev) == 0);
    assert(bev.mask == KVM_BTN_POWER && bev.ms == KVM_BTN_DEFAULT_MS);

    printf("kvm-core-host: PASS\n");
    return 0;
}
