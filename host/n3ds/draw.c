/* The drawing thread (draw.h). */
#include <3ds.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include "n3ds.h"
#include "draw.h"
#include "queue.h"
#include "render.h"

enum { SKIP = 1, SOURCE, PALETTE, FREE, BEGIN, VERTICES, TARGET, DRAW, KEPT, PUT, BLIT, OVERLAY, FILM, END, SPENT };
#define WORDS (1u << 16) /* 256 KiB of orders: a picture of 950 draws takes 130 */
static u32 *ring;
static volatile u32 head, tail; /* words given and done, counting up */
static u32 wpos;                /* the producer's, given at the next publish */
static LightEvent work;
static bool runs, on;           /* the thread was made; the orders go to it; else every order is carried out at once by its giver */
static volatile u32 begun;
static u32 frames;
unsigned dq_us_busy, dq_us_chip, dq_us_wait;

typedef struct { unsigned id, w, h, fmt, texa; const void *px; u32 sum; } OSource;
typedef struct { unsigned id; u32 col[256]; } OPalette;
typedef struct { const void *base; size_t n, room; } OVertices;
typedef struct { unsigned tgt, rt, w, h, clear; } OTarget;
typedef struct { Kf3Draw d; int pal; const float *mats; const void *verts; const void *idx; unsigned mlo, narrow, by; uint32_t byc, list; } ODraw;
typedef struct { int tgt; float x, y, w, h; unsigned h0; uint32_t *px; unsigned pw, ph; } OPut;
typedef struct { int tgt; float x, y, w, h; int src; float sx, sy; } OBlit;
typedef struct { void *t; unsigned w, h; } OFilm;

/* ---- the pictures' memory (draw.h) ---- */
#define UNIT 1024u
#define ORDERS 11 /* 1 KiB .. 1 MiB */
typedef struct Free { struct Free *next, *prev; } Free;
static u8 *arena, *state; /* a unit's: 0x80 | order where a taken block starts, 0x40 | order where a free one does, else 0 */
static u32 units;
static Free lists[ORDERS];
static LightLock px_lock;
size_t px_used;
static void put_free(u32 at, u32 o) {
    Free *f = (Free *)(arena + at * UNIT);
    f->next = lists[o].next; f->prev = &lists[o];
    lists[o].next->prev = f; lists[o].next = f;
    state[at] = (u8)(0x40 | o);
}
static void take_out(Free *f) { f->prev->next = f->next; f->next->prev = f->prev; }
bool px_start(size_t bytes) {
    u32 o, at;
    units = (u32)(bytes / UNIT) & ~((1u << (ORDERS - 1)) - 1);
    LightLock_Init(&px_lock);
    for (o = 0; o < ORDERS; o++) lists[o].next = lists[o].prev = &lists[o];
    if (!(arena = memalign(UNIT, (size_t)units * UNIT)) || !(state = calloc(units, 1))) { arena = NULL; units = 0; return false; }
    for (at = 0; at < units; at += 1u << (ORDERS - 1)) put_free(at, ORDERS - 1);
    return true;
}
void *kh1_n3ds_keep_alloc(unsigned long n); /* main.c */
void *px_alloc(size_t n) {
    u32 o = 0, k, at;
    Free *f;
    while (o < ORDERS && ((size_t)UNIT << o) < n) o++;
    if (n < UNIT / 2 || !arena) return malloc(n);
    if (o == ORDERS) return kh1_n3ds_keep_alloc(n);
    LightLock_Lock(&px_lock);
    for (k = o; k < ORDERS && lists[k].next == &lists[k]; k++) ;
    if (k == ORDERS) { LightLock_Unlock(&px_lock); return kh1_n3ds_keep_alloc(n); } /* full: the heap, while it has a piece as large and some to spare */
    f = lists[k].next;
    take_out(f);
    at = (u32)((u8 *)f - arena) / UNIT;
    while (k > o) { k--; put_free(at + (1u << k), k); }
    state[at] = (u8)(0x80 | o);
    px_used += (size_t)UNIT << o;
    LightLock_Unlock(&px_lock);
    return f;
}
void px_free(void *p) {
    u32 at, o, b;
    if (!p) return;
    if (!arena || (u8 *)p < arena || (u8 *)p >= arena + (size_t)units * UNIT) { free(p); return; }
    LightLock_Lock(&px_lock);
    at = (u32)((u8 *)p - arena) / UNIT;
    o = state[at] & 0x3F;
    if (!(state[at] & 0x80) || o >= ORDERS) { LightLock_Unlock(&px_lock); printf("kh1-n3ds: a picture's block given back twice (%p)\n", p); return; }
    px_used -= (size_t)UNIT << o;
    state[at] = 0;
    for (; o + 1 < ORDERS && state[b = at ^ (1u << o)] == (0x40 | o); o++) {
        take_out((Free *)(arena + b * UNIT));
        state[b] = 0;
        at &= ~(1u << o);
    }
    put_free(at, o);
    LightLock_Unlock(&px_lock);
}

/* ---- the chip stopped: what it was given, for a look on a computer (tools/n3ds/freeze.py) ---- */
volatile bool dq_boxed;
static u32 begins[3]; /* where the last frames' orders begin in the ring */
static void black_box(u32 from, u32 to) {
    FILE *f = fopen("sdmc:/3ds/kh1/freeze.bin", "wb");
    u32 t = from, n = 0;
    if (!f) return;
    fwrite("KH1FREEZ", 1, 8, f);
    while ((s32)(to - t) > 0) {
        const u32 *op = ring + (t & (WORDS - 1));
        u32 head_[4] = { op[0], 0, 0, 0 };
        if (op[1] < 2 || op[1] > WORDS) break;
        if (op[0] == TARGET) {
            fwrite(head_, 4, 4, f);
            fwrite(op + 2, 1, sizeof(OTarget), f);
        } else if (op[0] == DRAW || op[0] == KEPT) {
            const ODraw *o = (const ODraw *)(op + 2);
            const u8 *v = o->verts;
            u32 i;
            head_[1] = o->d.nv; head_[2] = o->d.nmat; head_[3] = o->mlo;
            fwrite(head_, 4, 4, f);
            fwrite(&o->d, 1, sizeof o->d, f);
            fwrite(o->mats, 64, o->d.nmat - o->mlo, f);
            for (i = 0; i < o->d.nv; i++) fwrite(v + 32 * (o->idx ? ((const u16 *)o->idx)[i] : i), 32, 1, f);
            n++;
        }
        t += op[1];
    }
    fclose(f);
    printf("kh1-n3ds: the stopped picture's %lu draws are in freeze.bin (%u bytes a draw's head)\n", n, (unsigned)sizeof(Kf3Draw));
    fflush(stdout);
}

static u32 pic_at;    /* where this picture's orders begin, counting up */
volatile int kh1_chip_want;
/* a test's picture for the chip test (chiptest/main.c): every order with what it points at (KH1_N3DS_CHIPDUMP=vblank, in the emulator) */
static void dump_rec(FILE *f, u32 kind, const void *a, u32 na, const void *b, u32 nb, const void *c, u32 nc, const void *d, u32 nd) {
    u32 h[2] = { kind, na + nb + nc + nd }, z = 0;
    fwrite(h, 4, 2, f);
    fwrite(a, 1, na, f);
    if (nb) fwrite(b, 1, nb, f);
    if (nc) fwrite(c, 1, nc, f);
    if (nd) fwrite(d, 1, nd, f);
    fwrite(&z, 1, (4 - (h[1] & 3)) & 3, f);
}
static void dump(u32 to, unsigned long at) {
    static u8 src_done[GPU_SOURCES], pal_done[GPU_PALETTES];
    char path[64];
    FILE *f;
    u32 t = pic_at, n = 0;
    snprintf(path, sizeof path, "sdmc:/3ds/kh1/chip_%05lu.bin", at);
    if (!(f = fopen(path, "wb"))) return;
    fwrite("CHP1", 1, 4, f);
    memset(src_done, 0, sizeof src_done);
    memset(pal_done, 0, sizeof pal_done);
    while ((s32)(to - t) > 0) {
        const u32 *op = ring + (t & (WORDS - 1));
        t += op[1];
        if (op[0] == TARGET) dump_rec(f, 3, op + 2, sizeof(OTarget), 0, 0, 0, 0, 0, 0);
        else if (op[0] == PALETTE) { const OPalette *o = (const OPalette *)(op + 2); dump_rec(f, 2, o, 4 + 1024, 0, 0, 0, 0, 0, 0); pal_done[o->id] = 1; }
        else if (op[0] == BLIT) dump_rec(f, 6, op + 2, sizeof(OBlit), 0, 0, 0, 0, 0, 0);
        else if (op[0] == DRAW || op[0] == KEPT) {
            const ODraw *o = (const ODraw *)(op + 2);
            u32 w[7], lo = ~0u, hi = 0, i, nm = o->d.nmat - o->mlo;
            const u16 *ix = o->idx;
            u16 *own = NULL;
            if (o->d.tex >= 0 && (u32)o->d.tex < GPU_SOURCES && !src_done[o->d.tex]) {
                u32 s[5], bytes;
                const void *px = gpu_source_of((unsigned)o->d.tex, s, &bytes);
                src_done[o->d.tex] = 1;
                if (px) dump_rec(f, 1, s, 20, px, bytes, 0, 0, 0, 0);
            }
            if (o->pal >= 0 && !pal_done[o->pal]) { u32 id = (u32)o->pal; dump_rec(f, 2, &id, 4, gpu_palette_of(id), 1024, 0, 0, 0, 0); pal_done[o->pal] = 1; }
            if (ix) {
                for (i = 0; i < o->d.nv; i++) { if (ix[i] < lo) lo = ix[i]; if (ix[i] > hi) hi = ix[i]; }
                own = malloc(o->d.nv * 2);
                for (i = 0; i < o->d.nv; i++) own[i] = (u16)(ix[i] - lo);
            } else { lo = 0; hi = o->d.nv - 1; }
            w[0] = (u32)o->pal; w[1] = o->mlo; w[2] = nm; w[3] = o->by; w[4] = o->byc; w[5] = hi - lo + 1; w[6] = ix ? o->d.nv : 0;
            { /* (the head and the seven words as one) */
                u8 head_[sizeof(Kf3Draw) + sizeof w];
                memcpy(head_, &o->d, sizeof o->d);
                memcpy(head_ + sizeof o->d, w, sizeof w);
                dump_rec(f, ix ? 5 : 4, head_, sizeof head_, o->mats, nm * 64, (const u8 *)o->verts + lo * o->d.stride, w[5] * o->d.stride, own, ix ? o->d.nv * 2 : 0);
            }
            free(own);
            n++;
        }
    }
    fclose(f);
    printf("kh1-n3ds: %s: a picture of %lu draws for the chip test\n", path, n);
    fflush(stdout);
}
static bool open; /* the chip takes this frame, and it is being listed */

/* (gpu.c gpu_again_due) the draws on the 3D target once more: the plain shapes and the sea, not the skins, which are bent anew each time */
static void draws_again(int way) {
    u32 t = pic_at, n = 0;
    bool there = false, any = false;
    for (;; n++) {
        const u32 *op = ring + (t & (WORDS - 1));
        if (op[0] == END || op[1] < 2 || n > 20000) break;
        if (op[0] == TARGET) { const OTarget *o = (const OTarget *)(op + 2); there = o->rt == KF3_RT_MAIN && gpu_again_begin(way, o->tgt); any |= there; }
        else if (there && (op[0] == DRAW || op[0] == KEPT)) {
            const ODraw *o = (const ODraw *)(op + 2);
            if (op[0] == DRAW) { if (o->d.nmat <= 16) gpu_draw(&o->d, o->pal, o->mats, o->verts); }
            else if (o->d.stride == 32 || o->d.stride == 64) gpu_draw_kept(&o->d, o->pal, o->mats, o->mlo, o->verts, o->idx, o->by, o->byc, o->list);
        }
        t += op[1];
    }
    if (any) gpu_again_end();
}

static void carry_out(u32 kind, const void *p) {
    static bool there; /* the target could be made */
    switch (kind) {
    case SOURCE: { const OSource *o = p; gpu_source(o->id, o->w, o->h, o->fmt, o->texa, o->px); if (gpu_sums) gpu_source_sum(o->id, o->sum); break; }
    case SPENT: gpu_source_spent(*(const u32 *)p); break;
    case PALETTE: { const OPalette *o = p; gpu_palette(o->id, (const uint32_t *)o->col); break; }
    case FREE: px_free(*(void *const *)p); break;
    case BEGIN: {
        kh1_perf_tick(2);
        kh1_n3ds_phase = 3;
        if (on && p) { begins[0] = begins[1]; begins[1] = (u32)((const u32 *)p - 2 - ring); }
        if (p) memcpy(gpu_eye_look, p, 12);
        open = gpu_frame_begin(false);
        there = false;
        __dmb();
        begun++;
        break;
    }
    case VERTICES: { const OVertices *o = p; if (open) gpu_vertices(o->base, o->n, o->room); break; }
    case TARGET: { const OTarget *o = p; there = open && gpu_target(o->tgt, o->rt, o->w, o->h, o->clear); break; }
    case DRAW: { const ODraw *o = p; if (there) gpu_draw(&o->d, o->pal, o->mats, o->verts); break; }
    case KEPT: {
        const ODraw *o = p;
        if (!there) break;
        if (o->narrow) { /* behind the reads */
            const u32 *w = o->idx;
            u16 *t = (u16 *)o->idx;
            u32 q, n = o->d.nv;
            for (q = 0; q + 1 < n; q += 2) { u32 a = w[q], e = w[q + 1]; *(u32 *)(t + q) = a | e << 16; }
            if (q < n) t[q] = (u16)w[q];
        }
        gpu_draw_kept(&o->d, o->pal, o->mats, o->mlo, o->verts, o->idx, o->by, o->byc, o->list);
        break;
    }
    case PUT: { const OPut *o = p; if (open && gpu_put(o->tgt, o->x, o->y, o->w, o->h, o->h0, o->px, o->pw, o->ph)) render_stats.puts++; free(o->px); break; }
    case BLIT: { const OBlit *o = p; if (open && gpu_blit(o->tgt, o->x, o->y, o->w, o->h, o->src, o->sx, o->sy)) render_stats.blits++; break; }
    case OVERLAY: gpu_overlay(*(const int *)p); break;
    case FILM: { const OFilm *o = p; gpu_film(o->t, o->w, o->h); break; }
    case END:
        if (open) { /* (it waits for the chip to end the picture before) */
            unsigned was = gpu_waited;
            queue_beat = *(const u32 *)p >> 1 & 3;
            if (*(const u32 *)p & 1) { const int way = gpu_again_due(); if (way >= 0) draws_again(way); }
            gpu_frame_end(*(const u32 *)p & 1, *(const u32 *)p >> 8);
            dq_us_chip += gpu_waited - was;
            render_stats.wait_us += gpu_waited - was;
        }
        if (gpu_stopped && on && !begins[2]) { u32 to = begins[1]; begins[2] = 1; black_box(begins[0], to > begins[0] ? to : to + WORDS); }
        if (gpu_stopped && !dq_boxed && gpu_short) { FILE *f = fopen("sdmc:/3ds/kh1/long.txt", "w"); if (f) { fputs("The graphics chip stopped with the short programs: the long ones are used until this file is deleted.\n", f); fclose(f); } }
        if (gpu_stopped) dq_boxed = true;
        open = there = false;
        render_stats.gpu_us += (u32)(gpu_ms() * 1000.0f);
        kh1_n3ds_phase = 0;
        break;
    }
}

/* HOME or the lid: the system takes the graphics hardware away, so no picture is begun until it is back */
static volatile bool hold, held;
static aptHookCookie cookie;
static void apt_event(APT_HookType what, void *p) {
    int i;
    (void)p;
    if (what == APTHOOK_ONSUSPEND || what == APTHOOK_ONSLEEP) {
        printf("kh1-n3ds: %s: the drawing rests\n", what == APTHOOK_ONSUSPEND ? "HOME" : "sleep"); fflush(stdout);
        held = false;
        hold = true;
        LightEvent_Signal(&work);
        for (i = 0; i < 50 && !held; i++) svcSleepThread(10000000);
        for (i = 0; i < 6 || (i < 30 && !queue_rests()); i++) svcSleepThread(10000000); /* (the picture before, on the chip or about to be) */
    } else if (what == APTHOOK_ONRESTORE || what == APTHOOK_ONWAKEUP) { hold = false; printf("kh1-n3ds: back\n"); fflush(stdout); }
}
bool dq_resting(void) { return hold; }
static void rest(void) {
    while (hold && !kh1_n3ds_closing) { held = true; svcSleepThread(5000000); }
    kh1_n3ds_ends();
}

/* What the drawing thread does when it has nothing to draw (gpu.c gpu_pack_some) takes and frees the chip's memory, whose list is for one
 * thread at a time.  Whoever has waited for this thread (dq_sync) takes from it too: a film its pictures' textures.  So from such a wait to
 * the next thing given, nothing of the kind is done here (build 17's films froze) */
static volatile bool still = true, sparing; /* (still from the start: the shapes' memory is taken after this thread has begun) */
static void be_still(void) {
    if (getenv("KH1_N3DS_NOSTILL")) return; /* (a test's: as build 17) */
    still = true;
    __dmb();
    while (sparing) svcSleepThread(50000);
    __dmb();
}
static bool spare(void) {
    static int race = -1;
    bool did = false;
    if (race < 0) race = getenv("KH1_N3DS_RACE") != NULL;
    sparing = true;
    __dmb();
    if (!still) {
        if (race) { /* a test's: the memory's list in use whenever it may be */
            void *p[8];
            unsigned i, k;
            for (k = 0; k < 40; k++) { for (i = 0; i < 8; i++) p[i] = linearAlloc(256 + 128 * i); for (i = 0; i < 8; i++) linearFree(p[(i * 3) & 7]); }
            did = true;
        } else if (!kh1_n3ds_movie_on()) did = gpu_pack_some(400, open);
    }
    __dmb();
    sparing = false;
    return did;
}

static void thread(void *a) {
    (void)a;
    kh1_n3ds_where_me(2);
    for (;;) {
        u32 t = tail;
        unsigned t0;
        while (t == head) {
            rest();
            if (!kh1_n3ds_idle(1)) LightEvent_WaitTimeout(&work, spare() ? 800000 : 3000000); /* (a rest after each go: the log and the map have this core only when this thread sleeps) */ /* (a step of the sound instead, audio.c: looked at again every 3 ms) */
        }
        __dmb();
        t0 = kh1_n3ds_us();
        while (t != head) {
            const u32 *op = ring + (t & (WORDS - 1));
            if (kh1_n3ds_closing || op[0] == BEGIN) rest();
            if (op[0] == BEGIN) pic_at = t;
            if (op[0] != SKIP) carry_out(op[0], op + 2);
            if (op[0] == END) {
                static unsigned long want = 1;
                extern unsigned long kh1_host_frame(void);
                if (want == 1) want = getenv("KH1_N3DS_CHIPDUMP") ? strtoul(getenv("KH1_N3DS_CHIPDUMP"), NULL, 10) : 0;
                if (!want && kh1_chip_want) { kh1_chip_want = 0; want = kh1_host_frame(); } /* (render.c KH1_N3DS_CHIPTEX) */
                if (want && kh1_host_frame() >= want && gpu_stats.draws > 20) { char path[64]; dump(t + op[1], want); snprintf(path, sizeof path, "sdmc:/3ds/kh1/chip_%05lu.ppm", want); if (!gpu_keep(path)) printf("kh1-n3ds: %s: not kept\n", path); want = 0; } /* (and what the chip made of it: tools/n3ds/chipview.c draws it by the book) */
            }
            t += op[1];
            __dmb();
            tail = t;
        }
        dq_us_busy += kh1_n3ds_us() - t0;
    }
}

static void publish(void) {
    if (head == wpos) return;
    __dmb();
    head = wpos;
    LightEvent_Signal(&work);
}
static u32 seen; /* tail as its giver last saw it: the other core writes that word all the time, so it is read again only when this is not far enough */
static void wait_tail(u32 want) {
    unsigned t0;
    if ((s32)(seen - want) >= 0 || (s32)((seen = tail) - want) >= 0) return;
    publish();
    t0 = kh1_n3ds_us();
    while ((s32)((seen = tail) - want) < 0) { kh1_n3ds_ends(); svcSleepThread(50000); }
    dq_us_wait += kh1_n3ds_us() - t0;
}

/* the next order's place, to be filled where it lies, then given */
static void *place(u32 kind, size_t bytes) {
    u32 n = 2 + (u32)(bytes + 3) / 4, at = wpos & (WORDS - 1), left = WORDS - at;
    u32 *op;
    still = false;
    n = (n + 1) & ~1u; /* (8-byte steps: room for a SKIP's head everywhere) */
    if (left < n) {
        wait_tail(wpos + left - WORDS);
        ring[at] = SKIP;
        ring[at + 1] = left;
        wpos += left;
        at = 0;
    }
    if ((s32)(seen - (wpos + n - WORDS)) < 0) wait_tail(wpos + n - WORDS);
    op = ring + at;
    op[0] = kind;
    op[1] = n;
    wpos += n;
    return op + 2;
}
static void given(void) { if (wpos - head > WORDS / 16) publish(); }
static void give(u32 kind, const void *p, size_t bytes) {
    if (!on) { carry_out(kind, p); return; }
    memcpy(place(kind, bytes), p, bytes);
    given();
}

bool dq_start(void) {
    Thread t;
    s32 prio = 0x30;
    u32 percent;
    ring = malloc(WORDS * 4);
    if (!ring || getenv("KH1_N3DS_ONETHREAD")) return false;
    LightEvent_Init(&work, RESET_ONESHOT);
    percent = kh1_n3ds_core1();
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    on = true;
    t = kh1_n3ds_thread(thread, NULL, 64 * 1024, prio, 1);
    if (!t) on = false;
    runs = on;
    if (runs) aptHook(&cookie, apt_event, NULL);
    printf("kh1-n3ds: the drawing thread on core 1: %s (%lu %% of it)\n", on ? "runs" : "REFUSED", percent);
    return on;
}

void dq_spent(unsigned id) { u32 i = id; give(SPENT, &i, sizeof i); } /* its picture is gone, the textures made of it stay */
void dq_source(unsigned id, unsigned w, unsigned h, unsigned fmt, bool texa, const void *px) { OSource o = { id, w, h, fmt, texa, px, 0 }; if (gpu_sums && px && w) o.sum = gpu_sum(px, w, h, fmt); give(SOURCE, &o, sizeof o); }
void dq_palette(unsigned id, const uint32_t *col) { OPalette o; o.id = id; memcpy(o.col, col, sizeof o.col); give(PALETTE, &o, sizeof o); }
void dq_free(void *p) { if (p) give(FREE, &p, sizeof p); }
void dq_begin(float near_) {
    extern float kh1_cam_eye[4] __asm__("D_002E2780"), kh1_cam_at[4] __asm__("D_002E2790"); /* (src/camera/view.c: this picture's, still) */
    static float was[6];
    float v[3], t[3], now[6], moved = 0, turned = 0;
    int i;
    for (i = 0; i < 3; i++) { now[i] = kh1_cam_eye[i]; t[i] = now[3 + i] = kh1_cam_at[i] - kh1_cam_eye[i]; moved += (now[i] - was[i]) * (now[i] - was[i]); turned += t[i] * was[3 + i]; }
    v[0] = __builtin_sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]); /* how far off it is what the camera looks at: the depth for two eyes (gpu.c eye_fit) */
    v[1] = near_;
    /* another camera: it stands a good way from where it stood, or looks 25 degrees and more elsewhere */
    v[2] = moved > 150.0f * 150.0f || turned < 0.9f * v[0] * __builtin_sqrtf(was[3] * was[3] + was[4] * was[4] + was[5] * was[5]);
    memcpy(was, now, sizeof was);
    kh1_perf_tick(1);
    frames++;
    give(BEGIN, v, sizeof v);
}
void dq_vertices(const void *base, size_t n, size_t room) { OVertices o = { base, n, room }; give(VERTICES, &o, sizeof o); }
bool dq_target(unsigned tgt, unsigned rt, unsigned w, unsigned h, bool clear) {
    OTarget o = { tgt, rt, w, h, clear };
    give(TARGET, &o, sizeof o);
    return rt == KF3_RT_MAIN || rt == KF3_RT_OFFSCREEN || rt == KF3_RT_SLOT || rt == KF3_RT_ZCOLOR || (rt == KF3_RT_MOVIE && w) || (rt == KF3_RT_OTHER && w && w <= 256 && h <= 256);
}
static void draw_as(u32 kind, const Kf3Draw *d, int pal, const float *mats, unsigned mlo, const void *verts, const void *idx, bool narrow, unsigned by, uint32_t byc, uint32_t list) {
    ODraw own, *o = on ? place(kind, sizeof *o) : &own;
    o->d = *d;
    o->pal = pal; o->mats = mats; o->verts = verts; o->idx = idx; o->mlo = mlo; o->narrow = narrow; o->by = by; o->byc = byc; o->list = list;
    if (on) given();
    else carry_out(kind, o);
}
void dq_draw(const Kf3Draw *d, int pal, const float *mats, const void *verts) { draw_as(DRAW, d, pal, mats, 0, verts, NULL, false, 0, 0, 0); }
void dq_draw_kept(const Kf3Draw *d, int pal, const float *mats, unsigned mlo, const void *verts, const void *idx, bool narrow, unsigned by, uint32_t byc, uint32_t list) {
    draw_as(KEPT, d, pal, mats, mlo, verts, idx, narrow, by, byc, list);
}
void dq_put(int tgt, float x, float y, float w, float h, unsigned h0, uint32_t *px, unsigned pw, unsigned ph) { OPut o = { tgt, x, y, w, h, h0, px, pw, ph }; give(PUT, &o, sizeof o); }
void dq_blit(int tgt, float x, float y, float w, float h, int src, float sx, float sy) { OBlit o = { tgt, x, y, w, h, src, sx, sy }; give(BLIT, &o, sizeof o); }
void dq_film(void *t, unsigned w, unsigned h) { OFilm o = { t, w, h }; give(FILM, &o, sizeof o); }
void dq_overlay(int tgt) { give(OVERLAY, &tgt, sizeof tgt); }
void dq_end(bool show, u32 shade, u32 beat) { u32 s = show | beat << 1 | shade << 8; give(END, &s, 4); if (on) publish(); }
void dq_begun(void) {
    unsigned t0;
    if (!on || (s32)(begun - frames) >= 0) return;
    publish();
    t0 = kh1_n3ds_us();
    while ((s32)(begun - frames) < 0) { kh1_n3ds_ends(); svcSleepThread(50000); }
    dq_us_wait += kh1_n3ds_us() - t0;
}
void dq_sync(void) { if (on) { wait_tail(wpos); be_still(); } }
void dq_direct(bool yes) { if (yes && runs) be_still(); on = runs && !yes; } /* (directly: from the caller's thread) */
