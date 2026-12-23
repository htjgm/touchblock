/* Runs heatfilter.h over the real recording: heat_test <heatmap.bin> */
#include <stdio.h>
#include <stdlib.h>
#include "heatfilter.h"
#define MAP 26
#define W 68
#define H 46

static int fails;
static LAYOUT lay;
#define CHECK(c) do { if (!(c)) { if (fails++ < 10) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(int argc, char **argv)
{
    static u8 f[HEAT_LEN], g[HEAT_LEN], keep[HEAT_LEN];
    const ZONE on = { 1, 2600, 0, 4900, 1100 }, off = { 0, 2600, 0, 4900, 1100 }, quarter = { 1, 13700, 9200, 99999, 99999 }, all = { 1, 0, 0, 99999, 99999 }, over = { 1, 13400, 9200, 99999, 99999 };
    int hdr[3], frames = 0, hits[4] = { 0 }, seen[4] = { 0 }, left = 0, i, k; u32 s = 1;
    FILE *in = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!in) { puts("no recording"); return 1; }

    while (fread(hdr, 4, 3, in) == 3 && hdr[2] == HEAT_LEN && fread(f, 1, HEAT_LEN, in) == HEAT_LEN) {
        int res;
        frames++;
        memcpy(g, f, HEAT_LEN); CHECK(BlankZone(&off, g, HEAT_LEN, &lay) == 0 && !memcmp(f, g, HEAT_LEN));
        res = BlankZone(&on, g, HEAT_LEN, &lay);
        if (f[0] != HEAT_ID) { CHECK(res == 0 && !memcmp(f, g, HEAT_LEN)); continue; }
        CHECK(res >= 1); seen[hdr[0]]++; hits[hdr[0]] += res == 2;
        for (i = 0; i < HEAT_LEN; i++) {
            int c = i - MAP, x = c % W, y = c / W, inside = c >= 0 && c < W * H && x >= 6 && x <= 12 && y <= 2;
            if (inside) CHECK(g[i] >= 180 && g[i] <= 181); else CHECK(g[i] == f[i]);
        }
        if (hdr[0] == 2) for (i = 0; i < W * H; i++) if (abs((int)g[MAP + i] - 180) > left) left = abs((int)g[MAP + i] - 180);
        /* a quarter of the panel is the most that is ever blanked (34 x 23 cells = 782 of 3128) */
        memcpy(g, f, HEAT_LEN); CHECK(BlankZone(&all, g, HEAT_LEN, &lay) == 0 && !memcmp(f, g, HEAT_LEN));
        memcpy(g, f, HEAT_LEN); CHECK(BlankZone(&over, g, HEAT_LEN, &lay) == 0 && !memcmp(f, g, HEAT_LEN));
        memcpy(g, f, HEAT_LEN); CHECK(BlankZone(&quarter, g, HEAT_LEN, &lay) >= 1);
        for (i = 0; i < W * H; i++) CHECK(i % W >= 34 && i / W >= 23 ? g[MAP + i] == g[MAP + W * H - 1] : g[MAP + i] == f[MAP + i]);
        memcpy(keep, f, HEAT_LEN);
    }
    printf("frames %d; touch removed in phases: %d/%d %d/%d %d/%d %d/%d\n", frames, hits[0], seen[0], hits[1], seen[1], hits[2], seen[2], hits[3], seen[3]);
    printf("strongest trace of the finger left in phase 2: %d (a touch is 50 or more)\n", left);
    CHECK(frames == 884 && hits[2] == seen[2] && !hits[0] && !hits[1] && !hits[3]);

    /* damaged frames: never write outside the buffer (guard bytes) */
    { u8 *b = malloc(HEAT_LEN + 64); memset(b + HEAT_LEN, 0x5A, 64);
      for (k = 0; k < 300000; k++) {
        memcpy(b, keep, 64); memcpy(b + 3150, keep + 3150, 200);
        for (i = 0; i < 4; i++) { u32 at; s = s * 1103515245u + 12345u; at = (s >> 16) % 80; if (at >= 40) at += 3150 - 40; s = s * 1103515245u + 12345u; b[at] = (u8)(s >> 16); }
        b[0] = HEAT_ID; BlankZone(k & 1 ? &quarter : &all, b, HEAT_LEN, &lay);
        for (i = 0; i < 64; i++) if (b[HEAT_LEN + i] != 0x5A) { CHECK(!"overrun"); break; }
      } }
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
