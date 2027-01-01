/* The room tour, a test of speed: goes to each room of a list, stands Sora on spots spread over the whole of its floor, its corners too, turns
 * the camera once round at each and writes down how fast the pictures came.  KH1_N3DS_TOUR="W,R,E;W,R,E;..." (world, room, entrance) with a
 * button script that loads a save (main.c: L and R held while the game starts, for the console).  Nothing is saved. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "seen.h"
#include "platform/room.h"
#include "data/data_002A.h"
#include "data/pieces/D_002A6238.h"
#include "data/pieces/D_002A624C.h"

extern s32 D_002BC128, D_002BC130, D_0037A378;
extern u8 *D_002E26A0[];
extern int kh1_skip_scenes;
unsigned long kh1_host_frame(void);
void kh1_n3ds_say(int row, const char *s);
void kh1_n3ds_shot(unsigned long at);

#define ROOMS 96
#define SPOTS 24
#define PTS 6000
typedef struct { f32 x, y, z; } P;
static struct { s16 w, r, e, a; } room[ROOMS]; /* a: which of its scenes (the save's table of them), -1 as the save has it */
static struct { f32 low; s16 in_time, spot; } result[ROOMS];
static P pt[PTS], spot[SPOTS];
static u8 high[PTS]; /* there is ground under it: the top of a shelf, a wall, a storey */
static int rooms = -1, at, nspot, k, want = 8, stay = 180, shots, hold = 1 << 30, only;
static enum { LOAD, ASK, ARRIVE, STAND, DONE } st;
static unsigned long since;
static u16 buttons;
static int cam;

/* ---- the pictures' times (main.c kh1_n3ds_shown, on the graphics side) */
static volatile unsigned gen;
static struct { unsigned gen, n, in_time, sum, most, last[15], worst15, tris, draws; struct { unsigned sum, last[15], worst15; } side[4]; } t;
/* us: since the picture before; side: of that, the graphics side at work, the drawing thread at work, the game waiting for the first, the game at work */
static QueueSeen seen0; /* the screen's own count when this spot's began */
void kh1_n3ds_tour_note(unsigned us, const unsigned side[4], unsigned tris, unsigned draws) {
    unsigned i, k, s = 0;
    if (rooms <= 0) return;
    if (t.gen != gen) { memset(&t, 0, sizeof t); t.gen = gen; seen0 = queue_seen; return; } /* (the one across the jump is no measure) */
    for (k = 0; k < 4; k++) { t.side[k].last[t.n % 15] = side[k]; t.side[k].sum += side[k]; }
    if (tris > t.tris) t.tris = tris;
    if (draws > t.draws) t.draws = draws;
    t.last[t.n++ % 15] = us;
    t.in_time += us <= 36000;
    t.sum += us;
    if (us > t.most) t.most = us;
    if (t.n < 15) return;
    for (i = 0; i < 15; i++) s += t.last[i];
    if (s > t.worst15) t.worst15 = s;
    for (k = 0; k < 4; k++) {
        for (s = i = 0; i < 15; i++) s += t.side[k].last[i];
        if (s > t.side[k].worst15) t.side[k].worst15 = s;
    }
}

static P vert(int i) { const f32 *v = ((Vec3_2a624c *)D_002A624C)[i].x; P p = { v[0], v[1], v[2] }; return p; }
static f32 dist2(P a, P b) { f32 x = a.x - b.x, y = a.y - b.y, z = a.z - b.z; return x * x + y * y + z * z; }
static s16 *up;
static int top(int i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; }
/* 2026-12-30: the floor he can walk to from where he came in: pieces that hang together, and those a step apart.  Without it half of the spots were
 * behind the walls, on floors that are never seen: nothing to draw there, and the room's speed looked better than it is.  -1: not to be told */
static int walkable(const u8 *fl, int nv, P from) {
    int i, j, near = -1;
    for (i = 0; i < nv; i++) if (fl[i] && (near < 0 || dist2(vert(i), from) < dist2(vert(near), from))) near = i;
    if (near < 0 || dist2(vert(near), from) > 800.0f * 800.0f) return -1;
    for (i = 0; i < nv; i++) if (fl[i]) {
        const P a = vert(i);
        for (j = i + 1; j < nv; j++) if (fl[j]) {
            const f32 *b = ((Vec3_2a624c *)D_002A624C)[j].x;
            const f32 x = b[0] - a.x, y = b[1] - a.y, z = b[2] - a.z;
            if (x < 60.0f && x > -60.0f && y < 60.0f && y > -60.0f && z < 60.0f && z > -60.0f) up[top(j)] = (s16)top(i);
        }
    }
    return near;
}

/* spots on the floor (up is -y), as far from each other as they can be */
static void choose(P from) {
    int i, j, n = D_002A6258, nv = 0, floors = 0, np = 0, pass, lids = 0, above = 0, o0, all = want;
    f32 *area, big = 0, total = 0;
    u8 *fl;
    int walk = getenv("KH1_N3DS_TOURALL") ? -1 : -2;
    const f32 lowest = getenv("KH1_N3DS_TOURMAXY") ? (f32)atof(getenv("KH1_N3DS_TOURMAXY")) : 1e9f; /* (ground under it is none: a sea's) */
    f32 lx = 1e9f, hx = -1e9f, lz = 1e9f, hz = -1e9f;
    nspot = 0;
    for (i = 0; i < n; i++) for (j = 0; j < 4; j++) if (D_002A6238[i].v[j] >= nv) nv = D_002A6238[i].v[j] + 1;
    up = malloc(nv * 2 + 2);
    area = calloc(nv + 1, sizeof *area);
    fl = calloc(nv + 1, 1);
    if (!up || !area || !fl || !n) { printf("kh1-tour: no floor to choose from (%d)\n", n); free(up); free(area); free(fl); return; }
    for (i = 0; i < nv; i++) up[i] = (s16)i;
    for (pass = 0; pass < 3; pass++) { /* the pieces of floor that hang together; how large each is; points on the large ones */
        if (pass == 1 && walk == -2) walk = walkable(fl, nv, from);
        for (i = 0; i < n; i++) {
            const s16 *v = D_002A6238[i].v;
            int q = v[3] >= 0 ? 4 : 3, c[4] = { v[0], v[1], v[2], v[3] };
            P p[4], m = { 0, 0, 0 };
            f32 ux, uy, uz, wx, wy, wz, nx, ny, nz, len;
            if (v[3] == -2) { c[0] = v[2]; c[2] = v[0]; }
            for (j = 0; j < q; j++) { p[j] = vert(c[j]); m.x += p[j].x / q; m.y += p[j].y / q; m.z += p[j].z / q; }
            ux = p[1].x - p[0].x; uy = p[1].y - p[0].y; uz = p[1].z - p[0].z;
            wx = p[2].x - p[0].x; wy = p[2].y - p[0].y; wz = p[2].z - p[0].z;
            nx = uy * wz - uz * wy; ny = uz * wx - ux * wz; nz = ux * wy - uy * wx;
            len = sqrtf(nx * nx + ny * ny + nz * nz);
            if (!pass && shots && len > 40000.0f && fabsf(ny) > 0.85f * len) printf("kh1-tour: flat %d form %d %s at %.0f %.0f %.0f area %.0f attr %08x\n", i, v[3] < 0 ? v[3] : 4, ny < 0 ? "up" : "down", m.x, m.y, m.z, len * (q == 4 ? 1.0f : 0.5f), D_002A6238[i].f.w);
            if (!(len > 1.0f) || !(fabsf(ny) > 0.85f * len) || m.y > lowest) continue; /* (either way up: the pieces are wound both ways) */
            if (len * (q == 4 ? 1.0f : 0.5f) > 1e6f) { /* a lid over the room: one large piece with others under it */
                f32 bx = fabsf(p[0].x - m.x), bz = fabsf(p[0].z - m.z);
                int o, under = 0;
                for (o = 0; o < n && !under; o++) if (o != i) { P w = vert(D_002A6238[o].v[0]); under = w.y > m.y + 150.0f && fabsf(w.x - m.x) < bx && fabsf(w.z - m.z) < bz; }
                if (under) { lids += !pass; continue; }
            }
            if (!pass) { floors++; fl[c[0]] = 1; for (j = 1; j < q; j++) { fl[c[j]] = 1; up[top(c[j])] = (s16)top(c[0]); } }
            else if (pass == 1) { f32 *a = &area[top(c[0])]; *a += len * (q == 4 ? 1.0f : 0.5f); total += len * (q == 4 ? 1.0f : 0.5f); if (*a > big) big = *a; }
            else if ((walk >= 0 ? top(c[0]) == top(walk) : area[top(c[0])] >= big * 0.04f) && len > 4000.0f) {
                if (np < PTS) pt[np++] = m;
                for (j = 0; j < q && np < PTS; j++) { P o = { m.x + (p[j].x - m.x) * 0.7f, m.y + (p[j].y - m.y) * 0.7f, m.z + (p[j].z - m.z) * 0.7f }; pt[np++] = o; }
            }
        }
    }
    free(up);
    free(area);
    free(fl);
    if (!np) { printf("kh1-tour: no floor large enough (%d of %d pieces)\n", floors, n); return; }
    for (i = j = 0; i < np; i++) {
        if (dist2(pt[i], from) < dist2(pt[j], from)) j = i;
        if (pt[i].x < lx) lx = pt[i].x;
        if (pt[i].x > hx) hx = pt[i].x;
        if (pt[i].z < lz) lz = pt[i].z;
        if (pt[i].z > hz) hz = pt[i].z;
    }
    for (i = 0; i < np; i++) {
        int o;
        high[i] = 0;
        for (o = 0; o < np && !high[i]; o++) { f32 x = pt[o].x - pt[i].x, z = pt[o].z - pt[i].z; high[i] = pt[o].y - pt[i].y > 150.0f && x * x + z * z < 200.0f * 200.0f; }
        above += high[i];
    }
    for (i = j = 0, o0 = -1; i < np; i++) if (!high[i] && (o0 < 0 || dist2(pt[i], from) < dist2(pt[o0], from))) o0 = i;
    spot[nspot++] = pt[o0 < 0 ? 0 : o0];
    while (nspot < want) {
        int low = nspot < want - want / 4; /* (three in four on the ground itself) */
        f32 far = 0;
        int o = -1, s;
        for (i = 0; i < np; i++) {
            f32 d = 1e30f, e;
            if (low && high[i]) continue;
            for (s = 0; s < nspot; s++) if ((e = dist2(pt[i], spot[s])) < d) d = e;
            if (d > far) far = d, o = i;
        }
        if (o < 0 || far < 100.0f * 100.0f) { if (low) { want -= 1; continue; } break; }
        spot[nspot++] = pt[o];
    }
    { /* the room's name among the lower screen's charts (FieldMap): its counts and a hash of its first and last pieces */
        extern s32 D_002A625C;
        const u8 *b[3] = { (const u8 *)D_002A624C, (const u8 *)&D_002A6238[0], (const u8 *)&D_002A6238[n - 1] };
        u32 h = 2166136261u;
        for (i = 0; i < 3; i++) for (j = 0; j < (i ? 8 : 12); j++) h = (h ^ b[i][j]) * 16777619u;
        printf("kh1-tour: chart %d %d %04x-%04x-%08x\n", (int)D_002BC128, (int)D_002BC130, (unsigned)n, (unsigned)D_002A625C, (unsigned)h);
    }
    printf("kh1-tour: room %d %d: %d of %d pieces are floor (%d lids), %.0f by %.0f; %d spots from %d points (%d high); arrived %.0f %.0f %.0f%s\n", (int)D_002BC128, (int)D_002BC130, floors, n, lids, hx - lx, hz - lz, nspot, np, above,
           from.x, from.y, from.z, walk >= 0 ? ", floor he can walk to" : ", ANY floor");
    want = all;
}

static P here(void) { const f32 *p = (const f32 *)(D_002E26A0[0] + 0x10); P o = { p[0], p[1], p[2] }; return o; }
static void place(P p) { /* (host/null/pad.c fx place: the position and its copies) */
    static const u32 off[] = { 0x10, 0x50, 0x100, 0x260, 0x2e0, 0x320 };
    extern f32 kh1_cam_eye[4] __asm__("D_002E2780"), kh1_cam_at[4] __asm__("D_002E2790"); /* (src/camera/fieldcam.c) */
    P o = here();
    f32 d[3];
    u32 i;
    /* the camera with him: left behind, the walls round it keep it there (Destiny Islands was measured from inside its shack) */
    d[0] = p.x - o.x; d[1] = p.y - 4.0f - o.y; d[2] = p.z - o.z;
    for (i = 0; i < 3; i++) { kh1_cam_eye[i] += d[i]; kh1_cam_at[i] += d[i]; }
    for (i = 0; i < sizeof off / sizeof *off; i++) { f32 *q = (f32 *)(D_002E26A0[0] + off[i]); q[0] = p.x; q[1] = p.y - 4.0f; q[2] = p.z; }
}
/* a test's (main.c frail): he stands before that enemy */
void kh1_n3ds_beside(const f32 *e) { P o = here(), p; f32 x = o.x - e[0], z = o.z - e[2], n = x * x + z * z; n = n > 1.0f ? 70.0f / __builtin_sqrtf(n) : 0.0f; p.x = e[0] + x * n; p.y = e[1] + 4.0f; p.z = e[2] + z * n; place(p); }
/* a test's (main.c): 0: this place is kept, 1: he goes back to it */
void kh1_n3ds_back(int go) { static P kept; if (go) place(kept); else kept = here(); }
/* a test's (main.c): he is FAR from that point, as high as it lies less the reach of his arms (up is -y) */
void kh1_n3ds_reach(const f32 *e, f32 far) {
    P o = here(), p;
    static const f32 DIR[8][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}, {0.7f, 0.7f}, {-0.7f, 0.7f}, {-0.7f, -0.7f}, {0.7f, -0.7f}};
    static unsigned turn; /* (from another side each time: one side may be a wall) */
    f32 x = o.x - e[0], z = o.z - e[2], n = x * x + z * z;
    n = n > 1.0f ? far / __builtin_sqrtf(n) : 0.0f;
    if (turn++ % 3) { x = DIR[turn & 7][0]; z = DIR[turn & 7][1]; n = far; }
    p.x = e[0] + x * n; p.z = e[2] + z * n; p.y = e[1] + 60.0f;
    place(p);
}
/* a test's (main.c): he is put down at X, Z, on the floor that is nearest to his own height there */
void kh1_n3ds_put_at(f32 x, f32 z, f32 floor) { /* floor: 99999 when it is not known */
    const P o = here();
    P p = o;
    f32 best = 1e30f;
    int i;
    for (i = 0; i < D_002A6258; i++) {
        const P v = vert(i);
        const f32 dx = v.x - x, dz = v.z - z, dy = v.y - o.y, d = dx * dx + dz * dz + dy * dy * 0.25f;
        if (d < best) { best = d; p.y = v.y; }
    }
    if (floor < 99998.0f) p.y = floor;
    p.x = x; p.z = z; p.y -= 60.0f; /* (up is -y: he lands) */
    place(p);
}
static void go(int s, unsigned long f) { st = s; since = f; }

int kh1_n3ds_tour_cam(void) { return rooms > 0 && st == STAND ? cam : 0; }
int kh1_n3ds_tour_done(void) { return rooms > 0 && st == DONE; }
/* once a pad's read, before the game looks: 1: the tour has the pad, *b its buttons (platform/pad.h's bits) */
int kh1_n3ds_tour(u16 *b) {
    unsigned long f = kh1_host_frame();
    char s[96];
    if (rooms < 0) {
        const char *e = getenv("KH1_N3DS_TOUR");
        int w, r, en, n;
        rooms = 0;
        while (e && rooms < ROOMS && sscanf(e, "%d,%d,%d%n", &w, &r, &en, &n) == 3) {
            room[rooms].w = (s16)w; room[rooms].r = (s16)r; room[rooms].e = (s16)en; room[rooms].a = -1;
            { int a, m; if (sscanf(e + n, ",%d%n", &a, &m) == 1) { room[rooms].a = (s16)a; n += m; } }
            rooms++;
            e += n;
            if (*e == ';') e++;
        }
        if (getenv("KH1_N3DS_TOURSPOTS")) want = atoi(getenv("KH1_N3DS_TOURSPOTS"));
        if (getenv("KH1_N3DS_TOURSTAY")) stay = atoi(getenv("KH1_N3DS_TOURSTAY"));
        shots = getenv("KH1_N3DS_TOURSHOTS") != NULL;
        if (getenv("KH1_N3DS_TOURHOLD")) hold = atoi(getenv("KH1_N3DS_TOURHOLD"));   /* the camera stops there: a heavy view, held */
        if (getenv("KH1_N3DS_TOURONLY")) only = atoi(getenv("KH1_N3DS_TOURONLY")); /* that spot alone */
        if (want > SPOTS) want = SPOTS;
        if (rooms) { kh1_skip_scenes = 1; printf("kh1-tour: %d rooms, %d spots, %d vblanks each\n", rooms, want, stay); }
    }
    if (!rooms) return 0;
    buttons = 0;
    cam = 0;
    if (st == LOAD) {
        if (f < 2400 || !D_002E26A0[0] || !D_002BC128) return 0; /* (the script has the pad: the title, the save) */
        go(ASK, f);
    }
    *b = 0;
    if (st == DONE) return 1;
    if (st == ASK) {
        if (at == rooms) { go(DONE, f); printf("kh1-tour: done\n"); fflush(stdout); kh1_n3ds_say(9, " The speed test is done: press HOME."); return 1; }
        snprintf(s, sizeof s, " Speed test: room %d of %d", at + 1, rooms);
        kh1_n3ds_say(9, s);
        kh1_room_goto_done = 0;
        if (room[at].a >= 0) { extern void func_00111600(s32, s32, u8); func_00111600(room[at].w, room[at].r, (u8)room[at].a); }
        kh1_room_goto_arm(room[at].w, room[at].r, room[at].e);
        go(ARRIVE, f);
        return 1;
    }
    if (st == ARRIVE) {
        static unsigned long stood;
        static int gone;
        if (f == since + 1) gone = 0;
        if (kh1_room_goto_done && !D_002E26A0[0]) gone = 1; /* (the old room's Sora: the new one is on its way) */
        if (D_002BC128 == room[at].w && D_002BC130 == room[at].r && D_002E26A0[0] && gone) {
            if (D_0037A378 && f % 40 < 3 && stood < 900) *b = 0x0008; /* an event: START */
            if (++stood > 120 && (!(D_0037A378 & 2) || stood > 900)) {
                stood = 0;
                choose(here());
                { /* KH1_N3DS_TOURAT=x,y,z;x,y,z..: those spots, for a fight that waits for him at a place */
                    const char *e = getenv("KH1_N3DS_TOURAT");
                    P q;
                    if (e) for (nspot = 0; nspot < SPOTS && sscanf(e, "%f,%f,%f", &q.x, &q.y, &q.z) == 3; ) { spot[nspot++] = q; if (!(e = strchr(e, ';'))) break; e++; }
                }
                k = only && only <= nspot ? (nspot = only) - 1 : 0;
                result[at].low = 999;
                result[at].spot = -1;
                go(STAND, f);
                if (!nspot) { at++; go(ASK, f); }
            }
        } else stood = 0;
        if (f - since > 1800) { printf("kh1-tour: room %d %d: not reached\n", room[at].w, room[at].r); stood = 0; at++; go(ASK, f); }
        return 1;
    }
    if (!D_002E26A0[0] || D_002BC130 != room[at].r) { /* (a door or a fall took him to another room) */
        if (f - since > 600) { printf("kh1-tour: room %d %d: left at spot %d\n", room[at].w, room[at].r, k + 1); at++; go(ASK, f); }
        return 1;
    }
    cam = f - since < (unsigned)hold ? 127 : 0;
    if (f - since < 4) { place(spot[k]); if (f == since) gen++; }
    if (f - since == 10) gen++; /* (from here on) */
    { /* (a slow room's pictures miss single vblanks: the first one from there on) */
        static unsigned shot_of;
        if (shots && shot_of != since && f - since >= (unsigned)stay / 2) { shot_of = since; kh1_n3ds_shot(f); }
        static unsigned long next;
        if (f - since < 3) next = 0;
        if (shots && f - since >= next) {
            next = f - since + 40;
            extern f32 kh1_cam_eye[4] __asm__("D_002E2780"), kh1_cam_at[4] __asm__("D_002E2790");
            P p = here();
            printf("kh1-cam: spot %d +%lu: he %.0f %.0f %.0f, eye %.0f %.0f %.0f, at %.0f %.0f %.0f\n", k + 1, f - since, p.x, p.y, p.z, kh1_cam_eye[0], kh1_cam_eye[1], kh1_cam_eye[2], kh1_cam_at[0], kh1_cam_at[1], kh1_cam_at[2]);
        }
    }
    if (f - since >= (unsigned)stay) {
        P p = here();
        f32 low = t.worst15 ? 15e6f / t.worst15 : t.n ? t.n * 1e6f / t.sum : 0;
        printf("kh1-tour: %d %d spot %d of %d at %.0f %.0f %.0f: %u pictures, %u in time, %.1f ms each, the slowest %.0f, the lowest %.1f a second; ms a picture, all and the worst 15: graphics side %.1f %.1f, drawing %.1f %.1f, the game waited %.1f %.1f; most %u triangles, %u draws; the game itself %.1f %.1f; he is %.0f away\n", room[at].w, room[at].r, k + 1, nspot,
               spot[k].x, spot[k].y, spot[k].z, t.n, t.in_time, t.n ? t.sum / 1000.0 / t.n : 0.0, t.most / 1000.0, low,
               t.n ? t.side[0].sum / 1000.0 / t.n : 0.0, t.side[0].worst15 / 15000.0, t.n ? t.side[1].sum / 1000.0 / t.n : 0.0, t.side[1].worst15 / 15000.0, t.n ? t.side[2].sum / 1000.0 / t.n : 0.0, t.side[2].worst15 / 15000.0, t.tris, t.draws, t.n ? t.side[3].sum / 1000.0 / t.n : 0.0, t.side[3].worst15 / 15000.0,
               sqrtf(dist2(p, spot[k])));
        {
            const QueueSeen q = queue_seen;
            const unsigned n = q.n - seen0.n;
            if (n) printf("kh1-seen: %d %d spot %d: of %u pictures %u on the beat, a vblank late %u, two %u, more %u; done %.1f ms before they were seen\n", room[at].w, room[at].r, k + 1, n, q.late[0] - seen0.late[0],
                          q.late[1] - seen0.late[1], q.late[2] - seen0.late[2], q.late[3] - seen0.late[3], (q.spare_us - seen0.spare_us) / 1000.0 / n);
            if (getenv("KH1_N3DS_BEATLOG")) { /* a test: every picture's vblanks, ms waited, ms the game was behind */
                unsigned i;
                printf("kh1-beat: %d %d spot %d:", room[at].w, room[at].r, k + 1);
                for (i = n < 200 ? n : 200; i--;) { const QueueLine *l = &queue_line[(q.n - i) & 255]; printf(" %u/%u/%d", l->gap, l->wait, l->late); }
                printf("\n");
            }
        }
        if (low && low < result[at].low) { result[at].low = low; result[at].spot = (s16)(k + 1); }
        since = f;
        if (++k == nspot) {
            printf("kh1-tour: room %d %d: the lowest %.1f a second, at spot %d\n", room[at].w, room[at].r, result[at].low, result[at].spot);
            fflush(stdout);
            snprintf(s, sizeof s, " Room %d,%d: lowest %.1f FPS", room[at].w, room[at].r, result[at].low);
            kh1_n3ds_say(11, s);
            at++;
            go(ASK, f);
        }
    }
    if (st == STAND && getenv("KH1_N3DS_TOURHIT") && f % 24 < 3) *b |= 0x2000; /* he hits */
    if (st == STAND && getenv("KH1_N3DS_TOURLOCK") && f - since >= 40 && f - since < 44) *b |= 0x0800; /* R1: the camera keeps the enemy in view */
    return 1;
}
