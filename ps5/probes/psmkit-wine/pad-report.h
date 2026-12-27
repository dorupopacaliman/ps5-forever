/* A DualSense USB input report (64 bytes, report 1) with nothing pressed, for
 * a pad that can no longer be read. */
#ifndef PW_PAD_REPORT_H
#define PW_PAD_REPORT_H

#include <stdint.h>
#include <string.h>

/* Releases everything in the last report. The packet number goes on, and the
 * sensor clock stands still: SDL takes a step back for a counter wrap. */
static inline void pw_pad_report_release(uint8_t report[64])
{
    uint32_t packet, clock;
    memcpy(&packet, report + 12, sizeof(packet));
    memcpy(&clock, report + 28, sizeof(clock));
    packet++;
    memset(report, 0, 64);
    report[0] = 1;
    memset(report + 1, 128, 4);
    report[7] = packet;
    report[8] = 8;
    memcpy(report + 12, &packet, sizeof(packet));
    memcpy(report + 28, &clock, sizeof(clock));
    report[33] = report[37] = 128;
}

#endif
