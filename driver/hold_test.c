/* Efficiency mode: a made-up ghost touch laid over real recorded fingers: hold_test <heatmap.bin> <seed> */
#include <stdio.h>
#include <stdlib.h>
#include "heatfilter.h"
#define MAP 26
#define W 68
#define H 46
static int fails;
#define CHECK(c) do { if (!(c)) { if (fails++ < 10) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static u8 fing[321][HEAT_LEN], flat[HEAT_LEN], out[HEAT_LEN], win[HEAT_LEN]; static u32 s;
static u32 rnd(void) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static const ZONE z = { 1, 3620, 0, 3908, 189 };      /* the patch in use: columns 8-9, row 0 */
static HOLD h; static LAYOUT m;
static int leak = 14;
static void put(int x, int y, int d) { int v; if (x < 0 || y < 0 || x >= W || y >= H) return; v = out[MAP + y * W + x] - d; out[MAP + y * W + x] = (u8)(v < 0 ? 0 : v > 255 ? 255 : v); }
/* one image: ghost (steady, leaking a little around the patch), finger k moved by dx,dy at pct % strength (k < 0: none) */
static int feed(int ghost, int k, int dx, int dy, int pct)
{
    static u32 clock; int i, r, held;
    memcpy(out, flat, HEAT_LEN); clock += 100; memcpy(out + 1, &clock, 2); memcpy(out + 3165 + 2, &clock, 2); memcpy(out + 3289, &clock, 2);
    memcpy(out + 3189, fing[clock / 100 % 321] + 3189, 68);                                        /* the flags as they really flicker */
    if (k >= 0) for (i = 0; i < W * H; i++) { int d = 180 - fing[k][MAP + i]; if (d) put(i % W + dx, i / W + dy, d * pct / 100); }
    if (ghost) { put(9, 0, 90 + (int)(rnd() % 5)); put(8, 0, 45); put(10, 0, leak + (int)(rnd() % 2)); put(9, 1, leak); put(8, 1, 5); put(7, 0, 4); }
    r = BlankZone(&z, out, HEAT_LEN, &m); held = HoldBack(&h, out, r, &m);
    if (held) { for (i = 0; i < W * H; i++) CHECK(abs(out[MAP + i] - win[MAP + i]) <= HOLD_STEP && abs(out[MAP + i] - m.idle) <= HOLD_LOW); CHECK(ghost); CHECK(!memcmp(out + 3173, win + 3173, 3289 - 3173)); } else memcpy(win, out, HEAT_LEN);
    return held;
}
int main(int argc, char **argv)
{
    int hdr[3], n = 0, i, j, held = 0, total = 0, taps = 0, light = 0; FILE *in = fopen(argv[1], "rb"); static u8 f[HEAT_LEN];
    if (argc < 3 || !in) return 1;
    s = (u32)atoi(argv[2]) * 2654435761u + 1;
    while (fread(hdr, 4, 3, in) == 3 && fread(f, 1, hdr[2], in) == (size_t)hdr[2]) if (f[0] == HEAT_ID) { if (hdr[0] == 2 && n < 321) memcpy(fing[n++], f, HEAT_LEN); if (hdr[0] == 0) memcpy(flat, f, HEAT_LEN); }
    for (i = 0; i < W * H; i++) flat[MAP + i] = 180;
    HoldReset(&h);
    for (i = 0; i < 2000; i++) CHECK(!feed(0, -1, 0, 0, 0));                                       /* no ghost: never held */
    for (i = 0; i < 2000; i++) CHECK(!feed(0, i % n, 20, 15, 100));                                /* finger, no ghost: never held */
    HoldReset(&h); for (i = 0; i <= HOLD_AFTER; i++) CHECK(!feed(1, -1, 0, 0, 0)); for (j = 0, i = 0; i < 60; i++) j += feed(1, -1, 0, 0, 0); CHECK(j > 20);       /* starts after a second */
    for (i = 0, j = 0; i < 5000; i++) { int x = feed(1, -1, 0, 0, 0); held += x; total++; j = x ? j + 1 : 0; CHECK(j < HOLD_AFTER); }
    printf("ghost alone: %d of %d images held back\n", held, total);
    leak = 40; HoldReset(&h); for (i = 0; i < 1000; i++) CHECK(!feed(1, -1, 0, 0, 0)); leak = 14;  /* something finger-like left over: never held */
    for (n = 321, i = 0; i < 1000; i++) {                                                          /* taps and holds */
        int len = 1 + (int)(rnd() % (i % 10 ? 25 : 400)), pct = 20 + (int)(rnd() % 81), dx = 4 + (int)(rnd() % 50), dy = 4 + (int)(rnd() % 38), k = (int)(rnd() % 321), quiet = (int)(rnd() % 260), peak = 0, first = 0;
        for (j = 0; j < quiet; j++) feed(1, -1, 0, 0, 0);
        for (j = 0; j < len; j++) { int x = feed(1, (k + j) % 321, dx, dy, pct); if (j == 0) first = x; peak = (int)h.rest; if (peak > HOLD_LOW) CHECK(!x); }
        CHECK(!first);                                              /* the first image of a tap always gets through, however light */
        for (j = 0; j < HOLD_AFTER; j++) CHECK(!feed(1, -1, 0, 0, 0));                             /* and a full second after it lifts */
        taps++; light += peak <= HOLD_LOW;
    }
    printf("%d taps (%d very light): none lost, a full second passed on after each\n", taps, light);
    for (i = 0; i < 400; i++) feed(1, -1, 0, 0, 0);
    for (j = 0; j < 40; j++) { int x; memcpy(f, flat, HEAT_LEN); flat[j < 16 ? 3261 + j % 4 + j / 8 * 8 : 3277 + j % 8] ^= 1; x = feed(1, -1, 0, 0, 0); CHECK(!x); for (i = 0; i < HOLD_AFTER; i++) CHECK(!feed(1, -1, 0, 0, 0)); for (i = 0; i < 300; i++) feed(1, -1, 0, 0, 0); }  /* other data changes (pen, buttons): passed on */
    { int x = 0; for (i = 0; i < 400; i++) feed(1, -1, 0, 0, 0); for (i = 1; i <= 60; i++) { memcpy(f, flat, HEAT_LEN); flat[MAP + 30 * W + 30] = (u8)(180 - i / 3); x += !feed(1, -1, 0, 0, 0); } flat[MAP + 30 * W + 30] = 180; CHECK(x >= 5); }   /* slow creep is noticed */
    for (i = 0; i < 100000; i++) {                                                                 /* damaged reports in exact-size memory */
        u8 *b = malloc(HEAT_LEN); int r; memcpy(b, fing[rnd() % 321], HEAT_LEN);
        for (j = (int)(rnd() % 8); j > 0; j--) { u32 at = rnd() % 180; if (at >= 40) at += 3150 - 40; b[at] = (u8)((rnd() & 3) ? rnd() : 0); }
        b[0] = HEAT_ID; r = BlankZone(&z, b, HEAT_LEN, &m); HoldBack(&h, b, r, &m); free(b); }
    printf("%s\n", fails ? "FAILED" : "all passed"); return fails != 0;
}
