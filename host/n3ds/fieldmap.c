/* The lower screen's field map: a chart of the room, Sora's place on it, a 2 x zoom.  The design, the charts (/3ds/kh1/fieldmaps/, made from the
 * player's own disc) and the drawing are the port owner's own work (FieldMap, 2026-12-29); fitted here to run on the log writer's thread
 * (main.c), beside the drawing and off the game's core.
 * A chart's name is the room's floor: its count of pieces and of corners, and a hash of its first and last (FM_DIR "%04x-%04x-%08x.map"). */
#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3ds.h"

#define FM_DIR "sdmc:/3ds/kh1/fieldmaps/"
enum { W = 320, H = 240, TOP = 58, END = 205 };
void *kh1_n3ds_keep_alloc(unsigned long n); /* main.c */

/* the game's: the player, and the room's main floor (src/coll/mapdata.c func_00105288).  Not D_002A6238 and its like: the game points those at
 * a second, simpler floor for a moment every frame */
extern unsigned char *D_002E26A0[];
extern unsigned char *D_002A6274; /* the pieces, 20 bytes each */
extern int D_002A6288, D_002A6294, D_002A6298; /* the corners, 12 bytes each; how many of both */

static struct {
    u16 pixels[W * H];
    float ox, oy, scale;
    bool there, zoom, dirty;
    int left, top;
    char key[32], next[32];
} fm;
/* Sora's place: the key of Kingdom Hearts II's own minimap (the owner, 2026-12-31: "make it behave 1:1"), from the owner's KH2 disc (3ds/kh1/kh2key.bin,
 * tools/n3ds/minimap/key.py); without that file the diamond of before.  As that game has it (dk::Radar, 0x15bc80 of SLPM_666.75): place and heading are read
 * anew for every picture, nothing smoothed; the picture, blade up, is turned about its middle so that the blade points where he faces; it stands on whole
 * points; and in the near view the map slides under it, the key leaving the middle only where the map ends.  A thread of its own draws it: the writer's, whose
 * the rest of this screen is, stands still while the card takes the log */
static struct { char magic[4]; s16 w, h, px, py; u8 rgba[32 * 32 * 4]; } key_;
static bool has_key;
static LightLock pen = 1;      /* who draws on the screen */
static struct { bool on; float x, y, dx, dy; int l, t, r, b; } mk; /* the marker as it is on the screen, and what it covers */
#define KEY_SIZE (fm.zoom ? 1.5f : 1.25f) /* 16 of the 96 its map is high there, 24 of our 147 near; a little less over the whole room */
static bool have;             /* the charts are on the card */
static volatile bool on;      /* the screen is the map's */
static volatile bool titled;  /* it is the title's (title.c) */
static bool begun;            /* and may be */
static volatile bool hidden;  /* the watch's words are there (main.c) */
bool kh1_title_now(void), kh1_title_tick(bool tap);
void kh1_title_leave(void), kh1_title_into(u16 *pixels);
static volatile unsigned fps; /* tenths */
static unsigned fps_shown;

/* the near view's own picture, twice as fine as the whole room's: behind the others in a map's file ("FINE", tools/n3ds/minimap/make.py), a byte for a point */
static struct { u16 pal[256]; u8 px[2 * W * 2 * (END - TOP)]; } fine;
static volatile bool fine_there;
static void load_fine(const char *name) { /* (in pieces: the game may want the card) */
    char path[96], magic[4];
    u32 n = 0, at = 0;
    bool ok;
    FILE *f;
    snprintf(path, sizeof path, FM_DIR "%s", name);
    kh1_n3ds_card(CARD_MAP);
    f = fopen(path, "rb");
    ok = f && !fseek(f, 16 + W * H * 2 + 4 + W * 50 * 2, SEEK_SET) && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "FINE", 4) && fread(&n, 4, 1, f) == 1 && fread(fine.pal, 2, 256, f) == 256;
    while (ok && at < sizeof fine.px) {
        const u32 k = sizeof fine.px - at < 48 * 1024 ? sizeof fine.px - at : 48 * 1024;
        ok = fread(fine.px + at, 1, k, f) == k;
        at += k;
        kh1_n3ds_card(0); svcSleepThread(1000000); kh1_n3ds_card(CARD_MAP);
    }
    if (f) fclose(f);
    kh1_n3ds_card(0);
    __dmb();
    fine_there = ok;
}
/* the small sign beside "Sora", under the map: the key too, upright, a point for a point (the pictures have a diamond there, about 14,222) */
static void legend(void) {
    int x, y, k;
    if (!has_key || key_.w > 17 || key_.h > 17 || fm.pixels[222 * W + 14] != 0xFE8E) return;
    for (y = 213; y < 232; y++) for (x = 5; x < 24; x++) fm.pixels[y * W + x] = fm.pixels[y * W + 2];
    for (y = 0; y < key_.h; y++) for (x = 0; x < key_.w; x++) {
        const u8 *t = &key_.rgba[(y * key_.w + x) * 4];
        u16 *o = &fm.pixels[(222 - key_.py + y) * W + 14 - key_.px + x];
        const unsigned m[3] = { (*o >> 11) * 255u / 31, (*o >> 5 & 63) * 255u / 63, (*o & 31) * 255u / 31 };
        unsigned c[3];
        for (k = 0; k < 3; k++) c[k] = (t[k] * t[3] + m[k] * (255u - t[3])) / 255;
        *o = (u16)((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3);
    }
}
static bool load_(const char *name) {
    char path[96], magic[4];
    float t[3];
    FILE *f;
    bool ok;
    snprintf(path, sizeof path, FM_DIR "%s", name);
    if (!(f = fopen(path, "rb"))) return false;
    ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "KFM1", 4) && fread(t, sizeof(float), 3, f) == 3 && isfinite(t[0]) && isfinite(t[1]) &&
         isfinite(t[2]) && t[2] >= 0 && fread(fm.pixels, 2, W * H, f) == W * H;
    fclose(f);
    if (ok) {
        fm.ox = t[0]; fm.oy = t[1]; fm.scale = t[2];
        fm.dirty = true; fm.zoom = false;
        legend();
    }
    return ok;
}
static bool load(const char *name) { bool ok; fine_there = false; kh1_n3ds_card(CARD_MAP); ok = load_(name); kh1_n3ds_card(0); return ok; }
/* ---- a chart of the port's own (the owner, 2027-01-02: "add the minimap", for the players, who have none on the card): drawn from the floor the game has in
 * memory, off the player's own disc, in the owner's design (roommap.h), when the card has no chart for the room.  On the writer's thread, in the dark between
 * two rooms: a tenth to half a second of what the drawing leaves over, once a room */
#include "roommap.h"
#include "roomnames.h"
#if __has_include("maptext_own.h") /* letters of one's own, which are not in the repository (tools/n3ds/minimap/lettering.py) */
#include "maptext_own.h"
#else
#include "maptext.h"
#endif
#include "mapframe.h"
static int words(const char *s, const MapLine *m, u16 colour, bool show) { /* how long it is */
    const u8 *pts = m->points;
    const int x = m->x, y = m->y;
    int at = x * 4;
    for (; *s; s++) {
        const MapLetter *c = &m->l[(u8)*s == 0x7F ? 95 : (u8)*s - 32];
        if (show) for (int v = 0; v < c->h; v++) for (int u = 0; u < c->w; u++) {
            const int i = v * c->w + u, X = (at >> 2) + c->left + u, Y = y + c->top + v;
            const u32 a = pts[c->at + (i >> 1)] >> ((i & 1) * 4) & 15;
            u16 *o;
            if (!a || X < 0 || X >= W || Y < 0 || Y >= H) continue;
            o = &fm.pixels[Y * W + X];
            *o = (u16)(((colour >> 11) * a + (*o >> 11) * (15 - a)) / 15 << 11 | ((colour >> 5 & 63) * a + (*o >> 5 & 63) * (15 - a)) / 15 << 5 | ((colour & 31) * a + (*o & 31) * (15 - a)) / 15);
        }
        at += c->wide;
    }
    return (at >> 2) - x;
}
static void around(const RoomName *r) { /* the header with the names, the bar below */
    const u16 *q = map_frame;
    unsigned n = 0;
    for (; q < map_frame + sizeof map_frame / sizeof *map_frame; q += 2) for (unsigned i = 0; i < q[0]; i++, n++) fm.pixels[n < TOP * W ? n : n + (END - TOP) * W] = q[1];
    words("Sora", &map_sora, 0xFF9A, true);
    words("Zoom", &map_zoom, 0xFF9A, true);
    if (!r) return;
    words(room_worlds[r->world], &map_world, 0xF64F, true);
    for (unsigned i = 0; i < sizeof map_names / sizeof *map_names; i++) if (words(r->name, &map_names[i], 0, false) <= 296) { words(r->name, &map_names[i], 0xFF9A, true); return; }
    { /* "Homecoming (Boss) - Destroyed Islands": in two, at its dash or its bracket */
        char a[64];
        const char *c, *cut = NULL, *on = NULL;
        for (c = r->name; (c = strstr(c, " - ")); c += 3) { cut = c; on = c + 3; }
        if (!cut) for (c = r->name; (c = strstr(c, " (")); c += 2) { cut = c; on = c + 1; }
        if (!cut && (cut = strrchr(r->name, ' '))) on = cut + 1;
        if (!cut || cut - r->name >= (int)sizeof a) { words(r->name, &map_two[0], 0xFF9A, true); return; }
        memcpy(a, r->name, cut - r->name);
        a[cut - r->name] = 0;
        words(a, &map_two[0], 0xFF9A, true);
        words(on, &map_two[1], 0xFF9A, true);
    }
}
typedef struct { s16 v[4], x; u8 act, y; float z; u32 kind; } Face; /* a piece of the room's collision */
static u32 hash(const u8 *p, size_t n, u32 h);
static bool same_room(const char *name) {
    char key[32];
    u32 h;
    if (!D_002A6274 || !D_002A6288 || D_002A6294 <= 0 || D_002A6294 > 65535 || D_002A6298 <= 0 || D_002A6298 > 65535) return false;
    h = hash((const u8 *)D_002A6288, 12, 2166136261u); h = hash(D_002A6274, 8, h); h = hash(D_002A6274 + (D_002A6294 - 1) * 20, 8, h);
    snprintf(key, sizeof key, "%04x-%04x-%08lx.map", (unsigned)D_002A6294, (unsigned)D_002A6298, h);
    return !strcmp(key, name);
}
static int make_again; /* ticks until it is tried once more: there was no room for it */
static bool make(const char *name) {
    const RoomName *r = NULL;
    const Face *f = (const Face *)D_002A6274;
    const float (*c)[3] = (const float (*)[3])(uintptr_t)D_002A6288;
    const int nf = D_002A6294, nc = D_002A6298;
    const u64 t0 = svcGetSystemTick();
    unsigned a, b;
    unsigned long h;
    int np = 0, ne = 0, pass, i, k;
    float most = 0;
    double mx = 0, mz = 0;
    RmWork *w;
    RmPiece *p = NULL;
    RmEvent *e = NULL;
    bool ok = false;
    make_again = 0;
    if (!same_room(name) || sscanf(name, "%4x-%4x-%8lx", &a, &b, &h) != 3) return false;
    for (i = 0; i < (int)(sizeof room_names / sizeof *room_names) && !r; i++) if (room_names[i].pieces == a && room_names[i].corners == b && room_names[i].hash == h) r = &room_names[i];
    w = kh1_n3ds_keep_alloc(sizeof *w); /* (what is only nice to have never takes the block set aside for the game) */
    { static int no = -1; if (no < 0) no = getenv("KH1_N3DS_MAPFAIL") ? atoi(getenv("KH1_N3DS_MAPFAIL")) : 0; if (no > 0) { no--; free(w); w = NULL; } } /* (a test: as if there were no memory, so many times) */
    if (w) e = kh1_n3ds_keep_alloc(RM_EVENTS * sizeof *e);
    if (e) for (pass = 0; pass < 2; pass++) { /* how many and how far they reach; then they */
        int n = 0;
        long corners = 0;
        ne = 0;
        for (i = 0; i < nf; i++) {
            const Face *q = &f[i];
            const float *v[4];
            int m = 0;
            for (k = 0; k < 4; k++) if (q->v[k] >= 0 && q->v[k] < nc) v[m++] = c[q->v[k]];
            if (m < 3) continue;
            if (q->act) {
                const unsigned s = q->act - 100u;
                if (!r || q->act < 100 || s > 127 || !(room_doors[r->file][s >> 5] >> (s & 31) & 1) || ne == RM_EVENTS) continue;
                if (pass) { e[ne].n = (u8)m; e[ne].act = q->act; }
            } else {
                const float ax = v[1][0] - v[0][0], ay = v[1][1] - v[0][1], az = v[1][2] - v[0][2], bx = v[2][0] - v[0][0], by = v[2][1] - v[0][1], bz = v[2][2] - v[0][2];
                const float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx, l = sqrtf(nx * nx + ny * ny + nz * nz);
                if (!(l >= 1) || ny < .6f * l || ny > 8e6f) continue; /* (a wall; a lid over it all) */
                if (r && r->sea && (q->kind == 0x10150 || q->kind == 0x20290100 || q->kind == 0x280000)) continue;
                if (pass && n == np) break;
                if (pass) p[n].n = (u8)m;
            }
            for (k = 0; k < m; k++) {
                for (int j = 0; j < 3; j++) {
                    if (!pass) most = fmaxf(most, fabsf(v[k][j]));
                    else (q->act ? e[ne].p[k] : p[n].p[k])[j] = (s16)lrintf(v[k][j] / w->k);
                }
                if (pass && !q->act) { mx += p[n].p[k][0]; mz += p[n].p[k][2]; corners++; }
            }
            if (q->act) ne++; else n++;
        }
        if (pass) { np = n; if (corners) { mx /= corners; mz /= corners; } break; }
        np = n;
        if (!np || !(most < 1e7f) || !(p = kh1_n3ds_keep_alloc((size_t)np * sizeof *p))) break;
        w->k = roommap_unit(most);
    }
    if (p && same_room(name)) {
        w->run = (RmRun *)(void *)fm.pixels; w->run2 = w->run + RM_RUNS;
        fine_there = false;
        roommap_doors(w, e, ne, (float)mx, (float)mz);
        ok = roommap_draw(w, p, np, &fm.pixels[TOP * W], fine.px, fine.pal);
    }
    if (ok) {
        around(r);
        fm.ox = w->ox; fm.oy = w->oy + TOP; fm.scale = w->f / w->k;
        fm.dirty = true; fm.zoom = false;
        legend();
        __dmb();
        fine_there = true;
    }
    printf("kh1-n3ds: field map: %s drawn from the disc: %s, %d pieces of floor, %d doors, %lu ms%s\n", name, ok ? r ? r->name : "a room with no name here" : p ? "NOTHING" : "no room for it", np, w ? w->ndoor : 0,
           (unsigned long)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000)), ok ? "" : p || !np ? "" : ", again later");
    if (!p && (np || !w || !e)) make_again = 40;
    free(p); free(e); free(w);
    return ok;
}
/* no chart for where he is, or no room at all (one being loaded, a film): the title's picture, dimmed (the owner's wish: never "no area map") */
static void crown(void) {
    kh1_title_into(fm.pixels);
    fm.ox = fm.oy = fm.scale = 0;
    fm.there = false; fm.dirty = true; fm.zoom = false;
}
static int clip(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static u32 hash(const u8 *p, size_t n, u32 h) { while (n--) h = (h ^ *p++) * 16777619u; return h; }

/* while the game is paused or a film plays the map stays, at half its light: src/game/pause.c's two, the PAUSE over a fight or a scene (1 while it is up) and the
 * menu START opens in the field (0 when there is none) */
extern volatile int kh1_pause_up __asm__("D_004D9340"), kh1_pause_menu __asm__("D_004D9330");
static bool dim;
static int light = 16; /* of 16: the fade from room to room */
static u16 lit(u16 v) {
    const u32 k = dim ? (u32)light >> 1 : (u32)light;
    return k >= 16 ? v : (u16)(((v & 0xF81Fu) * k >> 4 & 0xF81Fu) | ((v & 0x07E0u) * k >> 4 & 0x07E0u));
}
/* (all but the map's own part, which is paint_marked's) */
static void paint(u16 *fb, int l, int t, int r, int b) {
    int x, y;
    l = clip(l, 0, W); r = clip(r, 0, W); t = clip(t, 0, H); b = clip(b, 0, H);
    for (x = l; x < r; x++) for (y = t; y < b; y++) fb[x * H + H - 1 - y] = lit(fm.pixels[y * W + x]);
}
/* From one room to the next (the owner, 2026-12-31): the map goes dark, the crowned heart comes with the new room's name under it, goes, and the new map comes.
 * The heart is a picture on the card as the maps are (heart.map); the name is the header's own, cut out of the new map's picture.  One picture is in memory at
 * a time; all of it on the writer's thread, twenty steps a second */
enum { STEADY, GOING, HEART_COMES, HEART, HEART_GOES, COMES };
static int step_ = STEADY, step_n;
static char goal[32];     /* the map to come, "" none known yet */
static bool goal_live;
static bool heart(void) { /* into the picture: the heart, and the name of the room to come when it is known (behind the room's own picture in its file) */
    if (!load("heart.map")) return false;
    if (goal_live && goal[0]) {
        char path[96], magic[4];
        FILE *f;
        snprintf(path, sizeof path, FM_DIR "%s", goal);
        kh1_n3ds_card(CARD_MAP);
        if ((f = fopen(path, "rb"))) {
            if (!fseek(f, 16 + W * H * 2, SEEK_SET) && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "NAME", 4) && fread(fm.pixels + 157 * W, 2, W * 50, f) != W * 50)
                memset(fm.pixels + 157 * W, 0, W * 50 * 2);
            fclose(f);
        }
        kh1_n3ds_card(0);
    }
    fm.there = false;
    return true;
}
/* the pictures a second, small, in the header's corner (for the tests; the console's own font) */
static void number(u16 *fb) {
    PrintConsole *c = consoleGetDefault();
    char s[12];
    int i, x, y, n = snprintf(s, sizeof s, "%u FPS", (fps + 5) / 10), at = W - 4 - 8 * n;
    paint(fb, W - 62, 3, W, 13);
    for (i = 0; i < n; i++) {
        const u8 *g = c->font.gfx + 8 * ((u8)s[i] - c->font.asciiOffset);
        for (x = -1; x < 8; x++) for (y = -1; y < 9; y++) {
            bool in = x >= 0 && y >= 0 && y < 8 && g[y] >> (7 - x) & 1;
            fb[(at + i * 8 + x) * H + H - 1 - (4 + y)] = lit(in ? 0xFFDF : 0x0884);
        }
    }
    GSPGPU_FlushDataCache(fb + (W - 62) * H, 62 * H * 2);
    fps_shown = fps;
}
/* what the marker is at a point so far from its place: colour, and how much of it (0 to 255) */
static unsigned diamond(float x, float y, u8 *c) {
    const float e = fabsf(x) + fabsf(y);
    const u16 v = e >= 5.5f ? 0x18C2 : e >= 4.5f ? 0xFFFF : e < 1.5f ? 0xFFF4 : 0xFE26;
    c[0] = (u8)((v >> 11) * 255 / 31); c[1] = (u8)((v >> 5 & 63) * 255 / 63); c[2] = (u8)((v & 31) * 255 / 31);
    return e > 6.5f ? 0 : 255;
}
static unsigned key(float x, float y, float dx, float dy, u8 *c) { /* turned so that the blade, up in the picture, lies along (dx, dy); between four of its points */
    const float u = (y * dx - x * dy) / KEY_SIZE + key_.px - .5f, v = -(x * dx + y * dy) / KEY_SIZE + key_.py - .5f;
    const int iu = (int)floorf(u), iv = (int)floorf(v);
    float w[4], a = 0, s[3] = { 0, 0, 0 };
    const float fu = u - iu, fv = v - iv;
    int i, k;
    if (iu < -1 || iv < -1 || iu >= key_.w || iv >= key_.h) return 0;
    w[0] = (1 - fu) * (1 - fv); w[1] = fu * (1 - fv); w[2] = (1 - fu) * fv; w[3] = fu * fv;
    for (i = 0; i < 4; i++) {
        const int q = iu + (i & 1), r = iv + (i >> 1);
        const u8 *t;
        if (q < 0 || r < 0 || q >= key_.w || r >= key_.h) continue;
        t = &key_.rgba[(r * key_.w + q) * 4];
        for (k = 0; k < 3; k++) s[k] += w[i] * t[3] * t[k];
        a += w[i] * t[3];
    }
    if (a < 1) return 0;
    for (k = 0; k < 3; k++) c[k] = (u8)(s[k] / a + .5f);
    return (unsigned)(a + .5f);
}
/* the screen's part l..r, t..b anew: the map, and the marker on it, each point written once (nothing flickers), worked out aside and then copied: the screen is
 * read while it is drawn, and a map that moves whole showed a step where the two met */
static u16 aside[W * (END - TOP)];
static void paint_marked(u16 *fb, int l, int t, int r, int b) {
    int x, y;
    l = clip(l, 0, W); r = clip(r, 0, W); t = clip(t, TOP, END); b = clip(b, TOP, END);
    for (x = l; x < r; x++) for (y = t; y < b; y++) {
        const u16 m = !fm.zoom ? fm.pixels[y * W + x] : fine_there ? fine.pal[fine.px[(fm.top + y - TOP) * 2 * W + fm.left + x]] : fm.pixels[(TOP + (fm.top + y - TOP) / 2) * W + (fm.left + x) / 2]; /* (left and top in points of the screen) */
        u16 v = m;
        if (mk.on && x >= mk.l && x < mk.r && y >= mk.t && y < mk.b && (x - mk.x) * (x - mk.x) + (y - mk.y) * (y - mk.y) < 330) {
            unsigned a = 0, c[3] = { 0, 0, 0 };
            for (int k = 0; k < 4; k++) { /* four looks a point: smooth edges at every angle */
                u8 q[3] = { 0, 0, 0 };
                const float ax = x + .25f + (k & 1) * .5f - mk.x, ay = y + .25f + (k >> 1) * .5f - mk.y;
                const unsigned h = has_key ? key(ax, ay, mk.dx, mk.dy, q) : diamond(ax, ay, q);
                a += h; c[0] += h * q[0]; c[1] += h * q[1]; c[2] += h * q[2];
            }
            if (a) {
                const unsigned n = 1020 - a;
                const unsigned R_ = (c[0] + n * ((m >> 11) * 255u / 31)) / 1020, G_ = (c[1] + n * ((m >> 5 & 63) * 255u / 63)) / 1020, B_ = (c[2] + n * ((m & 31) * 255u / 31)) / 1020;
                v = (u16)((R_ >> 3) << 11 | (G_ >> 2) << 5 | B_ >> 3);
            }
        }
        aside[x * (END - TOP) + END - 1 - y] = lit(v);
    }
    if (b > t) for (x = l; x < r; x++) memcpy(fb + x * H + H - b, aside + x * (END - TOP) + END - b, (size_t)(b - t) * 2);
    if (r > l) GSPGPU_FlushDataCache(fb + l * H, (r - l) * H * 2);
}
/* where Sora is now, on the picture and turned as he is; false: not on it */
static bool sora(float *x, float *y, float *dx, float *dy) {
    const u8 *o = D_002E26A0[0];
    float p[3], f[3], n;
    if (!fm.there || !o || (step_ != STEADY && step_ != COMES) || kh1_n3ds_movie_on() || !D_002A6274 || !D_002A6288) return false;
    memcpy(p, o + 0x10, sizeof p); memcpy(f, o + 0x30, sizeof f);
    *x = fm.ox + p[0] * fm.scale; *y = fm.oy - p[2] * fm.scale;
    if (!(*x >= 0 && *x < W && *y >= TOP && *y < END)) return false;
    n = sqrtf(f[0] * f[0] + f[2] * f[2]);
    if (n > 1e-3f && n < 1e6f) { *dx = f[0] / n; *dy = -f[2] / n; } else { *dx = mk.dx; *dy = mk.dy; if (*dx == 0 && *dy == 0) *dy = -1; }
    return true;
}
/* (with the pen)  all: the whole of the map's part is asked for */
static void mark(u16 *fb, bool all) {
    float x = 0, y = 0, dx = 0, dy = -1;
    const bool now = sora(&x, &y, &dx, &dy);
    const int l = mk.l, t = mk.t, r = mk.r, b = mk.b, reach = has_key ? 18 : 8;
    const bool was = mk.on;
    if (fm.zoom && now) {
        int zl, zt;
        x = floorf(x * 2 + .5f); y = floorf((y - TOP) * 2 + .5f);
        zl = clip((int)x - W / 2, 0, W); zt = clip((int)y - (END - TOP) / 2, 0, END - TOP);
        if (zl != fm.left || zt != fm.top) all = true;
        fm.left = zl; fm.top = zt;
        x -= zl; y += TOP - zt;
    }
    else { x = floorf(x + .5f); y = floorf(y + .5f); }
    if (!all && now == was && (!now || (fabsf(x - mk.x) < .1f && fabsf(y - mk.y) < .1f && dx * mk.dx + dy * mk.dy > .9998f))) return;
    mk.on = now;
    if (now) { mk.x = x; mk.y = y; mk.dx = dx; mk.dy = dy; mk.l = (int)x - reach; mk.t = (int)y - reach; mk.r = (int)x + reach + 1; mk.b = (int)y + reach + 1; }
    if (all) paint_marked(fb, 0, TOP, W, END);
    else if (was && now && l < mk.r && mk.l < r && t < mk.b && mk.t < b) paint_marked(fb, l < mk.l ? l : mk.l, t < mk.t ? t : mk.t, r > mk.r ? r : mk.r, b > mk.b ? b : mk.b);
    else { if (was) { const bool k = mk.on; mk.on = false; paint_marked(fb, l, t, r, b); mk.on = k; } if (now) paint_marked(fb, mk.l, mk.t, mk.r, mk.b); }
}
/* the rest of the screen, on the writer's thread */
static void draw(void) {
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    const bool full = fm.dirty;
    if (!fb) return;
    LightLock_Lock(&pen);
    if (full) {
        fm.dirty = false;
        paint(fb, 0, 0, W, TOP); paint(fb, 0, END, W, H);
        GSPGPU_FlushDataCache(fb, W * H * 2);
        mark(fb, true);
    }
    else if (on && !titled && !hidden) mark(fb, false); /* (its thread may not be there) */
    if ((full || fps_shown != fps) && step_ == STEADY) number(fb);
    LightLock_Unlock(&pen);
}

void kh1_fieldmap_hide(bool h) { hidden = h; if (!h) fm.dirty = true; }
bool kh1_fieldmap_on(void) { return (on || titled) && !hidden; }
void kh1_fieldmap_fps(float f) { fps = (unsigned)(f * 10 + 0.5f); }
/* for a message that must be read (main.c stop), or a test's: the text screen, for good */
static volatile bool at_work; /* the writer's thread is drawing */
void kh1_fieldmap_off(void) {
    int n;
    have = on = begun = titled = false;
    for (n = 0; at_work && n < 150; n++) svcSleepThread(10000000); /* (the logo's first picture took longer than the message, and lay over it then) */
    titled = false;
}
void kh1_fieldmap_back(void) { if (!fm.pixels) return; kh1_title_leave(); crown(); have = on = begun = true; } /* after a message that was answered */
void kh1_fieldmap_start(void) {
    const bool charts = load("journal.map"); /* (every set has it) */
    { FILE *f; kh1_n3ds_card(CARD_MAP); if ((f = fopen("sdmc:/3ds/kh1/kh2key.bin", "rb"))) { fread(&key_, 1, sizeof key_, f); fclose(f); } kh1_n3ds_card(0);
      has_key = !memcmp(key_.magic, "K2KY", 4) && key_.w > 0 && key_.h > 0 && key_.w <= 32 && key_.h <= 32; }
    crown();
    have = on = begun = true;
    titled = kh1_title_tick(false);
    printf("kh1-n3ds: field map: %s, %s\n", charts ? "the charts are there" : "no charts on the card (/3ds/kh1/fieldmaps)", has_key ? "KH2's key" : "no key on the card: the diamond");
}

static int tap_x = -1, tap_y;
/* whether a touch there is the camera's (pad.c): not the title's, the header's or the zoom's */
bool kh1_fieldmap_free(int x, int y) { return !titled && !(have && y < TOP) && !(have && on && fm.there && x >= 210 && y >= END); }
void kh1_fieldmap_tap(int x, int y) { tap_y = y; tap_x = x; } /* (a test's finger) */

/* the marker's thread (main.c), after each picture of the lower screen, ahead of what lights it: nothing is drawn unless he moved or turned */
static void mark_now(void) {
    u16 *fb;
    if (hidden || !on || titled || !have || !fm.there || fm.dirty || !(fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL))) return;
    LightLock_Lock(&pen);
    if (!hidden && on && !titled && fm.there && !fm.dirty) mark(fb, false);
    LightLock_Unlock(&pen);
}
void kh1_fieldmap_marker(void *p) {
    (void)p;
    while (!kh1_n3ds_closing) { gspWaitForVBlank1(); if (!kh1_n3ds_closing) mark_now(); }
}

/* 20 times a second, on the writer's thread.  true: the player turned to the other screen (main.c draws the text again) */
static bool tick(void) {
    static bool touched;
    static unsigned n;
    if (hidden) return false;
    bool now = (hidKeysHeld() & KEY_TOUCH) != 0, tap = now && !touched && !(hidKeysHeld() & KEY_SELECT), live;
    char key[sizeof fm.key] = "";
    touched = now;
    if (begun && kh1_title_now()) {
        if (tap_x >= 0) { tap_x = -1; tap = true; }
        if (kh1_title_tick(tap)) { titled = true; return false; }
    }
    if (titled) { /* a room: the map, or the text without charts */
        titled = false;
        kh1_title_leave();
        fm.dirty = true;
        if (!on) return true;
    }
    if (!have) return false;
    if (tap || tap_x >= 0) {
        touchPosition p;
        hidTouchRead(&p);
        if (tap_x >= 0) { p.px = (u16)tap_x; p.py = (u16)tap_y; tap_x = -1; tap = true; }
        if (p.py < TOP) { on = !on; fm.dirty = true; if (!on) return true; }
        else if (on && fm.there && p.px >= 210 && p.py >= END) { fm.zoom = !fm.zoom; fm.dirty = true; }
        else tap = false;
    }
    if (!on || (++n % 2 && !tap && step_ == STEADY)) return false;
    live = !kh1_n3ds_movie_on() && D_002E26A0[0] && D_002A6274 && D_002A6288 && D_002A6294 > 0 && D_002A6294 <= 65535 && D_002A6298 > 0 && D_002A6298 <= 65535;
    if (live) {
        u32 h = hash((const u8 *)D_002A6288, 12, 2166136261u);
        h = hash(D_002A6274, 8, h);
        h = hash(D_002A6274 + (D_002A6294 - 1) * 20, 8, h);
        snprintf(key, sizeof key, "%04x-%04x-%08lx.map", (unsigned)D_002A6294, (unsigned)D_002A6298, h);
    }
    if (strcmp(fm.next, key)) strcpy(fm.next, key); /* (twice the same before it counts: a room may be half loaded) */
    else if (strcmp(fm.key, key)) {
        strcpy(fm.key, key);
        strcpy(goal, key);
        goal_live = live;
        if (step_ == STEADY || step_ == COMES) { step_ = GOING; step_n = 0; }
        else if (step_ == HEART && live) { light = 16; if (heart()) step_n = 0; } /* (its name now known: it stays a moment longer) */
    }
    if (step_ == STEADY && make_again && goal_live && !fm.there && !--make_again) { step_ = GOING; step_n = 0; } /* (there was no memory for the map: once more) */
    if (step_ != STEADY) {
        step_n++;
        switch (step_) {
        case GOING: light -= 3; if (light <= 0) { light = 0; step_n = 0; step_ = heart() ? HEART_COMES : HEART_GOES; } break;
        case HEART_COMES: light += 3; if (light >= 16) { light = 16; step_n = 0; step_ = HEART; } break;
        case HEART: if (step_n >= (goal_live ? 14 : 60)) { step_n = 0; step_ = HEART_GOES; } break;
        case HEART_GOES:
            light -= 3;
            if (light <= 0) {
                light = 0;
                fm.there = goal_live && load(goal);
                if (fm.there) load_fine(goal);
                else if (goal_live) { /* (the crowned heart stands there while the port draws: nothing else writes on the screen meanwhile) */
                    crown(); light = 12; draw();
                    fm.there = make(goal);
                    light = 0;
                }
                if (goal_live) printf("kh1-n3ds: field map: %s %s\n", goal, fm.there ? "shown" : "has no chart");
                if (!fm.there) crown();
                step_ = COMES;
            }
            break;
        case COMES: light += 2; if (light >= 16) { light = 16; step_ = STEADY; } break;
        }
        fm.dirty = true;
    }
    { const bool d = (!fm.there && step_ != HEART_COMES && step_ != HEART && step_ != HEART_GOES) || kh1_n3ds_movie_on() || (live && (kh1_pause_up == 1 || kh1_pause_menu != 0)); if (d != dim) { dim = d; fm.dirty = true; } } /* (and while a film plays) */
    if (fm.zoom && !(fm.there && live)) { fm.zoom = false; fm.dirty = true; }
    draw();
    return false;
}

/* a test's look at the lower screen */
void kh1_fieldmap_keep(const char *path) {
    const u16 *fb = (const u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    FILE *f = fopen(path, "wb");
    int x, y;
    static u16 still[W * H];
    if (!f) return;
    LightLock_Lock(&pen); /* (between two of the marker's drawings) */
    if (fb) memcpy(still, fb, sizeof still);
    LightLock_Unlock(&pen);
    fb = still;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (y = 0; y < H; y++) for (x = 0; x < W; x++) { u16 v = fb[x * H + H - 1 - y]; u8 c[3] = { (u8)((v >> 11) * 255 / 31), (u8)((v >> 5 & 63) * 255 / 63), (u8)((v & 31) * 255 / 31) }; fwrite(c, 1, 3, f); }
    fclose(f);
}
bool kh1_fieldmap_tick(void) { bool r; at_work = true; __dmb(); r = tick(); __dmb(); at_work = false; return r; }
