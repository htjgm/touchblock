/* Blanks a rectangle in the Surface Pro 8 touch heat map. No OS dependencies, tested by heat_test.c.
 *
 * Report 0x0B, 7488 bytes, as recorded from the device:
 *   [0] report id, [1..2] scan time, then nested frames { u32 size, u8, u8 type, u8 } (size includes the 7 byte header)
 *   type 0x00: container   type 0x01: heat map = 5 bytes, u32 cell count, then one byte per cell (idle = 180, touch = lower)
 *   type 0xFF: list of { u8 id, u8 flags, u16 length, data }, where id 0x03 = u8 rows, u8 columns, ...
 * Anything that does not match exactly is passed through untouched. So is everything when the area is larger than
 * a quarter of the panel: no setting can make the whole screen ignore touch.
 */
#pragma once
#include <string.h>

typedef unsigned char u8;
typedef unsigned int  u32;

#define HEAT_ID     0x0B
#define HEAT_LEN    7488
#define PANEL_X     27388   /* settings use the same units as Windows' touch reports */
#define PANEL_Y     18258

typedef struct { u32 enabled, x0, y0, x1, y1; } ZONE;
typedef struct { u32 map, cells, end; u8 idle; } LAYOUT;      /* where things are in the report just checked */

static u32 rd32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }

/* 0 = not a heat map we understand, 1 = blanked but nothing was there, 2 = a touch was removed */
static int BlankZone(const ZONE *z, u8 *r, u32 len, LAYOUT *out)
{
    u32 end, o, cells = 0, map = 0, rows = 0, cols = 0, c0, c1, r0, r1, x, y, i, best = 0;
    u32 hist[256];
    u8 idle = 0;
    int hit = 0;

    if (!z->enabled || z->x0 > z->x1 || z->y0 > z->y1 || len != HEAT_LEN || r[0] != HEAT_ID || r[8] != 0) return 0;
    end = rd32(r + 3);
    if (end < 14 || end > len - 3) return 0;
    end += 3;

    for (o = 10; o + 7 <= end; ) {
        u32 size = rd32(r + o), type = r[o + 5];
        if (size < 7 || size > end - o) return 0;
        if (type == 0x01 && size >= 16) {
            cells = rd32(r + o + 12);
            if (cells != size - 16) return 0;
            map = o + 16;
        } else if (type == 0xFF) {
            u32 q = o + 7, e = o + size;
            while (q + 4 <= e) {
                u32 n = r[q + 2] | (u32)r[q + 3] << 8;
                if (n > e - q - 4) return 0;
                if (r[q] == 0x03 && n >= 2) { rows = r[q + 4]; cols = r[q + 5]; }
                q += 4 + n;
            }
        }
        o += size;
    }
    if (!map || !rows || !cols || rows * cols != cells) return 0;

    c0 = z->x0 >= PANEL_X ? cols - 1 : z->x0 * cols / PANEL_X;
    c1 = z->x1 >= PANEL_X ? cols - 1 : z->x1 * cols / PANEL_X;
    r0 = z->y0 >= PANEL_Y ? rows - 1 : z->y0 * rows / PANEL_Y;
    r1 = z->y1 >= PANEL_Y ? rows - 1 : z->y1 * rows / PANEL_Y;

    if ((c1 - c0 + 1) * (r1 - r0 + 1) * 4 > cells) return 0;

    /* the most common value in this very frame is what "nobody is touching" looks like right now */
    memset(hist, 0, sizeof hist);
    for (i = 0; i < cells; i++) hist[r[map + i]]++;
    for (i = 0; i < 256; i++) if (hist[i] > best) { best = hist[i]; idle = (u8)i; }

    for (y = r0; y <= r1; y++)
        for (x = c0; x <= c1; x++) {
            u8 *c = r + map + y * cols + x;
            int d = (int)*c - idle;
            if (d > 8 || d < -8) hit = 1;
            *c = idle;
        }
    out->map = map; out->cells = cells; out->end = end; out->idle = idle;
    return 1 + hit;
}

/* Efficiency mode: decides whether a report may be held back because it tells Windows nothing new.
 *
 * Held back only when all of this is true, for HOLD_AFTER reports in a row (about 1 second):
 *   - a touch was just removed from the blocked area (without a ghost touch nothing is ever held back)
 *   - nothing else in the picture could be a finger: every cell is within HOLD_LOW of idle (fingers measured 50 or more)
 *   - nothing changed since the last report Windows got: cells within HOLD_STEP, everything else exactly equal
 * The first report that breaks any of these is passed on itself, so a tap is never delayed, and the count starts again,
 * so Windows always gets a full second of reports after a finger lifts. One report in HOLD_AFTER is passed on anyway.
 * Exception: item 0x04 is 16 on/off flags that flicker at random every 20 reports or so, with a steady finger too. A report
 * in which they changed is passed on, but the count goes on, or it would never get anywhere.
 */
#define HOLD_AFTER 100
#define HOLD_LOW   24
#define HOLD_STEP  3

typedef struct {
    u32 calm, run, have;        /* calm reports in a row, held back since the last one passed on, last[] is valid */
    u32 rest, step, other;      /* for tuning: strongest cell outside the area, largest change, other bytes changed (2 = only the flags) */
    u8 last[HEAT_LEN];
} HOLD;

static void HoldReset(HOLD *h) { h->calm = h->run = h->have = 0; }

/* r has been through BlankZone, which returned removed. 1 = hold it back. */
static int HoldBack(HOLD *h, const u8 *r, int removed, const LAYOUT *m)
{
    u32 i, o, rest = 0, step = 0, other = 0, flags = 0;
    if (removed != 2) { HoldReset(h); return 0; }
    for (i = m->map; i < m->map + m->cells; i++) {
        int d = (int)r[i] - m->idle, e = (int)r[i] - h->last[i];
        if (d < 0) d = -d;
        if (e < 0) e = -e;
        if ((u32)d > rest) rest = (u32)d;
        if ((u32)e > step) step = (u32)e;
    }
    /* everything around the picture, except the scan time and the two time stamp items (ids 0x00 and 0xFF) */
    if (r[0] != h->last[0] || memcmp(r + 3, h->last + 3, m->map - 3)) other = 1;
    for (o = m->map + m->cells; !other && o + 7 <= m->end; ) {
        u32 size = rd32(r + o), q = o + 7;                      /* sizes were checked by BlankZone */
        if (memcmp(r + o, h->last + o, 7)) { other = 1; break; }
        if (r[o + 5] == 0xFF)
            while (q + 4 <= o + size) {
                u32 n = r[q + 2] | (u32)r[q + 3] << 8;
                if (memcmp(r + q, h->last + q, 4)) { other = 1; break; }
                if (r[q] != 0x00 && r[q] != 0xFF && memcmp(r + q + 4, h->last + q + 4, n)) {
                    if (r[q] != 0x04) { other = 1; break; }
                    flags = 1;
                }
                q += 4 + n;
            }
        else if (memcmp(r + o, h->last + o, size)) other = 1;
        o += size;
    }
    h->rest = rest; h->step = h->have ? step : 0; h->other = !h->have ? 0 : other ? 1 : flags * 2;

    if (h->have && rest <= HOLD_LOW && step <= HOLD_STEP && !other) h->calm++; else h->calm = 0;
    if (h->calm > HOLD_AFTER && !flags && h->run + 1 < HOLD_AFTER) { h->run++; return 1; }
    h->run = 0; h->have = 1;
    memcpy(h->last, r, HEAT_LEN);
    return 0;
}
