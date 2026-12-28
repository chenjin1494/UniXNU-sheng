/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for QcomQshImu.h and ShengImu.c (IEEE-754 integer converter,
 * QSH SUID/accel/device_orient codec, orientation/flat-zone/hysteresis/debounce math,
 * QRTR port 0x4002 lifecycle, display off/on disable/re-enable state machine, and diag formatter). */
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomQrtr.h"
#include "QcomQshImu.h"

static unsigned gChecks;
#define CHECK(v) do { \
    __atomic_fetch_add(&gChecks, 1u, __ATOMIC_RELAXED); \
    if (!(v)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #v); exit(1); } \
} while (0)

/* ---- Kernel exports under test from ShengImu.c ---- */
extern volatile int32_t native_imu_stats[16];
extern void sheng_imu_init(void);
extern void sheng_imu_qrtr_service_event(uint32_t service, uint32_t instance,
                                         uint32_t node, uint32_t port, int up);
extern void sheng_imu_notify_display(int active);
extern size_t sheng_imu_format_diag(char *buf, size_t cap);

/* ---- Mock platform / QRTR shims ---- */
static uint32_t gBootAls;
static int      gHasBootImu;
static uint32_t gBootImu;
static QcomQrtr gQrtr;
static int      gFailQrtrReg;
static int      gFailQrtrSend;

typedef struct {
    uint32_t len;
    uint8_t  pkt[512];
} CapturedTx;

#define MAX_TX_LOG 32u
static CapturedTx      gTxLog[MAX_TX_LOG];
static unsigned        gTxCount;
static pthread_mutex_t gTxMu = PTHREAD_MUTEX_INITIALIZER;
typedef void (*TxSendHook)(const uint8_t *pkt, uint32_t len);
static TxSendHook      gTxHook;
static unsigned        gTxRefusedInjected;

int PE_parse_boot_argn(const char *name, void *ptr, int max_arg)
{
    if (strcmp(name, "als") == 0 && max_arg == (int)sizeof(uint32_t)) {
        memcpy(ptr, &gBootAls, sizeof gBootAls);
        return 1;
    }
    if (strcmp(name, "imu") == 0 && max_arg == (int)sizeof(uint32_t)) {
        if (!gHasBootImu) return 0;
        memcpy(ptr, &gBootImu, sizeof gBootImu);
        return 1;
    }
    return 0;
}

static int mock_qrtr_send(void *ctx, const uint8_t *pkt, uint32_t len)
{
    (void)ctx;
    TxSendHook hook = gTxHook;
    if (hook) hook(pkt, len);
    if (__atomic_load_n(&gFailQrtrSend, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&gTxRefusedInjected, 1u, __ATOMIC_RELAXED);
        return -1;
    }
    CHECK(len <= sizeof gTxLog[0].pkt);
    /* Serialize queue insertion just like AdspProbe.cpp sheng_adsp_send() under gClientLock. */
    pthread_mutex_lock(&gTxMu);
    if (gTxCount < MAX_TX_LOG) {
        memcpy(gTxLog[gTxCount].pkt, pkt, len);
        gTxLog[gTxCount].len = len;
    }
    gTxCount++;
    pthread_mutex_unlock(&gTxMu);
    return 0;
}

int sheng_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                             QcomQrtrReceive receive, void *context)
{
    if (gFailQrtrReg) return -1;
    return qcom_qrtr_add_service(&gQrtr, service, instance, port, receive, context);
}

int sheng_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                         const uint8_t *data, uint32_t length)
{
    return qcom_qrtr_send_data(&gQrtr, from_port, node, port, data, length);
}

static void service_bridge(void *ctx, QcomQrtr *q, uint32_t service, uint32_t instance,
                           uint32_t node, uint32_t port, int added)
{
    (void)ctx;
    (void)q;
    sheng_imu_qrtr_service_event(service, instance, node, port, added);
}

/* ---- Packet construction / inspection helpers ---- */
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t f32_bits(float f)
{
    union { float f; uint32_t u; } c;
    c.f = f;
    return c.u;
}

typedef struct {
    QshSuid  suid;
    uint32_t msg_id;
    uint32_t client_proc;
    uint32_t delivery;
    uint32_t sample_rate_bits;
    char     suid_dt[32];
} DecodedReq;

static DecodedReq decode_pkt_req(const uint8_t *pkt, uint32_t len)
{
    CHECK(len > 32u + 12u);
    CHECK(qsh_rd32(pkt + 12) == 0x4002u); /* local port 0x4002 */
    const uint8_t *qmi = pkt + 32u;
    CHECK(qmi[0] == QSH_QMI_TYPE_REQ);
    CHECK(qsh_rd16(qmi + 3) == QSH_SNS_CLIENT_REQ_MSG);
    const uint16_t pb_len = qsh_rd16(qmi + 10);
    const uint8_t *pb = qmi + 12u;

    DecodedReq out;
    memset(&out, 0, sizeof out);
    qshpb_reader r;
    qshpb_reader_init(&r, pb, pb_len);
    uint32_t f = 0, w = 0;
    while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
        if (f == 1u) {
            qshpb_reader sub;
            CHECK(qshpb_get_submsg(&r, w, &sub) == QSHPB_OK);
            CHECK(qsh_pb_parse_suid_msg(&sub, &out.suid) == 0);
        } else if (f == 2u) {
            CHECK(qshpb_get_fixed32(&r, w, &out.msg_id) == QSHPB_OK);
        } else if (f == 3u) {
            qshpb_reader sub;
            CHECK(qshpb_get_submsg(&r, w, &sub) == QSHPB_OK);
            uint32_t sf = 0, sw = 0;
            while (qshpb_next_field(&sub, &sf, &sw) == QSHPB_OK) {
                uint64_t val = 0;
                if (sf == 1u) {
                    CHECK(qshpb_get_uint64(&sub, sw, &val) == QSHPB_OK);
                    out.client_proc = (uint32_t)val;
                } else if (sf == 2u) {
                    CHECK(qshpb_get_uint64(&sub, sw, &val) == QSHPB_OK);
                    out.delivery = (uint32_t)val;
                } else {
                    CHECK(qshpb_skip(&sub, sw) == QSHPB_OK);
                }
            }
        } else if (f == 4u) {
            qshpb_reader req_sub;
            CHECK(qshpb_get_submsg(&r, w, &req_sub) == QSHPB_OK);
            uint32_t rf = 0, rw = 0;
            while (qshpb_next_field(&req_sub, &rf, &rw) == QSHPB_OK) {
                if (rf == 2u) {
                    const uint8_t *pay = NULL;
                    size_t plen = 0;
                    CHECK(qshpb_get_bytes(&req_sub, rw, &pay, &plen) == QSHPB_OK);
                    qshpb_reader ir;
                    qshpb_reader_init(&ir, pay, plen);
                    uint32_t inf = 0, inw = 0;
                    while (qshpb_next_field(&ir, &inf, &inw) == QSHPB_OK) {
                        if (out.msg_id == QSH_MSGID_SUID_REQ && inf == 1u) {
                            const uint8_t *dt = NULL;
                            size_t dlen = 0;
                            CHECK(qshpb_get_bytes(&ir, inw, &dt, &dlen) == QSHPB_OK);
                            size_t cpy = dlen < sizeof(out.suid_dt) - 1u ? dlen : sizeof(out.suid_dt) - 1u;
                            memcpy(out.suid_dt, dt, cpy);
                            out.suid_dt[cpy] = '\0';
                        } else if (out.msg_id == QSH_MSGID_STD_SENSOR_CFG && inf == 1u) {
                            CHECK(qshpb_get_fixed32(&ir, inw, &out.sample_rate_bits) == QSHPB_OK);
                        } else {
                            CHECK(qshpb_skip(&ir, inw) == QSHPB_OK);
                        }
                    }
                } else {
                    CHECK(qshpb_skip(&req_sub, rw) == QSHPB_OK);
                }
            }
        } else {
            CHECK(qshpb_skip(&r, w) == QSHPB_OK);
        }
    }
    return out;
}

static DecodedReq decode_tx_req(unsigned idx)
{
    CHECK(idx < gTxCount && idx < MAX_TX_LOG);
    const CapturedTx *tx = &gTxLog[idx];
    return decode_pkt_req(tx->pkt, tx->len);
}

static void feed_ctrl(uint32_t type, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    uint8_t pkt[32 + 20];
    memset(pkt, 0, sizeof pkt);
    wr32(pkt + 0, 1u);
    wr32(pkt + 4, type);
    wr32(pkt + 8, node);
    wr32(pkt + 12, QCOM_QRTR_PORT_CTRL);
    wr32(pkt + 20, 20u);
    wr32(pkt + 24, 1u);
    wr32(pkt + 28, QCOM_QRTR_PORT_CTRL);
    wr32(pkt + 32, type);
    wr32(pkt + 36, svc);
    wr32(pkt + 40, inst);
    wr32(pkt + 44, node);
    wr32(pkt + 48, port);
    CHECK(qcom_qrtr_receive(&gQrtr, pkt, sizeof pkt) == 0);
}

static void feed_ind_pb(uint32_t src_node, uint32_t src_port, const uint8_t *pb, size_t pb_len)
{
    uint8_t qmi[384];
    uint16_t tlv2_len = (uint16_t)(2u + pb_len);
    uint16_t msg_len = (uint16_t)(3u + 8u + 3u + tlv2_len);
    qmi[0] = QSH_QMI_TYPE_IND;
    qsh_wr16(qmi + 1, 1u);
    qsh_wr16(qmi + 3, QSH_SNS_CLIENT_REPORT_IND);
    qsh_wr16(qmi + 5, msg_len);
    qmi[7] = 0x01u;
    qsh_wr16(qmi + 8, 8u);
    wr32(qmi + 10, 0xA1B2C3D4u);
    wr32(qmi + 14, 0x01020304u);
    qmi[18] = 0x02u;
    qsh_wr16(qmi + 19, tlv2_len);
    qsh_wr16(qmi + 21, (uint16_t)pb_len);
    memcpy(qmi + 23, pb, pb_len);

    const uint32_t qlen = (uint32_t)(7u + msg_len);
    const uint32_t padded = (qlen + 3u) & ~3u;
    uint8_t pkt[32 + 384];
    memset(pkt, 0, 32u + padded);
    wr32(pkt + 0, 1u);
    wr32(pkt + 4, QCOM_QRTR_DATA);
    wr32(pkt + 8, src_node);
    wr32(pkt + 12, src_port);
    wr32(pkt + 20, qlen);
    wr32(pkt + 24, 1u);
    wr32(pkt + 28, 0x4002u);
    memcpy(pkt + 32, qmi, qlen);
    CHECK(qcom_qrtr_receive(&gQrtr, pkt, 32u + padded) == 0);
}

static size_t build_suid_event_pb(uint8_t *out, size_t cap, const char *dt, QshSuid found)
{
    uint8_t inner[64];
    qshpb_writer iw;
    size_t sm = 0;
    qshpb_writer_init(&iw, inner, sizeof inner);
    qshpb_put_bytes(&iw, 1u, (const uint8_t *)dt, strlen(dt));
    qshpb_submsg_begin(&iw, 2u, &sm);
    qshpb_put_fixed64(&iw, 1u, found.low);
    qshpb_put_fixed64(&iw, 2u, found.high);
    qshpb_submsg_end(&iw, sm);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, QSH_SUID_LOOKUP_LOW);
    qshpb_put_fixed64(&w, 2u, QSH_SUID_LOOKUP_HIGH);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_SUID_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static size_t build_accel_event_pb(uint8_t *out, size_t cap, QshSuid src,
                                   uint32_t bx, uint32_t by, uint32_t bz, int packed)
{
    uint8_t inner[48];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof inner);
    if (packed) {
        uint8_t fp[12];
        wr32(fp + 0, bx);
        wr32(fp + 4, by);
        wr32(fp + 8, bz);
        qshpb_put_bytes(&iw, 1u, fp, sizeof fp);
    } else {
        qshpb_put_fixed32(&iw, 1u, bx);
        qshpb_put_fixed32(&iw, 1u, by);
        qshpb_put_fixed32(&iw, 1u, bz);
    }
    qshpb_put_uint64(&iw, 2u, 3u);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static size_t build_device_orient_776_pb(uint8_t *out, size_t cap, QshSuid src, int32_t state)
{
    uint8_t inner[24];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof inner);
    /* Proto2 negative enum uses 64-bit sign-extended varint */
    qshpb_put_uint64(&iw, 1u, (uint64_t)(int64_t)state);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_DEVICE_ORIENT_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

static size_t build_device_orient_1025_pb(uint8_t *out, size_t cap, QshSuid src, float val)
{
    uint8_t inner[24];
    qshpb_writer iw;
    qshpb_writer_init(&iw, inner, sizeof inner);
    uint8_t fp[4];
    wr32(fp, f32_bits(val));
    qshpb_put_bytes(&iw, 1u, fp, 4u);
    CHECK(iw.err == QSHPB_OK);

    qshpb_writer w;
    size_t m1 = 0, m2 = 0;
    qshpb_writer_init(&w, out, cap);
    qshpb_submsg_begin(&w, 1u, &m1);
    qshpb_put_fixed64(&w, 1u, src.low);
    qshpb_put_fixed64(&w, 2u, src.high);
    qshpb_submsg_end(&w, m1);
    qshpb_submsg_begin(&w, 2u, &m2);
    qshpb_put_fixed32(&w, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&w, 3u, inner, iw.pos);
    qshpb_submsg_end(&w, m2);
    CHECK(w.err == QSHPB_OK);
    return w.pos;
}

/* ---- Test 1: IEEE-754 binary32 -> signed mm/s^2 integer bit-level converter ---- */
static void test_f32_to_mm_s2(void)
{
    int32_t v = 12345;

    /* +0.0 and -0.0 */
    CHECK(qsh_f32_bits_to_mm_s2(0x00000000u, &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(0x80000000u, &v) && v == 0);

    /* +/- 9.80665 m/s^2 (1g ~= 9807 mm/s^2) */
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(9.80665f), &v) && v == 9807);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-9.80665f), &v) && v == -9807);

    /* +/- 1.0, +/- 0.001, +/- 0.0005 rounding boundaries, +/- 0.0004 */
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(1.0f), &v) && v == 1000);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-1.0f), &v) && v == -1000);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(0.001f), &v) && v == 1);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-0.001f), &v) && v == -1);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(0.00051f), &v) && v == 1);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-0.00051f), &v) && v == -1);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(0.00049f), &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-0.00049f), &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(12.3456f), &v) && v == 12346);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-12.3456f), &v) && v == -12346);

    /* Subnormals (smallest and largest positive & negative) -> 0 */
    CHECK(qsh_f32_bits_to_mm_s2(0x00000001u, &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(0x80000001u, &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(0x007FFFFFu, &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(0x807FFFFFu, &v) && v == 0);

    /* Very small normal (e < -11) -> 0 */
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(1e-7f), &v) && v == 0);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-1e-7f), &v) && v == 0);

    /* Huge finite values -> clamped cleanly to +/- SHENG_IMU_MAX_ABS_MM_S2 */
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(1000.0f), &v) && v == SHENG_IMU_MAX_ABS_MM_S2);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-1000.0f), &v) && v == -SHENG_IMU_MAX_ABS_MM_S2);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(50000.0f), &v) && v == SHENG_IMU_MAX_ABS_MM_S2);
    CHECK(qsh_f32_bits_to_mm_s2(f32_bits(-50000.0f), &v) && v == -SHENG_IMU_MAX_ABS_MM_S2);
    CHECK(qsh_f32_bits_to_mm_s2(0x7F7FFFFFu, &v) && v == SHENG_IMU_MAX_ABS_MM_S2);   /* +FLT_MAX */
    CHECK(qsh_f32_bits_to_mm_s2(0xFF7FFFFFu, &v) && v == -SHENG_IMU_MAX_ABS_MM_S2);  /* -FLT_MAX */

    /* +Inf, -Inf, qNaN, sNaN, negative NaN -> rejected (return 0) */
    CHECK(!qsh_f32_bits_to_mm_s2(0x7F800000u, &v)); /* +Inf */
    CHECK(!qsh_f32_bits_to_mm_s2(0xFF800000u, &v)); /* -Inf */
    CHECK(!qsh_f32_bits_to_mm_s2(0x7FC00000u, &v)); /* qNaN */
    CHECK(!qsh_f32_bits_to_mm_s2(0x7F800001u, &v)); /* sNaN */
    CHECK(!qsh_f32_bits_to_mm_s2(0xFFC00001u, &v)); /* -NaN */
    CHECK(!qsh_f32_bits_to_mm_s2(0x00000000u, NULL));
    CHECK(!qsh_f32_bits_to_milli_s32(0x3F800000u, 0, &v));
    CHECK(!qsh_f32_bits_to_milli_s32(0x3F800000u, -10, &v));
}

/* ---- Test 2: QSH IMU protobuf encoders & batched/device_orient decoders ---- */
static void test_qsh_imu_codec(void)
{
    const QshSuid acc = {0x1111222233334444ULL, 0x5555666677778888ULL};
    const QshSuid ori = {0xAAAABBBBCCCCDDDDULL, 0x123456789ABCDEF0ULL};
    uint8_t pb[256];

    /* Encode SUID lookup, accel 10 Hz cfg, device_orient on-change cfg, client disable */
    size_t n = qsh_imu_encode_suid_lookup(pb, sizeof pb, "accel");
    CHECK(n > 0u);
    n = qsh_imu_encode_accel_cfg(pb, sizeof pb, acc, QSH_IMU_RATE_10HZ_F32_BITS);
    CHECK(n > 0u);
    n = qsh_imu_encode_device_orient_cfg(pb, sizeof pb, ori);
    CHECK(n > 0u);
    n = qsh_imu_encode_client_disable(pb, sizeof pb, acc);
    CHECK(n > 0u);

    /* Packed & unpacked 3-axis accel event decode */
    int32_t ax = 0, ay = 0, az = 0;
    QshImuEventParsed ev;
    n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(0.25f), f32_bits(9.80665f), f32_bits(-0.5f), 1);
    CHECK(qsh_imu_parse_client_event(pb, n, &ev) == 0);
    CHECK(qsh_suid_eq(ev.src_suid, acc) && ev.sample_events == 1u);
    CHECK(qsh_imu_decode_accel_mm_s2(&ev, &ax, &ay, &az));
    CHECK(ax == 250 && ay == 9807 && az == -500);

    n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(-9.80665f), f32_bits(0.1f), f32_bits(1.25f), 0);
    CHECK(qsh_imu_parse_client_event(pb, n, &ev) == 0);
    CHECK(qsh_imu_decode_accel_mm_s2(&ev, &ax, &ay, &az));
    CHECK(ax == -9807 && ay == 100 && az == 1250);

    /* Batched indication with two STD_SENSOR_EVENTs must keep the latest complete triplet */
    uint8_t i1[32], i2[32];
    qshpb_writer w1, w2, wb;
    uint8_t fp1[12], fp2[12];
    wr32(fp1 + 0, f32_bits(1.0f)); wr32(fp1 + 4, f32_bits(2.0f)); wr32(fp1 + 8, f32_bits(3.0f));
    wr32(fp2 + 0, f32_bits(-4.0f)); wr32(fp2 + 4, f32_bits(5.0f)); wr32(fp2 + 8, f32_bits(-6.0f));
    qshpb_writer_init(&w1, i1, sizeof i1); qshpb_put_bytes(&w1, 1u, fp1, 12u);
    qshpb_writer_init(&w2, i2, sizeof i2); qshpb_put_bytes(&w2, 1u, fp2, 12u);
    size_t m1 = 0, m2 = 0, m3 = 0;
    qshpb_writer_init(&wb, pb, sizeof pb);
    qshpb_submsg_begin(&wb, 1u, &m1);
    qshpb_put_fixed64(&wb, 1u, acc.low); qshpb_put_fixed64(&wb, 2u, acc.high);
    qshpb_submsg_end(&wb, m1);
    qshpb_submsg_begin(&wb, 2u, &m2);
    qshpb_put_fixed32(&wb, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&wb, 3u, i1, w1.pos);
    qshpb_submsg_end(&wb, m2);
    qshpb_submsg_begin(&wb, 2u, &m3);
    qshpb_put_fixed32(&wb, 1u, QSH_MSGID_STD_SENSOR_EVENT);
    qshpb_put_bytes(&wb, 3u, i2, w2.pos);
    qshpb_submsg_end(&wb, m3);
    CHECK(wb.err == QSHPB_OK);
    CHECK(qsh_imu_parse_client_event(pb, wb.pos, &ev) == 0);
    CHECK(ev.sample_events == 2u && ev.data_count == 3u);
    CHECK(qsh_imu_decode_accel_mm_s2(&ev, &ax, &ay, &az));
    CHECK(ax == -4000 && ay == 5000 && az == -6000);

    /* device_orient msg_id 776 (including negative -1 two's-complement varint) and msg_id 1025 float */
    int32_t dev_o = 99;
    n = build_device_orient_776_pb(pb, sizeof pb, ori, -1);
    CHECK(qsh_imu_parse_client_event(pb, n, &ev) == 0);
    CHECK(qsh_imu_decode_device_orient(&ev, &dev_o) && dev_o == -1);

    n = build_device_orient_776_pb(pb, sizeof pb, ori, 3);
    CHECK(qsh_imu_parse_client_event(pb, n, &ev) == 0);
    CHECK(qsh_imu_decode_device_orient(&ev, &dev_o) && dev_o == 3);

    n = build_device_orient_1025_pb(pb, sizeof pb, ori, 2.0f);
    CHECK(qsh_imu_parse_client_event(pb, n, &ev) == 0);
    CHECK(qsh_imu_decode_device_orient(&ev, &dev_o) && dev_o == 2);

    n = build_device_orient_1025_pb(pb, sizeof pb, ori, -1.0f);
    CHECK(qsh_imu_parse_client_event(pb, n, &ev) == 0);
    CHECK(qsh_imu_decode_device_orient(&ev, &dev_o) && dev_o == -1);
}

/* ---- Test 3: Pure-integer orientation solver (gravity gate, flat-zone, hysteresis, debounce) ---- */
static void test_orientation_math(void)
{
    ShengImuOrientState st;
    sheng_imu_orient_init(&st, 3u);
    CHECK(st.orient == SHENG_IMU_ORIENT_UNKNOWN);

    /* Initial upright landscape (+X = +9807, USB-C RIGHT) requires 3 consecutive samples (debounce) */
    CHECK(!sheng_imu_orient_update(&st, 9807, 0, 0));
    CHECK(st.orient == SHENG_IMU_ORIENT_UNKNOWN);
    CHECK(!sheng_imu_orient_update(&st, 9807, 0, 0));
    CHECK(st.orient == SHENG_IMU_ORIENT_UNKNOWN);
    CHECK(sheng_imu_orient_update(&st, 9807, 0, 0));
    CHECK(st.orient == SHENG_IMU_ORIENT_LANDSCAPE_L);

    /* Gravity magnitude gate: freefall (<0.7g) and hard shake (>1.3g) ignored */
    for (int i = 0; i < 5; ++i) CHECK(!sheng_imu_orient_update(&st, 0, 4000, 0));   /* ~0.41g */
    for (int i = 0; i < 5; ++i) CHECK(!sheng_imu_orient_update(&st, 0, 15000, 0));  /* ~1.53g */
    CHECK(st.orient == SHENG_IMU_ORIENT_LANDSCAPE_L);

    /* Flat-zone gate (FaceUp / FaceDown): hypot(ax, ay) < 0.42 * |a| holds previous orientation */
    /* |a| = 9807; planar = 3000 (0.306 * |a| < 0.42 * |a|) -> flat, must hold 3 */
    for (int i = 0; i < 5; ++i) CHECK(!sheng_imu_orient_update(&st, 0, 3000, 9337));
    for (int i = 0; i < 5; ++i) CHECK(!sheng_imu_orient_update(&st, 0, -3000, -9337));
    CHECK(st.orient == SHENG_IMU_ORIENT_LANDSCAPE_L);

    /* Cross-axis hysteresis: tilt to 50 deg toward Portrait (+Y: ax=6304, ay=7512 -> ratio 1.19 < 1.6) holds 3 */
    for (int i = 0; i < 5; ++i) CHECK(!sheng_imu_orient_update(&st, 6304, 7512, 0));
    CHECK(st.orient == SHENG_IMU_ORIENT_LANDSCAPE_L);

    /* Tilt to 62 deg toward Portrait (+Y: ax=4604, ay=8659 -> ratio 1.88 >= 1.6): 2 samples + glitch resets */
    CHECK(!sheng_imu_orient_update(&st, 4604, 8659, 0));
    CHECK(!sheng_imu_orient_update(&st, 4604, 8659, 0));
    CHECK(!sheng_imu_orient_update(&st, 0, 0, 9807)); /* flat interrupts debounce */
    CHECK(st.orient == SHENG_IMU_ORIENT_LANDSCAPE_L);
    CHECK(!sheng_imu_orient_update(&st, 4604, 8659, 0));
    CHECK(!sheng_imu_orient_update(&st, 4604, 8659, 0));
    CHECK(sheng_imu_orient_update(&st, 4604, 8659, 0));
    CHECK(st.orient == SHENG_IMU_ORIENT_PORTRAIT);

    /* Rotate to LandscapeRight (-X = -9807, USB-C LEFT) */
    CHECK(!sheng_imu_orient_update(&st, -9807, 0, 0));
    CHECK(!sheng_imu_orient_update(&st, -9807, 0, 0));
    CHECK(sheng_imu_orient_update(&st, -9807, 0, 0));
    CHECK(st.orient == SHENG_IMU_ORIENT_LANDSCAPE_R);

    /* Rotate to PortraitUpsideDown (-Y = -9807, USB-C UP) while tilted 30 deg from flat (planar = 0.50*|a| >= 0.42*|a|) */
    CHECK(!sheng_imu_orient_update(&st, 0, -4904, 8493));
    CHECK(!sheng_imu_orient_update(&st, 0, -4904, 8493));
    CHECK(sheng_imu_orient_update(&st, 0, -4904, 8493));
    CHECK(st.orient == SHENG_IMU_ORIENT_PORTRAIT_UD);
}

/* ---- Test 4: ShengImu.c full lifecycle, display off/on state machine, and diag formatter ---- */
static void reset_harness(uint32_t als, int has_imu, uint32_t imu)
{
    gBootAls = als;
    gHasBootImu = has_imu;
    gBootImu = imu;
    gFailQrtrReg = 0;
    gFailQrtrSend = 0;
    gTxHook = NULL;
    gTxRefusedInjected = 0u;
    gTxCount = 0u;
    memset(gTxLog, 0, sizeof gTxLog);
    qcom_qrtr_init(&gQrtr, 1u, mock_qrtr_send, NULL);
    qcom_qrtr_set_service_hook(&gQrtr, service_bridge, NULL);
}

static void test_lifecycle_and_display_power(void)
{
    const QshSuid acc = {0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    const QshSuid ori = {0x0102030405060708ULL, 0x1020304050607080ULL};
    uint8_t pb[256];
    char diag[192];

    /* Case A: als=0 -> IMU disabled, zero QRTR ports registered */
    reset_harness(0u, 0, 0u);
    sheng_imu_init();
    CHECK(gQrtr.local_count == 0u && native_imu_stats[0] == 0 && native_imu_stats[1] == 0);
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(gTxCount == 0u);
    CHECK(sheng_imu_format_diag(diag, sizeof diag) > 0u);
    CHECK(strcmp(diag, "st=0 seq=0 ax=0 ay=0 az=0 orient=0 dev_o=-1 on=0 rx=0 err=0") == 0);

    /* Case B: als=2, imu=0 -> explicit opt-out disables IMU */
    reset_harness(2u, 1, 0u);
    sheng_imu_init();
    CHECK(gQrtr.local_count == 0u && native_imu_stats[0] == 0);
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(gTxCount == 0u);

    /* Case C: als=2, imu absent -> auto-enabled on port 0x4002 */
    reset_harness(2u, 0, 0u);
    sheng_imu_init();
    CHECK(gQrtr.local_count == 1u && gQrtr.local[0].port == 0x4002u);
    CHECK(native_imu_stats[0] == 1 && native_imu_stats[1] == SHENG_IMU_ST_READY);

    /* SNS_CLIENT_SVC (400) up -> sends accel + device_orient SUID_REQs with SSC + NO_WAKEUP */
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(gTxCount == 2u);
    DecodedReq r0 = decode_tx_req(0u);
    DecodedReq r1 = decode_tx_req(1u);
    CHECK(r0.msg_id == QSH_MSGID_SUID_REQ && strcmp(r0.suid_dt, "accel") == 0);
    CHECK(r0.client_proc == QSH_CLIENT_PROC_SSC && r0.delivery == QSH_DELIVERY_NO_WAKEUP);
    CHECK(r1.msg_id == QSH_MSGID_SUID_REQ && strcmp(r1.suid_dt, "device_orient") == 0);
    CHECK(r1.client_proc == QSH_CLIENT_PROC_SSC && r1.delivery == QSH_DELIVERY_NO_WAKEUP);

    /* Duplicate NEW_SERVER for same node:port must not restart lookups */
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(gTxCount == 2u);

    /* SUID_EVENT for accel -> sends STD_SENSOR_CFG (513) @ 10 Hz (0x41200000) SSC NO_WAKEUP */
    size_t n = build_suid_event_pb(pb, sizeof pb, "accel", acc);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gTxCount == 3u && native_imu_stats[1] == SHENG_IMU_ST_ENABLED);
    DecodedReq r2 = decode_tx_req(2u);
    CHECK(r2.msg_id == QSH_MSGID_STD_SENSOR_CFG && qsh_suid_eq(r2.suid, acc));
    CHECK(r2.sample_rate_bits == QSH_IMU_RATE_10HZ_F32_BITS);
    CHECK(r2.client_proc == QSH_CLIENT_PROC_SSC && r2.delivery == QSH_DELIVERY_NO_WAKEUP);

    /* SUID_EVENT for device_orient -> sends STD_ON_CHANGE_CFG (514) SSC NO_WAKEUP */
    n = build_suid_event_pb(pb, sizeof pb, "device_orient", ori);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gTxCount == 4u);
    DecodedReq r3 = decode_tx_req(3u);
    CHECK(r3.msg_id == QSH_MSGID_STD_ON_CHANGE_CFG && qsh_suid_eq(r3.suid, ori));
    CHECK(r3.client_proc == QSH_CLIENT_PROC_SSC && r3.delivery == QSH_DELIVERY_NO_WAKEUP);

    /* Feed 3 Portrait (+Y = +9807, orient=1) accel samples + device_orient=1 event */
    for (int i = 0; i < 3; ++i) {
        n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(0.12f), f32_bits(9.80665f), f32_bits(-0.34f), 1);
        feed_ind_pb(5u, 0x13u, pb, n);
    }
    n = build_device_orient_776_pb(pb, sizeof pb, ori, 1);
    feed_ind_pb(5u, 0x13u, pb, n);

    const size_t dlen = sheng_imu_format_diag(diag, sizeof diag);
    CHECK(dlen == strlen(diag));
    CHECK(strcmp(diag, "st=6 seq=3 ax=120 ay=9807 az=-340 orient=1 dev_o=1 on=1 rx=6 err=0") == 0);

    /* NaN accel sample increments err without advancing seq */
    n = build_accel_event_pb(pb, sizeof pb, acc, 0x7FC00000u, f32_bits(9.80665f), 0u, 1);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(native_imu_stats[5] == 1 && native_imu_stats[6] == 3);

    /* Display OFF -> sends CLIENT_DISABLE_REQ (10) for BOTH accel and device_orient; stage pauses to 4 */
    sheng_imu_notify_display(0);
    CHECK(gTxCount == 6u);
    DecodedReq r4 = decode_tx_req(4u);
    DecodedReq r5 = decode_tx_req(5u);
    CHECK(r4.msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(r4.suid, acc));
    CHECK(r5.msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(r5.suid, ori));
    CHECK(native_imu_stats[1] == SHENG_IMU_ST_SUID_FOUND && native_imu_stats[13] == 0);

    /* Repeated display OFF is idempotent (no duplicate disable packets) */
    sheng_imu_notify_display(0);
    CHECK(gTxCount == 6u);

    /* Late in-flight accel sample during display OFF is suppressed without advancing seq */
    n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(9.80665f), 0u, 0u, 1);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(native_imu_stats[6] == 3 && native_imu_stats[15] == 1);

    /* Display ON -> cleanly re-enables accel (513 @ 10 Hz) and device_orient (514) */
    sheng_imu_notify_display(1);
    CHECK(gTxCount == 8u && native_imu_stats[1] == SHENG_IMU_ST_ENABLED && native_imu_stats[13] == 1);
    DecodedReq r6 = decode_tx_req(6u);
    DecodedReq r7 = decode_tx_req(7u);
    CHECK(r6.msg_id == QSH_MSGID_STD_SENSOR_CFG && qsh_suid_eq(r6.suid, acc) &&
          r6.sample_rate_bits == QSH_IMU_RATE_10HZ_F32_BITS);
    CHECK(r7.msg_id == QSH_MSGID_STD_ON_CHANGE_CFG && qsh_suid_eq(r7.suid, ori));

    /* Repeated display ON is idempotent */
    sheng_imu_notify_display(1);
    CHECK(gTxCount == 8u);

    /* Fresh samples after wake resume streaming and switch to LandscapeLeft (+X -> orient=3) after 3 samples */
    for (int i = 0; i < 3; ++i) {
        n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(9.80665f), f32_bits(0.0f), f32_bits(0.0f), 1);
        feed_ind_pb(5u, 0x13u, pb, n);
    }
    CHECK(sheng_imu_format_diag(diag, sizeof diag) > 0u);
    CHECK(strcmp(diag, "st=6 seq=6 ax=9807 ay=0 az=0 orient=3 dev_o=1 on=1 rx=11 err=1") == 0);

    /* Case D: SUID arriving while display is already OFF must NOT enable until wake */
    reset_harness(2u, 0, 0u);
    sheng_imu_init();
    sheng_imu_notify_display(0);
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(gTxCount == 2u); /* SUID lookups only */
    n = build_suid_event_pb(pb, sizeof pb, "accel", acc);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gTxCount == 2u && native_imu_stats[1] == SHENG_IMU_ST_SUID_FOUND);
    sheng_imu_notify_display(1);
    CHECK(gTxCount == 3u && decode_tx_req(2u).msg_id == QSH_MSGID_STD_SENSOR_CFG);

    /* DEL_SERVER resets stage back to READY and suppresses further TX until NEW_SERVER */
    feed_ctrl(QCOM_QRTR_DEL_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(native_imu_stats[1] == SHENG_IMU_ST_READY && native_imu_stats[2] == -1);
    sheng_imu_notify_display(0);
    CHECK(gTxCount == 3u);

    /* Case E: Truncation safety in sheng_imu_format_diag */
    char tiny[12];
    const size_t tlen = sheng_imu_format_diag(tiny, sizeof tiny);
    CHECK(tlen == 11u && tiny[11] == '\0');
    char one[1] = {'X'};
    CHECK(sheng_imu_format_diag(one, 1u) == 0u && one[0] == '\0');
    CHECK(sheng_imu_format_diag(NULL, 16u) == 0u);
    CHECK(sheng_imu_format_diag(tiny, 0u) == 0u);
}

/* ---- Test 5: Display-off vs enable GLINK reorder regression & concurrent stress ---- */
static volatile int gOffThreadStarted;
static volatile int gOffThreadDone;
static pthread_t    gOffThread;
static uint32_t     gHookTargetMsg;
static volatile int gHookFired;

static void *display_off_worker(void *arg)
{
    (void)arg;
    __atomic_store_n(&gOffThreadStarted, 1, __ATOMIC_RELEASE);
    sheng_imu_notify_display(0);
    __atomic_store_n(&gOffThreadDone, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* Fires while Thread A (imu_receive) is mid-send of ENABLE, before the packet enters GLINK FIFO.
 * Without serialization, display_off_worker would queue DISABLE first -> [DISABLE, ENABLE] reorder
 * and leave ADSP permanently streaming while display is OFF. */
static void inject_display_off_mid_enable(const uint8_t *pkt, uint32_t len)
{
    DecodedReq r = decode_pkt_req(pkt, len);
    if (r.msg_id != gHookTargetMsg) return;
    if (__atomic_exchange_n(&gHookFired, 1, __ATOMIC_ACQ_REL)) return;

    __atomic_store_n(&gOffThreadStarted, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gOffThreadDone, 0, __ATOMIC_RELEASE);
    CHECK(pthread_create(&gOffThread, NULL, display_off_worker, NULL) == 0);
    while (!__atomic_load_n(&gOffThreadStarted, __ATOMIC_ACQUIRE)) {
        sched_yield();
    }
    /* Give the concurrent display-off thread plenty of chances to overtake if unlocked. */
    for (int i = 0; i < 64; ++i) sched_yield();
    /* Under proper serialization, display_off_worker must still be blocked on imu_lock(). */
    CHECK(__atomic_load_n(&gOffThreadDone, __ATOMIC_ACQUIRE) == 0);
}

static QshSuid         gStressAcc;
static QshSuid         gStressOri;
static int             gWireAccOn;
static int             gWireOriOn;
static unsigned        gWireTransitions;
static volatile int    gStressStop;

static void stress_wire_audit_hook(const uint8_t *pkt, uint32_t len)
{
    if (__atomic_load_n(&gFailQrtrSend, __ATOMIC_ACQUIRE)) return;
    DecodedReq r = decode_pkt_req(pkt, len);
    pthread_mutex_lock(&gTxMu);
    if (qsh_suid_eq(r.suid, gStressAcc)) {
        if (r.msg_id == QSH_MSGID_STD_SENSOR_CFG) {
            CHECK(gWireAccOn == 0); /* never double-enable / reorder */
            gWireAccOn = 1;
            gWireTransitions++;
        } else if (r.msg_id == QSH_MSGID_CLIENT_DISABLE_REQ) {
            CHECK(gWireAccOn == 1); /* never spurious disable */
            gWireAccOn = 0;
            gWireTransitions++;
        }
    } else if (qsh_suid_eq(r.suid, gStressOri)) {
        if (r.msg_id == QSH_MSGID_STD_ON_CHANGE_CFG) {
            CHECK(gWireOriOn == 0);
            gWireOriOn = 1;
            gWireTransitions++;
        } else if (r.msg_id == QSH_MSGID_CLIENT_DISABLE_REQ) {
            CHECK(gWireOriOn == 1);
            gWireOriOn = 0;
            gWireTransitions++;
        }
    }
    pthread_mutex_unlock(&gTxMu);
    /* Small yield inside send path to widen any concurrency window. */
    sched_yield();
}

static void *stress_display_toggler(void *arg)
{
    const int seed = *(const int *)arg;
    for (int i = 0; i < 300; ++i) {
        sheng_imu_notify_display(((i + seed) & 1) ? 1 : 0);
        if ((i & 3) == 0) sched_yield();
    }
    return NULL;
}

static void *stress_adsp_rx_worker(void *arg)
{
    (void)arg;
    uint8_t pb[256];
    const size_t n_acc = build_accel_event_pb(pb, sizeof pb, gStressAcc,
                                              f32_bits(0.1f), f32_bits(9.80665f), f32_bits(0.0f), 1);
    uint8_t pb_ori[256];
    const size_t n_ori = build_device_orient_776_pb(pb_ori, sizeof pb_ori, gStressOri, 1);
    while (!__atomic_load_n(&gStressStop, __ATOMIC_ACQUIRE)) {
        feed_ind_pb(5u, 0x13u, pb, n_acc);
        feed_ind_pb(5u, 0x13u, pb_ori, n_ori);
        sched_yield();
    }
    return NULL;
}

static void test_display_off_reorder_and_concurrency(void)
{
    const QshSuid acc = {0x2233445566778899ULL, 0x1020304050607080ULL};
    const QshSuid ori = {0xAABBCCDDEEFF0011ULL, 0x0908070605040302ULL};
    uint8_t pb[256];

    /* 5A-1: Deterministic race — display-off arrives while accel SUID_EVENT is sending ENABLE. */
    reset_harness(2u, 0, 0u);
    sheng_imu_init();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    CHECK(gTxCount == 2u);

    gHookTargetMsg = QSH_MSGID_STD_SENSOR_CFG;
    gHookFired = 0;
    gTxHook = inject_display_off_mid_enable;
    size_t n = build_suid_event_pb(pb, sizeof pb, "accel", acc);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gHookFired == 1);
    CHECK(pthread_join(gOffThread, NULL) == 0);
    gTxHook = NULL;

    /* GLINK FIFO order MUST be [ENABLE, DISABLE], never [DISABLE, ENABLE]. */
    CHECK(gTxCount == 4u);
    DecodedReq r_en = decode_tx_req(2u);
    DecodedReq r_dis = decode_tx_req(3u);
    CHECK(r_en.msg_id == QSH_MSGID_STD_SENSOR_CFG && qsh_suid_eq(r_en.suid, acc));
    CHECK(r_dis.msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(r_dis.suid, acc));
    CHECK(native_imu_stats[13] == 0 && native_imu_stats[1] == SHENG_IMU_ST_SUID_FOUND);

    /* Subsequent sample while display is OFF must be suppressed without advancing seq. */
    n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(0.0f), f32_bits(9.80665f), f32_bits(0.0f), 1);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(native_imu_stats[6] == 0 && native_imu_stats[15] == 1 && gTxCount == 4u);

    /* 5A-2: Deterministic race — display-off arrives while device_orient SUID_EVENT is sending ENABLE. */
    sheng_imu_notify_display(1); /* re-enables accel -> gTxCount == 5 */
    CHECK(gTxCount == 5u && decode_tx_req(4u).msg_id == QSH_MSGID_STD_SENSOR_CFG);

    gHookTargetMsg = QSH_MSGID_STD_ON_CHANGE_CFG;
    gHookFired = 0;
    gTxHook = inject_display_off_mid_enable;
    n = build_suid_event_pb(pb, sizeof pb, "device_orient", ori);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gHookFired == 1);
    CHECK(pthread_join(gOffThread, NULL) == 0);
    gTxHook = NULL;

    /* Order after orient SUID: [orient ENABLE, accel DISABLE, orient DISABLE]. */
    CHECK(gTxCount == 8u);
    CHECK(decode_tx_req(5u).msg_id == QSH_MSGID_STD_ON_CHANGE_CFG && qsh_suid_eq(decode_tx_req(5u).suid, ori));
    CHECK(decode_tx_req(6u).msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(decode_tx_req(6u).suid, acc));
    CHECK(decode_tx_req(7u).msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(decode_tx_req(7u).suid, ori));
    CHECK(native_imu_stats[13] == 0);

    /* 5A-3: Transient GLINK send failure during display-off keeps accel_enabled=1 so suppressed RX retries DISABLE. */
    sheng_imu_notify_display(1); /* gTxCount == 10 (accel + orient enabled) */
    CHECK(gTxCount == 10u);
    __atomic_store_n(&gFailQrtrSend, 1, __ATOMIC_RELEASE);
    sheng_imu_notify_display(0); /* both disables refused by mock GLINK */
    CHECK(gTxCount == 10u && gQrtr.tx_refused == 2u && gTxRefusedInjected == 2u);
    __atomic_store_n(&gFailQrtrSend, 0, __ATOMIC_RELEASE);
    /* Next suppressed accel + orient samples while still display-off must retry and succeed! */
    n = build_accel_event_pb(pb, sizeof pb, acc, f32_bits(0.0f), f32_bits(9.80665f), f32_bits(0.0f), 1);
    feed_ind_pb(5u, 0x13u, pb, n);
    n = build_device_orient_776_pb(pb, sizeof pb, ori, 1);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gTxCount == 12u);
    CHECK(decode_tx_req(10u).msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(decode_tx_req(10u).suid, acc));
    CHECK(decode_tx_req(11u).msg_id == QSH_MSGID_CLIENT_DISABLE_REQ && qsh_suid_eq(decode_tx_req(11u).suid, ori));
    CHECK(gQrtr.tx_packets == gTxCount);

    /* 5B: Multi-threaded concurrency stress (2 display-toggle threads + ADSP RX thread). */
    reset_harness(2u, 0, 0u);
    sheng_imu_init();
    feed_ctrl(QCOM_QRTR_NEW_SERVER, QSH_SNS_CLIENT_SVC_ID, 1u, 5u, 0x13u);
    gStressAcc = acc;
    gStressOri = ori;
    gWireAccOn = 0;
    gWireOriOn = 0;
    gWireTransitions = 0u;
    gStressStop = 0;
    gTxHook = stress_wire_audit_hook;

    n = build_suid_event_pb(pb, sizeof pb, "accel", acc);
    feed_ind_pb(5u, 0x13u, pb, n);
    n = build_suid_event_pb(pb, sizeof pb, "device_orient", ori);
    feed_ind_pb(5u, 0x13u, pb, n);
    CHECK(gWireAccOn == 1 && gWireOriOn == 1);

    pthread_t t_rx, t_d1, t_d2;
    int s1 = 0, s2 = 1;
    CHECK(pthread_create(&t_rx, NULL, stress_adsp_rx_worker, NULL) == 0);
    CHECK(pthread_create(&t_d1, NULL, stress_display_toggler, &s1) == 0);
    CHECK(pthread_create(&t_d2, NULL, stress_display_toggler, &s2) == 0);
    CHECK(pthread_join(t_d1, NULL) == 0);
    CHECK(pthread_join(t_d2, NULL) == 0);
    __atomic_store_n(&gStressStop, 1, __ATOMIC_RELEASE);
    CHECK(pthread_join(t_rx, NULL) == 0);

    /* Final display OFF guarantees both ADSP streams end strictly disabled on the wire. */
    sheng_imu_notify_display(0);
    gTxHook = NULL;
    CHECK(gWireAccOn == 0 && gWireOriOn == 0);
    CHECK(gWireTransitions >= 10u);
    CHECK(native_imu_stats[13] == 0);
    /* QcomQrtr atomic tx_packets counter must exactly match total queued packets across all threads. */
    CHECK(gQrtr.tx_packets == gTxCount);
}

int main(void)
{
    test_f32_to_mm_s2();
    test_qsh_imu_codec();
    test_orientation_math();
    test_lifecycle_and_display_power();
    test_display_off_reorder_and_concurrency();
    printf("PASS qsh_imu: %u checks\n", gChecks);
    return 0;
}
