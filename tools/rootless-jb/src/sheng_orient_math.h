/* SPDX-License-Identifier: MIT
 * sheng_orient_math.h - Pure-C11 integer IMU orientation math & kern.unixnu_imu parser
 * for Xiaomi Pad 6S Pro 12.4 (sheng, SM8550, iPadOS 27.3.1 / 24C101).
 *
 * Shared between ShengOrientationFix.m (com.apple.springboard) and host ASan/UBSan tests.
 * Zero floating-point operations, zero dynamic allocations, zero external dependencies.
 */
#ifndef SHENG_ORIENT_MATH_H
#define SHENG_ORIENT_MATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* UIDeviceOrientation / UIInterfaceOrientation numeric values on sheng (display-rotation=270):
 *   0 = Unknown
 *   1 = Portrait
 *   2 = PortraitUpsideDown
 *   3 = LandscapeLeft (UIDevice) / LandscapeRight (UIInterface) — upright natural landscape
 *   4 = LandscapeRight (UIDevice) / LandscapeLeft (UIInterface) — upside-down landscape
 *   5 = FaceUp
 *   6 = FaceDown
 */
#define SHENG_ORIENT_UNKNOWN              0
#define SHENG_ORIENT_PORTRAIT             1
#define SHENG_ORIENT_PORTRAIT_UPSIDE_DOWN 2
#define SHENG_ORIENT_LANDSCAPE_UPRIGHT    3
#define SHENG_ORIENT_LANDSCAPE_INVERTED   4
#define SHENG_ORIENT_FACE_UP              5
#define SHENG_ORIENT_FACE_DOWN            6

/* Standard gravity in mm/s^2 (1g = 9.80665 m/s^2 ~= 9807 mm/s^2). */
#define SHENG_IMU_1G_MMS2        9807LL
/* Gravity magnitude gate: 0.7g .. 1.3g (6865 .. 12749 mm/s^2). */
#define SHENG_IMU_MIN_G_MMS2     6865LL
#define SHENG_IMU_MAX_G_MMS2     12749LL
#define SHENG_IMU_MIN_G2         (SHENG_IMU_MIN_G_MMS2 * SHENG_IMU_MIN_G_MMS2)
#define SHENG_IMU_MAX_G2         (SHENG_IMU_MAX_G_MMS2 * SHENG_IMU_MAX_G_MMS2)
/* Clamp raw accel components to +/-100 m/s^2 (100000 mm/s^2) to prevent int64 squaring overflow. */
#define SHENG_IMU_MAX_COMPONENT  100000

/* Flat-zone threshold: hypot(rx, ry) >= 0.42 * |a|  <=>  (rx^2 + ry^2)*10000 >= 1764 * g2. */
#define SHENG_IMU_FLAT_NUM       1764LL
#define SHENG_IMU_FLAT_DEN       10000LL

/* Cross-axis hysteresis ratio: dominant >= 1.6 * perpendicular (~58 deg past horizontal). */
#define SHENG_IMU_HYST_NUM       16LL
#define SHENG_IMU_HYST_DEN       10LL

/* Default debounce window before committing an orientation transition (milliseconds). */
#define SHENG_IMU_DEBOUNCE_MS    300ULL

/* Compile-time configurable axis transform defaults matching the verified Portrait-natural
 * sm8550_icm4x6xx_0.json sensor frame on sheng (+X toward FrontCam / portrait right,
 * +Y toward Power button / away from USB-C / portrait up, +Z out of screen).
 * Under ADT display-rotation=270:
 *   +ax (+right) -> 3 LandscapeLeft/Upright   (USB-C RIGHT, FrontCam UP)
 *   -ax (-right) -> 4 LandscapeRight/Inverted (USB-C LEFT,  FrontCam DOWN)
 *   +ay (+up)    -> 1 Portrait                (USB-C DOWN)
 *   -ay (-up)    -> 2 PortraitUpsideDown      (USB-C UP)
 * Override via -DSHENG_IMU_AXIS_* / -DSHENG_IMU_ORIENT_* at compile time for calibration.
 */
#ifndef SHENG_IMU_AXIS_RIGHT_IDX
#define SHENG_IMU_AXIS_RIGHT_IDX   0
#endif
#ifndef SHENG_IMU_AXIS_RIGHT_SIGN
#define SHENG_IMU_AXIS_RIGHT_SIGN  1
#endif
#ifndef SHENG_IMU_AXIS_UP_IDX
#define SHENG_IMU_AXIS_UP_IDX      1
#endif
#ifndef SHENG_IMU_AXIS_UP_SIGN
#define SHENG_IMU_AXIS_UP_SIGN     1
#endif
#ifndef SHENG_IMU_AXIS_OUT_IDX
#define SHENG_IMU_AXIS_OUT_IDX     2
#endif
#ifndef SHENG_IMU_AXIS_OUT_SIGN
#define SHENG_IMU_AXIS_OUT_SIGN    1
#endif
#ifndef SHENG_IMU_ORIENT_POS_RIGHT
#define SHENG_IMU_ORIENT_POS_RIGHT SHENG_ORIENT_LANDSCAPE_UPRIGHT
#endif
#ifndef SHENG_IMU_ORIENT_NEG_RIGHT
#define SHENG_IMU_ORIENT_NEG_RIGHT SHENG_ORIENT_LANDSCAPE_INVERTED
#endif
#ifndef SHENG_IMU_ORIENT_POS_UP
#define SHENG_IMU_ORIENT_POS_UP    SHENG_ORIENT_PORTRAIT
#endif
#ifndef SHENG_IMU_ORIENT_NEG_UP
#define SHENG_IMU_ORIENT_NEG_UP    SHENG_ORIENT_PORTRAIT_UPSIDE_DOWN
#endif

typedef struct {
    uint8_t right_idx;
    int8_t  right_sign;
    uint8_t up_idx;
    int8_t  up_sign;
    uint8_t out_idx;
    int8_t  out_sign;
    int32_t orient_pos_right;
    int32_t orient_neg_right;
    int32_t orient_pos_up;
    int32_t orient_neg_up;
} sheng_imu_axis_map_t;

typedef struct {
    int32_t  st;
    uint32_t seq;
    int32_t  ax;
    int32_t  ay;
    int32_t  az;
    int32_t  orient;
    int32_t  dev_o;
    int32_t  on;
    uint32_t rx;
    uint32_t err;
} sheng_imu_sample_t;

typedef struct {
    sheng_imu_axis_map_t map;
    uint64_t debounce_ms;
    int32_t  committed_orient;   /* Always 1..4 */
    int32_t  last_pose;          /* 1..6 (includes FaceUp=5 / FaceDown=6) */
    int32_t  pending_orient;     /* 0 or 1..4 */
    uint64_t pending_since_ms;
    uint32_t last_seq;
    bool     has_seq;
    bool     has_valid_sample;
} sheng_orient_filter_t;

typedef struct {
    bool    accepted;            /* Sample passed streaming/seq/gravity checks */
    bool    is_flat;             /* True when sample fell in FaceUp/FaceDown flat zone */
    bool    changed;             /* True iff committed_orient transitioned to a new 1..4 value */
    int32_t raw_pose;            /* 0 (rejected/ambiguous), 1..4 (candidate), or 5..6 (flat) */
    int32_t committed_orient;    /* Current committed non-flat orientation (1..4) */
} sheng_orient_result_t;

static inline bool sheng_orient_is_non_flat(int32_t o) {
    return o >= SHENG_ORIENT_PORTRAIT && o <= SHENG_ORIENT_LANDSCAPE_INVERTED;
}

static inline bool sheng_orient_is_flat(int32_t o) {
    return o == SHENG_ORIENT_FACE_UP || o == SHENG_ORIENT_FACE_DOWN;
}

static inline sheng_imu_axis_map_t sheng_imu_default_axis_map(void) {
    sheng_imu_axis_map_t m;
    m.right_idx        = SHENG_IMU_AXIS_RIGHT_IDX;
    m.right_sign       = SHENG_IMU_AXIS_RIGHT_SIGN;
    m.up_idx           = SHENG_IMU_AXIS_UP_IDX;
    m.up_sign          = SHENG_IMU_AXIS_UP_SIGN;
    m.out_idx          = SHENG_IMU_AXIS_OUT_IDX;
    m.out_sign         = SHENG_IMU_AXIS_OUT_SIGN;
    m.orient_pos_right = SHENG_IMU_ORIENT_POS_RIGHT;
    m.orient_neg_right = SHENG_IMU_ORIENT_NEG_RIGHT;
    m.orient_pos_up    = SHENG_IMU_ORIENT_POS_UP;
    m.orient_neg_up    = SHENG_IMU_ORIENT_NEG_UP;
    return m;
}

static inline void sheng_orient_filter_init(sheng_orient_filter_t *f,
                                            int32_t initial_orient,
                                            const sheng_imu_axis_map_t *map,
                                            uint64_t debounce_ms) {
    if (!f) return;
    f->map              = map ? *map : sheng_imu_default_axis_map();
    f->debounce_ms      = debounce_ms ? debounce_ms : SHENG_IMU_DEBOUNCE_MS;
    f->committed_orient = sheng_orient_is_non_flat(initial_orient)
                              ? initial_orient
                              : SHENG_ORIENT_LANDSCAPE_UPRIGHT;
    f->last_pose        = f->committed_orient;
    f->pending_orient   = SHENG_ORIENT_UNKNOWN;
    f->pending_since_ms = 0;
    f->last_seq         = 0;
    f->has_seq          = false;
    f->has_valid_sample = false;
}

static inline int64_t sheng_imu_clamp_comp(int32_t v) {
    if (v > SHENG_IMU_MAX_COMPONENT) return SHENG_IMU_MAX_COMPONENT;
    if (v < -SHENG_IMU_MAX_COMPONENT) return -SHENG_IMU_MAX_COMPONENT;
    return (int64_t)v;
}

static inline int64_t sheng_imu_abs64(int64_t v) {
    return v < 0 ? -v : v;
}

static inline bool sheng_imu_parse_i32(const char *p, const char *end, int32_t *out) {
    if (!p || p >= end || !out) return false;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    } else if (*p == '+') {
        p++;
    }
    if (p >= end || *p < '0' || *p > '9') return false;
    uint64_t acc = 0;
    uint64_t limit = neg ? ((uint64_t)INT32_MAX + 1ULL) : (uint64_t)INT32_MAX;
    while (p < end) {
        if (*p < '0' || *p > '9') return false;
        acc = acc * 10ULL + (uint64_t)(*p - '0');
        if (acc > limit) return false;
        p++;
    }
    if (neg) {
        *out = (acc == ((uint64_t)INT32_MAX + 1ULL)) ? INT32_MIN : -(int32_t)acc;
    } else {
        *out = (int32_t)acc;
    }
    return true;
}

static inline bool sheng_imu_parse_u32(const char *p, const char *end, uint32_t *out) {
    if (!p || p >= end || !out) return false;
    if (*p < '0' || *p > '9') return false;
    uint64_t acc = 0;
    while (p < end) {
        if (*p < '0' || *p > '9') return false;
        acc = acc * 10ULL + (uint64_t)(*p - '0');
        if (acc > (uint64_t)UINT32_MAX) return false;
        p++;
    }
    *out = (uint32_t)acc;
    return true;
}

static inline bool sheng_imu_key_eq(const char *k, size_t klen, const char *lit) {
    size_t i = 0;
    for (; i < klen && lit[i] != '\0'; i++) {
        if (k[i] != lit[i]) return false;
    }
    return i == klen && lit[i] == '\0';
}

/* Parse single-line kern.unixnu_imu string:
 *   "st=%d seq=%u ax=%d ay=%d az=%d orient=%d dev_o=%d on=%d rx=%u err=%u"
 * Tolerates extra unknown keys and trailing whitespace/newlines.
 * Returns true iff all mandatory fields (st, seq, ax, ay, az, on) parsed cleanly.
 */
static inline bool sheng_imu_parse_diag(const char *line, sheng_imu_sample_t *out) {
    if (!line || !out) return false;
    out->st     = 0;
    out->seq    = 0;
    out->ax     = 0;
    out->ay     = 0;
    out->az     = 0;
    out->orient = 0;
    out->dev_o  = 0;
    out->on     = 0;
    out->rx     = 0;
    out->err    = 0;

    unsigned seen = 0;
    enum {
        SEEN_ST  = 1u << 0,
        SEEN_SEQ = 1u << 1,
        SEEN_AX  = 1u << 2,
        SEEN_AY  = 1u << 3,
        SEEN_AZ  = 1u << 4,
        SEEN_ON  = 1u << 5,
        SEEN_REQ = SEEN_ST | SEEN_SEQ | SEEN_AX | SEEN_AY | SEEN_AZ | SEEN_ON,
    };

    const char *p = line;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == '\0') break;
        const char *tok = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        const char *tok_end = p;

        const char *eq = tok;
        while (eq < tok_end && *eq != '=') eq++;
        if (eq == tok || eq >= tok_end) continue;

        size_t klen = (size_t)(eq - tok);
        const char *val = eq + 1;

        if (sheng_imu_key_eq(tok, klen, "st")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->st)) return false;
            seen |= SEEN_ST;
        } else if (sheng_imu_key_eq(tok, klen, "seq")) {
            if (!sheng_imu_parse_u32(val, tok_end, &out->seq)) return false;
            seen |= SEEN_SEQ;
        } else if (sheng_imu_key_eq(tok, klen, "ax")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->ax)) return false;
            seen |= SEEN_AX;
        } else if (sheng_imu_key_eq(tok, klen, "ay")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->ay)) return false;
            seen |= SEEN_AY;
        } else if (sheng_imu_key_eq(tok, klen, "az")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->az)) return false;
            seen |= SEEN_AZ;
        } else if (sheng_imu_key_eq(tok, klen, "orient")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->orient)) return false;
        } else if (sheng_imu_key_eq(tok, klen, "dev_o")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->dev_o)) return false;
        } else if (sheng_imu_key_eq(tok, klen, "on")) {
            if (!sheng_imu_parse_i32(val, tok_end, &out->on)) return false;
            seen |= SEEN_ON;
        } else if (sheng_imu_key_eq(tok, klen, "rx")) {
            if (!sheng_imu_parse_u32(val, tok_end, &out->rx)) return false;
        } else if (sheng_imu_key_eq(tok, klen, "err")) {
            if (!sheng_imu_parse_u32(val, tok_end, &out->err)) return false;
        }
    }

    return (seen & SEEN_REQ) == SEEN_REQ;
}

/* Classify a single (ax, ay, az) sample in mm/s^2 using integer-only math:
 *   - Returns 0 if outside gravity gate (0.7g..1.3g) or inside cross-axis hysteresis deadband.
 *   - Returns 5 (FaceUp) or 6 (FaceDown) if inside flat zone (hypot(rx, ry) < 0.42*|a|).
 *   - Returns 1..4 if cleanly tilted past the 1.6x cross-axis threshold.
 *   - Sets *out_in_gravity_gate = true iff sample passed the 0.7g..1.3g gate.
 */
static inline int32_t sheng_orient_classify_accel(const sheng_imu_axis_map_t *map,
                                                  int32_t ax,
                                                  int32_t ay,
                                                  int32_t az,
                                                  bool *out_in_gravity_gate) {
    if (out_in_gravity_gate) *out_in_gravity_gate = false;
    if (!map) return SHENG_ORIENT_UNKNOWN;
    if (map->right_idx > 2 || map->up_idx > 2 || map->out_idx > 2) return SHENG_ORIENT_UNKNOWN;

    int64_t raw[3] = {
        sheng_imu_clamp_comp(ax),
        sheng_imu_clamp_comp(ay),
        sheng_imu_clamp_comp(az),
    };
    int64_t rx = raw[map->right_idx] * (int64_t)(map->right_sign < 0 ? -1 : 1);
    int64_t ry = raw[map->up_idx]    * (int64_t)(map->up_sign    < 0 ? -1 : 1);
    int64_t rz = raw[map->out_idx]   * (int64_t)(map->out_sign   < 0 ? -1 : 1);

    int64_t planar2 = rx * rx + ry * ry;
    int64_t g2      = planar2 + rz * rz;
    if (g2 < SHENG_IMU_MIN_G2 || g2 > SHENG_IMU_MAX_G2) {
        return SHENG_ORIENT_UNKNOWN;
    }
    if (out_in_gravity_gate) *out_in_gravity_gate = true;

    /* Flat-zone filter: require hypot(rx, ry) >= 0.42 * |a|. */
    if (planar2 * SHENG_IMU_FLAT_DEN < SHENG_IMU_FLAT_NUM * g2) {
        return (rz >= 0) ? SHENG_ORIENT_FACE_UP : SHENG_ORIENT_FACE_DOWN;
    }

    int64_t abs_x = sheng_imu_abs64(rx);
    int64_t abs_y = sheng_imu_abs64(ry);

    /* Cross-axis hysteresis: dominant axis >= 1.6x perpendicular axis. */
    if (abs_y * SHENG_IMU_HYST_DEN >= abs_x * SHENG_IMU_HYST_NUM) {
        return (ry >= 0) ? map->orient_pos_up : map->orient_neg_up;
    }
    if (abs_x * SHENG_IMU_HYST_DEN >= abs_y * SHENG_IMU_HYST_NUM) {
        return (rx >= 0) ? map->orient_pos_right : map->orient_neg_right;
    }

    /* Diagonal hysteresis deadband: hold previous orientation. */
    return SHENG_ORIENT_UNKNOWN;
}

/* Feed one parsed kern.unixnu_imu sample at monotonic timestamp now_ms. */
static inline sheng_orient_result_t sheng_orient_filter_feed(sheng_orient_filter_t *f,
                                                             const sheng_imu_sample_t *s,
                                                             uint64_t now_ms) {
    sheng_orient_result_t res;
    res.accepted         = false;
    res.is_flat          = false;
    res.changed          = false;
    res.raw_pose         = SHENG_ORIENT_UNKNOWN;
    res.committed_orient = f ? f->committed_orient : SHENG_ORIENT_LANDSCAPE_UPRIGHT;

    if (!f || !s) return res;

    /* Require active streaming sensor with advancing sequence number. */
    if (s->on == 0 || s->st < 5 || s->seq == 0) {
        return res;
    }
    if (f->has_seq && s->seq == f->last_seq) {
        return res;
    }
    f->last_seq = s->seq;
    f->has_seq  = true;

    bool in_gate = false;
    int32_t pose = sheng_orient_classify_accel(&f->map, s->ax, s->ay, s->az, &in_gate);
    if (!in_gate) {
        /* Shake / freefall / transient acceleration: cancel pending debounce & hold. */
        f->pending_orient = SHENG_ORIENT_UNKNOWN;
        return res;
    }

    res.accepted        = true;
    res.raw_pose        = pose;
    f->has_valid_sample = true;

    if (sheng_orient_is_flat(pose)) {
        res.is_flat       = true;
        f->last_pose      = pose;
        f->pending_orient = SHENG_ORIENT_UNKNOWN;
        return res;
    }

    if (!sheng_orient_is_non_flat(pose)) {
        /* Diagonal hysteresis deadband: cancel pending switch & hold current orientation. */
        f->pending_orient = SHENG_ORIENT_UNKNOWN;
        return res;
    }

    f->last_pose = pose;

    if (pose == f->committed_orient) {
        f->pending_orient = SHENG_ORIENT_UNKNOWN;
        return res;
    }

    if (f->pending_orient != pose) {
        f->pending_orient   = pose;
        f->pending_since_ms = now_ms;
        return res;
    }

    if (now_ms < f->pending_since_ms) {
        f->pending_since_ms = now_ms;
        return res;
    }

    if ((now_ms - f->pending_since_ms) >= f->debounce_ms) {
        f->committed_orient  = pose;
        f->pending_orient    = SHENG_ORIENT_UNKNOWN;
        res.changed          = true;
        res.committed_orient = pose;
    }
    return res;
}

#endif /* SHENG_ORIENT_MATH_H */
