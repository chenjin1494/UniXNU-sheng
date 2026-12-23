/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SHENG_CHARGE_ABI_H
#define SHENG_CHARGE_ABI_H
#include <stdint.h>
enum { ShengAbiUnknown = 0, ShengAbiOS1 = 1, ShengAbi734 = 2 };
/* The Linux sysfs bridge uses canonical 7.3.4 IDs internally. GLINK uses
 * actual firmware IDs for both requests and response matching. */
static inline uint32_t sheng_xm_property(unsigned abi, uint32_t id)
{
    if (abi != ShengAbiOS1) return id;
    if (id >= 0x0d && id <= 0x1e) return id - 4;
    switch (id) {
    case 0x20: return 0x1c;
    case 0x23: return 0x1f;
    case 0x2a: return 0x26;
    case 0x2b: return 0x27;
    case 0x31: return 0x2b;
    case 0x32: return 0x2c;
    case 0x33: return 0x2d;
    case 0x8a: return 0x86;
    case 0x8b: return 0x87;
    case 0x8f: return 0x8b;
    case 0xa5: return 0x9d;
    case 0xa6: return 0x9e;
    case 0xa7: return 0x9f;
    case 0xe4: return 0xdc;
    default: return id;
    }
}
#endif
