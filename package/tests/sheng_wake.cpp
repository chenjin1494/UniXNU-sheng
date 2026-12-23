// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../ShengWake.h"
#include <cassert>
#include <cstdio>

int main() {
    ShengPowerKey key;
    assert(!key.update(false, 0, 0));   // idle
    assert(!key.update(false, 1, 1));   // stale release
    assert(key.update(false, 2, 5));    // short pulse before worker
    assert(key.update(false, 0, 79));
    assert(!key.update(false, 0, 80));
    assert(key.update(true, 1, 150));
    assert(key.update(false, 1, 165));  // short physical press
    assert(key.update(true, 1, 169));   // contact bounce
    assert(!key.update(false, 1, 225));
    assert(key.update(true, 1, 400));
    assert(key.update(true, 0, 2400));  // held remains held
    assert(!key.update(false, 1, 2401));
    assert(!key.update(false, 3, 2410)); // no replay from ambiguous edges
    ShengWriteState a, b;
    a.finish(true, 2047, 2047, 0);
    b.finish(true, 2047, 2047, 0);
    assert(a.ready(0, 0) && b.ready(0, 0));
    a.finish(true, 0, 0, 0);
    for (unsigned i = 1; i <= 4; ++i) {
        b.finish(false, 0, 0, i * 30);
        assert(b.written == -1 && !b.ready(0, i * 30 - 1));
        assert(b.ready(0, i * 30) == (i <= 3));
        assert(!a.ready(0, i * 30));
    }
    assert(!b.ready(0, 100000));
    b.resetBudget();
    assert(b.ready(0, 100001));
    b.finish(false, 0, 1650, 100100);  // wake overtook the failed off write
    assert(b.ready(1650, 100002) && !b.retryAt);
    b.finish(true, 1650, 1650, 0);
    assert(!b.ready(1650, 100003) && b.written == 1650);
    puts("PASS sheng_wake host tests");
}
