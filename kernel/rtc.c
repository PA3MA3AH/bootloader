#include "rtc.h"
#include "interrupts.h"
#include "io.h"

static uint8_t reg(uint8_t index) {
    outb(0x70, index);
    io_wait();
    return inb(0x71);
}

static int sample(uint8_t data[7]) {
    const uint8_t ids[] = {9, 8, 7, 4, 2, 0, 0x0b};
    if (reg(0x0a) & 0x80) return 0;
    for (unsigned i = 0; i < 7; ++i) data[i] = reg(ids[i]);
    return !(reg(0x0a) & 0x80);
}

int rtc_read(rtc_time_t *out) {
    uint8_t a[7], b[7];
    if (!out) return 0;
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
        uint64_t flags = irq_save();
        int ok = sample(a) && sample(b);
        irq_restore(flags);
        if (!ok) continue;
        for (unsigned i = 0; i < 7; ++i) if (a[i] != b[i]) ok = 0;
        if (!ok) continue;
        int pm = a[3] & 0x80;
        a[3] &= 0x7f;
        if (!(a[6] & 4)) for (unsigned i = 0; i < 6; ++i) {
            if ((a[i] & 15) > 9 || a[i] > 0x99) return 0;
            a[i] = (a[i] >> 4) * 10 + (a[i] & 15);
        }
        if (!(a[6] & 2)) {
            if (!a[3] || a[3] > 12) return 0;
            a[3] = a[3] % 12 + (pm ? 12 : 0);
        }
        if (a[0] > 99 || !a[1] || a[1] > 12 || !a[2] || a[2] > 31 ||
            a[3] > 23 || a[4] > 59 || a[5] > 59) return 0;
        *out = (rtc_time_t){2000u + a[0], a[1], a[2], a[3], a[4], a[5]};
        return 1;
    }
    return 0;
}
