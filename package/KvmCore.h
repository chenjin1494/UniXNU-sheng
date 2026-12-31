// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure integer core for sheng kernel-level KVM:
//   - kern.unixnu_fb_frame    (RD, root-only): downsampled 762x508 RGB565 frame + SHFB header
//   - kern.unixnu_input_touch (RW, root-only): synthetic touch (id 1..8, UI coords, 3 s auto-release)
//   - kern.unixnu_input_button (RW, root-only): synthetic power/volume button press
// Safe under -mgeneral-regs-only -Wall -Wextra -Werror in both C and C++.
#ifndef UNIXNU_SHENG_KVM_CORE_H
#define UNIXNU_SHENG_KVM_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KVM_FB_MAGIC           0x42464853u /* "SHFB" little-endian */
#define KVM_FB_VERSION         1u
#define KVM_FB_FMT_RGB565      1u
#define KVM_FB_FMT_RGB888      2u

#define KVM_FB_FLAG_UNCHANGED    (1u << 0)
#define KVM_FB_FLAG_DIRECT_BOOT  (1u << 1)
#define KVM_FB_FLAG_NO_GOP       (1u << 2)
#define KVM_FB_FLAG_SNAP_SKIPPED (1u << 3)

#define KVM_FB_DEFAULT_W         762u
#define KVM_FB_DEFAULT_H         508u
#define KVM_FB_HD_W              1524u
#define KVM_FB_HD_H              1016u
#define KVM_FB_MIN_INTERVAL_NS   100000000ull  /* <= 10 fps */
#define KVM_FB_KEYFRAME_NS       2000000000ull /* forced full frame every 2 s */

struct kvm_fb_header {
    uint32_t magic;
    uint32_t version;
    uint32_t flip_count;
    uint16_t width;
    uint16_t height;
    uint16_t format;
    uint16_t flags;
    uint16_t src_width;
    uint16_t src_height;
    uint32_t pixel_bytes;
    uint32_t reserved;
};

#define KVM_TOUCH_ACTION_UP          0u
#define KVM_TOUCH_ACTION_DOWN        1u
#define KVM_TOUCH_ACTION_MOVE        2u
#define KVM_TOUCH_ACTION_RELEASE_ALL 3u

#define KVM_TOUCH_ID_MIN      1u
#define KVM_TOUCH_ID_MAX      8u
#define KVM_TOUCH_SLOTS       8u
#define KVM_TOUCH_MAX_X       30480u
#define KVM_TOUCH_MAX_Y       20320u
#define KVM_TOUCH_PUB_MAX_X   30479u
#define KVM_TOUCH_PUB_MAX_Y   20319u
#define KVM_TOUCH_TIMEOUT_NS  3000000000ull

struct kvm_touch_event {
    uint32_t action;
    uint32_t id;
    uint32_t x;
    uint32_t y;
};

struct kvm_touch_slot {
    uint8_t active;
    uint8_t id;
    uint16_t pad;
    uint32_t x;
    uint32_t raw_y;
};

struct kvm_touch_state {
    struct kvm_touch_slot slots[KVM_TOUCH_SLOTS];
    uint64_t last_event_ns;
    uint32_t active_count;
    uint32_t auto_releases;
};

#define KVM_BTN_POWER         (1u << 1)
#define KVM_BTN_VOL_UP        (1u << 2)
#define KVM_BTN_VOL_DOWN      (1u << 3)
#define KVM_BTN_ALLOWED_MASK  (KVM_BTN_POWER | KVM_BTN_VOL_UP | KVM_BTN_VOL_DOWN)
#define KVM_BTN_MIN_MS        20u
#define KVM_BTN_MAX_MS        5000u
#define KVM_BTN_DEFAULT_MS    150u

struct kvm_button_event {
    uint32_t mask;
    uint32_t ms;
};

#define KVM_INLINE static inline __attribute__((unused))

KVM_INLINE uint16_t kvm_bgrx_to_rgb565(uint32_t bgrx) {
    const uint32_t b = bgrx & 0xffu;
    const uint32_t g = (bgrx >> 8) & 0xffu;
    const uint32_t r = (bgrx >> 16) & 0xffu;
    return (uint16_t)(((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3));
}

KVM_INLINE int kvm_downsample_bgrx_to_rgb565(
    const uint8_t *src, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
    uint16_t *dst, uint32_t dst_w, uint32_t dst_h
) {
    if (!src || !dst || !src_w || !src_h || !dst_w || !dst_h) return -1;
    if (src_stride < src_w * 4u) return -1;
    for (uint32_t y = 0; y < dst_h; ++y) {
        const uint32_t sy = (uint32_t)(((uint64_t)y * src_h) / dst_h);
        const uint8_t *row = src + (size_t)sy * src_stride;
        uint16_t *out = dst + (size_t)y * dst_w;
        for (uint32_t x = 0; x < dst_w; ++x) {
            const uint32_t sx = (uint32_t)(((uint64_t)x * src_w) / dst_w);
            const uint8_t *p = row + (size_t)sx * 4u;
            const uint32_t bgrx = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                                  ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            out[x] = kvm_bgrx_to_rgb565(bgrx);
        }
    }
    return 0;
}

KVM_INLINE int kvm_downsample_bgrx_to_rgb888(
    const uint8_t *src, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
    uint8_t *dst, uint32_t dst_w, uint32_t dst_h
) {
    if (!src || !dst || !src_w || !src_h || !dst_w || !dst_h) return -1;
    if (src_stride < src_w * 4u) return -1;
    const int box2x2 = (src_w == dst_w * 2u && src_h == dst_h * 2u);
    for (uint32_t y = 0; y < dst_h; ++y) {
        uint8_t *out = dst + (size_t)y * dst_w * 3u;
        if (box2x2) {
            const uint8_t *r0 = src + (size_t)(y * 2u) * src_stride;
            const uint8_t *r1 = r0 + src_stride;
            for (uint32_t x = 0; x < dst_w; ++x) {
                const uint8_t *p00 = r0 + (size_t)(x * 2u) * 4u;
                const uint8_t *p01 = p00 + 4u;
                const uint8_t *p10 = r1 + (size_t)(x * 2u) * 4u;
                const uint8_t *p11 = p10 + 4u;
                out[x * 3u + 0u] = (uint8_t)(((uint32_t)p00[2] + p01[2] + p10[2] + p11[2] + 2u) >> 2);
                out[x * 3u + 1u] = (uint8_t)(((uint32_t)p00[1] + p01[1] + p10[1] + p11[1] + 2u) >> 2);
                out[x * 3u + 2u] = (uint8_t)(((uint32_t)p00[0] + p01[0] + p10[0] + p11[0] + 2u) >> 2);
            }
        } else {
            const uint32_t sy = (uint32_t)(((uint64_t)y * src_h) / dst_h);
            const uint8_t *row = src + (size_t)sy * src_stride;
            for (uint32_t x = 0; x < dst_w; ++x) {
                const uint32_t sx = (uint32_t)(((uint64_t)x * src_w) / dst_w);
                const uint8_t *p = row + (size_t)sx * 4u;
                out[x * 3u + 0u] = p[2];
                out[x * 3u + 1u] = p[1];
                out[x * 3u + 2u] = p[0];
            }
        }
    }
    return 0;
}

KVM_INLINE void kvm_fb_decide(
    uint32_t flip_count, uint32_t last_flip, int has_cache,
    uint64_t now_ns, uint64_t last_snap_ns, uint64_t last_full_ns,
    int *do_snapshot, int *send_unchanged
) {
    if (!has_cache) {
        *do_snapshot = 1;
        *send_unchanged = 0;
        return;
    }
    if (flip_count != 0u && flip_count == last_flip) {
        *do_snapshot = 0;
        *send_unchanged = (now_ns >= last_full_ns && (now_ns - last_full_ns) < KVM_FB_KEYFRAME_NS) ? 1 : 0;
        return;
    }
    if (now_ns >= last_snap_ns && (now_ns - last_snap_ns) < KVM_FB_MIN_INTERVAL_NS) {
        *do_snapshot = 0;
        *send_unchanged = 0;
        return;
    }
    *do_snapshot = 1;
    *send_unchanged = 0;
}

KVM_INLINE int kvm_touch_parse_uint(const char *s, size_t *pos, size_t len, uint32_t *out) {
    while (*pos < len && (s[*pos] == ' ' || s[*pos] == '\t')) ++(*pos);
    if (*pos >= len || s[*pos] < '0' || s[*pos] > '9') return -1;
    uint64_t val = 0;
    while (*pos < len && s[*pos] >= '0' && s[*pos] <= '9') {
        val = val * 10u + (uint64_t)(s[*pos] - '0');
        if (val > 0xffffffffull) return -1;
        ++(*pos);
    }
    *out = (uint32_t)val;
    return 0;
}

KVM_INLINE int kvm_touch_parse_ascii(const char *text, size_t len, struct kvm_touch_event *ev) {
    if (!text || !ev || !len) return -1;
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' ' || text[len - 1] == '\0')) --len;
    size_t pos = 0;
    while (pos < len && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
    if (pos >= len) return -1;

    uint32_t action = 99u;
    if (len - pos >= 3u && text[pos] == 'r' && text[pos + 1] == 'e' && text[pos + 2] == 'l') {
        ev->action = KVM_TOUCH_ACTION_RELEASE_ALL;
        ev->id = 0u;
        ev->x = 0u;
        ev->y = 0u;
        return 0;
    } else if (len - pos >= 4u && text[pos] == 'd' && text[pos + 1] == 'o' && text[pos + 2] == 'w' && text[pos + 3] == 'n') {
        action = KVM_TOUCH_ACTION_DOWN;
        pos += 4u;
    } else if (len - pos >= 4u && text[pos] == 'm' && text[pos + 1] == 'o' && text[pos + 2] == 'v' && text[pos + 3] == 'e') {
        action = KVM_TOUCH_ACTION_MOVE;
        pos += 4u;
    } else if (len - pos >= 2u && text[pos] == 'u' && text[pos + 1] == 'p') {
        action = KVM_TOUCH_ACTION_UP;
        pos += 2u;
    } else if (kvm_touch_parse_uint(text, &pos, len, &action) != 0) {
        return -1;
    }

    if (action == KVM_TOUCH_ACTION_RELEASE_ALL) {
        ev->action = action;
        ev->id = 0u;
        ev->x = 0u;
        ev->y = 0u;
        return 0;
    }
    if (action > KVM_TOUCH_ACTION_RELEASE_ALL) return -1;
    if (pos >= len || (text[pos] != ',' && text[pos] != ' ')) return -1;
    ++pos;
    uint32_t id = 0, x = 0, y = 0;
    if (kvm_touch_parse_uint(text, &pos, len, &id) != 0) return -1;
    if (action == KVM_TOUCH_ACTION_UP && pos >= len) {
        ev->action = action;
        ev->id = id;
        ev->x = 0u;
        ev->y = 0u;
        return 0;
    }
    if (pos >= len || (text[pos] != ',' && text[pos] != ' ')) return -1;
    ++pos;
    if (kvm_touch_parse_uint(text, &pos, len, &x) != 0) return -1;
    if (pos >= len || (text[pos] != ',' && text[pos] != ' ')) return -1;
    ++pos;
    if (kvm_touch_parse_uint(text, &pos, len, &y) != 0) return -1;
    while (pos < len && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
    if (pos != len) return -1;
    ev->action = action;
    ev->id = id;
    ev->x = x;
    ev->y = y;
    return 0;
}

KVM_INLINE int kvm_touch_validate(const struct kvm_touch_event *ev) {
    if (!ev) return -1;
    if (ev->action == KVM_TOUCH_ACTION_RELEASE_ALL) return 0;
    if (ev->action > KVM_TOUCH_ACTION_RELEASE_ALL) return -1;
    if (ev->id < KVM_TOUCH_ID_MIN || ev->id > KVM_TOUCH_ID_MAX) return -1;
    if (ev->action == KVM_TOUCH_ACTION_UP) return 0;
    if (ev->x > KVM_TOUCH_MAX_X || ev->y > KVM_TOUCH_MAX_Y) return -1;
    return 0;
}

KVM_INLINE int kvm_touch_apply(struct kvm_touch_state *st, const struct kvm_touch_event *ev, uint64_t now_ns) {
    if (!st || kvm_touch_validate(ev) != 0) return -1;
    if (ev->action == KVM_TOUCH_ACTION_RELEASE_ALL) {
        for (unsigned i = 0; i < KVM_TOUCH_SLOTS; ++i) st->slots[i].active = 0u;
        st->active_count = 0u;
        st->last_event_ns = now_ns;
        return 0;
    }
    const unsigned idx = (unsigned)(ev->id - 1u);
    if (ev->action == KVM_TOUCH_ACTION_UP) {
        st->slots[idx].active = 0u;
    } else {
        const uint32_t cx = ev->x > KVM_TOUCH_PUB_MAX_X ? KVM_TOUCH_PUB_MAX_X : ev->x;
        const uint32_t cy = ev->y > KVM_TOUCH_PUB_MAX_Y ? KVM_TOUCH_PUB_MAX_Y : ev->y;
        st->slots[idx].active = 1u;
        st->slots[idx].id = (uint8_t)ev->id;
        st->slots[idx].x = cx;
        // TouchProbe::publish() mirrors Y via (20319 - raw_y), so store pre-mirrored raw_y.
        st->slots[idx].raw_y = KVM_TOUCH_PUB_MAX_Y - cy;
    }
    uint32_t count = 0;
    for (unsigned i = 0; i < KVM_TOUCH_SLOTS; ++i) {
        if (st->slots[i].active) ++count;
    }
    st->active_count = count;
    st->last_event_ns = now_ns;
    return 0;
}

KVM_INLINE int kvm_touch_expire(struct kvm_touch_state *st, uint64_t now_ns) {
    if (!st || !st->active_count) return 0;
    if (now_ns >= st->last_event_ns && (now_ns - st->last_event_ns) >= KVM_TOUCH_TIMEOUT_NS) {
        for (unsigned i = 0; i < KVM_TOUCH_SLOTS; ++i) st->slots[i].active = 0u;
        st->active_count = 0u;
        st->auto_releases = st->auto_releases + 1u;
        return 1;
    }
    return 0;
}

KVM_INLINE int kvm_button_validate(uint32_t mask, uint32_t ms) {
    if (!mask || (mask & ~KVM_BTN_ALLOWED_MASK) != 0u) return -1;
    if (ms < KVM_BTN_MIN_MS || ms > KVM_BTN_MAX_MS) return -1;
    return 0;
}

KVM_INLINE int kvm_button_parse_ascii(const char *text, size_t len, struct kvm_button_event *ev) {
    if (!text || !ev || !len) return -1;
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' ' || text[len - 1] == '\0')) --len;
    size_t pos = 0;
    while (pos < len && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
    if (pos >= len) return -1;

    uint32_t mask = 0;
    if (len - pos >= 5u && text[pos] == 'p' && text[pos + 1] == 'o' && text[pos + 2] == 'w' &&
        text[pos + 3] == 'e' && text[pos + 4] == 'r') {
        mask = KVM_BTN_POWER;
        pos += 5u;
    } else if (len - pos >= 5u && text[pos] == 'v' && text[pos + 1] == 'o' && text[pos + 2] == 'l' &&
               text[pos + 3] == 'u' && text[pos + 4] == 'p') {
        mask = KVM_BTN_VOL_UP;
        pos += 5u;
    } else if (len - pos >= 7u && text[pos] == 'v' && text[pos + 1] == 'o' && text[pos + 2] == 'l' &&
               text[pos + 3] == 'd' && text[pos + 4] == 'o' && text[pos + 5] == 'w' && text[pos + 6] == 'n') {
        mask = KVM_BTN_VOL_DOWN;
        pos += 7u;
    } else if (kvm_touch_parse_uint(text, &pos, len, &mask) != 0) {
        return -1;
    }

    uint32_t ms = KVM_BTN_DEFAULT_MS;
    if (pos < len) {
        if (text[pos] != ',' && text[pos] != ' ') return -1;
        ++pos;
        if (kvm_touch_parse_uint(text, &pos, len, &ms) != 0) return -1;
    }
    while (pos < len && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
    if (pos != len) return -1;
    if (kvm_button_validate(mask, ms) != 0) return -1;
    ev->mask = mask;
    ev->ms = ms;
    return 0;
}

KVM_INLINE int kvm_touch_decode_input(const void *buf, size_t len, struct kvm_touch_event *ev) {
    if (!buf || !ev || len == 0u || len >= 64u) return -1;
    if (len == sizeof(struct kvm_touch_event)) {
        const uint8_t *b = (const uint8_t *)buf;
        if (b[0] <= KVM_TOUCH_ACTION_RELEASE_ALL && b[1] == 0u && b[2] == 0u && b[3] == 0u) {
            struct kvm_touch_event tmp;
            tmp.action = (uint32_t)b[0];
            tmp.id = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
            tmp.x = (uint32_t)b[8] | ((uint32_t)b[9] << 8) | ((uint32_t)b[10] << 16) | ((uint32_t)b[11] << 24);
            tmp.y = (uint32_t)b[12] | ((uint32_t)b[13] << 8) | ((uint32_t)b[14] << 16) | ((uint32_t)b[15] << 24);
            if (kvm_touch_validate(&tmp) != 0) return -1;
            *ev = tmp;
            return 0;
        }
    }
    return kvm_touch_parse_ascii((const char *)buf, len, ev);
}

KVM_INLINE int kvm_button_decode_input(const void *buf, size_t len, struct kvm_button_event *ev) {
    if (!buf || !ev || len == 0u || len >= 32u) return -1;
    const uint8_t *b = (const uint8_t *)buf;
    if ((len == sizeof(struct kvm_button_event) || len == sizeof(uint32_t)) &&
        b[0] != 0u && (b[0] & ~KVM_BTN_ALLOWED_MASK) == 0u &&
        b[1] == 0u && b[2] == 0u && b[3] == 0u) {
        struct kvm_button_event tmp;
        tmp.mask = (uint32_t)b[0];
        tmp.ms = (len == sizeof(struct kvm_button_event))
            ? ((uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24))
            : KVM_BTN_DEFAULT_MS;
        if (kvm_button_validate(tmp.mask, tmp.ms) != 0) return -1;
        *ev = tmp;
        return 0;
    }
    return kvm_button_parse_ascii((const char *)buf, len, ev);
}

#ifdef __cplusplus
}
#endif

#endif /* UNIXNU_SHENG_KVM_CORE_H */
