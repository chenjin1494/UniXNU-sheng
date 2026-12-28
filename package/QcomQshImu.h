/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C11, zero-allocation, integer-only QSH IMU (accel + device_orient) protobuf codec,
 * IEEE-754 binary32 -> int32 mm/s^2 bit-level converter, and pure-integer orientation solver
 * for SM8550 ADSP (TDK ICM-4x6xx behind SSC SPI3). Zero floating-point instructions used. */
#ifndef QCOM_QSH_IMU_H
#define QCOM_QSH_IMU_H

#include <stddef.h>
#include <stdint.h>
#include "QcomQshAls.h"

#ifdef __cplusplus
extern "C" {
#endif

/* QSH / SEE message IDs specific to IMU / device_orient */
#define QSH_MSGID_DEVICE_ORIENT_EVENT   776u

/* IEEE-754 binary32 sample-rate bit patterns (no FP literals needed in kernel C) */
#define QSH_IMU_RATE_5HZ_F32_BITS       0x40A00000u  /*  5.0f Hz */
#define QSH_IMU_RATE_10HZ_F32_BITS      0x41200000u  /* 10.0f Hz */
#define QSH_IMU_RATE_20HZ_F32_BITS      0x41A00000u  /* 20.0f Hz */

/* Sensor data_type strings registered by SM8550 ADSP sensor_pd */
#define SHENG_IMU_ACCEL_DATA_TYPE       "accel"
#define SHENG_IMU_ORIENT_DATA_TYPE      "device_orient"

/* Driver lifecycle stages (aligned with ShengAls.c native_als_stats[1]) */
#define SHENG_IMU_ST_DISABLED           0
#define SHENG_IMU_ST_READY              1   /* QRTR port 0x4002 registered, waiting for svc 400 */
#define SHENG_IMU_ST_SVC_UP             2   /* SNS_CLIENT_SVC (400) announced */
#define SHENG_IMU_ST_SUID_SENT          3   /* accel SUID_REQ sent */
#define SHENG_IMU_ST_SUID_FOUND         4   /* accel SUID resolved (or paused while display off) */
#define SHENG_IMU_ST_ENABLED            5   /* accel STD_SENSOR_CFG sent */
#define SHENG_IMU_ST_STREAMING          6   /* live accel samples arriving */

/* Acceleration scaling and orientation math bounds (mm/s^2; 1g = 9.80665 m/s^2 ~= 9807 mm/s^2) */
#define SHENG_IMU_MAX_ABS_MM_S2         1000000    /* +/-1000 m/s^2 (~102g), keeps int64 mag^2 overflow-free */
#define SHENG_IMU_GRAV_MIN_MM_S2        6865       /* 0.7g */
#define SHENG_IMU_GRAV_MAX_MM_S2        12749      /* 1.3g */
#define SHENG_IMU_GRAV_MIN_SQ           ((int64_t)SHENG_IMU_GRAV_MIN_MM_S2 * (int64_t)SHENG_IMU_GRAV_MIN_MM_S2)
#define SHENG_IMU_GRAV_MAX_SQ           ((int64_t)SHENG_IMU_GRAV_MAX_MM_S2 * (int64_t)SHENG_IMU_GRAV_MAX_MM_S2)
/* Flat-zone gate: hypot(ax, ay) >= 0.42 * |a|  <=>  10000 * (ax^2 + ay^2) >= 1764 * |a|^2 (~24.8 deg) */
#define SHENG_IMU_FLAT_NUM              1764LL
#define SHENG_IMU_FLAT_DEN              10000LL
/* Cross-axis hysteresis: dominant axis >= 1.6 * perpendicular axis (~58.0 deg past horizontal) */
#define SHENG_IMU_HYST_NUM              16LL
#define SHENG_IMU_HYST_DEN              10LL
#define SHENG_IMU_DEBOUNCE_SAMPLES      3u         /* 3 samples @ 10 Hz = 300 ms */

/* Orientation enum matching iPadOS UIDeviceOrientation / ShengOrientationFix (display-rotation=270) */
#define SHENG_IMU_ORIENT_UNKNOWN        0
#define SHENG_IMU_ORIENT_PORTRAIT       1
#define SHENG_IMU_ORIENT_PORTRAIT_UD    2
#define SHENG_IMU_ORIENT_LANDSCAPE_L    3          /* sheng upright natural landscape */
#define SHENG_IMU_ORIENT_LANDSCAPE_R    4          /* sheng upside-down landscape */

/* Convert IEEE-754 binary32 bits to signed int32_t scaled by 1000 (round half away from zero),
 * clamped to [-max_abs, +max_abs], using purely integer bit operations (zero FP instructions).
 * max_abs must be in [1, 2000000000].
 * Returns 1 on finite input (including +/-0.0 and subnormals), 0 on NaN, +/-Inf, or bad arguments. */
static inline int qsh_f32_bits_to_milli_s32(uint32_t bits, int32_t max_abs, int32_t *out_milli)
{
    if (!out_milli || max_abs <= 0 || max_abs > 2000000000) return 0;

    const uint32_t sign = bits >> 31;
    const uint32_t exp = (bits >> 23) & 0xFFu;
    const uint32_t frac = bits & 0x7FFFFFu;

    if (exp == 0xFFu) return 0; /* NaN or +/-Inf */
    if (exp == 0u) {
        /* +/-0.0 or subnormal (< 1.2e-38 * 1000 < 1.2e-35 -> rounds to 0) */
        *out_milli = 0;
        return 1;
    }

    const int e = (int)exp - 127;
    /* |v| < 2^-11 (~0.00048828) => |v| * 1000 < 0.4883 < 0.5 => rounds to 0 */
    if (e < -11) {
        *out_milli = 0;
        return 1;
    }
    /* |v| >= 2^21 (2,097,152) => |v| * 1000 >= 2,097,152,000 > max_abs (<= 2,000,000,000) */
    if (e >= 21) {
        *out_milli = sign ? -max_abs : max_abs;
        return 1;
    }

    /* -11 <= e <= 20 => shift = e - 23 is in [-34, -3] => rs is in [3, 34].
     * sig = (2^23 + frac) * 1000 <= 16,777,215,000; round <= 2^33 = 8,589,934,592;
     * sig + round < 2.6e10 << UINT64_MAX (overflow-free). */
    const uint64_t sig = (uint64_t)(0x800000u | frac) * 1000ull;
    const unsigned rs = (unsigned)(23 - e);
    const uint64_t round = 1ull << (rs - 1u);
    uint64_t mag = (sig + round) >> rs;
    if (mag > (uint64_t)max_abs) mag = (uint64_t)max_abs;

    if (mag == 0u) {
        *out_milli = 0;
    } else {
        *out_milli = sign ? -(int32_t)mag : (int32_t)mag;
    }
    return 1;
}

/* Convert IEEE-754 binary32 m/s^2 bits to signed int32_t mm/s^2 (clamped to +/-SHENG_IMU_MAX_ABS_MM_S2). */
static inline int qsh_f32_bits_to_mm_s2(uint32_t bits, int32_t *out_mm_s2)
{
    return qsh_f32_bits_to_milli_s32(bits, SHENG_IMU_MAX_ABS_MM_S2, out_mm_s2);
}

/* ---- QSH IMU protobuf encoders (reusing QcomQshPb.h / QcomQshAls.h, SSC + NO_WAKEUP) ---- */

static inline size_t qsh_imu_encode_suid_lookup(uint8_t *out, size_t cap, const char *data_type)
{
    return qsh_pb_encode_suid_lookup_ex(out, cap, data_type, 1,
                                        QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP);
}

static inline size_t qsh_imu_encode_accel_cfg(uint8_t *out, size_t cap, QshSuid accel_suid,
                                              uint32_t sample_rate_f32_bits)
{
    return qsh_pb_encode_sensor_cfg_ex(out, cap, accel_suid, sample_rate_f32_bits,
                                       QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP);
}

static inline size_t qsh_imu_encode_device_orient_cfg(uint8_t *out, size_t cap, QshSuid orient_suid)
{
    return qsh_pb_encode_client_req_ex(out, cap, orient_suid, QSH_MSGID_STD_ON_CHANGE_CFG,
                                       QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP, NULL, 0u);
}

static inline size_t qsh_imu_encode_client_disable(uint8_t *out, size_t cap, QshSuid sensor_suid)
{
    return qsh_pb_encode_client_req_ex(out, cap, sensor_suid, QSH_MSGID_CLIENT_DISABLE_REQ,
                                       QSH_CLIENT_PROC_SSC, QSH_DELIVERY_NO_WAKEUP, NULL, 0u);
}

/* ---- QSH IMU event decoder (handles batched STD_SENSOR_EVENT + DEVICE_ORIENT_EVENT) ---- */

typedef struct {
    QshSuid  src_suid;
    int      has_suid_resp;
    char     suid_data_type[32];
    QshSuid  found_suid;
    uint32_t suid_count;

    int      has_sensor_data;
    uint32_t data_count;
    uint32_t data_bits[4];   /* latest STD_SENSOR_EVENT raw IEEE-754 float bits */
    uint32_t accuracy;
    uint32_t sample_events;

    int      has_device_orient_ev;
    int32_t  device_orient_state; /* raw sns_device_orient_event.state (field 1 varint) */

    uint32_t ev_count;
    uint32_t last_msg_id;
    uint32_t error_code;
} QshImuEventParsed;

static inline int qsh_imu_parse_client_event(const uint8_t *pb, size_t pb_len, QshImuEventParsed *out)
{
    if (!pb || !out) return -1;
    for (size_t i = 0; i < sizeof(*out); ++i) ((uint8_t *)out)[i] = 0u;

    qshpb_reader r;
    qshpb_reader_init(&r, pb, pb_len);
    uint32_t f = 0, w = 0;
    int rc;
    while ((rc = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
        if (f == 1u && w == QSHPB_WT_LEN) {
            qshpb_reader sub;
            if (qshpb_get_submsg(&r, w, &sub) != QSHPB_OK) return -1;
            if (qsh_pb_parse_suid_msg(&sub, &out->src_suid) != 0) return -1;
        } else if (f == 2u && w == QSHPB_WT_LEN) {
            qshpb_reader ev;
            if (qshpb_get_submsg(&r, w, &ev) != QSHPB_OK) return -1;
            uint32_t ef = 0, ew = 0, msg_id = 0;
            const uint8_t *pay = NULL;
            size_t plen = 0;
            while ((rc = qshpb_next_field(&ev, &ef, &ew)) == QSHPB_OK) {
                if (ef == 1u && ew == QSHPB_WT_I32) {
                    if (qshpb_get_fixed32(&ev, ew, &msg_id) != QSHPB_OK) return -1;
                } else if (ef == 3u && ew == QSHPB_WT_LEN) {
                    if (qshpb_get_bytes(&ev, ew, &pay, &plen) != QSHPB_OK) return -1;
                } else {
                    if (qshpb_skip(&ev, ew) != QSHPB_OK) return -1;
                }
            }
            if (rc != QSHPB_END) return -1;

            out->last_msg_id = msg_id;
            out->ev_count++;

            if (msg_id == QSH_MSGID_SUID_EVENT && pay && plen > 0u) {
                qshpb_reader sr;
                qshpb_reader_init(&sr, pay, plen);
                uint32_t sf = 0, sw = 0;
                while ((rc = qshpb_next_field(&sr, &sf, &sw)) == QSHPB_OK) {
                    if (sf == 1u && sw == QSHPB_WT_LEN) {
                        const uint8_t *dt = NULL;
                        size_t dlen = 0;
                        if (qshpb_get_bytes(&sr, sw, &dt, &dlen) != QSHPB_OK) return -1;
                        size_t cpy = dlen < sizeof(out->suid_data_type) - 1u ? dlen : sizeof(out->suid_data_type) - 1u;
                        for (size_t k = 0; k < cpy; ++k) out->suid_data_type[k] = (char)dt[k];
                        out->suid_data_type[cpy] = '\0';
                    } else if (sf == 2u && sw == QSHPB_WT_LEN) {
                        qshpb_reader ssub;
                        QshSuid cand = {0u, 0u};
                        if (qshpb_get_submsg(&sr, sw, &ssub) != QSHPB_OK) return -1;
                        if (qsh_pb_parse_suid_msg(&ssub, &cand) != 0) return -1;
                        out->suid_count++;
                        if (!out->has_suid_resp ||
                            ((out->found_suid.low == 0u && out->found_suid.high == 0u) &&
                             (cand.low != 0u || cand.high != 0u))) {
                            out->found_suid = cand;
                            out->has_suid_resp = 1;
                        }
                    } else {
                        if (qshpb_skip(&sr, sw) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            } else if ((msg_id == 129u || msg_id == 770u) && pay && plen > 0u) {
                qshpb_reader er;
                qshpb_reader_init(&er, pay, plen);
                uint32_t erf = 0, erw = 0;
                while ((rc = qshpb_next_field(&er, &erf, &erw)) == QSHPB_OK) {
                    if (erf == 1u && erw == QSHPB_WT_VARINT) {
                        uint64_t code = 0;
                        if (qshpb_get_uint64(&er, erw, &code) != QSHPB_OK) return -1;
                        out->error_code = (uint32_t)code;
                    } else {
                        if (qshpb_skip(&er, erw) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            } else if (msg_id == QSH_MSGID_STD_SENSOR_EVENT && pay && plen > 0u) {
                /* Keep latest complete sample when multiple STD_SENSOR_EVENTs are batched in one IND. */
                uint32_t tmp_bits[4] = {0u, 0u, 0u, 0u};
                uint32_t tmp_cnt = 0u;
                uint32_t tmp_acc = out->accuracy;
                int tmp_has = 0;
                qshpb_reader dr;
                qshpb_reader_init(&dr, pay, plen);
                uint32_t df = 0, dw = 0;
                while ((rc = qshpb_next_field(&dr, &df, &dw)) == QSHPB_OK) {
                    if (df == 1u && dw == QSHPB_WT_LEN) {
                        const uint8_t *fp = NULL;
                        size_t flen = 0;
                        if (qshpb_get_bytes(&dr, dw, &fp, &flen) != QSHPB_OK) return -1;
                        if (flen % 4u != 0u) return -1;
                        const size_t cnt = flen / 4u;
                        for (size_t k = 0; k < cnt && tmp_cnt < 4u; ++k) {
                            tmp_bits[tmp_cnt++] = qsh_rd32(fp + k * 4u);
                        }
                        tmp_has = 1;
                    } else if (df == 1u && dw == QSHPB_WT_I32) {
                        uint32_t bits = 0;
                        if (qshpb_get_fixed32(&dr, dw, &bits) != QSHPB_OK) return -1;
                        if (tmp_cnt < 4u) tmp_bits[tmp_cnt++] = bits;
                        tmp_has = 1;
                    } else if (df == 2u && dw == QSHPB_WT_VARINT) {
                        uint64_t st = 0;
                        if (qshpb_get_uint64(&dr, dw, &st) != QSHPB_OK) return -1;
                        tmp_acc = (uint32_t)st;
                    } else {
                        if (qshpb_skip(&dr, dw) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
                if (tmp_has) {
                    out->has_sensor_data = 1;
                    out->data_count = tmp_cnt;
                    for (uint32_t k = 0; k < 4u; ++k) out->data_bits[k] = tmp_bits[k];
                    out->accuracy = tmp_acc;
                    out->sample_events++;
                }
            } else if (msg_id == QSH_MSGID_DEVICE_ORIENT_EVENT && pay && plen > 0u) {
                /* sns_device_orient_event { required sns_device_orient_event_type state = 1; }
                 * Negative enum (-1 = UNKNOWN) encodes as 10-byte 64-bit two's-complement varint. */
                qshpb_reader orr;
                qshpb_reader_init(&orr, pay, plen);
                uint32_t of = 0, ow = 0;
                while ((rc = qshpb_next_field(&orr, &of, &ow)) == QSHPB_OK) {
                    if (of == 1u && ow == QSHPB_WT_VARINT) {
                        uint64_t raw = 0;
                        if (qshpb_get_uint64(&orr, ow, &raw) != QSHPB_OK) return -1;
                        out->device_orient_state = (int32_t)(uint32_t)raw;
                        out->has_device_orient_ev = 1;
                    } else {
                        if (qshpb_skip(&orr, ow) != QSHPB_OK) return -1;
                    }
                }
                if (rc != QSHPB_END) return -1;
            }
        } else {
            if (qshpb_skip(&r, w) != QSHPB_OK) return -1;
        }
    }
    return (rc == QSHPB_END) ? 0 : -1;
}

/* Decode 3-axis accel triplet (m/s^2 IEEE-754 floats -> mm/s^2 int32). Returns 1 on success, 0 on error. */
static inline int qsh_imu_decode_accel_mm_s2(const QshImuEventParsed *ev,
                                             int32_t *ax, int32_t *ay, int32_t *az)
{
    if (!ev || !ax || !ay || !az) return 0;
    if (!ev->has_sensor_data || ev->data_count < 3u) return 0;
    int32_t x = 0, y = 0, z = 0;
    if (!qsh_f32_bits_to_mm_s2(ev->data_bits[0], &x)) return 0;
    if (!qsh_f32_bits_to_mm_s2(ev->data_bits[1], &y)) return 0;
    if (!qsh_f32_bits_to_mm_s2(ev->data_bits[2], &z)) return 0;
    *ax = x;
    *ay = y;
    *az = z;
    return 1;
}

/* Decode device_orient scalar from either QSH_MSGID_DEVICE_ORIENT_EVENT (776) or
 * QSH_MSGID_STD_SENSOR_EVENT (1025, data[0]). Returns 1 if a valid state [-1..6] was decoded. */
static inline int qsh_imu_decode_device_orient(const QshImuEventParsed *ev, int32_t *out_state)
{
    if (!ev || !out_state) return 0;
    int32_t st = 0;
    if (ev->has_device_orient_ev) {
        st = ev->device_orient_state;
    } else if (ev->has_sensor_data && ev->data_count >= 1u) {
        int32_t milli = 0;
        if (!qsh_f32_bits_to_milli_s32(ev->data_bits[0], 100000, &milli)) return 0;
        st = (milli >= 0) ? ((milli + 500) / 1000) : ((milli - 500) / 1000);
    } else {
        return 0;
    }
    if (st < -1 || st > 6) return 0;
    *out_state = st;
    return 1;
}

/* ---- Pure-integer kernel-side orientation summary helper ---- */

typedef struct {
    int32_t  orient;            /* current committed orientation (0=unknown, 1..4) */
    int32_t  pending_orient;    /* candidate orientation being debounced */
    uint32_t pending_count;     /* consecutive qualifying samples for pending_orient */
    uint32_t debounce_samples;  /* samples required to commit a switch (default 3) */
} ShengImuOrientState;

static inline void sheng_imu_orient_init(ShengImuOrientState *s, uint32_t debounce_samples)
{
    if (!s) return;
    s->orient = SHENG_IMU_ORIENT_UNKNOWN;
    s->pending_orient = SHENG_IMU_ORIENT_UNKNOWN;
    s->pending_count = 0u;
    s->debounce_samples = (debounce_samples >= 1u) ? debounce_samples : 1u;
}

static inline void sheng_imu_orient_reset_debounce(ShengImuOrientState *s)
{
    if (!s) return;
    s->pending_orient = SHENG_IMU_ORIENT_UNKNOWN;
    s->pending_count = 0u;
}

static inline int64_t qsh_imu_abs64(int32_t v)
{
    const int64_t v64 = (int64_t)v;
    return (v64 < 0) ? -v64 : v64;
}

/* Feed one accel sample in mm/s^2 (verified Portrait-natural sm8550_icm4x6xx_0.json frame:
 * +X=FrontCam, +Y=Power/away from USB-C, +Z=out of screen; under display-rotation=270:
 * +Y -> 1 Portrait, -Y -> 2 PortraitUD, +X -> 3 LandscapeLeft, -X -> 4 LandscapeRight).
 * Enforces:
 *   1. Gravity magnitude gate [0.7g .. 1.3g] (rejects shake/freefall)
 *   2. Flat-zone filter hypot(ax, ay) >= 0.42 * |a| (holds last non-flat orientation)
 *   3. Cross-axis hysteresis >= 1.6x when switching away from an established orientation
 *   4. Consecutive-sample debounce (default 3 samples = 300 ms @ 10 Hz)
 * Returns 1 if s->orient changed, 0 otherwise. */
static inline int sheng_imu_orient_update(ShengImuOrientState *s, int32_t ax, int32_t ay, int32_t az)
{
    if (!s) return 0;

    /* Clamp inputs defensively in case caller bypassed qsh_f32_bits_to_mm_s2 */
    if (ax > SHENG_IMU_MAX_ABS_MM_S2 || ax < -SHENG_IMU_MAX_ABS_MM_S2 ||
        ay > SHENG_IMU_MAX_ABS_MM_S2 || ay < -SHENG_IMU_MAX_ABS_MM_S2 ||
        az > SHENG_IMU_MAX_ABS_MM_S2 || az < -SHENG_IMU_MAX_ABS_MM_S2) {
        sheng_imu_orient_reset_debounce(s);
        return 0;
    }

    const int64_t x = (int64_t)ax;
    const int64_t y = (int64_t)ay;
    const int64_t z = (int64_t)az;
    const int64_t planar_sq = x * x + y * y;
    const int64_t mag_sq = planar_sq + z * z;

    /* 1. Gravity magnitude gate: 0.7g .. 1.3g */
    if (mag_sq < SHENG_IMU_GRAV_MIN_SQ || mag_sq > SHENG_IMU_GRAV_MAX_SQ) {
        sheng_imu_orient_reset_debounce(s);
        return 0;
    }

    /* 2. Flat-zone filter: hypot(ax, ay) >= 0.42 * |a| */
    if (planar_sq * SHENG_IMU_FLAT_DEN < mag_sq * SHENG_IMU_FLAT_NUM) {
        sheng_imu_orient_reset_debounce(s);
        return 0;
    }

    const int64_t abs_x = qsh_imu_abs64(ax);
    const int64_t abs_y = qsh_imu_abs64(ay);
    int32_t cand;
    int64_t dom;
    int64_t perp;
    if (abs_y >= abs_x) {
        cand = (ay >= 0) ? SHENG_IMU_ORIENT_PORTRAIT : SHENG_IMU_ORIENT_PORTRAIT_UD;
        dom = abs_y;
        perp = abs_x;
    } else {
        cand = (ax >= 0) ? SHENG_IMU_ORIENT_LANDSCAPE_L : SHENG_IMU_ORIENT_LANDSCAPE_R;
        dom = abs_x;
        perp = abs_y;
    }

    if (cand == s->orient) {
        sheng_imu_orient_reset_debounce(s);
        return 0;
    }

    /* 3. Cross-axis hysteresis when transitioning from a committed orientation */
    if (s->orient != SHENG_IMU_ORIENT_UNKNOWN) {
        if (dom * SHENG_IMU_HYST_DEN < perp * SHENG_IMU_HYST_NUM) {
            sheng_imu_orient_reset_debounce(s);
            return 0;
        }
    }

    /* 4. Consecutive-sample debounce */
    if (cand == s->pending_orient) {
        s->pending_count++;
    } else {
        s->pending_orient = cand;
        s->pending_count = 1u;
    }

    const uint32_t need = (s->debounce_samples >= 1u) ? s->debounce_samples : 1u;
    if (s->pending_count >= need) {
        s->orient = cand;
        sheng_imu_orient_reset_debounce(s);
        return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif /* QCOM_QSH_IMU_H */
