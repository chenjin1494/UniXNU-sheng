// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// The PMIC reports digital edges, not force. Preserve a short, complete
// physical pulse even if the worker first runs after the release.
struct ShengPowerKey {
    uint64_t began = 0;
    bool down = false;
    bool update(bool high, uint32_t edges, uint64_t ms) {
        if (!down && (high || edges == 2)) {
            began = ms;
            down = true;
        } else if (down && !high && ms - began >= 75) {
            down = false;
        }
        return down;
    }
};

// On home-button-type=2 iPadOS, SpringBoard routes Power+Volume long-press
// to Slide-to-Power-Off while a solo Power hold triggers Siri or is ignored.
// Synthesize VolumeUp once Power alone has been held continuously past
// `thresholdMs`, without disturbing short presses or physical combos.
struct ShengPowerLongPressChord {
    uint64_t soloBegan = 0;
    bool tracking = false;
    bool chordActive = false;
    uint32_t update(uint32_t mask, uint32_t powerBit, uint32_t volUpBit, uint32_t volDownBit,
                    uint64_t ms, uint64_t thresholdMs, bool enabled) {
        if (!enabled) {
            tracking = false;
            chordActive = false;
            return mask;
        }
        const bool powerDown = (mask & powerBit) != 0;
        const bool physVolDown = (mask & (volUpBit | volDownBit)) != 0;
        if (!powerDown) {
            tracking = false;
            chordActive = false;
            return mask;
        }
        if (chordActive) return mask | volUpBit;
        if (physVolDown) {
            tracking = false;
            return mask;
        }
        if (!tracking) {
            soloBegan = ms;
            tracking = true;
            return mask;
        }
        if (ms - soloBegan >= thresholdMs) {
            chordActive = true;
            return mask | volUpBit;
        }
        return mask;
    }
};

// Only a completed write sequence establishes a known hardware level.
struct ShengWriteState {
    int32_t written = -1;
    unsigned failures = 0;
    uint64_t retryAt = 0;
    void resetBudget() { failures = 0; retryAt = 0; }
    void finish(bool ok, uint32_t sent, uint32_t goal, uint64_t deadline) {
        written = ok ? (int32_t)sent : -1;
        if (ok || sent != goal) { resetBudget(); return; }
        retryAt = ++failures <= 3 ? deadline : 0;
    }
    bool ready(uint32_t goal, uint64_t now) const {
        return written != (int32_t)goal && failures <= 3 && now >= retryAt;
    }
};
