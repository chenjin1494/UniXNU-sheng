/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8550 ADSP QSH IMU (ICM-4x6xx accel + optional device_orient) client over QRTR.
 *
 * Auto-enabled whenever boot-arg als != 0 unless imu=0 is passed (zero board.toml cmdline growth).
 * Uses dedicated QRTR local port 0x4002 (SSC + NO_WAKEUP), pure integer arithmetic (zero FP),
 * zero heap allocations in the diagnostic path, and sends QSH_MSGID_CLIENT_DISABLE_REQ (10)
 * on display-off/lid-close/sleep with clean re-enable on wake for zero sleep wakeups. */
#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <stdbool.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#endif
#include "QcomQrtr.h"
#include "QcomQshImu.h"

#define SHENG_IMU_CLIENT_PORT 0x4002u

/* [0] enabled (0/1), [1] stage (SHENG_IMU_ST_* or <0 error), [2] remote node, [3] remote port,
 * [4] rx indications, [5] errors, [6] accel samples, [7] tx requests,
 * [8] ax mm/s^2, [9] ay mm/s^2, [10] az mm/s^2, [11] orient (0..4),
 * [12] dev_o (-1..6), [13] display_active, [14] disable tx count, [15] suppressed rx (display off). */
volatile int32_t native_imu_stats[16];

extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg) __attribute__((weak_import));
extern int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                                    QcomQrtrReceive receive, void *context);
extern int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                                const uint8_t *data, uint32_t length);

typedef struct {
    uint32_t remote_node;
    uint32_t remote_port;
    uint8_t  svc_up;
    uint8_t  has_accel_suid;
    uint8_t  has_orient_suid;
    QshSuid  accel_suid;
    QshSuid  orient_suid;
} ShengImuEndpoint;

typedef struct {
    volatile uint32_t enabled;
    volatile int32_t  stage;
    volatile uint32_t display_active;
    volatile uint32_t display_epoch;
    uint32_t          seen_display_epoch;

    /* Endpoint/SUID table and stream state: serialized under imu_lock() together with
     * display_active transitions and send_pb_to() so [DISABLE, ENABLE] cannot reorder on GLINK. */
    ShengImuEndpoint  ep;
    uint32_t          accel_enabled;
    uint32_t          orient_enabled;
    volatile uint32_t txn;

    uint32_t          sample_rate_bits;

    /* Latest accel sample + orientation summary: written on ADSP thread, read via sample_lock seqlock. */
    volatile uint32_t sample_lock;
    uint32_t          sample_seq;
    int32_t           ax_mm_s2;
    int32_t           ay_mm_s2;
    int32_t           az_mm_s2;
    int32_t           orient;

    /* ADSP-thread-only orientation debounce tracker. */
    ShengImuOrientState orient_state;

    /* Atomic telemetry counters (safe to read concurrently from sysctl). */
    volatile int32_t  dev_orient;
    volatile uint32_t rx_count;
    volatile uint32_t err_count;
    volatile uint32_t tx_count;
    volatile uint32_t disable_count;
    volatile uint32_t suppressed_count;
    volatile uint32_t qmi_resp_count;
    volatile uint32_t last_qmi_resp;
} ShengImuState;

static ShengImuState gImu;

/* Serializes stream state transitions (display_active, ep, accel_enabled, orient_enabled)
 * together with send_pb_to() -> sheng_qrtr_send_data() -> sheng_adsp_send().
 * Lock hierarchy: caller lock (if any) -> gImuLock -> AdspProbe gClientLock (leaf lock).
 * Kept outside gImu so repeated sheng_imu_init() calls in host tests never overwrite the lock. */
#ifdef KERNEL
static IOLock *gImuLock;

static IOLock *imu_get_lock(void)
{
    IOLock *lock = __atomic_load_n(&gImuLock, __ATOMIC_ACQUIRE);
    while (!lock) {
        IOLock *candidate = IOLockAlloc();
        if (!candidate) {
            IOSleep(1);
            continue;
        }
        if (__atomic_compare_exchange_n(&gImuLock, &lock, candidate, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lock = candidate;
        } else {
            IOLockFree(candidate);
        }
    }
    return lock;
}

static void imu_lock(void)
{
    IOLockLock(imu_get_lock());
}

static void imu_unlock(void)
{
    IOLockUnlock(__atomic_load_n(&gImuLock, __ATOMIC_ACQUIRE));
}
#else
static volatile uint32_t gImuHostLock;

static void imu_lock(void)
{
    while (__atomic_exchange_n(&gImuHostLock, 1u, __ATOMIC_ACQUIRE) != 0u) {
#if defined(__aarch64__)
        __asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
        __asm__ volatile("pause" ::: "memory");
#endif
    }
}

static void imu_unlock(void)
{
    __atomic_store_n(&gImuHostLock, 0u, __ATOMIC_RELEASE);
}
#endif

static int str_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

static void record_err(void)
{
    const uint32_t e = __atomic_add_fetch(&gImu.err_count, 1u, __ATOMIC_RELAXED);
    native_imu_stats[5] = (int32_t)e;
}

static void set_stage(int32_t st)
{
    __atomic_store_n(&gImu.stage, st, __ATOMIC_RELEASE);
    native_imu_stats[1] = st;
}

static int send_pb_to(uint32_t remote_node, uint32_t remote_port, const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[384];
    if (!pb || !pb_len || pb_len > 360u) {
        record_err();
        return -1;
    }
    const uint16_t txn = (uint16_t)__atomic_add_fetch(&gImu.txn, 1u, __ATOMIC_RELAXED);
    const size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof qmi, txn, pb, (uint16_t)pb_len);
    if (!qlen) {
        record_err();
        return -1;
    }
    if (sheng_qrtr_send_data(SHENG_IMU_CLIENT_PORT, remote_node, remote_port, qmi, (uint32_t)qlen) != 0) {
        record_err();
        return -1;
    }
    const uint32_t tx = __atomic_add_fetch(&gImu.tx_count, 1u, __ATOMIC_RELAXED);
    native_imu_stats[7] = (int32_t)tx;
    return 0;
}

static void send_disable_accel_locked(void)
{
    if (!gImu.ep.svc_up || !gImu.ep.has_accel_suid || !gImu.accel_enabled) return;
    uint8_t pb[128];
    const size_t n = qsh_imu_encode_client_disable(pb, sizeof pb, gImu.ep.accel_suid);
    if (!n || send_pb_to(gImu.ep.remote_node, gImu.ep.remote_port, pb, n) != 0) {
        /* Keep accel_enabled=1 so suppressed RX or a subsequent display-off retries cleanly. */
        return;
    }
    gImu.accel_enabled = 0u;
    const uint32_t d = __atomic_add_fetch(&gImu.disable_count, 1u, __ATOMIC_RELAXED);
    native_imu_stats[14] = (int32_t)d;
    if (__atomic_load_n(&gImu.stage, __ATOMIC_ACQUIRE) >= SHENG_IMU_ST_ENABLED) {
        set_stage(SHENG_IMU_ST_SUID_FOUND);
    }
}

static void send_disable_orient_locked(void)
{
    if (!gImu.ep.svc_up || !gImu.ep.has_orient_suid || !gImu.orient_enabled) return;
    uint8_t pb[128];
    const size_t n = qsh_imu_encode_client_disable(pb, sizeof pb, gImu.ep.orient_suid);
    if (!n || send_pb_to(gImu.ep.remote_node, gImu.ep.remote_port, pb, n) != 0) {
        return;
    }
    gImu.orient_enabled = 0u;
    const uint32_t d = __atomic_add_fetch(&gImu.disable_count, 1u, __ATOMIC_RELAXED);
    native_imu_stats[14] = (int32_t)d;
}

static void send_enable_accel_locked(void)
{
    if (!gImu.ep.svc_up || !gImu.ep.has_accel_suid) return;
    if (!__atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE)) return;
    if (gImu.accel_enabled) return;
    uint8_t pb[128];
    const size_t n = qsh_imu_encode_accel_cfg(pb, sizeof pb, gImu.ep.accel_suid, gImu.sample_rate_bits);
    if (!n || send_pb_to(gImu.ep.remote_node, gImu.ep.remote_port, pb, n) != 0) {
        set_stage(-5);
        return;
    }
    gImu.accel_enabled = 1u;
    set_stage(SHENG_IMU_ST_ENABLED);
}

static void send_enable_orient_locked(void)
{
    if (!gImu.ep.svc_up || !gImu.ep.has_orient_suid) return;
    if (!__atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE)) return;
    if (gImu.orient_enabled) return;
    uint8_t pb[128];
    const size_t n = qsh_imu_encode_device_orient_cfg(pb, sizeof pb, gImu.ep.orient_suid);
    if (!n || send_pb_to(gImu.ep.remote_node, gImu.ep.remote_port, pb, n) != 0) {
        return;
    }
    gImu.orient_enabled = 1u;
}

static void send_suid_lookups(uint32_t remote_node, uint32_t remote_port)
{
    uint8_t pb[160];
    const size_t n_acc = qsh_imu_encode_suid_lookup(pb, sizeof pb, SHENG_IMU_ACCEL_DATA_TYPE);
    if (!n_acc || send_pb_to(remote_node, remote_port, pb, n_acc) != 0) {
        set_stage(-3);
        return;
    }
    set_stage(SHENG_IMU_ST_SUID_SENT);

    /* Optional probe of ADSP built-in device_orient (best-effort; accel works independently). */
    const size_t n_ori = qsh_imu_encode_suid_lookup(pb, sizeof pb, SHENG_IMU_ORIENT_DATA_TYPE);
    if (n_ori) {
        (void)send_pb_to(remote_node, remote_port, pb, n_ori);
    }
}

static void imu_receive(void *ctx, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                        const uint8_t *data, uint32_t length)
{
    (void)ctx;
    (void)q;
    (void)port;
    (void)node;
    (void)from_port;
    if (!__atomic_load_n(&gImu.enabled, __ATOMIC_ACQUIRE) || !data || !length) return;

    if (data[0] == QSH_QMI_TYPE_RESP) {
        uint32_t res_err = 0u;
        __atomic_add_fetch(&gImu.qmi_resp_count, 1u, __ATOMIC_RELAXED);
        if (qsh_qmi_extract_resp_err(data, length, &res_err) == 0) {
            __atomic_store_n(&gImu.last_qmi_resp, res_err, __ATOMIC_RELAXED);
        }
        return;
    }
    if (data[0] != QSH_QMI_TYPE_IND) return;

    const uint8_t *pb = NULL;
    size_t pb_len = 0u;
    uint64_t client_id = 0u;
    if (qsh_qmi_extract_ind_pb(data, length, &client_id, &pb, &pb_len) != 0) {
        record_err();
        return;
    }
    const uint32_t rx = __atomic_add_fetch(&gImu.rx_count, 1u, __ATOMIC_RELAXED);
    native_imu_stats[4] = (int32_t)rx;

    QshImuEventParsed ev;
    if (qsh_imu_parse_client_event(pb, pb_len, &ev) != 0) {
        record_err();
        return;
    }

    if (ev.has_suid_resp) {
        if (ev.found_suid.low == 0u && ev.found_suid.high == 0u) return;

        if (str_eq(ev.suid_data_type, SHENG_IMU_ACCEL_DATA_TYPE)) {
            imu_lock();
            if (gImu.ep.svc_up) {
                gImu.ep.accel_suid = ev.found_suid;
                gImu.ep.has_accel_suid = 1u;
                if (__atomic_load_n(&gImu.stage, __ATOMIC_ACQUIRE) < SHENG_IMU_ST_SUID_FOUND) {
                    set_stage(SHENG_IMU_ST_SUID_FOUND);
                }
                send_enable_accel_locked();
            }
            imu_unlock();
            return;
        }
        if (str_eq(ev.suid_data_type, SHENG_IMU_ORIENT_DATA_TYPE)) {
            imu_lock();
            if (gImu.ep.svc_up) {
                gImu.ep.orient_suid = ev.found_suid;
                gImu.ep.has_orient_suid = 1u;
                send_enable_orient_locked();
            }
            imu_unlock();
            return;
        }
        return;
    }

    const uint32_t depoch = __atomic_load_n(&gImu.display_epoch, __ATOMIC_ACQUIRE);
    if (depoch != gImu.seen_display_epoch) {
        gImu.seen_display_epoch = depoch;
        sheng_imu_orient_reset_debounce(&gImu.orient_state);
    }

    const int active = __atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE) != 0u;

    /* Accel sample handling */
    if (gImu.ep.has_accel_suid && qsh_suid_eq(ev.src_suid, gImu.ep.accel_suid) && ev.has_sensor_data) {
        if (!active) {
            const uint32_t sup = __atomic_add_fetch(&gImu.suppressed_count, 1u, __ATOMIC_RELAXED);
            native_imu_stats[15] = (int32_t)sup;
            imu_lock();
            if (!__atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE)) {
                send_disable_accel_locked();
            }
            imu_unlock();
            return;
        }
        int32_t ax = 0, ay = 0, az = 0;
        if (!qsh_imu_decode_accel_mm_s2(&ev, &ax, &ay, &az)) {
            record_err();
            return;
        }
        (void)sheng_imu_orient_update(&gImu.orient_state, ax, ay, az);
        const int32_t orient = gImu.orient_state.orient;

        const uint32_t sl = __atomic_load_n(&gImu.sample_lock, __ATOMIC_RELAXED);
        __atomic_store_n(&gImu.sample_lock, sl + 1u, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_ACQ_REL);
        gImu.ax_mm_s2 = ax;
        gImu.ay_mm_s2 = ay;
        gImu.az_mm_s2 = az;
        gImu.orient = orient;
        gImu.sample_seq++;
        const uint32_t seq = gImu.sample_seq;
        __atomic_store_n(&gImu.sample_lock, sl + 2u, __ATOMIC_RELEASE);

        if (__atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE)) {
            set_stage(SHENG_IMU_ST_STREAMING);
        }
        native_imu_stats[6] = (int32_t)seq;
        native_imu_stats[8] = ax;
        native_imu_stats[9] = ay;
        native_imu_stats[10] = az;
        native_imu_stats[11] = orient;
        return;
    }

    /* Optional device_orient event handling */
    if (gImu.ep.has_orient_suid && qsh_suid_eq(ev.src_suid, gImu.ep.orient_suid) &&
        (ev.has_device_orient_ev || ev.has_sensor_data)) {
        if (!active) {
            imu_lock();
            if (!__atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE)) {
                send_disable_orient_locked();
            }
            imu_unlock();
            return;
        }
        int32_t dev_o = -1;
        if (!qsh_imu_decode_device_orient(&ev, &dev_o)) {
            record_err();
            return;
        }
        __atomic_store_n(&gImu.dev_orient, dev_o, __ATOMIC_RELEASE);
        native_imu_stats[12] = dev_o;
    }
}

void sheng_imu_qrtr_service_event(uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int up)
{
    (void)instance;
    if (!__atomic_load_n(&gImu.enabled, __ATOMIC_ACQUIRE) || service != QSH_SNS_CLIENT_SVC_ID) return;

    imu_lock();
    if (!__atomic_load_n(&gImu.enabled, __ATOMIC_ACQUIRE)) {
        imu_unlock();
        return;
    }

    if (!up) {
        gImu.ep.svc_up = 0u;
        gImu.ep.has_accel_suid = 0u;
        gImu.ep.has_orient_suid = 0u;
        gImu.ep.remote_node = 0u;
        gImu.ep.remote_port = 0u;
        gImu.accel_enabled = 0u;
        gImu.orient_enabled = 0u;

        set_stage(SHENG_IMU_ST_READY);
        native_imu_stats[2] = -1;
        native_imu_stats[3] = -1;
        imu_unlock();
        return;
    }

    if (gImu.ep.svc_up && gImu.ep.remote_node == node && gImu.ep.remote_port == port) {
        imu_unlock();
        return;
    }

    gImu.ep.remote_node = node;
    gImu.ep.remote_port = port;
    gImu.ep.svc_up = 1u;
    gImu.ep.has_accel_suid = 0u;
    gImu.ep.has_orient_suid = 0u;
    gImu.accel_enabled = 0u;
    gImu.orient_enabled = 0u;

    set_stage(SHENG_IMU_ST_SVC_UP);
    native_imu_stats[2] = (int32_t)node;
    native_imu_stats[3] = (int32_t)port;
    send_suid_lookups(node, port);
    imu_unlock();
}

void sheng_imu_notify_display(int active)
{
    if (!__atomic_load_n(&gImu.enabled, __ATOMIC_ACQUIRE)) return;

    imu_lock();
    if (!__atomic_load_n(&gImu.enabled, __ATOMIC_ACQUIRE)) {
        imu_unlock();
        return;
    }

    const uint32_t next = active ? 1u : 0u;
    const uint32_t prev = __atomic_exchange_n(&gImu.display_active, next, __ATOMIC_ACQ_REL);
    native_imu_stats[13] = (int32_t)next;
    if (next != prev) {
        __atomic_add_fetch(&gImu.display_epoch, 1u, __ATOMIC_RELEASE);
    }

    if (gImu.ep.svc_up) {
        if (!next) {
            send_disable_accel_locked();
            send_disable_orient_locked();
        } else {
            send_enable_accel_locked();
            send_enable_orient_locked();
        }
    }
    imu_unlock();
}

void sheng_imu_init(void)
{
    uint32_t als_mode = 0u;
    uint32_t imu_arg = 1u;
    if (&PE_parse_boot_argn) {
        (void)PE_parse_boot_argn("als", &als_mode, (int)sizeof als_mode);
        (void)PE_parse_boot_argn("imu", &imu_arg, (int)sizeof imu_arg);
    }
    const uint32_t enabled = (als_mode != 0u && imu_arg != 0u) ? 1u : 0u;

    gImu = (ShengImuState){0};
    gImu.sample_rate_bits = QSH_IMU_RATE_10HZ_F32_BITS;
    gImu.dev_orient = -1;
    sheng_imu_orient_init(&gImu.orient_state, SHENG_IMU_DEBOUNCE_SAMPLES);

    for (unsigned i = 0; i < 16u; ++i) native_imu_stats[i] = 0;
    native_imu_stats[0] = (int32_t)enabled;
    native_imu_stats[2] = -1;
    native_imu_stats[3] = -1;
    native_imu_stats[12] = -1;

    if (!enabled) {
        __atomic_store_n(&gImu.display_active, 0u, __ATOMIC_RELEASE);
        set_stage(SHENG_IMU_ST_DISABLED);
        return;
    }

    __atomic_store_n(&gImu.display_active, 1u, __ATOMIC_RELEASE);
    native_imu_stats[13] = 1;
#ifdef KERNEL
    (void)imu_get_lock();
#endif

    if (sheng_qrtr_register_port(0u, 0u, SHENG_IMU_CLIENT_PORT, imu_receive, NULL) != 0) {
        set_stage(-1);
        __atomic_store_n(&gImu.enabled, 0u, __ATOMIC_RELEASE);
        native_imu_stats[0] = 0;
        return;
    }

    __atomic_store_n(&gImu.enabled, 1u, __ATOMIC_RELEASE);
    set_stage(SHENG_IMU_ST_READY);
}

/* ---- Stack-only, zero-allocation ASCII formatter for kern.unixnu_imu ---- */

static void fmt_puts(char *buf, size_t limit, size_t *at, const char *s)
{
    while (*s && *at < limit) {
        buf[(*at)++] = *s++;
    }
}

static void fmt_putu(char *buf, size_t limit, size_t *at, uint32_t v)
{
    char digits[12];
    unsigned n = 0u;
    do {
        digits[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n > 0u && *at < limit) {
        buf[(*at)++] = digits[--n];
    }
}

static void fmt_puti(char *buf, size_t limit, size_t *at, int32_t v)
{
    uint32_t mag;
    if (v < 0) {
        if (*at < limit) buf[(*at)++] = '-';
        mag = 0u - (uint32_t)v;
    } else {
        mag = (uint32_t)v;
    }
    fmt_putu(buf, limit, at, mag);
}

size_t sheng_imu_format_diag(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return 0u;
    if (cap == 1u) {
        buf[0] = '\0';
        return 0u;
    }

    uint32_t seq = 0u;
    int32_t ax = 0, ay = 0, az = 0, orient = 0;
    for (unsigned attempt = 0; attempt < 8u; ++attempt) {
        const uint32_t s0 = __atomic_load_n(&gImu.sample_lock, __ATOMIC_ACQUIRE);
        if (s0 & 1u) continue;
        seq = gImu.sample_seq;
        ax = gImu.ax_mm_s2;
        ay = gImu.ay_mm_s2;
        az = gImu.az_mm_s2;
        orient = gImu.orient;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&gImu.sample_lock, __ATOMIC_ACQUIRE) == s0) break;
    }

    const int32_t st = __atomic_load_n(&gImu.stage, __ATOMIC_ACQUIRE);
    const int32_t dev_o = __atomic_load_n(&gImu.dev_orient, __ATOMIC_ACQUIRE);
    const int32_t on = (int32_t)__atomic_load_n(&gImu.display_active, __ATOMIC_ACQUIRE);
    const uint32_t rx = __atomic_load_n(&gImu.rx_count, __ATOMIC_ACQUIRE);
    const uint32_t err = __atomic_load_n(&gImu.err_count, __ATOMIC_ACQUIRE);

    const size_t limit = cap - 1u;
    size_t at = 0u;
    fmt_puts(buf, limit, &at, "st=");     fmt_puti(buf, limit, &at, st);
    fmt_puts(buf, limit, &at, " seq=");   fmt_putu(buf, limit, &at, seq);
    fmt_puts(buf, limit, &at, " ax=");    fmt_puti(buf, limit, &at, ax);
    fmt_puts(buf, limit, &at, " ay=");    fmt_puti(buf, limit, &at, ay);
    fmt_puts(buf, limit, &at, " az=");    fmt_puti(buf, limit, &at, az);
    fmt_puts(buf, limit, &at, " orient="); fmt_puti(buf, limit, &at, orient);
    fmt_puts(buf, limit, &at, " dev_o="); fmt_puti(buf, limit, &at, dev_o);
    fmt_puts(buf, limit, &at, " on=");    fmt_puti(buf, limit, &at, on);
    fmt_puts(buf, limit, &at, " rx=");    fmt_putu(buf, limit, &at, rx);
    fmt_puts(buf, limit, &at, " err=");   fmt_putu(buf, limit, &at, err);
    buf[at] = '\0';
    return at;
}
