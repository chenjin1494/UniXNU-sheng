/* SPDX-License-Identifier: MIT
 * orient_math_host.c - Host ASan/UBSan unit tests for sheng_orient_math.h.
 */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "../src/sheng_orient_math.h"

static sheng_imu_sample_t make_sample(uint32_t seq, int32_t ax, int32_t ay, int32_t az) {
    sheng_imu_sample_t s;
    memset(&s, 0, sizeof(s));
    s.st  = 6;
    s.seq = seq;
    s.ax  = ax;
    s.ay  = ay;
    s.az  = az;
    s.on  = 1;
    s.rx  = seq;
    return s;
}

static void test_parse_diag(void) {
    sheng_imu_sample_t s;
    assert(sheng_imu_parse_diag(
        "st=6 seq=42 ax=-120 ay=9807 az=-45 orient=3 dev_o=3 on=1 rx=100 err=0\n", &s));
    assert(s.st == 6);
    assert(s.seq == 42);
    assert(s.ax == -120);
    assert(s.ay == 9807);
    assert(s.az == -45);
    assert(s.orient == 3);
    assert(s.dev_o == 3);
    assert(s.on == 1);
    assert(s.rx == 100);
    assert(s.err == 0);

    /* Extra trailing fields and tabs/spaces tolerated. */
    assert(sheng_imu_parse_diag(
        "  st=5\tseq=1 ax=0 ay=-9800 az=0 on=1 extra=12345  ", &s));
    assert(s.st == 5 && s.seq == 1 && s.ay == -9800 && s.on == 1);

    /* Negative st and INT32 extremes. */
    assert(sheng_imu_parse_diag(
        "st=-2 seq=4294967295 ax=-2147483648 ay=2147483647 az=0 on=0", &s));
    assert(s.st == -2 && s.seq == UINT32_MAX && s.ax == INT32_MIN && s.ay == INT32_MAX);

    /* Malformed / missing mandatory fields / overflow rejected. */
    assert(!sheng_imu_parse_diag(NULL, &s));
    assert(!sheng_imu_parse_diag("", &s));
    assert(!sheng_imu_parse_diag("st=6 seq=1 ax=0 ay=9807 on=1", &s)); /* missing az */
    assert(!sheng_imu_parse_diag("st=6 seq=-1 ax=0 ay=9807 az=0 on=1", &s)); /* negative u32 */
    assert(!sheng_imu_parse_diag("st=6 seq=1 ax=999999999999 ay=0 az=0 on=1", &s)); /* i32 overflow */
    assert(!sheng_imu_parse_diag("st=abc seq=1 ax=0 ay=0 az=0 on=1", &s));
}

static void test_four_way_axes_and_custom_map(void) {
    sheng_imu_axis_map_t m = sheng_imu_default_axis_map();
    bool gate = false;

    /* Verified Portrait-natural sm8550_icm4x6xx_0.json mapping (display-rotation=270):
     * +Y -> 1 Portrait (USB-C DOWN), -Y -> 2 PortraitUD (USB-C UP),
     * +X -> 3 LandscapeUpright (USB-C RIGHT), -X -> 4 LandscapeInverted (USB-C LEFT). */
    assert(sheng_orient_classify_accel(&m, 0, 9807, 0, &gate) == SHENG_ORIENT_PORTRAIT && gate);
    assert(sheng_orient_classify_accel(&m, 0, -9807, 0, &gate) == SHENG_ORIENT_PORTRAIT_UPSIDE_DOWN && gate);
    assert(sheng_orient_classify_accel(&m, 9807, 0, 0, &gate) == SHENG_ORIENT_LANDSCAPE_UPRIGHT && gate);
    assert(sheng_orient_classify_accel(&m, -9807, 0, 0, &gate) == SHENG_ORIENT_LANDSCAPE_INVERTED && gate);

    /* Custom 90-deg rotated sensor map: rx = -raw[1], ry = +raw[0]. */
    sheng_imu_axis_map_t rot = m;
    rot.right_idx  = 1;
    rot.right_sign = -1;
    rot.up_idx     = 0;
    rot.up_sign    = 1;
    assert(sheng_orient_classify_accel(&rot, 9807, 0, 0, &gate) == SHENG_ORIENT_PORTRAIT && gate);
    assert(sheng_orient_classify_accel(&rot, -9807, 0, 0, &gate) == SHENG_ORIENT_PORTRAIT_UPSIDE_DOWN && gate);
    assert(sheng_orient_classify_accel(&rot, 0, -9807, 0, &gate) == SHENG_ORIENT_LANDSCAPE_UPRIGHT && gate);
    assert(sheng_orient_classify_accel(&rot, 0, 9807, 0, &gate) == SHENG_ORIENT_LANDSCAPE_INVERTED && gate);
}

static void test_gravity_gate_and_overflow_safety(void) {
    sheng_imu_axis_map_t m = sheng_imu_default_axis_map();
    bool gate = false;

    /* Freefall (0g) and below 0.7g rejected */
    assert(sheng_orient_classify_accel(&m, 0, 0, 0, &gate) == 0 && !gate);
    assert(sheng_orient_classify_accel(&m, 0, 6800, 0, &gate) == 0 && !gate);
    assert(sheng_orient_classify_accel(&m, 6800, 0, 0, &gate) == 0 && !gate);
    /* Just inside 0.7g..1.3g accepted */
    assert(sheng_orient_classify_accel(&m, 0, 6900, 0, &gate) == SHENG_ORIENT_PORTRAIT && gate);
    assert(sheng_orient_classify_accel(&m, 0, 12700, 0, &gate) == SHENG_ORIENT_PORTRAIT && gate);
    assert(sheng_orient_classify_accel(&m, 6900, 0, 0, &gate) == SHENG_ORIENT_LANDSCAPE_UPRIGHT && gate);
    assert(sheng_orient_classify_accel(&m, 12700, 0, 0, &gate) == SHENG_ORIENT_LANDSCAPE_UPRIGHT && gate);
    /* High-g shake (>1.3g) and INT32 extremes safely rejected without UB */
    assert(sheng_orient_classify_accel(&m, 0, 13000, 0, &gate) == 0 && !gate);
    assert(sheng_orient_classify_accel(&m, 13000, 0, 0, &gate) == 0 && !gate);
    assert(sheng_orient_classify_accel(&m, INT32_MAX, INT32_MIN, INT32_MAX, &gate) == 0 && !gate);
}

static void test_flat_zone_and_hysteresis(void) {
    sheng_imu_axis_map_t m = sheng_imu_default_axis_map();
    bool gate = false;

    /* Flat on table: FaceUp (+Z) and FaceDown (-Z). */
    assert(sheng_orient_classify_accel(&m, 0, 0, 9807, &gate) == SHENG_ORIENT_FACE_UP && gate);
    assert(sheng_orient_classify_accel(&m, 0, 0, -9807, &gate) == SHENG_ORIENT_FACE_DOWN && gate);

    /* Slight ~15 deg tilt: planar ~= 2538 < 0.42*9807 (4119) -> still FaceUp. */
    assert(sheng_orient_classify_accel(&m, 0, 2538, 9473, &gate) == SHENG_ORIENT_FACE_UP && gate);
    assert(sheng_orient_classify_accel(&m, 2538, 0, 9473, &gate) == SHENG_ORIENT_FACE_UP && gate);
    /* ~30 deg tilt: planar = 4903 >= 0.42*9807 (4119) -> Portrait (+Y, 1) / Landscape (+X, 3). */
    assert(sheng_orient_classify_accel(&m, 0, 4903, 8493, &gate) == SHENG_ORIENT_PORTRAIT && gate);
    assert(sheng_orient_classify_accel(&m, 4903, 0, 8493, &gate) == SHENG_ORIENT_LANDSCAPE_UPRIGHT && gate);

    /* 45 deg diagonal: |ax| == |ay| -> deadband (0). */
    assert(sheng_orient_classify_accel(&m, 6935, 6935, 0, &gate) == 0 && gate);
    /* Ratio 1.5x (< 1.6x) -> deadband (0). */
    assert(sheng_orient_classify_accel(&m, 5440, 8160, 0, &gate) == 0 && gate);
    assert(sheng_orient_classify_accel(&m, 8160, 5440, 0, &gate) == 0 && gate);
    /* Ratio 1.65x (>= 1.6x) -> cleanly commits to +Y (1) or +X (3). */
    assert(sheng_orient_classify_accel(&m, 5090, 8398, 0, &gate) == SHENG_ORIENT_PORTRAIT && gate);
    assert(sheng_orient_classify_accel(&m, 8398, 5090, 0, &gate) == SHENG_ORIENT_LANDSCAPE_UPRIGHT && gate);
}

static void test_debounce_flat_hold_and_stale_seq(void) {
    sheng_orient_filter_t f;
    sheng_orient_filter_init(&f, SHENG_ORIENT_LANDSCAPE_UPRIGHT, NULL, 300);
    assert(f.committed_orient == SHENG_ORIENT_LANDSCAPE_UPRIGHT);

    /* Stale / inactive samples ignored. */
    sheng_imu_sample_t off = make_sample(1, 0, 9807, 0);
    off.on = 0;
    sheng_orient_result_t r = sheng_orient_filter_feed(&f, &off, 100);
    assert(!r.accepted && !r.changed && f.committed_orient == SHENG_ORIENT_LANDSCAPE_UPRIGHT);

    sheng_imu_sample_t boot = make_sample(1, 0, 9807, 0);
    boot.st = 3;
    r = sheng_orient_filter_feed(&f, &boot, 100);
    assert(!r.accepted && !r.changed);

    /* Rotate to Portrait (+Y, USB-C DOWN) and verify 300 ms debounce. */
    sheng_imu_sample_t s1 = make_sample(10, 0, 9807, 0);
    r = sheng_orient_filter_feed(&f, &s1, 1000);
    assert(r.accepted && !r.changed && f.committed_orient == SHENG_ORIENT_LANDSCAPE_UPRIGHT);

    /* Duplicate seq must NOT advance debounce even after 500 ms. */
    r = sheng_orient_filter_feed(&f, &s1, 1500);
    assert(!r.accepted && !r.changed && f.committed_orient == SHENG_ORIENT_LANDSCAPE_UPRIGHT);

    /* 200 ms elapsed (< 300 ms): still pending. */
    sheng_imu_sample_t s2 = make_sample(11, 0, 9807, 0);
    r = sheng_orient_filter_feed(&f, &s2, 1200);
    assert(r.accepted && !r.changed && f.committed_orient == SHENG_ORIENT_LANDSCAPE_UPRIGHT);

    /* 300 ms elapsed: commits Portrait (1)! */
    sheng_imu_sample_t s3 = make_sample(12, 0, 9807, 0);
    r = sheng_orient_filter_feed(&f, &s3, 1300);
    assert(r.accepted && r.changed && r.committed_orient == SHENG_ORIENT_PORTRAIT);

    /* Lay flat (FaceUp): holds Portrait (1) without snapping! */
    sheng_imu_sample_t s4 = make_sample(13, 0, 0, 9807);
    r = sheng_orient_filter_feed(&f, &s4, 1600);
    assert(r.accepted && r.is_flat && !r.changed);
    assert(r.raw_pose == SHENG_ORIENT_FACE_UP);
    assert(f.committed_orient == SHENG_ORIENT_PORTRAIT);

    /* Start rotating to inverted landscape (-X, 4), interrupt with high-g shake -> resets debounce! */
    sheng_imu_sample_t s5 = make_sample(14, -9807, 0, 0);
    r = sheng_orient_filter_feed(&f, &s5, 2000);
    assert(r.accepted && !r.changed);
    sheng_imu_sample_t shake = make_sample(15, -25000, 0, 0);
    r = sheng_orient_filter_feed(&f, &shake, 2200);
    assert(!r.accepted && !r.changed);
    sheng_imu_sample_t s6 = make_sample(16, -9807, 0, 0);
    r = sheng_orient_filter_feed(&f, &s6, 2350);
    assert(r.accepted && !r.changed && f.committed_orient == SHENG_ORIENT_PORTRAIT);
    sheng_imu_sample_t s7 = make_sample(17, -9807, 0, 0);
    r = sheng_orient_filter_feed(&f, &s7, 2650);
    assert(r.accepted && r.changed && r.committed_orient == SHENG_ORIENT_LANDSCAPE_INVERTED);

    /* Rotate to PortraitUpsideDown (-Y, 2) and lay FaceDown -> holds 2. */
    sheng_imu_sample_t s7b = make_sample(18, 0, -9807, 0);
    r = sheng_orient_filter_feed(&f, &s7b, 2700);
    assert(r.accepted && !r.changed);
    sheng_imu_sample_t s7c = make_sample(19, 0, -9807, 0);
    r = sheng_orient_filter_feed(&f, &s7c, 3000);
    assert(r.accepted && r.changed && r.committed_orient == SHENG_ORIENT_PORTRAIT_UPSIDE_DOWN);
    sheng_imu_sample_t s7d = make_sample(20, 0, 0, -9807);
    r = sheng_orient_filter_feed(&f, &s7d, 3100);
    assert(r.accepted && r.is_flat && !r.changed && r.raw_pose == SHENG_ORIENT_FACE_DOWN);
    assert(f.committed_orient == SHENG_ORIENT_PORTRAIT_UPSIDE_DOWN);

    /* Return to upright landscape (+X, 3) across uint32_t seq wraparound. */
    f.last_seq = UINT32_MAX;
    sheng_imu_sample_t s8 = make_sample(1, 9807, 0, 0);
    r = sheng_orient_filter_feed(&f, &s8, 3400);
    assert(r.accepted && !r.changed);
    sheng_imu_sample_t s9 = make_sample(2, 9807, 0, 0);
    r = sheng_orient_filter_feed(&f, &s9, 3700);
    assert(r.accepted && r.changed && r.committed_orient == SHENG_ORIENT_LANDSCAPE_UPRIGHT);
}

int main(void) {
    test_parse_diag();
    test_four_way_axes_and_custom_map();
    test_gravity_gate_and_overflow_safety();
    test_flat_zone_and_hysteresis();
    test_debounce_flat_hold_and_stale_seq();
    puts("PASS: orient_math_host (all checks OK)");
    return 0;
}
