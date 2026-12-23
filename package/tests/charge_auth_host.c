/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exercise the GLINK byte order, HMAC-SHA256 verification, SVID/PDO2 discovery
 * backoff, Xiaomi 6A A-to-C / non-DRP direct-VDM fallback, VDM retry recovery,
 * and late PD->PD_PPS re-probing against an independent HMAC implementation. */
#include "../ShengChargeAuth.h"
#ifdef __APPLE__
#include <CommonCrypto/CommonHMAC.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;
static void require(int ok, const char *message) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
    ++g_checks;
}
static uint32_t word(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;}
static void store(uint8_t *p, uint32_t value) {for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(value>>(8*i));}

#ifdef __APPLE__
static void hmac(const uint8_t *key, uint32_t n, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    CCHmac(kCCHmacAlgSHA256, key, n, message, bytes, digest);
}
#else
/* Independent clean-room FIPS-180-4 SHA-256 + RFC 2104 HMAC-SHA256 peer for Linux host testing. */
typedef struct {
    uint32_t h[8];
    uint64_t bits;
    uint8_t buf[64];
    uint32_t len;
} PeerSha256;

static uint32_t ror32(uint32_t x, unsigned n) {return (x >> n) | (x << (32u - n));}

static void peer_sha256_block(PeerSha256 *s, const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[4*i] << 24) | ((uint32_t)block[4*i+1] << 16) |
               ((uint32_t)block[4*i+2] << 8) | (uint32_t)block[4*i+3];
    }
    for (unsigned i = 16; i < 64; ++i) {
        const uint32_t s0 = ror32(w[i-15], 7) ^ ror32(w[i-15], 18) ^ (w[i-15] >> 3);
        const uint32_t s1 = ror32(w[i-2], 17) ^ ror32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3],
             e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + S1 + ch + k[i] + w[i];
        const uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void peer_sha256_init(PeerSha256 *s) {
    s->h[0] = 0x6a09e667u; s->h[1] = 0xbb67ae85u; s->h[2] = 0x3c6ef372u; s->h[3] = 0xa54ff53au;
    s->h[4] = 0x510e527fu; s->h[5] = 0x9b05688cu; s->h[6] = 0x1f83d9abu; s->h[7] = 0x5be0cd19u;
    s->bits = 0; s->len = 0;
}

static void peer_sha256_update(PeerSha256 *s, const uint8_t *data, uint32_t bytes) {
    s->bits += (uint64_t)bytes * 8u;
    for (uint32_t i = 0; i < bytes; ++i) {
        s->buf[s->len++] = data[i];
        if (s->len == 64u) {
            peer_sha256_block(s, s->buf);
            s->len = 0;
        }
    }
}

static void peer_sha256_final(PeerSha256 *s, uint8_t out[32]) {
    s->buf[s->len++] = 0x80u;
    if (s->len > 56u) {
        while (s->len < 64u) s->buf[s->len++] = 0;
        peer_sha256_block(s, s->buf);
        s->len = 0;
    }
    while (s->len < 56u) s->buf[s->len++] = 0;
    for (unsigned i = 0; i < 8u; ++i) s->buf[56u + i] = (uint8_t)(s->bits >> (56u - 8u * i));
    peer_sha256_block(s, s->buf);
    for (unsigned i = 0; i < 8u; ++i) {
        out[4*i] = (uint8_t)(s->h[i] >> 24);
        out[4*i+1] = (uint8_t)(s->h[i] >> 16);
        out[4*i+2] = (uint8_t)(s->h[i] >> 8);
        out[4*i+3] = (uint8_t)s->h[i];
    }
}

static void hmac(const uint8_t *key, uint32_t n, const uint8_t *message, uint32_t bytes, uint8_t digest[32]) {
    uint8_t kblock[64], ipad[64], opad[64], inner[32];
    memset(kblock, 0, sizeof kblock);
    if (n > 64u) {
        PeerSha256 ks;
        peer_sha256_init(&ks);
        peer_sha256_update(&ks, key, n);
        peer_sha256_final(&ks, kblock);
    } else {
        memcpy(kblock, key, n);
    }
    for (unsigned i = 0; i < 64u; ++i) {
        ipad[i] = kblock[i] ^ 0x36u;
        opad[i] = kblock[i] ^ 0x5cu;
    }
    PeerSha256 s;
    peer_sha256_init(&s);
    peer_sha256_update(&s, ipad, 64u);
    peer_sha256_update(&s, message, bytes);
    peer_sha256_final(&s, inner);

    peer_sha256_init(&s);
    peer_sha256_update(&s, opad, 64u);
    peer_sha256_update(&s, inner, 32u);
    peer_sha256_final(&s, digest);
}
#endif

static void verify_rfc4231_vectors(void) {
    /* RFC 4231 Test Case 1 & Test Case 2 official HMAC-SHA256 vectors. */
    uint8_t key1[20], out[32];
    memset(key1, 0x0b, sizeof key1);
    const uint8_t msg1[8] = {'H','i',' ','T','h','e','r','e'};
    static const uint8_t exp1[32] = {
        0xb0,0x34,0x4c,0x61,0xd8,0xdb,0x38,0x53,0x5c,0xa8,0xaf,0xce,0xaf,0x0b,0xf1,0x2b,
        0x88,0x1d,0xc2,0x00,0xc9,0x83,0x3d,0xa7,0x26,0xe9,0x37,0x6c,0x2e,0x32,0xcf,0xf7
    };
    hmac(key1, sizeof key1, msg1, sizeof msg1, out);
    require(!memcmp(out, exp1, 32), "RFC 4231 Test Case 1 HMAC-SHA256 mismatch");

    const uint8_t key2[4] = {'J','e','f','e'};
    const uint8_t msg2[] = "what do ya want for nothing?";
    static const uint8_t exp2[32] = {
        0x5b,0xdc,0xc1,0x46,0xbf,0x60,0x75,0x4e,0x6a,0x04,0x24,0x26,0x08,0x95,0x75,0xc7,
        0x5a,0x00,0x3f,0x08,0x9d,0x27,0x39,0x83,0x9d,0xec,0x58,0xb9,0x64,0xec,0x38,0x43
    };
    hmac(key2, sizeof key2, msg2, 28, out);
    require(!memcmp(out, exp2, 32), "RFC 4231 Test Case 2 HMAC-SHA256 mismatch");
}

static void random_bytes(void *out, uint32_t bytes) {
    static uint8_t nonce;
    const uint8_t offset=bytes>1?++nonce:0;
    for (uint32_t i=0;i<bytes;i++) ((uint8_t *)out)[i]=(uint8_t)(17*i+offset);
}
static const uint8_t gauge_key[32] = {
    0x45,0xf0,0xf5,0xa0,0x23,0xb0,0x9a,0x74,0x37,0xd9,0xb8,0x5a,0x6e,0xa2,0x03,0x35,
    0x39,0x32,0x1d,0x54,0x37,0xb9,0x54,0x3f,0x3f,0x22,0x92,0xe0,0xc9,0x66,0xd6,0x75
};
static const uint8_t adapter_keys_raw[2][32] = {
    {0x5c,0x4d,0x41,0x79,0xda,0x15,0x01,0xed,0x11,0x74,0x74,0x92,0xe2,0x60,0x83,0xd9,
     0x6b,0x8f,0xbc,0x73,0xc8,0x2e,0x7b,0xdf,0x5d,0x32,0x55,0xc2,0xa0,0x36,0xa1,0xdc},
    {0x45,0x54,0xea,0x90,0x7f,0xc3,0x25,0x0d,0x20,0x78,0xbd,0x62,0x77,0xd6,0xcf,0x0c,
     0xb8,0x23,0xe6,0x22,0x58,0xd0,0x87,0x37,0x8a,0xf2,0x9c,0x46,0x6b,0x10,0x10,0x26}
};
struct firmware {
    uint8_t gauge_challenge[2][32], adapter_challenge[16];
    uint32_t gauges, verified, pd_verified, vdm, active_seed;
    int require_host_for_svid, host_role_seen;
    unsigned step, first_pdo2_step, first_host_step, first_svid_step;
    int corrupt, non_xiaomi, host_role_mode, zero_pdo2_always;
    unsigned svid_zero_polls, pdo2_zero_polls, vdm_stall_passes;
};
static unsigned answer(struct firmware *f, const uint8_t *request, unsigned bytes, uint8_t *reply) {
    const uint32_t opcode=word(request+8), property=word(request+(bytes==24?16:12));
    memset(reply,0,52); store(reply,32778); store(reply+4,1); store(reply+8,opcode); store(reply+12,property);
    if (opcode==0x51) {
        if (property==1) memcpy(f->gauge_challenge[request[48]],request+16,32);
        else if (property==3 || property==0xa5) f->gauges|=property==3?1:2;
        else if (property>=0x0d && property<=0x11) {
            f->vdm=property-0x0c;
            if (property==0x10) {
                const uint8_t seed0[16]={0x05,0x77,0xe9,0xd6,0xf4,0xf5,0xc7,0x06,0x00,0x40,0x7a,0xdf,0xb8,0x67,0x74,0x8c};
                const uint8_t seed1[16]={0xb9,0x4e,0x60,0x09,0x7b,0xe1,0x37,0xad,0xf2,0xa4,0xb2,0xd6,0x84,0x59,0x51,0xa3};
                if (!memcmp(request+16,seed0,16)) f->active_seed=0;
                else if (!memcmp(request+16,seed1,16)) f->active_seed=1;
                else require(0,"MiPPS session seed word order differs from Linux");
            }
            if (property==0x11)
                for (unsigned i=0;i<16;i++) f->adapter_challenge[i]=request[16+(i&~3u)+3-(i&3u)];
        } else if (property==0x12) f->verified=word(request+20);
        else if (property==0x14) f->vdm=8;
        else if (property==0x18) f->pd_verified=word(request+20);
        return 24;
    }
    if (property==1) {
        hmac(gauge_key,32,f->gauge_challenge[request[48]],32,reply+16); return 48;
    }
    if (property==0x11) {
        uint8_t message[20], digest[32];
        memcpy(message,f->adapter_challenge,16);
        memcpy(message+16,"\x12\x34\x56\x78",4);
        hmac(adapter_keys_raw[f->active_seed % 2u],32,message,20,digest);
        if (f->corrupt) digest[0]^=1;
        for (unsigned i=0;i<16;i++) reply[16+i]=digest[(i&~3u)+3-(i&3u)];
        return 32;
    }
    uint32_t value=0;
    if (property==3) value=f->gauges&1;
    else if (property==0xa5) value=(f->gauges>>1)&1;
    else if (property==0x17) {
        if (!f->first_svid_step) f->first_svid_step=++f->step;
        if (f->require_host_for_svid && !f->host_role_seen) return 24;
        if (f->svid_zero_polls) {f->svid_zero_polls--; value=0;}
        else value=f->non_xiaomi?(f->non_xiaomi==2?0:0x8086):0x2717;
    }
    else if (property==0x19) {
        if (!f->first_pdo2_step) f->first_pdo2_step=++f->step;
        if (f->zero_pdo2_always) value=0;
        else if (f->pdo2_zero_polls) {f->pdo2_zero_polls--; value=0;}
        else value=0xc0dc213c;
    }
    else if (property==0x1a) {
        if (f->vdm_stall_passes && f->vdm == 4) value = 0;
        else value = f->vdm;
    }
    else if (property==0x16) value=0x12345678;
    else if (property==0x32) value=120;
    else if (property==0x33) value=120;
    else if (property==0x1b || property==0x1c) value=1;
    store(reply+16,value); return 24;
}
static int os1;
static void complete(ShengChargeAuth *a, struct firmware *f, uint64_t *time) {
    if (os1) a->abi=ShengAbiOS1;
    unsigned guard=0; uint64_t now=*time;
    while (a->state!=ChargeDone && a->state!=ChargeFailed && guard++<800) {
        uint8_t request[52], reply[52];
        if (a->state==ChargeHostRole) {
            if (!f->first_host_step) f->first_host_step=++f->step;
            f->host_role_seen=1;
            if (f->host_role_mode == 0) a->host_ready = 1;
            else if (f->host_role_mode == -95) a->host_ready = -95;
            else if (f->host_role_mode == -107) a->host_ready = -107;
            else if (f->host_role_mode == 2) a->host_ready = 0; /* time out deadline_ms */
        }
        if (now<a->due_ms) now=a->due_ms;
        unsigned bytes=sheng_charge_auth_next(a,now,request);
        if (!bytes) {now+=100; continue;}
        /* Independent OS1 vendor fixture. Validate every write on the wire. */
        unsigned at=bytes==24?16:12, physical=word(request+at);
        if (os1) {
            unsigned logical=physical;
            if (physical>=9 && physical<=0x1a) logical=physical+4;
            else switch (physical) {
            case 0x9d:logical=0xa5;break;
            case 0x1c:logical=0x20;break;
            case 0x1f:logical=0x23;break;
            case 0x27:logical=0x2b;break;
            case 0x2b:logical=0x31;break;
            case 0x2c:logical=0x32;break;
            case 0x2d:logical=0x33;break;
            case 0x8b:logical=0x8f;break;
            default:require(physical==1 || physical==3 || physical==0xe7,"unknown OS1 property");
            }
            store(request+at,logical);
        }
        unsigned n=answer(f,request,bytes,reply);
        store(reply+12,physical);
        if (f->vdm_stall_passes && a->state==ChargeVdmState && f->vdm==4 && now >= a->deadline_ms) {
            f->vdm_stall_passes--;
        }
        if (guard==1 && f->gauges==0) {
            store(reply+12,0xa5);
            require(!sheng_charge_auth_receive(a,reply,n,now) && a->pending,"Unrelated GLINK answer consumed the authentication request");
            store(reply+12,3);
        }
        require(sheng_charge_auth_receive(a,reply,n,now),"Authentication reply was not accepted");
    }
    require(guard<800 && f->gauges==3,"Fuel-gauge authentication did not complete");
    const int expect_verified = !f->corrupt && !f->non_xiaomi && !f->zero_pdo2_always && f->host_role_mode != -107 &&
                                !(a->strict_host_role && f->host_role_mode != 0);
    if (f->host_role_mode != -107 && !(a->strict_host_role && f->host_role_mode != 0)) {
        require(f->pd_verified==(uint32_t)expect_verified && f->verified==f->pd_verified,
                "Adapter authentication published an incorrect verification result");
    }
    require(a->mark_confirmed == (unsigned)expect_verified, "PD acknowledgement differs from verified session");
    const uint32_t expect_state = (f->corrupt || f->host_role_mode == -107 || (a->strict_host_role && f->host_role_mode != 0))
                                      ? ChargeFailed : ChargeDone;
    require(a->state==expect_state,"Authentication did not reach its expected final state");
    *time=now;
}
static void run(struct firmware *f) {
    ShengChargeAuth a;
    const ShengChargeCrypto crypto={random_bytes,hmac};
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,8,0);
    uint64_t now=0;
    complete(&a,f,&now);
    sheng_charge_auth_observe(&a,0,0,now);
    sheng_charge_auth_observe(&a,1,1,now);
    require(!a.online && !a.pending,"Reconnecting to a computer retained the prior PD authentication");
}
static void reconnect(void) {
    ShengChargeAuth a;
    const ShengChargeCrypto crypto={random_bytes,hmac};
    struct firmware old={0}, replacement={.non_xiaomi=1};
    uint8_t request[52], reply[52], ordinary[24]={0}; uint64_t now=0;
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,8,now);
    while (a.state!=ChargeGaugeDigest || !a.pending) {
        if (now<a.due_ms) now=a.due_ms;
        unsigned n=sheng_charge_auth_next(&a,now,request);
        if (!n) continue;
        if (a.state==ChargeGaugeDigest) break;
        unsigned bytes=answer(&old,request,n,reply);
        sheng_charge_auth_receive(&a,reply,bytes,now);
    }
    store(ordinary,32778); store(ordinary+4,1); store(ordinary+8,0x50); store(ordinary+12,3); store(ordinary+16,1);
    require(!sheng_charge_auth_receive(&a,ordinary,sizeof ordinary,now) && a.pending,
            "A normal battery property response consumed a pending gauge digest");
    ShengChargeAuth short_reply=a;
    store(ordinary+12,1);
    sheng_charge_auth_receive(&short_reply,ordinary,sizeof ordinary,now);
    require(!short_reply.gauge_verified && short_reply.state!=ChargeGaugeMark,
            "A scalar acknowledgement was accepted as a fuel-gauge digest");
    unsigned bytes=answer(&old,request,52,reply);
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    require(!sheng_charge_auth_next(&a,now,request),"Replacement attachment bypassed an outstanding GLINK exchange");
    sheng_charge_auth_receive(&a,reply,bytes,now);
    require(!a.pending && !a.gauge_verified && !a.adapter_verified,
            "Retired digest reply authenticated the replacement attachment");
    complete(&a,&replacement,&now);
    struct firmware second={0};
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    complete(&a,&second,&now);
    require(a.generation==3 && a.adapter_verified,"PD-to-PD replacement did not authenticate the new source");
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    sheng_charge_auth_next(&a,now,request);
    sheng_charge_auth_reconnect(&a,now); sheng_charge_auth_observe(&a,1,8,now);
    sheng_charge_auth_timeout(&a,now+2000);
    require(!a.pending && !a.gauge_verified && !a.adapter_verified,
            "Retired request timeout retained an authenticated attachment");
    unsigned requests=0;
    unsigned rounds=0;
    while (a.state!=ChargeFailed && rounds++<100) {
        if (now<a.due_ms) now=a.due_ms;
        if (sheng_charge_auth_next(&a,now,request)) {
            now+=2000; sheng_charge_auth_timeout(&a,now); requests++;
        }
    }
    require(a.state==ChargeFailed && !a.gauge_verified && !a.adapter_verified && requests<100,
            "Unresponsive GLINK did not end authentication without publishing verification");
}
static void test_hardened_mipps_cases(void) {
    const ShengChargeCrypto crypto = {random_bytes, hmac};

    /* 1. Pre-authenticated gauges (2nd+ daily plug-in) + delayed SVID (4x 0) & PDO2 (3x 0). */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .svid_zero_polls = 4, .pdo2_zero_polls = 3};
        uint64_t now = 1000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.adapter_verified == 1 && a.discovery_waits == 7,
                "Delayed SVID/PDO2 discovery failed to wait and authenticate");
    }

    /* 2. Xiaomi 120W 6A USB-A-to-C / non-DRP wall brick rejecting SET_UOR (-95) -> direct VDM fallback. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = -95};
        uint64_t now = 5000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.adapter_verified == 1 && a.host_fallback == 1 && a.host_fallbacks == 1,
                "Non-DRP / 6A A-to-C -95 fallback did not complete direct VDM authentication");
    }

    /* 3. Host-role deadline timeout (UCSI absent/usb=0) -> direct VDM fallback succeeds. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = 2};
        uint64_t now = 10000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.adapter_verified == 1 && a.host_fallback == 1,
                "UCSI host-role deadline fallback did not authenticate");
    }

    /* 4. Strict DRP mode (charge-auth=2) refuses -95 without VDM writes, and preserves strict flag across reconnect. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = -95};
        uint64_t now = 20000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_set_strict_host_role(&a, 1);
        sheng_charge_auth_reconnect(&a, now);
        require(a.strict_host_role == 1, "strict_host_role lost across reconnect");
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.state == ChargeFailed && !a.adapter_verified && a.result == -95 && a.writes == 0,
                "Strict DRP mode did not fail cleanly on -95");
    }

    /* 5. Disconnected port (-107 ENOTCONN) during ChargeHostRole aborts immediately without VDM writes. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .host_role_mode = -107};
        uint64_t now = 30000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.state == ChargeFailed && !a.adapter_verified && a.result == -107 && a.writes == 0,
                "Disconnected port (-107) sent spurious VDM writes");
    }

    /* 6. Transient VDM state timeout (-60 on first attempt) rotates seed and succeeds on 1-retry recovery. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .vdm_stall_passes = 1};
        uint64_t now = 40000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 8, now);
        complete(&a, &f, &now);
        require(a.state == ChargeDone && a.adapter_verified == 1 && a.vdm_retry_count == 1 && f.active_seed == 1,
                "Transient VDM timeout did not rotate seed and recover");
    }

    /* 7. Late PD (6) -> PD_PPS (8) upgrade after initial SVID==0 exhaustion re-probes once and authenticates. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .non_xiaomi = 2};
        uint64_t now = 50000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, now);
        complete(&a, &f, &now);
        require(a.state == ChargeDone && !a.adapter_verified && a.discovery_waits == SHENG_CHARGE_DISCOVERY_MAX_TRIES,
                "Initial unadvertised SVID=0 PD pass did not finish cleanly");
        f.non_xiaomi = 0;
        sheng_charge_auth_observe(&a, 1, 8, now + 500);
        require(a.state == ChargeAdapterCheck && a.pps_reprobed == 1,
                "PD -> PD_PPS upgrade did not trigger one-shot adapter re-probe");
        now += 500;
        complete(&a, &f, &now);
        require(a.state == ChargeDone && a.adapter_verified == 1 && f.pd_verified == 1,
                "Late PD_PPS re-probe did not authenticate Xiaomi adapter");
    }

    /* 8. Physical sheng ADSP stale-SVID capture: PC USB-C PD 3.0 port (type=6, stale SVID=0x2717,
     *    pdo2=0) finishes in 2 PDO2 checks without requesting host role (preserving USB Device link),
     *    and still re-probes cleanly if the source upgrades to PD_PPS (8) with valid PDO2. */
    {
        ShengChargeAuth a;
        struct firmware f = {.gauges = 3, .zero_pdo2_always = 1, .host_role_mode = -95};
        uint64_t now = 60000;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, now);
        complete(&a, &f, &now);
        require(a.state == ChargeDone && !a.adapter_verified && a.result == 0 &&
                a.discovery_waits == SHENG_CHARGE_PDO2_FIXED_PD_TRIES && a.host_fallbacks == 0 && a.writes == 0,
                "PC USB-C PD port with stale SVID=0x2717 & pdo2=0 did not finish cleanly without VDM/SET_UOR");
        f.zero_pdo2_always = 0;
        f.host_role_mode = 0;
        sheng_charge_auth_observe(&a, 1, 8, now + 400);
        require(a.state == ChargeAdapterCheck && a.pps_reprobed == 1,
                "Stale-SVID=0x2717 + pdo2=0 session did not re-probe on PD -> PD_PPS upgrade");
        now += 400;
        complete(&a, &f, &now);
        require(a.state == ChargeDone && a.adapter_verified == 1 && f.pd_verified == 1,
                "Stale-SVID PD -> PD_PPS upgrade failed to complete MiPPS authentication");
    }
}
static void delayed_svid_and_throttle(void) {
    ShengChargeAuth a;
    const ShengChargeCrypto crypto={random_bytes,hmac};
    // Exact Xiaomi 120W behavior: PDO2 (0x2d12c) is valid, SVID is 0 until after DR_Swap to host role,
    // plus 2 delayed zero reads of SVID and 1 delayed zero read of PDO2.
    struct firmware delayed={.svid_zero_polls=2, .pdo2_zero_polls=1, .require_host_for_svid=1};
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,6,0);
    uint64_t now=0;
    complete(&a,&delayed,&now);
    require(delayed.host_role_seen && a.adapter_verified==1 && a.retries==3,
            "Host-role-first Xiaomi 120W flow did not authenticate after delayed PDO2/SVID");
    require(delayed.first_pdo2_step>0 && delayed.first_host_step>delayed.first_pdo2_step &&
            delayed.first_svid_step>delayed.first_host_step,
            "PR #166 ordering violated: expected PDO2 before Host/DFP before SVID discovery");
    // Diagnostic refresh must be throttled for 30 s after ChargeDone.
    uint8_t request[52];
    sheng_charge_auth_observe(&a,1,6,now+1000);
    require(sheng_charge_auth_next(&a,now+1000,request)==0,"Diagnostics re-ran before 30 s throttle window");
    // Wake refresh clears the 30 s diagnostic throttle when due_ms is pulled forward.
    ShengChargeAuth wake_copy=a;
    wake_copy.due_ms=now+1000;
    require(sheng_charge_auth_next(&wake_copy,now+1000,request)==24 && wake_copy.state==ChargeDiagnostics,
            "Wake refresh did not trigger immediate diagnostics");
    require(sheng_charge_auth_next(&a,now+30000,request)==24,"Diagnostics did not run after 30 s throttle window");
    // Permanent PDO2==0 (e.g. Mac/PC 5V port) must stop cleanly without requesting host role.
    struct firmware no_pdo2={.pdo2_zero_polls=100, .non_xiaomi=1};
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,6,0);
    now=0;
    complete(&a,&no_pdo2,&now);
    require(!no_pdo2.host_role_seen && !a.adapter_verified && a.discovery_waits==SHENG_CHARGE_PDO2_FIXED_PD_TRIES && a.state==ChargeDone,
            "Zero PDO2 partner unexpectedly requested host role or failed to converge");
    require(a.pdo2_reprobe_due_ms != 0 && sheng_charge_auth_wait_ms(&a, now) > 0,
            "Initial zero PDO2 did not schedule background re-probe");
    for (unsigned rp = 0; rp < 3; ++rp) {
        now = a.pdo2_reprobe_due_ms;
        for (unsigned g = 0; g < 200; ++g) {
            uint8_t req[52], rep[52];
            if (g > 0 && (a.state == ChargeDone || a.state == ChargeFailed)) break;
            if (now < a.due_ms) now = a.due_ms;
            unsigned bn = sheng_charge_auth_next(&a, now, req);
            if (!bn) {now++; continue;}
            if (g == 0)
                require(bn == 24 && a.state == ChargeAdapterCheck && word(req + 16) == sheng_xm_property(a.abi, 0x19) && a.pdo2_reprobes == rp + 1,
                        "Background PDO2 re-probe did not issue 0x19 read");
            unsigned rn = answer(&no_pdo2, req, bn, rep);
            require(sheng_charge_auth_receive(&a, rep, rn, now), "Background PDO2 re-probe reply rejected");
        }
        require(!no_pdo2.host_role_seen && !a.adapter_verified && a.state == ChargeDone && a.pdo2_reprobes == rp + 1,
                "Background PDO2 re-probe count or state mismatch");
    }
    require(a.pdo2_reprobe_due_ms == 0 && sheng_charge_auth_wait_ms(&a, now) == 0,
            "Background PDO2 re-probes did not stop cleanly after 3 attempts");
    // Transient PDO2==0 during PD reconnect (exceeding initial 2.5 s window) must recover on re-probe.
    struct firmware late_pdo2={.pdo2_zero_polls=6, .require_host_for_svid=1};
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,6,0);
    now=0;
    for (unsigned g = 0; g < 200 && a.state != ChargeDone && a.state != ChargeFailed; ++g) {
        uint8_t req[52], rep[52];
        if (now < a.due_ms) now = a.due_ms;
        unsigned bn = sheng_charge_auth_next(&a, now, req);
        if (!bn) continue;
        unsigned rn = answer(&late_pdo2, req, bn, rep);
        require(sheng_charge_auth_receive(&a, rep, rn, now), "Late PDO2 initial reply rejected");
    }
    require(!a.adapter_verified && a.state==ChargeDone && a.pdo2_reprobe_due_ms != 0,
            "Transient zero PDO2 should enter ChargeDone with scheduled re-probe");
    now = a.pdo2_reprobe_due_ms;
    for (unsigned g = 0; g < 400; ++g) {
        uint8_t req[52], rep[52];
        if (g > 0 && (a.state == ChargeDone || a.state == ChargeFailed)) break;
        if (a.state == ChargeHostRole) {a.host_ready = 1; late_pdo2.host_role_seen = 1;}
        if (now < a.due_ms) now = a.due_ms;
        unsigned bn = sheng_charge_auth_next(&a, now, req);
        if (!bn) {now++; continue;}
        if (g == 0)
            require(bn == 24 && a.state == ChargeAdapterCheck && word(req + 16) == sheng_xm_property(a.abi, 0x19),
                    "Late PDO2 re-probe did not issue 0x19 read");
        unsigned rn = answer(&late_pdo2, req, bn, rep);
        require(sheng_charge_auth_receive(&a, rep, rn, now), "Late PDO2 re-probe reply rejected");
    }
    require(late_pdo2.host_role_seen && a.adapter_verified==1 && a.state==ChargeDone && a.pdo2_reprobe_due_ms == 0,
            "Delayed PD reconnect PDO2 did not recover via background re-probe");
    // Permanent SVID==0 after host role must stop cleanly after 5 bounded retries.
    struct firmware no_svid={.svid_zero_polls=100, .non_xiaomi=1};
    sheng_charge_auth_init(&a,&crypto); sheng_charge_auth_observe(&a,1,6,0);
    now=0;
    complete(&a,&no_svid,&now);
    require(no_svid.host_role_seen && !a.adapter_verified && a.discovery_waits==SHENG_CHARGE_DISCOVERY_MAX_TRIES && a.state==ChargeDone,
            "Permanent SVID=0 did not stop cleanly after bounded retries");
}
static void test_diagnostic_errors(void) {
    const ShengChargeCrypto crypto = {random_bytes, hmac};
    for (int abi = ShengAbiOS1; abi <= ShengAbi734; ++abi) {
        ShengChargeAuth a;
        uint8_t request[52], reply[52] = {0};
        sheng_charge_auth_init(&a, &crypto);
        a.abi = ShengAbiUnknown;
        sheng_charge_auth_observe(&a, 1, 8, 0);
        require(!sheng_charge_auth_next(&a, 0, request) && !a.pending, "unclassified table performed I/O");
        a.abi = (uint8_t)abi;
        a.state = ChargeDiagnostics;
        a.diagnostic_valid = (1u << ChargeDiagnosticCount) - 1;
        for (unsigned i = 0; i < ChargeDiagnosticCount; i++) {
            require(sheng_charge_auth_next(&a, 0, request) == 24 && a.opcode == 0x50,
                    "diagnostic sweep failed to produce one read");
            store(reply,32778); store(reply+4,1); store(reply+8,a.opcode); store(reply+12,a.property);
            if (i % 3 == 0) sheng_charge_auth_timeout(&a, 0);
            else {
                store(reply+20, i % 3 == 1 ? 1 : 0);
                require(sheng_charge_auth_receive(&a, reply, i % 3 == 1 ? 24 : 32, 0), "malformed diagnostic ignored");
            }
            require(!a.pending && a.diagnostic_cursor == i+1, "diagnostic error repeated a field");
        }
        require(!sheng_charge_auth_next(&a, 0, request) && a.state == ChargeDone && !a.diagnostic_valid &&
                a.errors == ChargeDiagnosticCount && !a.writes && !a.mark_confirmed, "unbounded diagnostic sweep");

        sheng_charge_auth_reconnect(&a, 1);
        sheng_charge_auth_observe(&a, 1, 8, 1);
        a.state = ChargeReverse;
        a.adapter_verified = 1;
        require(sheng_charge_auth_next(&a, 1, request) == 32, "reverse was not scheduled");
        sheng_charge_auth_timeout(&a, 2001);
        require(!a.adapter_verified && !a.mark_confirmed && a.state == ChargeDiagnostics && a.result != 0,
                "reverse timeout retained successful authentication");
    }
}
static void sharkywoa_parity(void) {
    ShengChargeAuth a;
    const ShengChargeCrypto crypto = {random_bytes, hmac};
    uint8_t request[52], reply[52];

    /* 1. Already PD_VERIFIED=1 && FASTCHGMODE=1 skips PDO2/HostRole/VDM completely. */
    {
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        uint64_t now = 0;
        unsigned saw_pdo2 = 0, saw_vdm = 0, saw_pd_ver = 0, saw_fastchg = 0;
        for (unsigned g = 0; g < 100 && a.state != ChargeDone; ++g) {
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (a.state == ChargeCheckPdVerified && prop == 0x18 && op == 0x50) saw_pd_ver = 1;
            if (a.state == ChargeCheckFastchg && prop == 0x2b && op == 0x50) saw_fastchg = 1;
            if (a.state == ChargeAdapterCheck && prop == 0x19 && op == 0x50) saw_pdo2 = 1;
            if (op == 0x51 && prop >= 0x0d && prop <= 0x11) saw_vdm = 1;
            memset(reply, 0, sizeof reply);
            store(reply, 32778); store(reply + 4, 1); store(reply + 8, op); store(reply + 12, prop);
            if (op == 0x50 && (prop == 3 || prop == 0xa5 || prop == 0x18 || prop == 0x2b)) store(reply + 16, 1);
            require(sheng_charge_auth_receive(&a, reply, 24, now), "already-verified reply rejected");
        }
        require(saw_pd_ver && saw_fastchg && !saw_pdo2 && !saw_vdm && a.adapter_verified == 1 && a.state == ChargeDone,
                "PD_VERIFIED=1 && FASTCHGMODE=1 did not skip VDM");
    }

    /* 2. PD_VERIFIED=1 && FASTCHGMODE=0 falls through to PDO2. */
    {
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        uint64_t now = 0;
        unsigned saw_pdo2 = 0;
        for (unsigned g = 0; g < 20 && !saw_pdo2; ++g) {
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (a.state == ChargeAdapterCheck && prop == 0x19 && op == 0x50) {saw_pdo2 = 1; break;}
            memset(reply, 0, sizeof reply);
            store(reply, 32778); store(reply + 4, 1); store(reply + 8, op); store(reply + 12, prop);
            if (op == 0x50 && (prop == 3 || prop == 0xa5 || prop == 0x18)) store(reply + 16, 1);
            sheng_charge_auth_receive(&a, reply, 24, now);
        }
        require(saw_pdo2, "PD_VERIFIED=1 && FASTCHGMODE=0 did not proceed to PDO2");
    }

    /* 3. HostRole timeout (3000 ms) and host_ready < 0 both fall back to SVID (0x17); -16 aborts cleanly. */
    for (int mode = 0; mode < 3; ++mode) {
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        uint64_t now = 0;
        unsigned saw_svid = 0;
        uint64_t host_entered = 0;
        for (unsigned g = 0; g < 120 && a.state != ChargeDone && a.state != ChargeFailed && !saw_svid; ++g) {
            if (a.state == ChargeHostRole) {
                if (!host_entered) host_entered = now;
                if (mode == 0) a.host_ready = 0;          /* timeout after 3000 ms */
                else if (mode == 1) a.host_ready = -95;   /* SET_UOR error -> fallback */
                else a.host_ready = -16;                  /* DP Alt-Mode guard -> abort */
            }
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (prop == 0x17 && op == 0x50 && a.state == ChargeAdapterCheck) {saw_svid = 1; break;}
            memset(reply, 0, sizeof reply);
            store(reply, 32778); store(reply + 4, 1); store(reply + 8, op); store(reply + 12, prop);
            if (op == 0x50 && (prop == 3 || prop == 0xa5)) store(reply + 16, 1);
            else if (op == 0x50 && prop == 0x19) store(reply + 16, 0x2d12c);
            sheng_charge_auth_receive(&a, reply, 24, now);
        }
        if (mode == 0) {
            require(saw_svid && (now - host_entered) == 3000, "HostRole timeout did not fall back to SVID at 3000 ms");
        } else if (mode == 1) {
            require(saw_svid, "HostRole error (-95) did not fall back to SVID");
        } else {
            require(!saw_svid && a.state == ChargeFailed && a.result == -16, "DP Alt-Mode (-16) did not abort cleanly");
        }
    }

    /* 4. VDM5 waits 500 ms after VDM4, digest 0x11 waits 500 ms after VDM5, transient VdmState err keeps polling,
     *    and AdapterId retries 14 zeros and succeeds on the 15th read. */
    {
        struct firmware fw = {0};
        unsigned id_reads = 0, vdm_err_injected = 0;
        uint64_t vdm4_ok_at = 0, vdm5_sent_at = 0, vdm5_ok_at = 0, digest_sent_at = 0;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        uint64_t now = 0;
        for (unsigned g = 0; g < 300 && a.state != ChargeDone && a.state != ChargeFailed; ++g) {
            if (a.state == ChargeHostRole) a.host_ready = 1;
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (op == 0x51 && prop == 0x11) vdm5_sent_at = now;
            if (op == 0x50 && prop == 0x11) digest_sent_at = now;
            unsigned rn = answer(&fw, request, n, reply);
            if (a.state == ChargeVdmState && op == 0x50 && prop == 0x1a && a.vdm_command == 2 && !vdm_err_injected) {
                vdm_err_injected = 1;
                store(reply + 20, 5); /* transient error */
            } else if (a.state == ChargeAdapterId && op == 0x50 && prop == 0x16 && id_reads++ < 14) {
                store(reply + 16, 0);
            }
            require(sheng_charge_auth_receive(&a, reply, rn, now), "timing test reply rejected");
            if (op == 0x50 && prop == 0x1a && fw.vdm == 4 && !vdm4_ok_at) vdm4_ok_at = now;
            if (op == 0x50 && prop == 0x1a && fw.vdm == 5 && !vdm5_ok_at) vdm5_ok_at = now;
        }
        require(a.state == ChargeDone && a.adapter_verified == 1 && id_reads == 15,
                "AdapterId 15-try retry or transient VdmState poll failed");
        require(vdm4_ok_at && vdm5_sent_at - vdm4_ok_at == 500, "VDM5 did not wait 500 ms after VDM4");
        require(vdm5_ok_at && digest_sent_at - vdm5_ok_at == 500, "VDM digest (0x11) did not wait 500 ms after VDM5");
    }

    /* 5. Whole-MiPPS retry (3 attempts x 1000 ms) on HMAC mismatch: succeeds on 2nd attempt, gives up after 3rd. */
    {
        struct firmware flaky = {.corrupt = 1};
        unsigned pd_marks = 0;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        uint64_t now = 0;
        for (unsigned g = 0; g < 600 && a.state != ChargeDone && a.state != ChargeFailed; ++g) {
            if (a.state == ChargeHostRole) a.host_ready = 1;
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (op == 0x51 && prop == 0x18) {
                pd_marks++;
                if (pd_marks == 1) flaky.corrupt = 0; /* 2nd attempt succeeds */
            }
            unsigned rn = answer(&flaky, request, n, reply);
            sheng_charge_auth_receive(&a, reply, rn, now);
        }
        require(pd_marks == 2 && a.mipps_attempts == 1 && a.adapter_verified == 1 && a.state == ChargeDone,
                "Whole-MiPPS retry did not recover on 2nd attempt");

        struct firmware bad = {.corrupt = 1};
        pd_marks = 0;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        now = 0;
        for (unsigned g = 0; g < 900 && a.state != ChargeDone && a.state != ChargeFailed; ++g) {
            if (a.state == ChargeHostRole) a.host_ready = 1;
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (op == 0x51 && prop == 0x18) pd_marks++;
            unsigned rn = answer(&bad, request, n, reply);
            sheng_charge_auth_receive(&a, reply, rn, now);
        }
        require(pd_marks == 3 && a.mipps_attempts == 2 && !a.adapter_verified && a.state == ChargeFailed,
                "Whole-MiPPS retry did not stop cleanly after 3 attempts");
    }

    /* 6. FG1 fails 10 initial tries -> continues to FG2 + MiPPS -> schedules 1 late FG1 retry at +15000 ms. */
    {
        struct firmware f = {0};
        unsigned fg1_challenges = 0, allow_fg1 = 0;
        sheng_charge_auth_init(&a, &crypto);
        sheng_charge_auth_observe(&a, 1, 6, 0);
        uint64_t now = 0;
        for (unsigned g = 0; g < 400 && a.state != ChargeDone && a.state != ChargeFailed; ++g) {
            if (a.state == ChargeHostRole) a.host_ready = 1;
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            uint32_t op = word(request + 8), prop = word(request + (n == 24 ? 16 : 12));
            if (op == 0x51 && prop == 1 && request[48] == 0) fg1_challenges++;
            unsigned rn = answer(&f, request, n, reply);
            if (op == 0x50 && prop == 1 && request[48] == 0 && !allow_fg1) reply[16] ^= 1;
            sheng_charge_auth_receive(&a, reply, rn, now);
        }
        require(fg1_challenges == 10 && a.fg1_failed && !(a.gauge_verified & 1u) && (a.gauge_verified & 2u) &&
                a.adapter_verified == 1 && a.fg1_late_due_ms != 0,
                "FG1 10-try failure did not continue to FG2/MiPPS and schedule late FG1 retry");
        require(sheng_charge_auth_wait_ms(&a, now) > 0, "wait_ms ignored pending late FG1 retry");
        /* Pull late retry forward by advancing past fg1_late_due_ms and allow FG1 to succeed. */
        allow_fg1 = 1;
        now = a.fg1_late_due_ms;
        for (unsigned g = 0; g < 100 && !(a.gauge_verified & 1u); ++g) {
            if (now < a.due_ms) now = a.due_ms;
            unsigned n = sheng_charge_auth_next(&a, now, request);
            if (!n) continue;
            unsigned rn = answer(&f, request, n, reply);
            sheng_charge_auth_receive(&a, reply, rn, now);
        }
        require(a.fg1_late_done && (a.gauge_verified & 3u) == 3u, "Late FG1 retry did not verify FG1");
    }
}
int main(void) {
    test_diagnostic_errors();
    delayed_svid_and_throttle();
    verify_rfc4231_vectors();
    struct firmware authentic={0}, mismatch={.corrupt=1}, standard_pps={.non_xiaomi=1};
    run(&authentic); run(&mismatch); run(&standard_pps);
    reconnect();
    test_hardened_mipps_cases();
    os1=1;
    struct firmware os1_ok={0}, os1_bad={.corrupt=1};
    run(&os1_ok); run(&os1_bad);
    delayed_svid_and_throttle();
    sharkywoa_parity();
    test_hardened_mipps_cases();
    printf("PASS charge authentication: %u checks (RFC 4231, Linux word order, HMAC, SVID/PDO2 wait, non-DRP fallback, VDM retry, PPS upgrade, SharkyWoA 1:1 parity)\n",
           g_checks);
    return 0;
}
