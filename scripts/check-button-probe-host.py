#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host test for ButtonProbe sink seqlock ownership, bounded IRQ SPMI writes, and pressed() read-failure preservation."""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = (ROOT / "package" / "ButtonProbe.cpp").read_text()
CORE_H = ROOT / "package" / "BootResetCore.h"

# Extract the real helpers directly from ButtonProbe.cpp so host tests verify live source.
def grab_block(start_marker: str, end_marker: str) -> str:
    s = SRC.index(start_marker)
    e = SRC.index(end_marker, s)
    return SRC[s:e]

helpers = grab_block("inline void cpuRelax()", "// Primary interrupt context:")
# Keep only storeSink, loadSink, kIrqSpmiPolls, br_write8_bounded, flushDeferredClears.
cut = helpers.find("bool mapWindow(")
if cut != -1:
    helpers = helpers[:cut]
pressed_fn = grab_block("uint32_t pressed(", "bool setup()")

for required in (
    "br_write8_bounded(gChn.va, apid, kLatchedClr, (uint8_t)status, kIrqSpmiPolls)",
    "__atomic_fetch_or(&gDeferredClrPon, status & 0xffu, __ATOMIC_RELEASE)",
    "__atomic_fetch_or(&gDeferredClrGpio, status & 0xffu, __ATOMIC_RELEASE)",
    "flushDeferredClears();",
    "uint32_t mask = pressed(last);",
    'extern "C" void native_buttons_clear_sink(void *context)',
    "storeSink(nullptr, context, true);",
    "if (loadSink(sink, sinkContext)) sink(sinkContext, 0);",
):
    if required not in SRC:
        raise SystemExit(f"FAIL: ButtonProbe.cpp missing {required!r}")

harness = f"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
extern "C" {{
#include "{CORE_H}"
}}

volatile int32_t native_buttons_stats[10];
static constexpr uint8_t kPowerBit = 1u << 7, kResinBit = 1u << 6, kGpioBit = 1u << 0;
static constexpr uint8_t kRtSts = 0x10, kLatchedClr = 0x14;
static constexpr uint32_t kReportPower = 1u << 1, kReportVolumeUp = 1u << 2, kReportVolumeDown = 1u << 3;

struct Window {{ volatile uint32_t *va; }};
static uint32_t gObsMem[0x10000 / 4];
static uint32_t gChnMem[0x4000 / 4];
static Window gObs = {{ gObsMem }}, gChn = {{ gChnMem }};
static br_arbiter gArb = {{ nullptr, nullptr, 0 }};
static int gPon = 1, gGpio = 2;

volatile uint32_t gSinkSeq;
void (*volatile gSink)(void *, uint32_t);
void *volatile gSinkContext;
volatile uint32_t gDeferredClrPon, gDeferredClrGpio;

{helpers}
{pressed_fn}

static int gTagA = 0x1111, gTagB = 0x2222;
static void sinkA(void *ctx, uint32_t) {{ assert(ctx == &gTagA); }}
static void sinkB(void *ctx, uint32_t) {{ assert(ctx == &gTagB); }}

int main() {{
    // 1. Seqlock store/load + ownership-checked clear.
    void (*fn)(void *, uint32_t) = nullptr;
    void *ctx = nullptr;
    assert(!loadSink(fn, ctx));
    storeSink(sinkA, &gTagA, false);
    assert(loadSink(fn, ctx) && fn == sinkA && ctx == &gTagA);
    // Non-owner clear must NOT clear sinkA.
    storeSink(nullptr, &gTagB, true);
    assert(loadSink(fn, ctx) && fn == sinkA && ctx == &gTagA);
    // Owner clear clears cleanly.
    storeSink(nullptr, &gTagA, true);
    assert(!loadSink(fn, ctx));

    // 2. Concurrent seqlock stress: sink/context pair must never tear.
    std::atomic<bool> stop{{false}};
    std::thread writer([&]() {{
        for (int i = 0; i < 20000; ++i) {{
            if (i & 1) storeSink(sinkA, &gTagA, false);
            else storeSink(sinkB, &gTagB, false);
        }}
        stop.store(true, std::memory_order_release);
    }});
    while (!stop.load(std::memory_order_acquire)) {{
        void (*f)(void *, uint32_t) = nullptr;
        void *c = nullptr;
        if (loadSink(f, c)) {{
            assert((f == sinkA && c == &gTagA) || (f == sinkB && c == &gTagB));
            f(c, 0);
        }}
    }}
    writer.join();

    // 3. Bounded SPMI write returns timeout (1) instead of spinning BR_POLLS when DONE never rises.
    static_assert(kIrqSpmiPolls == 256u, "IRQ SPMI polling must stay tightly bounded");
    std::memset(gChnMem, 0, sizeof(gChnMem));
    assert(br_write8_bounded(gChn.va, gPon, kLatchedClr, 0x80, kIrqSpmiPolls) == 1);
    assert(gChnMem[(BR_CHNL_APID_STRIDE * gPon + BR_WDATA0) / 4] == 0x80);

    // 4. Successful bounded write and deferred clear retry.
    gChnMem[(BR_CHNL_APID_STRIDE * gPon + BR_STATUS) / 4] = BR_STATUS_DONE;
    assert(br_write8_bounded(gChn.va, gPon, kLatchedClr, 0x40, 16) == 0);
    gChnMem[(BR_CHNL_APID_STRIDE * gPon + BR_STATUS) / 4] = BR_STATUS_DONE | 2u; // error bit
    assert(br_write8_bounded(gChn.va, gPon, kLatchedClr, 0x40, 16) == 2);
    gDeferredClrPon = 0x80u;
    gChnMem[(BR_CHNL_APID_STRIDE * gPon + BR_STATUS) / 4] = BR_STATUS_DONE;
    flushDeferredClears();
    assert(gDeferredClrPon == 0u);
    gDeferredClrPon = 0x40u;
    gChnMem[(BR_CHNL_APID_STRIDE * gPon + BR_STATUS) / 4] = BR_STATUS_DONE | 2u;
    flushDeferredClears();
    assert(gDeferredClrPon == 0x40u); // retained for retry on error

    // 5. pressed(prevMask) preserves previous state on SPMI read failure instead of reporting release.
    std::memset(gObsMem, 0, sizeof(gObsMem));
    // Status=0 -> timeout -> both PON and GPIO fail, previous held mask must survive.
    assert(pressed(kReportPower | kReportVolumeUp) == (kReportPower | kReportVolumeUp));
    // Status=DONE with power bit cleared, GPIO still failing -> power releases, vol+ preserved.
    gObsMem[(BR_OBS_APID_STRIDE * gPon + BR_STATUS) / 4] = BR_STATUS_DONE;
    gObsMem[(BR_OBS_APID_STRIDE * gPon + BR_RDATA0) / 4] = 0u;
    assert(pressed(kReportPower | kReportVolumeUp) == kReportVolumeUp);
    // GPIO reports active low pressed (0) -> vol+ stays on; PON reports resin (bit 6) -> vol-.
    gObsMem[(BR_OBS_APID_STRIDE * gPon + BR_RDATA0) / 4] = kResinBit;
    gObsMem[(BR_OBS_APID_STRIDE * gGpio + BR_STATUS) / 4] = BR_STATUS_DONE;
    gObsMem[(BR_OBS_APID_STRIDE * gGpio + BR_RDATA0) / 4] = 0u;
    assert(pressed(0u) == (kReportVolumeDown | kReportVolumeUp));

    std::puts("PASS: ButtonProbe seqlock, ownership clear, bounded IRQ SPMI write, deferred clear, and read-fail hold");
    return 0;
}}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = pathlib.Path(tmp) / "test_button_probe.cpp"
    exe = pathlib.Path(tmp) / "test_button_probe"
    cpp.write_text(harness)
    subprocess.run(
        ["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-pthread", str(cpp), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)
