/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure decision policy for the SM8550 Adreno 740 GPU DCVS governor.
 * Shared verbatim by GpuPowerProbe.cpp and host unit tests (tests/gpu_dcvs_policy_host.cpp). */
#ifndef SHENG_GPU_DCVS_POLICY_H
#define SHENG_GPU_DCVS_POLICY_H

#include <stdbool.h>
#include <stdint.h>

enum {
    SHENG_GPU_TOP = 8u,
    SHENG_GPU_THERMAL_GROUP_GPU = 4u,
    SHENG_GPU_THERMAL_NONE = (-2147483647 - 1),
    SHENG_GPU_PM_AUTO = 0u,
    SHENG_GPU_PM_LOW_POWER = 1u,
    SHENG_GPU_PM_HIGH_POWER = 2u,
    SHENG_GPU_DISPLAY_WAKE_OFF = 0u,
    SHENG_GPU_DISPLAY_WAKE_DESKTOP = 1u,
    SHENG_GPU_DISPLAY_WAKE_ALWAYS = 2u
};

#ifdef __APPLE__
#define SHENG_GPU_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_GPU_RO_CONST
#endif

static const uint32_t sheng_gpu_mhz[SHENG_GPU_TOP + 1u] SHENG_GPU_RO_CONST = {0u, 220u, 295u, 348u, 401u, 475u, 550u, 615u, 680u};

typedef struct {
    unsigned floor;             /* Idle floor OPP index [1..SHENG_GPU_TOP], default 3 (348 MHz) */
    unsigned active_floor;      /* Active floor OPP index [floor..SHENG_GPU_TOP], default 6 (550 MHz) */
    unsigned max_level;         /* Software ceiling OPP index [floor..SHENG_GPU_TOP], default SHENG_GPU_TOP (8) */
    uint64_t idle_ns;           /* Quiet span before dropping to floor, default 400 ms */
    uint64_t display_bound_ns;  /* Max age of display fence wait to trigger L8 boost, default 250 ms */
    bool display_wake;          /* Enable display-wait early wake & boost */
    unsigned display_wake_mode; /* Tri-state policy: 0=off, 1=desktop-only (!active_gpu_render), 2=always */
    bool allow_boost;           /* Enable touch & wake boosts (false in LowPower / PanelOff) */
    bool cpuss_thermal_cap;     /* Legacy rollback: apply CPUSS thermal_level 1/2 caps (default false) */
    int32_t max_mc;             /* GPU cooldown threshold (millidegrees C), default 95000 (95 C) */
    int32_t hyst_mc;            /* Thermal ramp band below max_mc (millidegrees C), default 5000 (5 C -> 90..95 C) */
    unsigned thermal_floor;     /* Lowest OPP thermal cooldown may drop to [1..floor] */
} ShengGpuDcvsConfig;

typedef struct {
    unsigned cur;
    unsigned hold;
    unsigned span_active;
    bool active;
    bool busy_active;
    uint64_t sum_busy;
    uint64_t sum_ns;
    uint64_t need_mhz;
    uint64_t peak_mhz;
    uint64_t run_ns;
    uint64_t quiet_ns;
    uint64_t disp_age_ns;
    bool touch_active;
    bool wake_active;
    int32_t gpu_mc;
} ShengGpuDcvsInput;

typedef struct {
    unsigned down;
    bool cooling;
    uint8_t warm_cap;
} ShengGpuDcvsState;

typedef struct {
    unsigned want;
    unsigned reason;
    bool rested;
    bool display_boosted;
    bool warm_capped;
    bool cooling_sample;
} ShengGpuDcvsDecision;

static inline unsigned sheng_gpu_level_for(uint64_t mhz)
{
    unsigned l = 1u;
    while (l < SHENG_GPU_TOP && sheng_gpu_mhz[l] < mhz) ++l;
    return l;
}

static inline ShengGpuDcvsConfig sheng_gpu_dcvs_make_config(
    unsigned floor,
    unsigned active_floor,
    unsigned idle_ms,
    bool display_wake,
    unsigned max_c,
    unsigned hyst_c)
{
    ShengGpuDcvsConfig cfg;
    if (floor < 1u) floor = 1u;
    if (floor > SHENG_GPU_TOP) floor = SHENG_GPU_TOP;
    if (active_floor < floor) active_floor = floor;
    if (active_floor > SHENG_GPU_TOP) active_floor = SHENG_GPU_TOP;
    if (idle_ms < 80u) idle_ms = 80u;
    if (idle_ms > 5000u) idle_ms = 5000u;
    if (max_c < 70u) max_c = 70u;
    if (max_c > 105u) max_c = 105u;
    if (hyst_c < 2u) hyst_c = 2u;
    if (hyst_c >= max_c - 50u) hyst_c = 5u;
    cfg.floor = floor;
    cfg.active_floor = active_floor;
    cfg.max_level = SHENG_GPU_TOP;
    cfg.idle_ns = (uint64_t)idle_ms * 1000000ull;
    cfg.display_bound_ns = 250000000ull;
    cfg.display_wake = display_wake;
    cfg.display_wake_mode = display_wake ? SHENG_GPU_DISPLAY_WAKE_ALWAYS : SHENG_GPU_DISPLAY_WAKE_OFF;
    cfg.allow_boost = true;
    cfg.cpuss_thermal_cap = false;
    cfg.max_mc = (int32_t)max_c * 1000;
    cfg.hyst_mc = (int32_t)hyst_c * 1000;
    cfg.thermal_floor = floor;
    return cfg;
}

static inline void sheng_gpu_dcvs_set_display_wake_mode(ShengGpuDcvsConfig *cfg, unsigned mode)
{
    if (!cfg) return;
    if (mode > SHENG_GPU_DISPLAY_WAKE_ALWAYS) mode = SHENG_GPU_DISPLAY_WAKE_ALWAYS;
    cfg->display_wake_mode = mode;
    cfg->display_wake = (mode != SHENG_GPU_DISPLAY_WAKE_OFF);
}

static inline void sheng_gpu_dcvs_set_cpuss_thermal_cap(ShengGpuDcvsConfig *cfg, bool enabled)
{
    if (!cfg) return;
    cfg->cpuss_thermal_cap = enabled;
}

/* Distinguish sustained 3D gaming renderers from lightweight background/compositor-side
 * Metal clients (SpringBoard, UI kits, widgets) so desktop/120 Hz display-flip bursts still
 * wake & boost GPU promptly instead of starving display_wake.
 *
 * Enters sustained-render suppression only when a non-WindowServer Metal client is active AND
 * GPU utilization is genuinely sustained (>= 250 pm to enter across 3 consecutive samples,
 * >= 200 pm to hold), AND drops suppression immediately if an active display flip-wait burst
 * hits while the GPU is sitting at a low OPP floor without sustained heavy load. */
typedef struct {
    uint8_t busy_streak;
    bool sustained;
} ShengGpuDcvsRenderState;

static inline bool sheng_gpu_dcvs_sustained_render_update(
    ShengGpuDcvsRenderState *st,
    bool raw_active_gpu_render,
    uint32_t gpu_busy_pm,
    bool display_flip_burst)
{
    if (!st) return raw_active_gpu_render && !display_flip_burst;
    if (!raw_active_gpu_render) {
        st->busy_streak = 0u;
        st->sustained = false;
        return false;
    }
    const uint32_t thr = st->sustained ? 200u : 250u;
    if (gpu_busy_pm >= thr) {
        if (st->busy_streak < 3u) ++st->busy_streak;
        if (st->busy_streak >= 3u) st->sustained = true;
    } else {
        st->busy_streak = 0u;
        st->sustained = false;
    }
    /* Active 120 Hz display flip burst overrides suppression unless GPU is heavily saturated (>= 500 pm). */
    if (display_flip_burst && gpu_busy_pm < 500u) {
        return false;
    }
    return st->sustained;
}

/* Compute runtime effective DCVS config from boot defaults, power mode, panel-off state,
 * multi-source thermal pressure level (0=Nominal, 1=Moderate, 2=Heavy, 3=Trapping, 4=Sleeping),
 * and sustained non-WindowServer 3D GPU renderer state (desktop-only display_wake suppression
 * during sustained gaming). Always allows thermal cooldown down to L1 (220 MHz / 2.14 GB/s). */
static inline ShengGpuDcvsConfig sheng_gpu_dcvs_effective_config_ex(
    const ShengGpuDcvsConfig *base,
    uint32_t power_mode,
    bool panel_off,
    uint32_t thermal_level,
    bool active_gpu_render)
{
    ShengGpuDcvsConfig cfg = *base;
    if (cfg.max_level < 1u || cfg.max_level > SHENG_GPU_TOP) cfg.max_level = SHENG_GPU_TOP;
    cfg.thermal_floor = 1u;

    /* When cpuss_thermal_cap=false (default decoupled GPU-die curve), CPUSS Moderate/Heavy
     * (thermal_level 1..2) must not starve display_wake; GPU thermal safety stays enforced
     * by the GPU-die ramp/cooldown curve (gpu_mc < resume_mc) and thermal_level >= 3. */
    const bool cpuss_blocks_wake = (thermal_level >= 3u) || (cfg.cpuss_thermal_cap && thermal_level >= 1u);

    if (cfg.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_OFF) {
        cfg.display_wake = false;
    } else if (cfg.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_DESKTOP) {
        cfg.display_wake = (!active_gpu_render && !cpuss_blocks_wake &&
                            power_mode == SHENG_GPU_PM_AUTO && !panel_off);
    } else {
        cfg.display_wake = true;
    }

    if (power_mode == SHENG_GPU_PM_LOW_POWER) {
        cfg.floor = 1u;
        if (cfg.active_floor > 3u) cfg.active_floor = 3u;
        if (cfg.max_level > 5u) cfg.max_level = 5u;
        cfg.display_wake = false;
        cfg.allow_boost = false;
        if (cfg.idle_ns > 200000000ull) cfg.idle_ns = 200000000ull;
    }

    if (panel_off) {
        cfg.floor = 1u;
        cfg.active_floor = 1u;
        if (cfg.max_level > 3u) cfg.max_level = 3u;
        cfg.display_wake = false;
        cfg.allow_boost = false;
        cfg.idle_ns = 80000000ull;
    }

    if (thermal_level >= 1u) {
        if (thermal_level >= 3u) {
            cfg.display_wake = false;
            cfg.floor = 1u;
            cfg.active_floor = 1u;
            if (thermal_level == 3u) {
                if (cfg.max_level > 2u) cfg.max_level = 2u;
            } else {
                cfg.max_level = 1u;
            }
            cfg.allow_boost = false;
        } else if (cfg.cpuss_thermal_cap) {
            /* Legacy rollback (gpu-dcvs-cpuss-cap=1): clamp GPU max_level & disable display_wake on CPUSS Moderate/Heavy.
             * By default (cpuss_thermal_cap=false), thermal_level <= 2 leaves Adreno 740 governed by
             * its own GPU-die thermal curve (90.5..94.5 C ramp, >= 95 C cooldown to L1). */
            cfg.display_wake = false;
            if (thermal_level == 1u) {
                if (cfg.max_level > 6u) cfg.max_level = 6u;
            } else {
                cfg.floor = 1u;
                if (cfg.active_floor > 3u) cfg.active_floor = 3u;
                if (cfg.max_level > 4u) cfg.max_level = 4u;
                cfg.allow_boost = false;
            }
        }
    }

    if (cfg.floor < 1u) cfg.floor = 1u;
    if (cfg.floor > SHENG_GPU_TOP) cfg.floor = SHENG_GPU_TOP;
    if (cfg.max_level < cfg.floor) cfg.max_level = cfg.floor;
    if (cfg.active_floor < cfg.floor) cfg.active_floor = cfg.floor;
    if (cfg.active_floor > cfg.max_level) cfg.active_floor = cfg.max_level;
    if (cfg.thermal_floor < 1u) cfg.thermal_floor = 1u;
    if (cfg.thermal_floor > cfg.floor) cfg.thermal_floor = cfg.floor;
    return cfg;
}

static inline ShengGpuDcvsConfig sheng_gpu_dcvs_effective_config(
    const ShengGpuDcvsConfig *base,
    uint32_t power_mode,
    bool panel_off,
    uint32_t thermal_level)
{
    return sheng_gpu_dcvs_effective_config_ex(base, power_mode, panel_off, thermal_level, false);
}

/* Wave B1 bright-screen desktop idle floor: allows quiet bright desktops to rest at L1 (220 MHz)
 * instead of L3 (348 MHz) when no non-WindowServer GPU renderer is active, keeping active_floor/boosts intact. */
static inline void sheng_gpu_dcvs_apply_bright_save(
    ShengGpuDcvsConfig *cfg,
    uint32_t power_mode,
    bool panel_off,
    bool active_gpu_render,
    bool bright_save)
{
    if (!cfg || !bright_save || panel_off || active_gpu_render || power_mode != SHENG_GPU_PM_AUTO) return;
    if (cfg->floor > 1u) cfg->floor = 1u;
    if (cfg->thermal_floor > cfg->floor) cfg->thermal_floor = cfg->floor;
}

static inline unsigned sheng_gpu_dcvs_poll_ms(bool panel_off, bool idle_at_floor, bool trace_perf)
{
    if (panel_off) return idle_at_floor ? 250u : 100u;
    if (trace_perf) return 16u;
    return idle_at_floor ? 100u : 16u;
}

static inline bool sheng_gpu_dcvs_eligible(const ShengGpuDcvsConfig *cfg, bool cooling, int32_t gpu_mc, unsigned cur)
{
    const unsigned top = (cfg->max_level >= 1u && cfg->max_level <= SHENG_GPU_TOP) ? cfg->max_level : SHENG_GPU_TOP;
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    return cfg->display_wake && !cooling && (gpu_mc == SHENG_GPU_THERMAL_NONE || gpu_mc < resume_mc) && cur < top;
}

/* True when the DCVS governor should sleep in an interruptible wait (rather than an
 * uninterruptible IOSleep) so touch/HID events, first-frame GPU submits after idle,
 * or display fence waits can wake it immediately with zero idle polling overhead. */
static inline bool sheng_gpu_dcvs_can_early_wake(
    const ShengGpuDcvsConfig *cfg,
    bool panel_off,
    bool cooling,
    int32_t gpu_mc)
{
    if (!cfg || panel_off || cooling) return false;
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    if (gpu_mc != SHENG_GPU_THERMAL_NONE && gpu_mc >= resume_mc) return false;
    return cfg->display_wake || cfg->allow_boost;
}

/* Desktop deceleration-scroll / post-touch animation glide hold:
 * After finger lift (touch_active expires at gpu-dcvs-boost-ms=300 ms), iPadOS 120 Hz
 * inertial scrolling and Control Center / multitasking transitions still render frames
 * for ~600-900 ms at low average GPU busy (5-12%). While the desktop compositor keeps
 * submitting active frames within glide_cap_ns of the last touch, hold the wake boost
 * floor (L7 615 MHz) instead of dropping to L4/L1 mid-scroll; drops immediately once
 * frames stop so idle screens still rest cleanly at L1 (220 MHz). */
static inline bool sheng_gpu_dcvs_desktop_glide_active(
    const ShengGpuDcvsConfig *cfg,
    bool active_gpu_render,
    bool active,
    bool touch_active,
    uint64_t since_touch_ns,
    uint64_t glide_cap_ns)
{
    if (!cfg || active_gpu_render || !active || touch_active || glide_cap_ns == 0ull) return false;
    if (!cfg->allow_boost || !cfg->display_wake) return false;
    return since_touch_ns <= glide_cap_ns;
}

static inline ShengGpuDcvsDecision sheng_gpu_dcvs_decide(
    const ShengGpuDcvsConfig *cfg,
    const ShengGpuDcvsInput *in,
    ShengGpuDcvsState *st)
{
    ShengGpuDcvsDecision out = {in->cur, 0u, false, false, false, false};
    const unsigned top = (cfg->max_level >= 1u && cfg->max_level <= SHENG_GPU_TOP) ? cfg->max_level : SHENG_GPU_TOP;
    const unsigned tfloor = (cfg->thermal_floor >= 1u && cfg->thermal_floor <= cfg->floor) ? cfg->thermal_floor : cfg->floor;
    const bool display_bound = cfg->display_wake && in->active && in->disp_age_ns <= cfg->display_bound_ns;

    if (in->sum_busy * 100ull >= in->sum_ns * 85ull || in->run_ns >= 50000000ull || display_bound) {
        if (display_bound && in->sum_busy * 100ull < in->sum_ns * 85ull && in->cur < top)
            out.display_boosted = true;
        out.want = top;
        out.reason = 1u;
    } else if (sheng_gpu_level_for(in->need_mhz * 11ull / 10ull) > in->cur) {
        out.want = sheng_gpu_level_for(in->need_mhz * 11ull / 10ull);
        if (out.want > top) out.want = top;
        out.reason = 2u;
    } else if (in->span_active) {
        const unsigned min_active = in->busy_active ? cfg->active_floor : cfg->floor;
        if (in->cur < min_active) {
            out.want = min_active;
            out.reason = 7u;
        } else if (in->cur > min_active && in->peak_mhz * 10ull <= (uint64_t)sheng_gpu_mhz[in->cur - 1u] * 8ull) {
            if (cfg->display_wake && in->disp_age_ns <= cfg->display_bound_ns) {
                /* Recent display fence wait on an active desktop stream: suppress premature
                 * step-down while frames remain active so heavy blur/scroll bursts don't sawtooth. */
                st->down = 0u;
            } else if (++st->down >= 4u + in->hold) {
                out.want = in->cur - 1u;
                out.reason = 3u;
            }
        } else {
            st->down = 0u;
        }
    } else {
        if (in->quiet_ns >= cfg->idle_ns) {
            out.want = cfg->floor;
            out.reason = 4u;
            out.rested = true;
        }
    }

    if (cfg->allow_boost && in->touch_active) {
        out.want = top;
        out.reason = 5u;
    } else if (cfg->allow_boost && in->wake_active) {
        const uint64_t wake_mhz = (uint64_t)sheng_gpu_mhz[in->cur] * 2ull > 578ull ? (uint64_t)sheng_gpu_mhz[in->cur] * 2ull : 578ull;
        unsigned wake = sheng_gpu_level_for(wake_mhz);
        if (wake > top) wake = top;
        if (out.want < wake) {
            out.want = wake;
            out.reason = 6u;
        }
    }
    if (out.want > top) {
        out.want = top;
        out.reason = 3u;
    }
    if (out.want < cfg->floor) {
        out.want = cfg->floor;
        out.reason = 7u;
    }

    /* Smooth thermal headroom envelope using ThermalProbe GPU TSENS:
     * default max_mc=95 C, hyst_mc=5 C (resume_mc=90 C, 15 C below SM8550 110 C critical trip, avoiding throttling during
     * normal 86-89 C gaming equilibrium). Full top level through 90.6 C, smooth nearest-step easing across 90.7..94.9 C down to
     * warm_floor (L4 = 401 MHz when top >= 4, preventing steep mid-band drops), hard cooldown >= 95 C down to thermal_floor
     * (L1 = 220 MHz / 2.14 GB/s under runtime effective config) until <= 90 C. */
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    if (in->gpu_mc != SHENG_GPU_THERMAL_NONE) {
        if (in->gpu_mc >= cfg->max_mc) {
            st->cooling = true;
            st->warm_cap = 0u;
        } else if (in->gpu_mc <= resume_mc) {
            st->cooling = false;
            st->warm_cap = 0u;
        }
        if (st->cooling) {
            if (out.want > tfloor) {
                out.want = tfloor;
                out.reason = 3u;
            }
            out.cooling_sample = true;
        } else if (in->gpu_mc > resume_mc) {
            const unsigned warm_floor = (top >= 4u && tfloor < 4u) ? 4u : tfloor;
            const uint32_t headroom = (uint32_t)(cfg->max_mc - in->gpu_mc);
            const uint32_t span_levels = top > warm_floor ? (uint32_t)(top - warm_floor) : 0u;
            const uint32_t step = (span_levels * headroom + (uint32_t)cfg->hyst_mc / 2u) / (uint32_t)cfg->hyst_mc;
            unsigned limit = warm_floor + (unsigned)step;
            if (limit > top) limit = top;
            /* Match SM8550 DTS 1 C hysteresis before relaxing an active intermediate warm cap. */
            if (st->warm_cap != 0u && limit > st->warm_cap) {
                const int32_t hyst_mc = in->gpu_mc + 1000;
                if (hyst_mc >= cfg->max_mc) {
                    limit = st->warm_cap;
                } else {
                    const uint32_t h_head = (uint32_t)(cfg->max_mc - hyst_mc);
                    const uint32_t h_step = (span_levels * h_head + (uint32_t)cfg->hyst_mc / 2u) / (uint32_t)cfg->hyst_mc;
                    const unsigned h_limit = warm_floor + (unsigned)h_step;
                    if (h_limit <= st->warm_cap) limit = st->warm_cap;
                }
            }
            st->warm_cap = limit < top ? (uint8_t)limit : 0u;
            if (out.want > limit) {
                out.want = limit;
                out.reason = 3u;
                out.warm_capped = true;
            }
        }
    } else {
        st->cooling = false;
        st->warm_cap = 0u;
    }
    return out;
}

#endif /* SHENG_GPU_DCVS_POLICY_H */
