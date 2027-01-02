/* roommap.h: a room's chart, drawn from the floor the game has in memory (fieldmap.c, for whoever has no charts on the card; the way of
 * tools/n3ds/minimap/make.py and draw.c, which made the owner's): four blues by height, a pale outline, thin lines where the floor steps, a straight red bar
 * from wall to wall in each doorway and what lies behind it fading away.  Worked out on points half a pixel wide, a bit each, so that it fits in what is free
 * between two rooms: the rows of bits, the pieces of floor and the runs below are the caller's memory, the heights lie where the near view comes to be.
 * No system calls: tools/n3ds/minimap/roommap_test.c draws all rooms of a disc with it on a computer. */
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { RM_W = 320, RM_H = 147, RM_FW = 2 * RM_W, RM_FH = 2 * RM_H, RM_WORDS = RM_FW / 32, RM_RUNS = 5200, RM_DOORS = 48, RM_EVENTS = 400 };
typedef uint32_t RmBits[RM_FH][RM_WORDS];
typedef struct { int16_t p[4][3]; uint8_t n; } RmPiece; /* x, y, z; 3 or 4 corners; in units of RmWork's k (some rooms reach further than 16 bits) */
typedef struct { uint16_t y, x0, x1, up; uint32_t size; } RmRun; /* x1 inclusive; up: another run of the same patch, itself at the root, whose size is the patch's */
typedef struct { float x0, y0, x1, y1; uint8_t pad; } RmDoor;
typedef struct {
    RmBits m, beyond, step, a, b; /* a, b: what is being worked out; at the end the floor without its outline, for the near view and for the whole room */
    RmRun *run, *run2; /* RM_RUNS each, the caller's (not needed any more when OUT is written: they may lie there) */
    uint16_t row[RM_FH + 1], row2[RM_FH + 1];
    RmDoor door[RM_DOORS];
    int nrun, nrun2, ndoor;
    float ox, oy, f;  /* x = ox + X f, y = oy - Z f, in the chart's own pixels (row 0 its first) */
    float k;          /* how many of the game's units one of the pieces' is: roommap_unit */
    float lo, unit;   /* a height's step: y = lo + (v - 1) unit */
} RmWork;

static inline float roommap_unit(float most) { float k = 1; while (most / k > 32000) k *= 2; return k; } /* most: the largest coordinate, without its sign */
static inline int rm_get(const RmBits b, int x, int y) { return b[y][x >> 5] >> (x & 31) & 1; }
static inline void rm_put(RmBits b, int x, int y) { b[y][x >> 5] |= 1u << (x & 31); }
static void rm_span(uint32_t *r, int x0, int x1) { for (; x0 <= x1 && (x0 & 31); x0++) r[x0 >> 5] |= 1u << (x0 & 31); for (; x0 + 31 <= x1; x0 += 32) r[x0 >> 5] = ~0u; for (; x0 <= x1; x0++) r[x0 >> 5] |= 1u << (x0 & 31); }
static void rm_wide(uint32_t *o, const uint32_t *r, int d) { /* each bit and the d beside it, added to o */
    for (int w = 0; w < RM_WORDS; w++) {
        const uint32_t l = w ? r[w - 1] : 0, c = r[w], n = w + 1 < RM_WORDS ? r[w + 1] : 0;
        uint32_t v = c;
        for (int k = 1; k <= d; k++) v |= c << k | l >> (32 - k) | c >> k | n << (32 - k);
        o[w] |= v;
    }
}
/* all within r points of a set one (off: of one that is not, which then are not) */
static void rm_grow(RmBits to, const RmBits from, float r, bool off) {
    const int q = (int)r;
    int d[8];
    for (int k = 0; k <= q; k++) d[k] = (int)sqrtf(r * r - (float)(k * k));
    for (int y = 0; y < RM_FH; y++) {
        uint32_t o[RM_WORDS] = { 0 }, t[RM_WORDS];
        for (int k = -q; k <= q; k++) {
            if (y + k < 0 || y + k >= RM_FH) { if (off) memset(o, 0xFF, sizeof o); continue; }
            if (!off) { rm_wide(o, from[y + k], d[k < 0 ? -k : k]); continue; }
            for (int w = 0; w < RM_WORDS; w++) t[w] = ~from[y + k][w];
            rm_wide(o, t, d[k < 0 ? -k : k]);
        }
        for (int w = 0; w < RM_WORDS; w++) to[y][w] = off ? ~o[w] : o[w];
    }
}
static void rm_close(RmWork *w, float g, float s) { rm_grow(w->a, w->m, g, false); rm_grow(w->m, w->a, s, true); }
static void rm_open(RmWork *w, float s, float g) { rm_grow(w->a, w->m, s, true); rm_grow(w->m, w->a, g, false); }
static void rm_smooth(RmWork *w) { /* more than half of the nine around it: no teeth.  32 points at a time, the nine added up in planes of bits */
    memcpy(w->a, w->m, sizeof w->a);
    for (int y = 1; y < RM_FH - 1; y++) for (int i = 0; i < RM_WORDS; i++) {
        uint32_t one = 0, two = 0, four = 0, eight = 0;
        for (int k = -1; k <= 1; k++) {
            const uint32_t *r = w->a[y + k], c = r[i], v[3] = { c, c << 1 | (i ? r[i - 1] >> 31 : 0), c >> 1 | (i + 1 < RM_WORDS ? r[i + 1] << 31 : 0) };
            for (int j = 0; j < 3; j++) { uint32_t a = one & v[j], b; one ^= v[j]; b = two & a; two ^= a; a = four & b; four ^= b; eight |= a; }
        }
        w->m[y][i] = eight | (four & (two | one)); /* 5 and more */
    }
}
/* ---- patches: the runs of each row, joined where they touch */
static int rm_root(RmRun *r, int i) { while (r[i].up != i) i = r[i].up = r[r[i].up].up; return i; }
static int rm_runs(const RmBits b, RmRun *r, uint16_t *row, bool inv) {
    int n = 0, was = 0;
    for (int y = 0; y < RM_FH; y++) {
        const int from = n;
        row[y] = (uint16_t)n;
        for (int x = 0; x < RM_FW;) {
            uint32_t v = (inv ? ~b[y][x >> 5] : b[y][x >> 5]) >> (x & 31);
            if (!v) { x = (x | 31) + 1; continue; }
            x += __builtin_ctz(v);
            const int x0 = x;
            while (x < RM_FW) { v = (inv ? b[y][x >> 5] : ~b[y][x >> 5]) >> (x & 31); if (!v) { x = (x | 31) + 1; continue; } x += __builtin_ctz(v); break; }
            if (x > RM_FW) x = RM_FW;
            if (n == RM_RUNS) { for (; y < RM_FH; y++) row[y + 1] = (uint16_t)n; return -1; }
            r[n].y = (uint16_t)y; r[n].x0 = (uint16_t)x0; r[n].x1 = (uint16_t)(x - 1); r[n].up = (uint16_t)n; r[n].size = (uint32_t)(x - x0);
            n++;
        }
        for (int i = from, j = was; i < n && j < from;) { /* (side by side only, as the other program has it) */
            if (r[i].x1 < r[j].x0) { i++; continue; }
            if (r[j].x1 < r[i].x0) { j++; continue; }
            { const int p = rm_root(r, i), q = rm_root(r, j); if (p != q) { const int t = p < q ? p : q, o = p < q ? q : p; r[o].up = (uint16_t)t; r[t].size += r[o].size; } }
            if (r[i].x1 < r[j].x1) i++; else j++;
        }
        was = from;
    }
    row[RM_FH] = (uint16_t)n;
    return n;
}
static int rm_at(const RmRun *r, const uint16_t *row, int x, int y) { for (int i = row[y]; i < row[y + 1]; i++) if (x >= r[i].x0 && x <= r[i].x1) return i; return -1; }
static void rm_small(RmBits b, RmRun *r, uint16_t *row, bool inv, uint32_t least) { /* patches (inv: holes) of fewer points than that go */
    const int n = rm_runs(b, r, row, inv);
    for (int i = 0; i < n; i++) if (r[rm_root(r, i)].size < least) {
        uint32_t t[RM_WORDS] = { 0 };
        rm_span(t, r[i].x0, r[i].x1);
        for (int w = r[i].x0 >> 5; w <= r[i].x1 >> 5; w++) if (inv) b[r[i].y][w] |= t[w]; else b[r[i].y][w] &= ~t[w];
    }
}
/* ---- the doors: a bar stands from wall to wall (all in points) */
static int rm_on(const RmWork *w, float x, float y) { const int a = (int)floorf(x), b = (int)floorf(y); return a >= 0 && b >= 0 && a < RM_FW && b < RM_FH && rm_get(w->m, a, b); }
static float rm_bar(const RmDoor *d, float x, float y, float half, float *along) {
    float ux = d->x1 - d->x0, uy = d->y1 - d->y0, a, b;
    const float l = sqrtf(ux * ux + uy * uy);
    if (l < 1e-3f) return 1e9f;
    ux /= l; uy /= l;
    a = (x - d->x0) * ux + (y - d->y0) * uy; b = fabsf((x - d->x0) * uy - (y - d->y0) * ux);
    if (along) *along = a / l;
    a = a < 0 ? -a : a > l ? a - l : 0; b = b > half ? b - half : 0;
    return sqrtf(a * a + b * b);
}
static void rm_padded(const RmWork *w, RmDoor *d) { /* a square on the floor: the bar goes along the side where the floor ends; between two walls, across; in the open, level through its middle */
    const float x0 = fminf(d->x0, d->x1), x1 = fmaxf(d->x0, d->x1), y0 = fminf(d->y0, d->y1), y1 = fmaxf(d->y0, d->y1), q = 4, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    int out[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < 40; i++) { const float t = ((float)i + .5f) / 40, x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t; out[0] += !rm_on(w, x0 - q, y); out[1] += !rm_on(w, x1 + q, y); out[2] += !rm_on(w, x, y0 - q); out[3] += !rm_on(w, x, y1 + q); }
    {
        const bool l = out[0] > 24, r = out[1] > 24, t = out[2] > 24, b = out[3] > 24;
        d->x0 = x0; d->x1 = x1; d->y0 = d->y1 = cy;
        if (l && r && !(t && b)) d->y0 = d->y1 = t ? y0 : b ? y1 : cy;
        else if (t && b && !(l && r)) { d->y0 = y0; d->y1 = y1; d->x0 = d->x1 = l ? x0 : r ? x1 : cx; }
        else if (t || b) d->y0 = d->y1 = t ? y0 : y1;
        else if (l || r) { d->y0 = y0; d->y1 = y1; d->x0 = d->x1 = l ? x0 : x1; }
    }
}
static bool rm_fitted(const RmWork *w, RmDoor *d) { /* false: no floor near it, or as wide as a field: no doorway */
    const float S = 2;
    float ux = d->x1 - d->x0, uy = d->y1 - d->y0;
    const float l = sqrtf(ux * ux + uy * uy), cx = (d->x0 + d->x1) / 2, cy = (d->y0 + d->y1) / 2, more = 5 * S;
    if (l < .34f) return false;
    ux /= l; uy /= l;
    for (float o = 0; o <= 9 * S; o += .5f) for (int side = -1; side <= 1; side += 2) {
        const float nx = cx - uy * o * (float)side, ny = cy + ux * o * (float)side;
        float at = 0, best = 1e9f, a, b;
        for (float k = -l / 2; k <= l / 2; k += .5f) if (fabsf(k) < best && rm_on(w, nx + ux * k, ny + uy * k)) { best = fabsf(k); at = k; }
        if (best > 1e8f) continue;
        for (a = at; a > -l / 2 - more && rm_on(w, nx + ux * a, ny + uy * a); a -= .5f) ;
        for (b = at; b < l / 2 + more && rm_on(w, nx + ux * b, ny + uy * b); b += .5f) ;
        if (a <= -l / 2 - more) a = -l / 2;
        if (b >= l / 2 + more) b = l / 2;
        if (b - a < 2.5f * S && o < 9 * S) continue; /* (grazes a corner: further in) */
        a -= S; b += S;
        if (b - a < 7 * S) { const float q = (a + b) / 2; a = q - 3.5f * S; b = q + 3.5f * S; }
        if (b - a > 62 * S) return false;
        d->x0 = nx + ux * a; d->y0 = ny + uy * a; d->x1 = nx + ux * b; d->y1 = ny + uy * b;
        return true;
    }
    return false;
}
/* ---- the floor: its points and their heights, the highest that is seen from above (heights grow downwards) */
static void rm_floor(RmWork *w, const RmPiece *p, int np, uint8_t *high) {
    memset(w->m, 0, sizeof w->m);
    memset(high, 0, RM_FW * RM_FH);
    for (int i = 0; i < np; i++) for (int t = 0; t + 2 < p[i].n; t++) {
        const int16_t *const v[3] = { p[i].p[0], p[i].p[t + 1], p[i].p[t + 2] };
        float x[3], y[3], h[3], ar;
        int x0, x1, y0, y1;
        for (int k = 0; k < 3; k++) { x[k] = 2 * (w->ox + v[k][0] * w->f); y[k] = 2 * (w->oy - v[k][2] * w->f); h[k] = 1 + (v[k][1] - w->lo) / w->unit; }
        ar = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
        if (fabsf(ar) < 1e-5f) continue;
        x0 = (int)floorf(fminf(x[0], fminf(x[1], x[2]))); x1 = (int)ceilf(fmaxf(x[0], fmaxf(x[1], x[2]))); y0 = (int)floorf(fminf(y[0], fminf(y[1], y[2]))); y1 = (int)ceilf(fmaxf(y[0], fmaxf(y[1], y[2])));
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 >= RM_FW) x1 = RM_FW - 1;
        if (y1 >= RM_FH) y1 = RM_FH - 1;
        {
            const float r = 1 / ar, ax = -(y[2] - y[1]) * r, bx = -(y[0] - y[2]) * r, cx = -ax - bx;
            const float ra = fabsf(ax) > 1e-9f ? 1 / ax : 0, rb = fabsf(bx) > 1e-9f ? 1 / bx : 0, rc = fabsf(cx) > 1e-9f ? 1 / cx : 0, px = (float)x0 + .5f;
            const int dz = (int)((ax * h[0] + bx * h[1] + cx * h[2]) * 65536);
            for (int Y = y0; Y <= y1; Y++) {
                /* (a little wider than it is: where two pieces meet no point falls between them) */
                const float py = (float)Y + .5f, a = ((x[1] - px) * (y[2] - py) - (y[1] - py) * (x[2] - px)) * r + 1e-3f, b = ((x[2] - px) * (y[0] - py) - (y[2] - py) * (x[0] - px)) * r + 1e-3f, c = 1.003f - a - b + .0f;
                const float v[3] = { a, b, c }, k[3] = { ax, bx, cx }, q[3] = { ra, rb, rc };
                float from = 0, to = (float)(x1 - x0);
                bool none = false;
                for (int j = 0; j < 3; j++) {
                    const float t = -v[j] * q[j];
                    if (q[j] == 0) none |= v[j] < 0;
                    else if (k[j] > 0) { if (t > from) from = t; }
                    else if (t < to) to = t;
                }
                if (none || to < from) continue;
                {
                    const int X0 = x0 + (int)ceilf(from), X1 = x0 + (int)to;
                    int z;
                    uint8_t *o;
                    if (X1 < X0) continue;
                    z = (int)((a * h[0] + b * h[1] + (1 - a - b) * h[2]) * 65536) + dz * (X0 - x0);
                    o = &high[Y * RM_FW + X0];
                    for (int X = X0; X <= X1; X++, o++, z += dz) { const int l = z >> 16, e = l < 1 ? 1 : l > 254 ? 254 : l; if (!*o || e < *o) *o = (uint8_t)e; }
                    rm_span(w->m[Y], X0, X1);
                }
            }
        }
    }
}
/* the heights carried over onto what the cleaning added, from the nearest that is known */
static void rm_carry(RmWork *w, uint8_t *h) { /* b: who has none yet */
    int left = 0;
    for (int y = 0; y < RM_FH; y++) for (int i = 0; i < RM_WORDS; i++) {
        uint32_t m = w->m[y][i], o = 0;
        const uint8_t *q = &h[y * RM_FW + i * 32];
        if (m) for (int k = 0; k < 32; k++) if (!q[k]) o |= 1u << k;
        w->b[y][i] = m & o;
        left |= (m & o) != 0;
    }
    for (int go = 0; go < 24 && left; go++) {
        left = 0;
        for (int y = 0; y < RM_FH; y++) for (int i = 0; i < RM_WORDS; i++) for (uint32_t v = w->b[y][i]; v; v &= v - 1) {
            const int x = i * 32 + __builtin_ctz(v);
            uint8_t *o = &h[y * RM_FW + x], t = x ? o[-1] : 0;
            if (!t && x < RM_FW - 1) t = o[1];
            if (!t && y) t = o[-RM_FW];
            if (!t && y < RM_FH - 1) t = o[RM_FW];
            if (t) { *o = t; w->b[y][i] &= ~(1u << (x & 31)); } else left = 1;
        }
    }
}
static unsigned rm_ones(const RmBits b) { unsigned n = 0; for (int y = 0; y < RM_FH; y++) for (int i = 0; i < RM_WORDS; i++) n += (unsigned)__builtin_popcount(b[y][i]); return n; }
/* what the bars cut off from the rest, if it has one bar only and is small beside it: that lies behind a door */
static void rm_behind(RmWork *w) {
    static uint16_t best[RM_RUNS];
    memset(w->beyond, 0, sizeof w->beyond);
    if (!w->ndoor) return;
    memcpy(w->b, w->m, sizeof w->b);
    for (int k = 0; k < w->ndoor; k++) {
        const RmDoor *d = &w->door[k];
        const float l = sqrtf((d->x1 - d->x0) * (d->x1 - d->x0) + (d->y1 - d->y0) * (d->y1 - d->y0));
        const int x0 = (int)fminf(d->x0, d->x1) - 12, x1 = (int)fmaxf(d->x0, d->x1) + 12, y0 = (int)fminf(d->y0, d->y1) - 12, y1 = (int)fmaxf(d->y0, d->y1) + 12;
        for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < RM_FH; y++) for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < RM_FW; x++) if (rm_get(w->b, x, y)) {
            float al;
            const float q = rm_bar(d, (float)x + .5f, (float)y + .5f, 0, &al), past = al < 0 ? -al * l : al > 1 ? (al - 1) * l : 0;
            if (past < 8 && q * q - past * past < 1.96f * 4) w->b[y][x >> 5] &= ~(1u << (x & 31)); /* (as if it were a little longer: a passage somewhat wider than its door) */
        }
    }
    w->nrun = rm_runs(w->m, w->run, w->row, false);
    w->nrun2 = rm_runs(w->b, w->run2, w->row2, false);
    if (w->nrun < 0 || w->nrun2 < 0) return;
    for (int i = 0; i < w->nrun; i++) best[i] = 0xFFFF;
    for (int i = 0; i < w->nrun2; i++) if (rm_root(w->run2, i) == i) {
        const int whole = rm_root(w->run, rm_at(w->run, w->row, w->run2[i].x0, w->run2[i].y));
        if (best[whole] == 0xFFFF || w->run2[i].size > w->run2[best[whole]].size) best[whole] = (uint16_t)i;
    }
    for (int i = 0; i < w->nrun2; i++) if (rm_root(w->run2, i) == i) {
        const int whole = rm_root(w->run, rm_at(w->run, w->row, w->run2[i].x0, w->run2[i].y)), big = best[whole];
        int bars = 0;
        if (big == i || w->run2[i].size * 4 >= w->run2[big].size) continue;
        for (int k = 0; k < w->ndoor; k++) { /* how many bars it touches */
            bool touch = false;
            for (int j = i; j < w->nrun2 && !touch; j++) if (rm_root(w->run2, j) == i) {
                const RmDoor *d = &w->door[k];
                if (w->run2[j].y < fminf(d->y0, d->y1) - 6 || w->run2[j].y > fmaxf(d->y0, d->y1) + 6) continue;
                for (int x = w->run2[j].x0; x <= w->run2[j].x1 && !touch; x++) touch = rm_bar(d, (float)x + .5f, (float)w->run2[j].y + .5f, 2.4f, NULL) < 2;
            }
            bars += touch;
        }
        if (bars == 1) for (int j = i; j < w->nrun2; j++) if (rm_root(w->run2, j) == i) rm_span(w->beyond[w->run2[j].y], w->run2[j].x0, w->run2[j].x1); /* (a hall between two doors is a place to be) */
    }
}
/* the picture's colours */
static inline uint16_t rm_565(const float *c) { return (uint16_t)((unsigned)(c[0] * 31 / 255 + .5f) << 11 | (unsigned)(c[1] * 63 / 255 + .5f) << 5 | (unsigned)(c[2] * 31 / 255 + .5f)); }
static float rm_soft(const RmBits b, int x, int y) { /* a bit and those around it, 0 to 1: the outline without steps */
    int n = 4 * rm_get(b, x, y);
    if (x) n += 2 * rm_get(b, x - 1, y);
    if (x < RM_FW - 1) n += 2 * rm_get(b, x + 1, y);
    if (y) { n += 2 * rm_get(b, x, y - 1); if (x) n += rm_get(b, x - 1, y - 1); if (x < RM_FW - 1) n += rm_get(b, x + 1, y - 1); }
    if (y < RM_FH - 1) { n += 2 * rm_get(b, x, y + 1); if (x) n += rm_get(b, x - 1, y + 1); if (x < RM_FW - 1) n += rm_get(b, x + 1, y + 1); }
    { const float v = ((float)n / 16 - .5f) * 1.6f + .5f; return v < 0 ? 0 : v > 1 ? 1 : v; }
}
typedef struct { uint16_t *pal; int n; uint16_t slot[1024]; uint8_t at[1024]; } RmPal;
static uint8_t rm_colour(RmPal *p, uint16_t c) { /* its number among the near view's 256; when they are all given, the nearest */
    unsigned h = (c * 40503u >> 6) & 1023;
    int best = 0, far = 1 << 30;
    for (; p->slot[h]; h = (h + 1) & 1023) if (p->slot[h] == c) return p->at[h];
    if (p->n < 256) { p->pal[p->n] = c; p->slot[h] = c; p->at[h] = (uint8_t)p->n; return (uint8_t)p->n++; }
    for (int i = 0; i < 256; i++) { const int r = (c >> 11) - (p->pal[i] >> 11), g = (c >> 5 & 63) - (p->pal[i] >> 5 & 63), b = (c & 31) - (p->pal[i] & 31), d = 4 * r * r + g * g + 4 * b * b; if (d < far) { far = d; best = i; } }
    return (uint8_t)best;
}
/* P, NP: the pieces of floor; E: the doors' lines or squares in the room's own places, as roommap_doors left them in w->door (world places).  OUT: 320 x 147;
 * NEAR: 640 x 294, a byte each for a colour of PAL.  false: nothing to draw */
static bool roommap_draw(RmWork *w, const RmPiece *p, int np, uint16_t *out, uint8_t *near_, uint16_t *pal) {
    static RmPal pa;
    static RmDoor doors[RM_DOORS];
    const int nd = w->ndoor;
    float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f, hi = -1e30f, lo, top, jump;
    if (np < 1) return false;
    w->lo = 1e30f;
    memcpy(doors, w->door, sizeof doors);
    for (int i = 0; i < np; i++) for (int k = 0; k < p[i].n; k++) {
        const int16_t *v = p[i].p[k];
        x0 = fminf(x0, v[0]); x1 = fmaxf(x1, v[0]); z0 = fminf(z0, v[2]); z1 = fmaxf(z1, v[2]); w->lo = fminf(w->lo, v[1]); hi = fmaxf(hi, v[1]);
    }
    w->unit = fmaxf(1, (hi - w->lo) / 253);
    w->f = fminf((RM_W - 22) / fmaxf(1, x1 - x0), (RM_H - 16) / fmaxf(1, z1 - z0));
    w->ox = RM_W / 2.f - w->f * (x0 + x1) / 2; w->oy = RM_H / 2.f + w->f * (z0 + z1) / 2;
    for (int go = 0; go < 3; go++) { /* (crumbs of floor far away are gone after the first: what is left fills the place) */
        unsigned had, left;
        int a = RM_FW, b = RM_FH, c = -1, d = -1;
        rm_floor(w, p, np, near_);
        memcpy(w->step, w->m, sizeof w->step);
        had = rm_ones(w->m);
        rm_close(w, 2.3f, 2.3f);
        rm_smooth(w);
        rm_open(w, 1.1f, 1.1f);
        rm_small(w->m, w->run, w->row, false, 24 * 4);
        left = 0;
        for (int y = 0; y < RM_FH; y++) for (int i = 0; i < RM_WORDS; i++) left += (unsigned)__builtin_popcount(w->m[y][i] & w->step[y][i]);
        if (left * 10 < had * 7) { memcpy(w->m, w->step, sizeof w->m); rm_close(w, 2.6f, 1.f); } /* a path so long and thin that it went with the hairs: all of it, made wide enough to be seen */
        rm_small(w->m, w->run, w->row, true, 10 * 4);
        w->ndoor = 0;
        for (int k = 0; k < nd; k++) {
            RmDoor e = doors[k];
            e.x0 = 2 * (w->ox + doors[k].x0 * w->f); e.x1 = 2 * (w->ox + doors[k].x1 * w->f); e.y0 = 2 * (w->oy - doors[k].y0 * w->f); e.y1 = 2 * (w->oy - doors[k].y1 * w->f);
            if (e.pad) rm_padded(w, &e);
            if (rm_fitted(w, &e)) w->door[w->ndoor++] = e;
        }
        rm_behind(w);
        for (int y = 0; y < RM_FH; y++) for (int i = 0; i < RM_WORDS; i++) {
            const uint32_t v = w->m[y][i] & ~w->beyond[y][i];
            if (!v) continue;
            if (i * 32 + __builtin_ctz(v) < a) a = i * 32 + __builtin_ctz(v);
            if (i * 32 + 31 - __builtin_clz(v) > c) c = i * 32 + 31 - __builtin_clz(v);
            if (y < b) b = y;
            d = y;
        }
        if (c <= a || d <= b) { w->ndoor = 0; return false; }
        if (go < 2) {
            const float X0 = a / 2.f, X1 = (c + 1) / 2.f, Y0 = b / 2.f, Y1 = (d + 1) / 2.f, k = fminf((RM_W - 26) / (X1 - X0), (RM_H - 20) / (Y1 - Y0));
            w->ox = RM_W / 2.f + k * (w->ox - (X0 + X1) / 2); w->oy = RM_H / 2.f + k * (w->oy - (Y0 + Y1) / 2); w->f *= k;
        }
    }
    rm_carry(w, near_);
    { /* the heights that matter: without the lowest and the highest few */
        unsigned n[256] = { 0 }, all = 0, s = 0;
        int i;
        for (int y = 0; y < RM_FH; y++) for (int q = 0; q < RM_WORDS; q++) for (uint32_t m = w->m[y][q]; m; m &= m - 1) { const uint8_t v = near_[y * RM_FW + q * 32 + __builtin_ctz(m)]; n[v]++; all += v != 0; }
        n[0] = 0;
        for (i = 1; i < 255 && (s += n[i]) * 100 <= all * 4; i++) ;
        lo = (float)i;
        for (s = 0, i = 254; i > 1 && (s += n[i]) * 100 <= all * 4; i--) ;
        top = (float)i;
        jump = fmaxf(45 / w->k / w->unit, (top - lo) * .05f);
    }
    memset(w->step, 0, sizeof w->step); /* where the top surface jumps; short ones are clutter */
    for (int y = 0; y < RM_FH - 1; y++) for (int i = 0; i < RM_WORDS; i++) {
        const uint32_t c = w->m[y][i], right = c >> 1 | (i + 1 < RM_WORDS ? w->m[y][i + 1] << 31 : 0), under = w->m[y + 1][i];
        const uint8_t *q = &near_[y * RM_FW + i * 32];
        const int j = (int)jump;
        uint32_t o = 0;
        for (uint32_t v = c & (right | under); v; v &= v - 1) {
            const int k = __builtin_ctz(v), h = q[k], r = h - q[k + 1], u = h - q[k + RM_FW];
            if ((right >> k & 1 && (r > j || -r > j)) || (under >> k & 1 && (u > j || -u > j))) o |= 1u << k;
        }
        w->step[y][i] = o;
    }
    rm_grow(w->a, w->step, 1, false);
    memcpy(w->step, w->a, sizeof w->step);
    rm_small(w->step, w->run, w->row, false, 11 * 4);
    { /* four tones, the higher the lighter; each the mean of what is around it, so that none of a few points is left */
        static uint8_t line[5][RM_FW], share[RM_FW];
        static uint16_t sums[RM_FW];
        uint8_t of[256];
        uint32_t per[26];
        for (int i = 1; i < 26; i++) per[i] = 65536 / i + 1;
        for (int i = 0; i < 256; i++) { const float k = top - lo > 1 ? (top - (float)i) / (top - lo) : .4f; of[i] = (uint8_t)(1 + 20 * (int)((k < 0 ? 0 : k > 1 ? 1 : k) * 3.999f)); }
        for (int y = 0; y < RM_FH; y++) for (int i = 0; i < RM_WORDS; i++) {
            uint8_t *q = &near_[y * RM_FW + i * 32];
            const uint32_t m = w->m[y][i];
            if (!m) memset(q, 0, 32); else for (int k = 0; k < 32; k++) q[k] = m >> k & 1 ? of[q[k]] : 0;
        }
        memset(line, 0, sizeof line); memset(sums, 0, sizeof sums); memset(share, 0, sizeof share);
        for (int y = -2; y < RM_FH; y++) { /* the five rows around y, a column's sum and count at a time */
            uint8_t *in = line[(y + 7) % 5];
            const uint8_t *from = y + 2 < RM_FH ? &near_[(y + 2) * RM_FW] : NULL;
            for (int x = 0; x < RM_FW; x++) {
                const uint8_t o = in[x], n = from ? from[x] : 0;
                if (o != n) { if (o) { sums[x] = (uint16_t)(sums[x] - (o - 1)); share[x]--; } if (n) { sums[x] = (uint16_t)(sums[x] + (n - 1)); share[x]++; } in[x] = n; }
            }
            if (y < 0) continue;
            for (int i = 0; i < RM_WORDS; i++) for (uint32_t m = w->m[y][i]; m; m &= m - 1) {
                const int x = i * 32 + __builtin_ctz(m), a = x < 2 ? 0 : x - 2, b = x > RM_FW - 3 ? RM_FW - 1 : x + 2;
                unsigned t = 0, n = 0;
                for (int k = a; k <= b; k++) { t += sums[k]; n += share[k]; }
                near_[y * RM_FW + x] = (uint8_t)(1 + (n ? t * per[n] >> 16 : 0));
            }
        }
    }
    rm_grow(w->a, w->beyond, 1.5f, false); /* (the outline's soft edge fades with it) */
    memcpy(w->beyond, w->a, sizeof w->beyond);
    rm_grow(w->a, w->m, 1.6f, true);
    rm_grow(w->b, w->m, 2.5f, true);
    memset(&pa, 0, sizeof pa);
    pa.pal = pal;
    {
        static const float dark[3] = { 8, 16, 24 }, low[3] = { 35, 57, 97 }, high[3] = { 74, 104, 146 }, rim[3] = { 198, 219, 239 }, red[3] = { 214, 42, 50 };
        static int32_t sum[RM_W][3]; /* in 256ths of a colour's step, of four points */
        float flat[4][2][3];
        int32_t whole[4][2][3], empty[3]; /* the floor itself, by tone, and where it steps */
        uint8_t plain[4][2];
        const uint8_t none = rm_colour(&pa, rm_565(dark));
        for (int t = 0; t < 4; t++) for (int j = 0; j < 2; j++) {
            for (int k = 0; k < 3; k++) { flat[t][j][k] = low[k] + (high[k] - low[k]) * (float)t / 3; if (j) flat[t][j][k] += (rim[k] - flat[t][j][k]) * .34f; }
            for (int k = 0; k < 3; k++) whole[t][j][k] = (int32_t)(flat[t][j][k] * 64 + .5f);
            plain[t][j] = rm_colour(&pa, rm_565(flat[t][j]));
        }
        for (int k = 0; k < 3; k++) empty[k] = (int32_t)(dark[k] * 128 + .5f);
        for (int y = 0; y < RM_FH; y++) {
            uint32_t bars[RM_WORDS] = { 0 }, full[RM_WORDS]; /* where a bar may be; where the floor is all there is */
            if (!(y & 1)) memset(sum, 0, sizeof sum);
            for (int k = 0; k < w->ndoor; k++) {
                const RmDoor *d = &w->door[k];
                const int a = (int)fminf(d->x0, d->x1) - 6, b = (int)fmaxf(d->x0, d->x1) + 6;
                if (y >= fminf(d->y0, d->y1) - 6 && y <= fmaxf(d->y0, d->y1) + 6) rm_span(bars, a < 0 ? 0 : a, b >= RM_FW ? RM_FW - 1 : b);
            }
            for (int i = 0; i < RM_WORDS; i++) {
                if (!y || y == RM_FH - 1) { full[i] = 0; continue; }
                { const uint32_t v = w->b[y - 1][i] & w->b[y][i] & w->b[y + 1][i], l = i ? (w->b[y - 1][i - 1] & w->b[y][i - 1] & w->b[y + 1][i - 1]) >> 31 : 0, r = i + 1 < RM_WORDS ? (w->b[y - 1][i + 1] & w->b[y][i + 1] & w->b[y + 1][i + 1]) << 31 : 0; full[i] = v & (v << 1 | l) & (v >> 1 | r) & ~bars[i] & ~w->beyond[y][i]; }
            }
            for (int x = 0; x < RM_FW; x++) {
                uint8_t *q = &near_[y * RM_FW + x];
                if (!(x & 31)) {
                    const int i = x >> 5;
                    const uint32_t *u = w->m[y ? y - 1 : 0], *v_ = w->m[y], *l = w->m[y < RM_FH - 1 ? y + 1 : y];
                    if (!(bars[i] | u[i] | v_[i] | l[i]) && !(i && (u[i - 1] | v_[i - 1] | l[i - 1]) >> 31) && !(i + 1 < RM_WORDS && ((u[i + 1] | v_[i + 1] | l[i + 1]) & 1))) {
                        memset(q, none, 32);
                        for (int k = x >> 1; k < (x >> 1) + 16; k++) for (int j = 0; j < 3; j++) sum[k][j] += empty[j];
                        x += 31; continue;
                    }
                }
                if (full[x >> 5] >> (x & 31) & 1) {
                    const int t = *q > 50 ? 3 : *q > 30 ? 2 : *q > 10 ? 1 : 0, j = rm_get(w->step, x, y);
                    const int32_t *const v = whole[t][j];
                    int32_t *const u = sum[x >> 1];
                    u[0] += v[0]; u[1] += v[1]; u[2] += v[2];
                    *q = plain[t][j];
                    continue;
                }
                const float in = rm_soft(w->m, x, y);
                float c[2][3], a = in, door[2] = { 0, 0 }, tone;
                int v = *q;
                if (in > 0) {
                    const float i1 = rm_soft(w->a, x, y), i2 = rm_soft(w->b, x, y);
                    if (!v) v = 1; /* (the outline's: its tone is not seen) */
                    tone = (float)(v - 1) / 60;
                    tone = floorf(tone * 3 + .5f) / 3;
                    if (rm_get(w->beyond, x, y)) {
                        float b = 1e9f;
                        for (int k = 0; k < w->ndoor; k++) { const float e = rm_bar(&w->door[k], (float)x + .5f, (float)y + .5f, 0, NULL); if (e < b) b = e; }
                        b = 1 - b / 22;
                        a *= b < 0 ? 0 : b * .8f;
                    }
                    for (int k = 0; k < 3; k++) {
                        float e = low[k] + (high[k] - low[k]) * tone;
                        if (rm_get(w->step, x, y)) e += (rim[k] - e) * .34f;
                        c[0][k] = dark[k] + (rim[k] + (e - rim[k]) * i1 - dark[k]) * a;
                        c[1][k] = dark[k] + (rim[k] + (e - rim[k]) * i2 - dark[k]) * a;
                    }
                } else { memcpy(c[0], dark, sizeof dark); memcpy(c[1], dark, sizeof dark); }
                for (int k = 0; k < w->ndoor; k++) {
                    const RmDoor *d = &w->door[k];
                    if (y < fminf(d->y0, d->y1) - 5 || y > fmaxf(d->y0, d->y1) + 5 || x < fminf(d->x0, d->x1) - 5 || x > fmaxf(d->x0, d->x1) + 5) continue;
                    { const float e = rm_bar(d, (float)x + .5f, (float)y + .5f, 2.8f, NULL), g = rm_bar(d, (float)x + .5f, (float)y + .5f, 3.5f, NULL); door[0] = fmaxf(door[0], 1 - e); door[1] = fmaxf(door[1], 1 - g); }
                }
                for (int j = 0; j < 2; j++) if (door[j] > 0) for (int k = 0; k < 3; k++) c[j][k] += (red[k] - c[j][k]) * door[j];
                for (int k = 0; k < 3; k++) sum[x >> 1][k] += (int32_t)(c[1][k] * 64);
                {
                    /* (fewer shades than there are: 256 are enough for all of them) */
                    uint16_t o = rm_565(c[0]);
                    if (in > 0 && in < 1) o &= 0xF7DE;
                    *q = rm_colour(&pa, o);
                }
            }
            if (y & 1) for (int x = 0; x < RM_W; x++) out[(y >> 1) * RM_W + x] = (uint16_t)((uint32_t)(sum[x][0] * 31 + 32640) / 65280 << 11 | (uint32_t)(sum[x][1] * 63 + 32640) / 65280 << 5 | (uint32_t)(sum[x][2] * 31 + 32640) / 65280);
        }
    }
    return true;
}
/* ---- the doorways: pieces of the room's collision with an event of its own (ACT 100 + n: the world's script n), of those scripts that send the player to
 * another place.  Upright sheets across the doorway: from above the line from wall to wall; or boxes and squares to step on.  Into w->door, in the room's places */
typedef struct { int16_t p[4][3]; uint8_t n, act, group; } RmEvent;
static bool rm_close_by(const RmEvent *a, const RmEvent *b) { for (int i = 0; i < a->n; i++) for (int k = 0; k < b->n; k++) { const int x = a->p[i][0] - b->p[k][0], y = a->p[i][1] - b->p[k][1], z = a->p[i][2] - b->p[k][2]; if (x > -3 && x < 3 && y > -3 && y < 3 && z > -3 && z < 3) return true; } return false; }
static void roommap_doors(RmWork *w, RmEvent *e, int n, float midx, float midz) {
    bool again = true;
    w->ndoor = 0;
    for (int i = 0; i < n; i++) e[i].group = (uint8_t)i;
    for (int i = 0; i < n; i++) for (int k = 0; k < i; k++) if (e[i].act == e[k].act && e[i].group != e[k].group && rm_close_by(&e[i], &e[k])) { const uint8_t from = e[i].group, to = e[k].group; for (int j = 0; j < n; j++) if (e[j].group == from) e[j].group = to; }
    while (again) { /* one number may stand at several doors: what touches or lies over one another belongs together */
        again = false;
        for (int i = 0; i < n && !again; i++) for (int k = 0; k < i && !again; k++) {
            float a[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, b[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
            if (e[i].act != e[k].act || e[i].group == e[k].group) continue;
            for (int j = 0; j < n; j++) for (int q = 0; q < e[j].n; q++) { float *t = e[j].group == e[i].group ? a : e[j].group == e[k].group ? b : NULL; if (!t) continue; t[0] = fminf(t[0], e[j].p[q][0]); t[1] = fminf(t[1], e[j].p[q][2]); t[2] = fmaxf(t[2], e[j].p[q][0]); t[3] = fmaxf(t[3], e[j].p[q][2]); }
            if (a[0] <= b[2] + 110 / w->k && b[0] <= a[2] + 110 / w->k && a[1] <= b[3] + 110 / w->k && b[1] <= a[3] + 110 / w->k) { const uint8_t from = e[i].group, to = e[k].group; for (int j = 0; j < n; j++) if (e[j].group == from) e[j].group = to; again = true; }
        }
    }
    for (int i = 0; i < n && w->ndoor < RM_DOORS; i++) {
        float cx = 0, cz = 0, sxx = 0, szz = 0, sxz = 0, x0 = 1e9f, x1 = -1e9f, z0 = 1e9f, z1 = -1e9f, a, ux, uz, al0 = 1e9f, al1 = -1e9f, ac0 = 1e9f, ac1 = -1e9f, side = 0, wide, len;
        int c = 0;
        RmDoor d;
        bool first = true, twice = false;
        for (int k = 0; k < i; k++) if (e[k].group == e[i].group && e[k].act == e[i].act) first = false;
        if (!first) continue;
#define RM_EACH for (int j = 0; j < n; j++) if (e[j].group == e[i].group && e[j].act == e[i].act) for (int q = 0; q < e[j].n; q++)
        RM_EACH { const float x = e[j].p[q][0], z = e[j].p[q][2]; cx += x; cz += z; c++; x0 = fminf(x0, x); x1 = fmaxf(x1, x); z0 = fminf(z0, z); z1 = fmaxf(z1, z); }
        cx /= (float)c; cz /= (float)c;
        RM_EACH { const float x = e[j].p[q][0] - cx, z = e[j].p[q][2] - cz; sxx += x * x; szz += z * z; sxz += x * z; }
        a = .5f * atan2f(2 * sxz, sxx - szz); ux = cosf(a); uz = sinf(a);
        if (fabsf(uz) < .11f) { ux = 1; uz = 0; }
        if (fabsf(ux) < .11f) { ux = 0; uz = 1; }
        RM_EACH { const float x = e[j].p[q][0] - cx, z = e[j].p[q][2] - cz, l = x * ux + z * uz, s = -x * uz + z * ux; al0 = fminf(al0, l); al1 = fmaxf(al1, l); ac0 = fminf(ac0, s); ac1 = fmaxf(ac1, s); }
#undef RM_EACH
        wide = ac1 - ac0; len = al1 - al0;
        if (wide * w->k > 12) side = -(midx - cx) * uz + (midz - cz) * ux > 0 ? ac1 : ac0;
        if (wide * w->k > 40 && len * w->k > 900) continue; /* a zone to fall through, no door */
        d.pad = wide * w->k > 40 && (len < 1.6f * wide || (fmaxf(x1 - x0, z1 - z0) < 1.6f * fminf(x1 - x0, z1 - z0) && c > 16));
        if (d.pad) { d.x0 = x0; d.y0 = z0; d.x1 = x1; d.y1 = z1; }
        else { d.x0 = cx + ux * al0 - uz * side; d.y0 = cz + uz * al0 + ux * side; d.x1 = cx + ux * al1 - uz * side; d.y1 = cz + uz * al1 + ux * side; }
        for (int k = 0; k < w->ndoor && !twice; k++) {
            const RmDoor *t = &w->door[k];
            if (t->pad != d.pad) continue;
            if (d.pad && fminf(x1, t->x1) - fmaxf(x0, t->x0) > .5f * fminf(x1 - x0, t->x1 - t->x0) && fminf(z1, t->y1) - fmaxf(z0, t->y0) > .5f * fminf(z1 - z0, t->y1 - t->y0)) twice = true;
#define RM_FAR(a, b, c, d) sqrtf(((a) - (c)) * ((a) - (c)) + ((b) - (d)) * ((b) - (d)))
            if (fmaxf(RM_FAR(d.x0, d.y0, t->x0, t->y0), RM_FAR(d.x1, d.y1, t->x1, t->y1)) * w->k < 60 || fmaxf(RM_FAR(d.x0, d.y0, t->x1, t->y1), RM_FAR(d.x1, d.y1, t->x0, t->y0)) * w->k < 60) twice = true;
#undef RM_FAR
        }
        if (!twice) w->door[w->ndoor++] = d;
    }
}
