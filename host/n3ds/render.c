/* The running game's frames on the 3DS's graphics chip: the frame hook of host/null/pipes.c, as host/vita/gxm.c is the
 * Vita's.  The recorder's list (include/platform/cmdbuf.h) becomes calls (gxmrec.h); this hands each to gpu.c.
 *
 * Compiled with the game's own flags and headers (tools/n3ds/build.py), so it names none of libctru's types.
 *
 * What is kept between frames: each texture cache entry's texels in their compact form (an index a texel for most), as
 * the recorder gives its own copy back, and the palettes in gpu.c.  A texture is made from them when a draw needs it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "gsmem.h"
#include "platform/cmdbuf.h"
#include "platform/gxmrec.h"
#include "platform/natdraw.h"
#include "platform/palcache.h"
#include "platform/texcache.h"
#include "platform/texfmt.h"
#include "gsqueue.h"
#include "platform/target.h"
#include "draw.h"
#include "render.h"

extern void (*kh1_pipes_frame_hook)(const KH1CmdRec *r);
const u32 *kh1_pipes_frame_pal(s32 slot);
extern int kh1_pipes_gxm_count;
void kh1_pipes_frame(void);
const KH1TexCache *kh1_pipes_texcache_if(void);
u32 *kh1_texcache_spare(void);
u32 *kh1_texcache_work(KH1TexCache *c);
int kh1_texcache_forget(KH1TexCache *c, s32 slot, u32 age);
const KH1CmdRec *kh1_pipes_recorder(void);
extern void (*kh1_gs_store_hook)(u32 psm, u32 sbp, u32 sbw, u32 sx, u32 sy, u32 w, u32 h, void *dst);
static u32 kh1_n3ds_view_w = 640; /* the 3D target's width in the game's pixels */
extern u32 (*kh1_vu1_clock)(void);
extern u32 kh1_texcache_budget;

_Static_assert(sizeof(Kf3Pipe) == sizeof(KH1PipeKey) && sizeof(Kf3Uni) == sizeof(KH1DrawUniforms), "kf3.h follows drawstate.h");
_Static_assert((int)GPU_SRC_P4 == (int)KH1_TEXFMT_P4 && (int)GPU_SRC_RGBA8 == (int)KH1_TEXFMT_RGBA8, "gpu.h follows texfmt.h");
_Static_assert(KH1_PALCACHE_SLOTS <= GPU_PALETTES, "palettes");

/* pictures neither cache keeps, read from the GS memory as the frame left it (the title's full-screen layer) */
#define LOOSE 16
typedef struct { void *px; u32 bytes, lo, hi, ver, used; } Held;
static Held slot[KH1_TEXCACHE_SLOTS], loose[LOOSE];
static KH1GxmRec *rec; /* (563 KiB, taken when something looks at the calls: by_calls, a report) */
static bool by_calls;
/* pictures the game wrote into a target's pages with the CPU, not drawn there yet: put when something next reads the target */
typedef struct { u16 x, y, w, h; u32 psm, bp, bw; } Up;
#define UPS 16
static struct { Up up[UPS]; u32 n; u8 rt; } pend[KH1_CMD_TARGETS];
#define STRIP 31u      /* gpu.c's target for it: none of the recorder's reaches it */
void *kh1_n3ds_movie_picture(unsigned *w, unsigned *h, bool *news); /* movie.c */
static u32 shade = 0x808080, bare; /* the brightness of the game's copy to its display (src/screen/brightfade.c), 0x80 a channel: as it is; shown frames in a row without a copy */
static bool owed;       /* the wipe of the last hollow frame is still to be made */
static u32 hollows;     /* frames in a row that only wiped the 3D target */
static int part;       /* this frame op is a frame's first half, ended for a store (below): not shown */
static u32 frame_no;
RenderStats render_stats;
volatile uint32_t kh1_n3ds_phase; /* the drawing thread's step, for main.c's sampler (gpu.h; 2 waiting for the chip, 3 the rest of a draw) */
volatile uint32_t kh1_n3ds_list;  /* the recorder's: 1 the list, 2 giving the orders, 3 waiting for the drawing thread */

static void size_of(u32 lo, u32 hi, u32 *w, u32 *h) {
    *w = 1u << (lo >> 26 & 15);
    *h = 1u << ((lo >> 30 | hi << 2) & 15);
}

static void let_go(s32 i) {
    dq_source((u32)i, 0, 0, 0, false, 0);
    render_stats.held -= slot[i].bytes;
    dq_free(slot[i].px); /* (a picture not drawn yet may still be made from it) */
    memset(&slot[i], 0, sizeof slot[i]);
}

static u32 main_at[3]; /* the 3D target of this picture: its number and size (0: none yet) */
static void note(const char *what, u32 a, u32 b) { /* what is not drawn, in the log: the first few of each kind, then at 8, 16, 32 .. of them */
    static struct { const char *what; u32 n; } kind[16];
    u32 i;
    render_stats.missing++;
    for (i = 0; i < 16 && kind[i].what && strcmp(kind[i].what, what); i++) ;
    if (i == 16) return;
    kind[i].what = what;
    if (++kind[i].n <= 4 || !(kind[i].n & (kind[i].n - 1))) printf("kh1-n3ds: frame %u: not drawn: %s (%08x %08x; %u so far)\n", frame_no, what, a, b, kind[i].n);
}

/* the kept texture longest not drawn gives its memory back (decoded again when it returns); none this frame or the last
 * two draws.  A texture that found no memory was read from the GS memory every frame instead, slow and by then often
 * holding something else */
static int make_way(void) {
    KH1TexCache *c = (KH1TexCache *)kh1_pipes_texcache_if();
    s32 i, o = -1;
    for (i = 0; c && i < KH1_TEXCACHE_SLOTS; i++)
        if (slot[i].px && c->slot[i].n && c->frame - c->slot[i].frame > 3 && (o < 0 || c->frame - c->slot[i].frame > c->frame - c->slot[o].frame)) o = i;
    if (o < 0 || !kh1_texcache_forget(c, o, 3)) return 0;
    let_go(o);
    render_stats.madeway++;
    return 1;
}

/* a TEX0 the PS2 could mean: as a door is gone through, a few are what lay in the memory of the room left (46a62d64 46a25e48: a corner's
 * place), and one of those asked for a megabyte, for which every other picture was let go */
static bool sane_(u32 lo, u32 hi) {
    u32 w, h, psm = lo >> 20 & 63, cpsm = hi >> 19 & 15;
    size_of(lo, hi, &w, &h);
    if (w > 1024 || h > 1024 || !kh1_texfmt_of(psm)) return false;
    /* (not by its buffer's width: the title's are 512 wide in one of 64) */
    if (psm == 0x13 || psm == 0x14 || psm == 0x1B || psm == 0x24 || psm == 0x2C) return cpsm <= 2 || cpsm == 10; /* (1 is the title's) */
    return true;
}
static bool loose_log, odd;
static u32 odd_lo, odd_hi;
static bool sane(u32 lo, u32 hi) {
    if (sane_(lo, hi)) return true;
    if (loose_log) {
        static u32 seen[256][2], n;
        u32 k;
        for (k = 0; k < n && !(seen[k][0] == lo && seen[k][1] == hi); k++) ;
        if (k == n && n < 256) { seen[n][0] = lo; seen[n++][1] = hi; printf("kh1-insane: %08x %08x picture %u\n", lo, hi, frame_no); }
    }
    return false;
}
static int hold(Held *s, u32 id, u32 lo, u32 hi, const u32 *t) {
    u32 w, h, psm = lo >> 20 & 63, n, freed = 0;
    size_of(lo, hi, &w, &h);
    n = kh1_texfmt_stride(psm, w) * h;
    if (!n || !t || !sane(lo, hi)) { /* nothing rather than the slot's old picture */
        dq_source(id, 0, 0, 0, false, 0);
        return 0;
    }
    { /* a new place each time: the old texels are the drawing thread's until it is past their last picture */
        render_stats.held -= s->bytes;
        dq_source(id, 0, 0, 0, false, 0);
        dq_free(s->px);
        s->px = px_alloc(n);
        if (!s->px) { dq_sync(); s->px = px_alloc(n); }
        while (!s->px && freed < 2 * n) { /* (twice its size let go and still no room in one piece: another picture, not all of them now) */
            const u32 was = render_stats.held;
            if (!make_way()) break;
            freed += was - render_stats.held;
            dq_sync();
            s->px = px_alloc(n);
        }
        if (!s->px) s->px = malloc(n); /* (no more to let go: from what px_alloc leaves for others, before the picture lacks it; px_free takes it) */
        s->bytes = s->px ? n : 0;
        render_stats.held += s->bytes;
    }
    s->lo = lo;
    s->hi = hi;
    if (!s->px) {
        dq_source(id, 0, 0, 0, false, 0);
        return 0;
    }
    if (s->px) kh1_texfmt_convert(psm, t, w, h, s->px);
    dq_source(id, w, h, kh1_texfmt_of(psm), kh1_texfmt_texa(psm) != 0, s->px);
    render_stats.uploads++;
    return s->px != 0;
}

static u16 again[64];
static u32 nagain;
static void ask_again(void) {
    KH1TexCache *c = (KH1TexCache *)kh1_pipes_texcache_if();
    while (nagain) {
        s32 i = again[--nagain];
        if (c && !slot[i].px) kh1_texcache_forget(c, i, 0);
    }
}

/* host/null/pipes.c, as a texture is decoded: the entry's texels, before they are given back */
void kh1_n3ds_take(s32 s, u32 lo, u32 hi, const u32 *texels) {
    u32 t0 = kh1_n3ds_us();
    if (s >= 0 && s < KH1_TEXCACHE_SLOTS && !hold(&slot[s], (u32)s, lo, hi, texels)) {
        note("a texture's texels", lo, hi);
        if (!sane(lo, hi)) { render_stats.insane++; return; } /* (nothing to ask for again) */
        /* the cache has its entry, so would never decode it again: forgotten before the next picture, and asked for anew */
        if (nagain < sizeof again / sizeof *again) again[nagain++] = (u16)s;
    }
    render_stats.take_us += kh1_n3ds_us() - t0;
}

static u32 loose_hash[LOOSE];
/* A large one (the screen as the pause menu's background, 512 x 512 in 24 bits: a megabyte in one piece) is not kept: the chip's texture is made straight
 * from the buffer it was read into, and is all there is of it from then on.  Kept, it found no room on the console, 99 other pictures were let go for it
 * at every pause and all of them made again after, and for some pictures the background was not there (2026-12-30) */
#define LARGE (512u << 10)
static s32 large = -1; /* the source whose picture lies in the buffer still */
static void large_made(void) { /* the drawing thread has drawn all it was given, so the texture is there and the buffer free */
    if (large < 0) return;
    dq_sync();
    dq_spent((u32)large);
    large = -1;
}
static s32 loose_of(u32 lo, u32 hi) {
    u32 w, h, i, ver, sum = 2166136261u, psm = lo >> 20 & 63;
    Held *o = 0, *old = 0;
    size_of(lo, hi, &w, &h);
    if (w * h > 512 * 512 || !kh1_texfmt_of(psm) || !sane(lo, hi)) return -1;
    ver = kh1_gsmem_tex_ver(lo, hi);
    for (i = 0; i < LOOSE; i++) {
        if (loose[i].ver && loose[i].lo == lo && loose[i].hi == hi && loose[i].ver == ver && !(!loose[i].px && large != (s32)(KH1_TEXCACHE_SLOTS + i) && gpu_lost(KH1_TEXCACHE_SLOTS + i))) {
            loose[i].used = frame_no;
            return (s32)(KH1_TEXCACHE_SLOTS + i);
        }
        if (loose[i].ver && loose[i].lo == lo && loose[i].hi == hi && loose[i].px) old = &loose[i];
        if (loose[i].used != frame_no && (!o || loose[i].used < o->used)) o = &loose[i];
    }
    if (!o) return -1;
    {
        u32 *buf;
        large_made();
        buf = kh1_texcache_work((KH1TexCache *)kh1_pipes_texcache_if());
        if (!buf || kh1_gsmem_read_rect(psm, lo & 0x3FFF, lo >> 14 & 63, 0, 0, w, h, buf, w)) return -1;
        for (i = 0; i < w * h; i++) { sum = (sum ^ buf[i]) * 16777619u; sum ^= sum >> 15; }
        if (old && loose_hash[old - loose] == sum) { /* something else in its pages was written: the same picture still, and the same texture (a Destiny
                                                      * Islands picture was made 423 times in a minute) */
            old->ver = ver;
            old->used = frame_no;
            render_stats.loose_same++;
            return (s32)(KH1_TEXCACHE_SLOTS + (u32)(old - loose));
        }
        i = KH1_TEXCACHE_SLOTS + (u32)(o - loose);
        o->ver = 0;
        if (kh1_texfmt_of(psm) == KH1_TEXFMT_RGBA8 && kh1_texfmt_stride(psm, w) * h >= LARGE && !getenv("KH1_N3DS_KEEPLARGE")) { /* (KEEPLARGE, HOG: tests) */
            render_stats.held -= o->bytes;
            dq_source(i, 0, 0, 0, false, 0);
            dq_free(o->px);
            o->px = 0; o->bytes = 0; o->lo = lo; o->hi = hi;
            kh1_texfmt_convert(psm, buf, w, h, buf); /* (a word a texel, before and after) */
            dq_source(i, w, h, KH1_TEXFMT_RGBA8, kh1_texfmt_texa(psm) != 0, buf);
            large = (s32)i;
        } else if (!hold(o, i, lo, hi, buf)) return -1;
        loose_hash[o - loose] = sum;
        render_stats.loose++;
    }
    o->ver = ver;
    o->used = frame_no;
    return (s32)i;
}

/* the pending pictures of target t into it: the GS memory's bytes as they are now */
static void put_pending(u32 t) {
    u32 i, disp = pend[t].rt == KH1_RT_DISPLAY;
    for (i = 0; i < pend[t].n; i++) {
        const Up *u = &pend[t].up[i];
        u32 *buf = malloc(u->w * u->h * 4), j;
        if (!buf) break;
        if (!kh1_gsmem_read_rect(u->psm, u->bp, u->bw, u->x, u->y, u->w, u->h, buf, u->w)) {
            f32 kx = (f32)kh1_n3ds_view_w / 512.0f; /* the canvas's 512 columns over the wide view */
            if (u->psm == KH1_PSMCT24) for (j = 0; j < (u32)u->w * u->h; j++) buf[j] |= 0x80000000u;
            if (disp || pend[t].rt == KH1_RT_MAIN) dq_put(-1, u->x * kx, u->y, u->w * kx, u->h, disp ? 448 : 0, buf, u->w, u->h);
            else dq_put((s32)t, u->x, u->y, u->w, u->h, 0, buf, u->w, u->h);
        } else free(buf);
    }
    pend[t].n = 0;
}

void kh1_n3ds_flush(const void *p, u32 bytes) { gpu_flush(p, bytes); }

/* pictures nothing has drawn for 10 seconds (the room before) give their memory back; the recorder decodes them again if
 * they return */
static void age(void) {
    KH1TexCache *c = (KH1TexCache *)kh1_pipes_texcache_if();
    u32 i;
    for (i = 0; c && i < KH1_TEXCACHE_SLOTS; i++)
        if (slot[i].px && kh1_texcache_forget(c, (s32)i, 600)) let_go((s32)i);
}

/* a report (main.c: the lower screen touched): one picture's draws in a list, then the picture and its textures */
volatile unsigned kh1_n3ds_report;  /* its number, 0 none */
static unsigned reporting;
static void report_end(void) {
    char path[64];
    unsigned n;
    fclose(gpu_report);
    gpu_report = 0;
    dq_direct(false);
    snprintf(path, sizeof path, "sdmc:/3ds/kh1/report_%02u.ppm", reporting);
    gpu_keep(path);
    snprintf(path, sizeof path, "sdmc:/3ds/kh1/report_%02u.tex", reporting);
    n = gpu_textures(path);
    printf("kh1-n3ds: report %u: picture %u, %u textures\n", reporting, frame_no - 1, n);
    fflush(stdout);
    reporting = 0;
    kh1_n3ds_report = 0;
}
static void report_start(void) {
    char path[64];
    snprintf(path, sizeof path, "sdmc:/3ds/kh1/report_%02u.txt", kh1_n3ds_report);
    if ((gpu_report = fopen(path, "w"))) { reporting = kh1_n3ds_report; dq_direct(true); } /* its lines in the draws' order */
    else kh1_n3ds_report = 0;
}

/* ---- the recorder's commands straight to orders (2026-12-30) ----
 * They went by host/port/gxmrec.c's list of calls (a scene, its programs, a texture, a region, a draw: 90 bytes each, up to 6,144 a picture), and that
 * list was walked four times.  Here the commands are walked once, and what comes of a command's state (cmdbuf.h KH1CmdState, a record that draws in
 * a row share) is worked out when the record changes, not for every draw.  The orders are the same, one for one.  KH1_N3DS_CALLS=1: by the calls,
 * as the tests that look at them go still (LIST, PASSES, LOOSELOG, a report). */
int kh1_cmd_atf_free(const KH1CmdRec *r, const KH1Cmd *c);
void kh1_cmd_atf_frame(KH1CmdRec *r);
const KH1PipeKey *kh1_gxm_frag_cut(const KH1CmdRec *r, const KH1Cmd *k, const KH1PipeKey *q, KH1PipeKey *out);
extern int kh1_cmd_light;

/* a command gives calls, more than a note of what the processor did in the GS memory */
static bool gives(const KH1Cmd *k) {
    return k->kind == KH1_CMD_DRAW || k->kind == KH1_CMD_TEXTURE || (k->kind == KH1_CMD_CLUT ? k->x.src || k->x.fill : k->x.src || k->x.dst);
}
static bool gives_any(const KH1CmdRec *r) {
    u32 i;
    for (i = 0; i < r->ncmd; i++) if (gives(&r->cmd[i])) return true;
    return false;
}
static u32 first_draw(const KH1CmdRec *r, const KH1CmdPass *p) {
    u32 i = p->cmd0;
    while (i < r->ncmd && r->cmd[i].kind != KH1_CMD_DRAW) i++;
    return i;
}
/* what frame() says of strips, of draws that wait for the picture and of hollow frames, asked of the passes */
static void look(const KH1CmdRec *r, u32 *strip, u32 *pro, u32 *hollow) {
    u32 i, j, at = 0, disp = 0, main = 0, n = 0, solid = 0;
    *strip = *pro = *hollow = 0;
    if (part) return;
    for (i = 0; i < r->npass && r->pass[i].rt == KH1_RT_SLOT && r->pass[i].tgt < KH1_CMD_TARGETS && (r->tgt[r->pass[i].tgt] >> 20 & 63) == 8; i++) ;
    if (i && i == r->npass) { *strip = 1; return; }
    for (i = 0; i < r->npass; i++) { /* a copy to the display with nothing but plain draws on the 3D target before it, and that target wiped after */
        const KH1CmdPass *p = &r->pass[i];
        const u32 e = p->cmd0 + p->ncmd < r->ncmd ? p->cmd0 + p->ncmd : r->ncmd;
        if (p->rt == KH1_RT_DISPLAY) {
            if (disp) continue;
            j = first_draw(r, p);
            while (at < j && !gives(&r->cmd[at])) at++;
            if (at < j) disp = j; /* (the picture's very first call is none that waits) */
        } else if (p->rt == KH1_RT_MAIN) {
            if (disp && p->load != KH1_LOAD_LOAD) { *pro = disp; break; }
            if (disp) continue;
            for (j = p->cmd0; j < e; j++) {
                const KH1Cmd *k = &r->cmd[j];
                if (k->kind == KH1_CMD_DRAW && k->nv && ((k->d->setup && k->d->setup_pipe.shader.tex) || (k->d->n && k->d->pipe[0].shader.tex) || (k->d->n > 1 && k->d->pipe[1].shader.tex))) break;
            }
            if (j < e) break;
        } else if (!disp) break;
    }
    for (i = 0; i < r->npass && n < 2; i++) { /* the 3D target wiped and no more */
        const KH1CmdPass *p = &r->pass[i];
        const u32 e = p->cmd0 + p->ncmd < r->ncmd ? p->cmd0 + p->ncmd : r->ncmd;
        if (p->rt != KH1_RT_MAIN || p->cmd0 + p->ncmd <= *pro) continue;
        main = 1;
        for (j = p->cmd0; j < e && n < 2; j++) {
            const KH1DrawState *s = r->cmd[j].d;
            if (r->cmd[j].kind != KH1_CMD_DRAW || !r->cmd[j].nv) continue;
            n += s->n + (s->setup ? 2 : 0);
            solid += n == 1 && !s->pipe[0].shader.tex && !s->pipe[0].blend;
        }
    }
    if (main && n <= 1 && solid == n) *hollow = ++hollows == 1;
    else if (main) hollows = 0;
    if (*hollow) owed = !getenv("KH1_N3DS_NOWIPE"); /* (as in frame()) */
}

typedef struct {
    const KH1CmdRec *r;
    const u8 *ub, *vb;
    u32 strip, hollow, on, shown, copied, rt;
} Walk;
/* a pass's scene begins (early: its draws wait for the picture) */
static void scene(Walk *w, const KH1CmdPass *p, bool early) {
    const u16 pw = (u16)p->w, ph = (u16)p->h;
    w->rt = p->rt;
    w->on = 0;
    if ((early && !w->shown) || (w->hollow && p->rt == KH1_RT_MAIN)) return;
    w->on = w->strip ? dq_target(STRIP, KF3_RT_SLOT, 512, 192, true) : dq_target(p->tgt, p->rt, pw, ph, p->load == KH1_LOAD_DONT_CARE || (owed && p->rt == KH1_RT_MAIN));
    if (p->rt == KH1_RT_MAIN && !w->strip) owed = 0;
    if (w->strip) dq_overlay(STRIP);
    if (p->tgt < KH1_CMD_TARGETS) {
        pend[p->tgt].rt = p->rt;
        if (p->rt == KH1_RT_MAIN) { kh1_n3ds_view_w = pw; main_at[0] = p->tgt; main_at[1] = pw; main_at[2] = ph; }
        if (w->on && p->load == KH1_LOAD_LOAD && p->rt == KH1_RT_MAIN) put_pending(p->tgt);
        else if (w->on) pend[p->tgt].n = 0; /* (drawn over) */
    }
    if (w->on && p->rt == KH1_RT_MAIN) w->shown = 1;
    if (!w->on && p->rt != KH1_RT_DISPLAY) note("a render target", p->rt, (u32)pw << 16 | ph);
}
/* vertex.h's variant of a native draw's form (KH1Cmd.skin), less the pipeline's own number, and its stride */
static const u8 form[7][2] = { { KH1_VERT_NAT, KH1_VTX_STRIDE }, { KH1_VERT_SKIN, KH1_VTX_SKP_STRIDE }, { KH1_VERT_SKIN4, KH1_VTX_SKP_STRIDE }, { KH1_VERT_LIT, KH1_VTX_LIT_STRIDE },
                               { KH1_VERT_MAP, KH1_VTX_STRIDE }, { KH1_VERT_SKIN5, KH1_VTX_SKP_STRIDE }, { KH1_VERT_PPP, KH1_VTX_PPP_STRIDE } };
static u32 variant(const KH1ShaderKey *s) { return s->setup ? 0 : 1 + (!s->tex ? 0 : s->fst ? 2 : 4) + (s->fog != 0); } /* (kh1_vertkey_index) */
static void walk(Walk *w, u32 pro) {
    const KH1CmdRec *r = w->r;
    const KH1DrawState *had = 0;   /* the record d holds the numbers of */
    const KH1BatchKey *hadk = 0;   /* and the region */
    u32 j, open, base = 0, turn;
    struct { bool set; s16 tslot, pslot; u8 src, wtex, sreg; u32 lo, hi, tile, tile2; } b = { false, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    int pal = -1;
    Kf3Draw d;
    memset(&d, 0, sizeof d);
    d.tex = -1;
    for (turn = 0; turn < (pro ? 2u : 1u); turn++) { /* (from pro on, then what comes before it) */
        const u32 to = turn ? pro : r->ncmd;
        open = 0; /* 1 + the pass whose scene is open */
        for (j = turn ? 0 : pro; j < to; j++) {
            const KH1Cmd *k = &r->cmd[j];
            const KH1CmdXfer *x = &k->x;
            const KH1DrawState *s = k->d;
            const KH1PipeKey *ps[4];
            KH1PipeKey clear, own;
            u32 i, n = 0;
            if (k->kind != KH1_CMD_DRAW) {
                if (k->kind == KH1_CMD_TEXTURE) continue; /* (taken when it was decoded) */
                if (k->kind == KH1_CMD_CLUT) {
                    if (x->src) { /* (a CLUT in a target's pages: its palette came with an earlier fill) */
                        if (kh1_cmd_rbjoin && open && r->pass[open - 1].tgt != x->src - 1u) b.set = false;
                        else open = 0;
                        render_stats.readbacks++;
                    } else if (x->fill) {
                        const u32 *c = x->slot >= 0 && x->slot < KH1_PALCACHE_SLOTS ? kh1_pipes_frame_pal(x->slot) : 0;
                        if (c) dq_palette((u32)x->slot, c);
                        else note("a palette", (u32)x->slot, 0);
                    }
                    continue;
                }
                if (!x->src && !x->dst) continue; /* (the GS memory's alone) */
                if (k->kind == KH1_CMD_COPY || x->src || !open) open = 0;
                else { /* an upload into another target leaves the scene open when the next draw is in it still */
                    for (i = j + 1; i < r->ncmd && r->cmd[i].kind != KH1_CMD_DRAW; i++) ;
                    if (i == r->ncmd || r->cmd[i].pass != open - 1) open = 0;
                }
                if (k->kind == KH1_CMD_UPLOAD) { /* a picture in the target's own layout (others are textures that only lie in its pages) */
                    const u32 t = x->dst - 1u, bb = x->bb_hi, bp = bb & 0x3FFF, bw = bb >> 16 & 63, psm = bb >> 24 & 63;
                    if (!x->dst || t >= KH1_CMD_TARGETS || bp != (r->tgt[t] >> 8 & 0xFFF) * 32 || bw != (r->tgt[t] >> 20 & 63) || (psm != KH1_PSMCT32 && psm != KH1_PSMCT24) ||
                        (u32)x->w * x->h < 1024)
                        continue;
                    pend[t].rt = r->tgt[t] & 0xFF;
                    if (pend[t].n < UPS) pend[t].up[pend[t].n++] = (Up){ x->dx, x->dy, x->w, x->h, psm, bp, bw };
                    render_stats.ups++;
                } else if (x->dst && x->src) dq_blit(x->dst - 1, x->dx, x->dy, x->w, x->h, x->src - 1, x->sx, x->sy);
                else note("a copy between targets", (u32)x->src << 8 | x->dst, (u32)x->w << 16 | x->h);
                continue;
            }
            if (open != k->pass + 1) {
                scene(w, &r->pass[k->pass], j < pro);
                open = k->pass + 1;
                b.set = false;
            }
            if (!k->nv || !(s->n || s->setup)) continue;
            if (s->pipe[0].shader.tex) {
                const KH1SamplerAxis *u = &s->sampler.u, *v = &s->sampler.v;
                const u32 tile = u->tile ? (u32)u->tile << 20 | (u32)u->lo << 10 | u->hi : 0, tile2 = v->tile ? (u32)v->tile << 20 | (u32)v->lo << 10 | v->hi : 0;
                if (!b.set || b.tslot != k->tslot || b.pslot != k->pslot || b.src != k->samples || b.sreg != k->sreg || b.wtex != k->wtex || b.lo != s->tex0_lo || b.hi != s->tex0_hi ||
                    b.tile != tile || b.tile2 != tile2) {
                    b.set = true;
                    b.tslot = k->tslot; b.pslot = k->pslot; b.src = k->samples; b.sreg = k->sreg; b.wtex = k->wtex; b.lo = s->tex0_lo; b.hi = s->tex0_hi; b.tile = tile; b.tile2 = tile2;
                    d.src = k->samples;
                    d.tw = s->tex0_lo >> 26 & 15;
                    d.th = (s->tex0_lo >> 30 | s->tex0_hi << 2) & 15;
                    d.wtex = k->wtex;
                    pal = s->pipe[0].shader.tex >= KH1_TEXFMT_P8 ? k->pslot : -1;
                    d.tex = -1;
                    if (d.src) { if (d.src <= KH1_CMD_TARGETS && pend[d.src - 1].n && w->rt != KH1_RT_DISPLAY) put_pending(d.src - 1u); }
                    else if (k->tslot >= 0 && k->tslot < KH1_TEXCACHE_SLOTS && slot[k->tslot].px && slot[k->tslot].lo == s->tex0_lo) d.tex = k->tslot;
                    else if (k->tslot >= 0) note("a texture without room", s->tex0_lo, s->tex0_hi); /* nothing, not what lies at its address by now */
                    else if (w->on && (d.tex = loose_of(s->tex0_lo, s->tex0_hi)) < 0) note("a picture", s->tex0_lo, s->tex0_hi);
                }
            }
            if (s != had) { /* another record */
                const KH1Sampler *a = &s->sampler;
                had = s;
                memcpy(&d.pipe, &s->pipe[0], sizeof d.pipe);
                base = variant(&s->pipe[0].shader);
                memcpy(&d.u, &s->u, sizeof d.u);
                d.addr_u = a->u.addr; d.addr_v = a->v.addr; d.linear = a->linear;
                d.shade_u = a->u.shader; d.shade_v = a->v.shader;
                d.ulo = a->u.lo; d.uhi = a->u.hi; d.vlo = a->v.lo; d.vhi = a->v.hi;
            }
            if (k->k != hadk) { /* (each draw's own: the pieces of a window or a texture sheet differ in their region only) */
                hadk = k->k;
                d.sx0 = (s16)hadk->sx0; d.sy0 = (s16)hadk->sy0; d.sx1 = (s16)(w->strip && (s16)hadk->sx1 >= 320 ? 512 : hadk->sx1); d.sy1 = (s16)hadk->sy1;
            }
            if (s->setup) { /* DATE: its clear, then its set-up, then the draws */
                kh1_date_clear_pipe(&s->setup_pipe, &clear);
                ps[n++] = &clear;
                ps[n++] = &s->setup_pipe;
            }
            for (i = 0; i < s->n; i++) ps[n++] = &s->pipe[i];
            if (n == 1 && !k->nmat && !k->xv && !k->xi32) { /* the GS's own: a test that cannot fail, a shader that does too much */
                const KH1PipeKey *q = ps[0];
                if (q->shader.discard == KH1_DISCARD_FAIL && kh1_cmd_atf_free(r, k)) {
                    own = *q;
                    own.shader.discard = KH1_DISCARD_NONE;
                    own.shader.atst = 0;
                    q = &own;
                    d.u.aref = 0;
                }
                if (q->shader.texa && q->shader.tex == KH1_TEXFMT_RGBA8) q = kh1_gxm_frag_cut(r, k, q, &clear);
                if (q != ps[0]) { ps[0] = q; had = 0; memcpy(&d.pipe, q, sizeof d.pipe); base = variant(&q->shader); }
            }
            for (i = 0; i < n; i++) {
                if (n > 1) { memcpy(&d.pipe, ps[i], sizeof d.pipe); base = variant(&ps[i]->shader); had = 0; }
                d.vert = !k->nmat ? base : k->skin == 6 ? KH1_VERT_PPP : base + form[k->skin > 6 ? 1 : k->skin][0];
                d.stride = !k->nmat ? KH1_VTX_STRIDE : form[k->skin > 6 ? 1 : k->skin][1];
                if (!w->on) { /* the PS2's copy of the finished picture to its display is all that is expected there */
                    if (w->rt != KH1_RT_DISPLAY) continue;
                    if (!(d.src && d.src <= KH1_CMD_TARGETS)) {
                        /* 2026-12-31: what the game writes on the finished picture itself, after its copy to the display (a line of the English patch's in the
                         * Queen's court, every picture): that picture is the 3D target here, so it goes on there */
                        if (w->copied && main_at[1] && dq_target(main_at[0], KH1_RT_MAIN, main_at[1], main_at[2], false)) w->on = 1;
                        else note("a draw on the display", d.tex, k->nv);
                    }
                    else if (!k->lost && !w->copied && !k->xv && d.stride == 32) {
                        w->copied = 1;
                        shade = d.pipe.sh.tfx ? 0x808080 : ((const u32 *)(w->vb + (size_t)k->v0 * 32))[6] & 0xFFFFFF; /* (MODULATE by its corners' one colour) */
                    }
                    if (!w->on) continue;
                }
                if (k->lost) { note("a shape without room", k->nv, k->nmat); render_stats.lost++; continue; } /* its vertices or matrices found no room (ring.h): nothing of it is there to draw */
                d.cls = ps[i]->cls;
                d.stencil = ps[i]->stencil;
                d.cull = k->cull;
                d.nmat = k->nmat;
                d.nv = k->nv;
                {
                    const f32 *m = (const f32 *)(w->ub + k->moff);
                    if (d.vert == KH1_VERT_PPP) { /* an effect's mesh, placed by the chip (host/port/b3870mesh.c, mesh.v.pica) */
                        if (!k->xv || !k->xi || k->xi32 || k->nmat != 4) { note("a mesh", k->nv, k->nmat); continue; }
                        dq_draw_kept(&d, pal, m, 0, k->xv, k->xi, 0, 0, 0, 0);
                    } else if (d.stride != 32 && !(k->xv && (d.stride == KH1_VTX_SKP_STRIDE || d.stride == KH1_VTX_LIT_STRIDE))) note("a vertex form", d.vert, d.stride); /* (the skinned shapes that stay: gpu.c) */
                    else if (!k->xv) dq_draw(&d, pal, m, w->vb + (size_t)k->v0 * 32);
                    else if (k->xi32 == 2) dq_draw_kept(&d, pal, m, k->mlo, k->xv, kh1_natjc_mem + k->xoff, 0, k->byf, k->byc, k->xkeep == KH1_KEEP_JC ? k->xgen : 0); /* a run of them whose joined list stays as well */
                    else if (k->xi32 == 1 ? k->xspan > 65536 || k->v0 * 32 + k->nv * 4 > r->vring.head : k->xi32 || !k->xi) note("a kept list", k->xspan, k->nv);
                    else dq_draw_kept(&d, pal, m, k->mlo, k->xv, k->xi32 == 1 ? (const void *)(w->vb + (size_t)k->v0 * 32) : k->xi, k->xi32 == 1, k->byf, k->byc, 0); /* a shape that stays (natdraw.h natvb): its own indices, or a joined draw's from the frame's memory */
                }
            }
        }
    }
}

/* how many vblanks the game has counted since the last picture that was shown: as many of the screen's this one waits for (queue.c, the beat); 0: none,
 * a test as fast as it goes, or a film, whose pictures come by its own clock */
unsigned long kh1_n3ds_at;
static u32 beat(void) {
    static unsigned long was, had;
    const unsigned long d = kh1_n3ds_at - was, before = had;
    was = kh1_n3ds_at;
    had = d;
    extern volatile int kh1_free_now; /* (sixty.h) */
    return !kh1_n3ds_beats() ? kh1_n3ds_beats_not() : d == 1 && (before == 1 || kh1_free_now) ? 1 : 2; /* (one after a three is the game's own unevenness: two and two) */
}
/* for two eyes: how far off the nearest character is whom the picture shows, by his bones (the map's pieces have their middle anywhere); 0 nobody */
static f32 nearest(const KH1CmdRec *r, const u8 *ub) {
    f32 o = 0;
    u32 i, j;
    if (!gpu_eyes_on()) return 0;
    for (j = 0; j < r->ncmd; j++) {
        const KH1Cmd *k = &r->cmd[j];
        const f32 *m = (const f32 *)(ub + k->moff);
        const u32 lo = k->xv ? k->mlo : 0;
        if (k->kind != KH1_CMD_DRAW || k->lost || k->skin > 2 || k->nmat < lo + 4 || k->pass >= r->npass || r->pass[k->pass].rt != KH1_RT_MAIN) continue;
        for (i = lo; i < k->nmat; i++, m += 16) {
            const f32 w = m[15], x = m[3] < 0 ? -m[3] : m[3], y = m[7] < 0 ? -m[7] : m[7];
            if (w > 8 && x < w && y < w && (!(o > 0) || w < o)) o = w;
        }
    }
    return o;
}
static void frame(const KH1CmdRec *r) {
    const u8 *ub = r->uring.base + r->uring.cur * r->uring.slot, *vb = r->vring.base + r->vring.cur * r->vring.slot;
    u32 i, j, pro = 0, copied = 0, on = 0, shown = 0, strip, hollow, t0 = kh1_n3ds_us(), rt = 0;
    int pal = -1;
    Kf3Draw d;
    const bool asked = kh1_n3ds_report != 0;
    bool direct = !by_calls && !asked;
    kh1_n3ds_list = 1;
    if (!direct && !rec && !(rec = calloc(1, sizeof *rec))) direct = true;
    if (!direct) {
        if (kh1_cmd_light) kh1_cmd_atf_frame((KH1CmdRec *)r);
        kh1_gxm_frame(rec, r);
    }
    kh1_n3ds_list = 0;
    { /* the joined lists made since the last picture (cmdbuf.c natjc), for the chip */
        extern u32 kh1_natjc_fresh[2];
        if (kh1_natjc_fresh[1] > kh1_natjc_fresh[0]) gpu_flush(kh1_natjc_mem + kh1_natjc_fresh[0], kh1_natjc_fresh[1] - kh1_natjc_fresh[0]);
        kh1_natjc_fresh[0] = ~0u;
        kh1_natjc_fresh[1] = 0;
    }
    if (direct ? !gives_any(r) : !rec->n) { /* the game draws every second frame, and nothing while a film plays */
        unsigned w, h;
        bool news;
        void *t = kh1_n3ds_movie_picture(&w, &h, &news);
        if (!t || !news) return;
        frame_no++;
        dq_begin(0);
        dq_film(t, w, h);
        dq_end(0, 0x808080, 0);
        dq_begun();
        render_stats.frames++;
        kh1_n3ds_shown(++render_stats.shown);
        return;
    }
    { /* KH1_N3DS_JCDUMP=picture: the map's lists of the six from there on */
        extern u32 kh1_cmd_jcdump;
        static u32 at = 1;
        if (at == 1) at = getenv("KH1_N3DS_JCDUMP") ? (u32)atoi(getenv("KH1_N3DS_JCDUMP")) : 0;
        kh1_cmd_jcdump = at && frame_no >= at && frame_no < at + 6 ? frame_no : 0;
    }
    frame_no++;
    render_stats.list_us += kh1_n3ds_us() - t0;
    if (kh1_n3ds_keeps() || reporting || asked) {
        dq_sync();
        kh1_n3ds_keep();
        if (reporting) report_end();
        else if (asked && !part) report_start();
    }
    t0 = kh1_n3ds_us();
    kh1_n3ds_list = 2;
    dq_begin(nearest(r, ub));
    ask_again();
    if (frame_no % 60 == 0) age();
    t0 = kh1_n3ds_us();
    dq_vertices(vb, r->vring.head, r->vring.slot);
    if (r->vring.head > render_stats.v_hi) render_stats.v_hi = r->vring.head;
    if (r->uring.head > render_stats.u_hi) render_stats.u_hi = r->uring.head;
    render_stats.v_room = r->vring.slot;
    render_stats.u_room = r->uring.slot;
    render_stats.v_over = r->vring.overflows;
    render_stats.u_over = r->uring.overflows;
    render_stats.lost += r->frame.lost + r->dropped + (direct ? 0 : rec->frame.lost);
    if (direct) { look(r, &strip, &pro, &hollow); goto orders; }
    /* a frame of nothing but the texture slot's page 512 pixels wide: the pause's or a message's strip for the video output's second
     * circuit (src/screen/fade.c, framectl.c).  The recorder takes it for a capture, half the view wide: its own size here */
    strip = 0;
    for (i = 0; i < rec->n; i++)
        if (rec->call[i].op == KH1_GXM_BEGIN_SCENE) {
            const KH1GxmCall *c = &rec->call[i];
            if (c->rt != KH1_RT_SLOT || c->tgt >= KH1_CMD_TARGETS || (r->tgt[c->tgt] >> 20 & 63) != 8) { strip = 0; break; }
            strip = 1;
        }
    if (part) strip = 0;
    /* What the game draws over a finished picture (a fade's colour, a scene's black bars) opens its next frame, before the copy to the
     * display and the wipe: src/screen/brightfade.c func_00106000.  Here a frame's own picture is shown at its end, so those draws wait
     * for it: first the rest of the frame, then calls 0..pro */
    if (!strip && !part) {
        u32 other = 0, wiped = 0, disp = 0, in = 0;
        const KH1PipeKey *p = 0;
        for (i = 0; i < rec->n && !wiped; i++) {
            const KH1GxmCall *c = &rec->call[i];
            if (c->op == KH1_GXM_BEGIN_SCENE) {
                in = c->rt == KH1_RT_MAIN;
                if (c->rt == KH1_RT_DISPLAY) { if (!disp) disp = i; }
                else if (in) { if (disp && c->load != KH1_LOAD_LOAD) wiped = 1; }
                else if (!disp) other = 1;
            } else if (c->op == KH1_GXM_SET_PROGRAMS && c->pipe < rec->npipe) p = &rec->pipe[c->pipe];
            else if (c->op == KH1_GXM_DRAW && !disp && in && p) { Kf3Pipe k; memcpy(&k, p, sizeof k); other |= k.sh.tex; }
        }
        if (wiped && !other) pro = disp;
    }
    /* The PS2 shows a copy of the 3D picture made at the start of the next frame.  A frame that only wipes the 3D target (as START's
     * does, src/game/pause.c, before frames of nothing but the strip) leaves that copy on the screen: here the picture itself stays.
     * A second one in a row has shown the wiped one: black, as a fade ends */
    hollow = 0;
    if (!strip && !part) {
        u32 main = 0, n = 0, solid = 0, in = 0;
        const KH1PipeKey *p = 0;
        for (i = pro; i < rec->n; i++) {
            const KH1GxmCall *c = &rec->call[i];
            if (c->op == KH1_GXM_BEGIN_SCENE) { in = c->rt == KH1_RT_MAIN; main |= in; }
            else if (c->op == KH1_GXM_SET_PROGRAMS && c->pipe < rec->npipe) p = &rec->pipe[c->pipe];
            else if (c->op == KH1_GXM_DRAW && in) {
                Kf3Pipe k;
                n++;
                if (p) { memcpy(&k, p, sizeof k); solid += !k.sh.tex && !k.blend; }
            }
        }
        if (main && n <= 1 && solid == n) hollow = ++hollows == 1;
        else if (main) hollows = 0;
        if (hollow) owed = !getenv("KH1_N3DS_NOWIPE"); /* (the wipe left out is made before the next picture: that one, the first after a pause, does not wipe again
                                                        * and was drawn over the old picture and its depths) */
    }
    {   /* a test's look at some pictures' passes (KH1_N3DS_PASSES=vblank from:to) */
        static unsigned long from, to; static int init; extern unsigned long kh1_host_frame(void);
        if (!init) { const char *e = getenv("KH1_N3DS_PASSES"), *q = e ? strchr(e, ':') : 0; init = 1; from = e ? strtoul(e, 0, 10) : 0; to = q ? strtoul(q + 1, 0, 10) : 0; }
        if (from && kh1_host_frame() >= from && kh1_host_frame() <= to) {
            u32 q, n = 0;
            printf("passes: vblank %lu picture %u%s:", kh1_host_frame(), frame_no, part ? " (part)" : "");
            for (q = 0; q < rec->n; q++) {
                const KH1GxmCall *c = &rec->call[q];
                if (c->op == KH1_GXM_BEGIN_SCENE) { if (q) printf(" %u;", n); n = 0; printf(" rt %u tgt %u %ux%u load %u,", c->rt, c->tgt, c->w, c->h, c->load); }
                else if (c->op == KH1_GXM_DRAW) n++;
                else if (c->op == KH1_GXM_TARGET_UPLOAD) printf(" upload,");
            }
            printf(" %u\n", n);
        }
    }
orders:
    memset(&d, 0, sizeof d);
    d.tex = -1;
    if (direct) {
        Walk w = { r, ub, vb, strip, hollow, 0, 0, 0, 0 };
        walk(&w, pro);
        shown = w.shown;
        copied = w.copied;
    } else for (j = 0; j < rec->n; j++) {
        const KH1GxmCall *c = &rec->call[i = j < rec->n - pro ? j + pro : j + pro - rec->n];
        const KH1Cmd *k = c->cmd < r->ncmd ? &r->cmd[c->cmd] : 0;
        switch (c->op) {
        case KH1_GXM_TEX_UPLOAD: /* taken when it was decoded */
            break;
        case KH1_GXM_TARGET_UPLOAD: { /* a picture in the target's own layout (others are textures that only lie in its pages) */
            u32 t = c->tgt - 1u, bb = k ? k->x.bb_hi : 0, bp = bb & 0x3FFF, bw = bb >> 16 & 63, psm = bb >> 24 & 63;
            if (!c->tgt || t >= KH1_CMD_TARGETS || !k || bp != (r->tgt[t] >> 8 & 0xFFF) * 32 || bw != (r->tgt[t] >> 20 & 63) ||
                (psm != KH1_PSMCT32 && psm != KH1_PSMCT24) || (u32)k->x.w * k->x.h < 1024)
                break;
            pend[t].rt = r->tgt[t] & 0xFF;
            if (pend[t].n < UPS) pend[t].up[pend[t].n++] = (Up){ k->x.dx, k->x.dy, k->x.w, k->x.h, psm, bp, bw };
            render_stats.ups++;
            break;
        }
        case KH1_GXM_BLIT:
            if (c->tgt && c->src && k) dq_blit(c->tgt - 1, c->dx, c->dy, c->w, c->h, c->src - 1, k->x.sx, k->x.sy);
            else note("a copy between targets", (u32)c->src << 8 | c->tgt, (u32)c->w << 16 | c->h);
            break;
        case KH1_GXM_PAL_READBACK: /* (a CLUT in a target's pages: its palette came with an earlier fill) */
            render_stats.readbacks++;
            break;
        case KH1_GXM_PAL_FILL:
            if (c->slot >= 0 && c->slot < KH1_PALCACHE_SLOTS && kh1_pipes_frame_pal(c->slot)) dq_palette((u32)c->slot, kh1_pipes_frame_pal(c->slot));
            else note("a palette", (u32)c->slot, 0);
            break;
        case KH1_GXM_BEGIN_SCENE:
            rt = c->rt;
            if (i < pro && !shown) { on = 0; break; } /* (no picture of this frame's to draw over) */
            if (hollow && c->rt == KH1_RT_MAIN) { on = 0; break; }
            on = strip ? dq_target(STRIP, KF3_RT_SLOT, 512, 192, true) : dq_target(c->tgt, c->rt, c->w, c->h, c->load == KH1_LOAD_DONT_CARE || (owed && c->rt == KH1_RT_MAIN));
            if (c->rt == KH1_RT_MAIN && !strip) owed = 0;
            if (strip) dq_overlay(STRIP);
            if (c->tgt < KH1_CMD_TARGETS) {
                pend[c->tgt].rt = c->rt;
                if (c->rt == KH1_RT_MAIN) kh1_n3ds_view_w = c->w;
                if (on && c->load == KH1_LOAD_LOAD && c->rt == KH1_RT_MAIN) put_pending(c->tgt);
                else if (on) pend[c->tgt].n = 0; /* (drawn over) */
            }
            if (on && c->rt == KH1_RT_MAIN) shown = 1;
            if (!on && c->rt != KH1_RT_DISPLAY) note("a render target", c->rt, c->w << 16 | c->h);
            d.sx0 = d.sy0 = 0;
            d.sx1 = (s16)(strip ? 512 : c->w);
            d.sy1 = (s16)c->h;
            break;
        case KH1_GXM_SET_PROGRAMS:
            if (c->pipe < rec->npipe) memcpy(&d.pipe, &rec->pipe[c->pipe], sizeof d.pipe);
            d.vert = c->vert;
            break;
        case KH1_GXM_SET_REGION:
            d.sx0 = c->sx0; d.sy0 = c->sy0; d.sx1 = strip && c->sx1 >= 320 ? 512 : c->sx1; d.sy1 = c->sy1;
            break;
        case KH1_GXM_SET_TEXTURE: {
            d.src = c->src;
            d.tw = c->tex0_lo >> 26 & 15;
            d.th = (c->tex0_lo >> 30 | c->tex0_hi << 2) & 15;
            d.wtex = c->wtex;
            pal = c->pslot;
            odd = loose_log && !c->src && !sane_(c->tex0_lo, c->tex0_hi) ? 1 : 0; if (odd) { odd_lo = c->tex0_lo; odd_hi = c->tex0_hi; }
            if (c->src && c->src <= KH1_CMD_TARGETS && pend[c->src - 1].n && rt != KH1_RT_DISPLAY) put_pending(c->src - 1);
            d.tex = -1;
            if (gpu_log && gpu_log[0] == '2' && !c->src && d.pipe.sh.fst && pal >= 0 && frame_no % 64 == 0) { /* a test's look at the menus' palettes */
                const u32 *p = kh1_pipes_frame_pal(pal);
                u32 q;
                printf("kh1-n3ds: picture %u: tex0 %08x %08x slot %d palette %d:", frame_no, c->tex0_lo, c->tex0_hi, c->slot, pal);
                for (q = 0; q < 16 && p; q++) printf(" %08x", p[q]);
                printf("\n");
            }
            if (c->src) break;
            if (c->slot >= 0 && c->slot < KH1_TEXCACHE_SLOTS && slot[c->slot].px && slot[c->slot].lo == c->tex0_lo) d.tex = c->slot;
            else if (c->slot >= 0) note("a texture without room", c->tex0_lo, c->tex0_hi); /* nothing, not what lies at its address by now */
            else if (on && (d.tex = loose_of(c->tex0_lo, c->tex0_hi)) < 0) note("a picture", c->tex0_lo, c->tex0_hi);
            break;
        }
        case KH1_GXM_DRAW:
            if (!on) { /* the PS2's copy of the finished picture to its display is all that is expected there */
                if (rt == KH1_RT_DISPLAY && d.src && d.src <= KH1_CMD_TARGETS && k && !k->lost && !copied && !k->xv && c->nv && kh1_vertex_stride(d.vert) == 32) {
                    copied = 1;
                    shade = d.pipe.sh.tfx ? 0x808080 : ((const u32 *)(vb + (size_t)c->v0 * 32))[6] & 0xFFFFFF; /* (MODULATE by its corners' one colour) */
                }
                if (rt == KH1_RT_DISPLAY && !(d.src && d.src <= KH1_CMD_TARGETS)) note("a draw on the display", d.tex, c->nv);
                break;
            }
            if (!k) break;
            if (odd && !k->xv) { /* a test's (KH1_N3DS_LOOSELOG): who draws with a TEX0 that is none */
                const f32 *v = (const f32 *)(vb + (size_t)c->v0 * 32), *e = v + (c->nv - 1) * 8;
                printf("kh1-odd: picture %u tex0 %08x %08x slot %d: %u corners vert %u mats %u on %u: %.1f %.1f %g st %.3f %.3f %08x .. %.1f %.1f st %.3f %.3f | tex %u fst %u blend %u %u/%u/%u z %u%c lost %u\n", frame_no, odd_lo, odd_hi, d.tex, c->nv, d.vert, c->nmat, rt,
                       v[0], v[1], v[2], v[3], v[4], ((const u32 *)v)[6], e[0], e[1], e[3], e[4], d.pipe.sh.tex, d.pipe.sh.fst, d.pipe.blend, d.pipe.eq, d.pipe.fs, d.pipe.fd, d.pipe.ztest, d.pipe.zwrite ? 'w' : '-', k->lost);
            } else if (odd) printf("kh1-odd: picture %u tex0 %08x %08x: a kept shape, %u corners vert %u mats %u\n", frame_no, odd_lo, odd_hi, c->nv, d.vert, c->nmat);
            if (k->lost) { note("a shape without room", c->nv, c->nmat); break; } /* its vertices or matrices found no room (ring.h): nothing of it is there to draw */
            d.cls = c->cls;
            d.stencil = c->stencil;
            d.cull = c->cull;
            d.nmat = c->nmat;
            d.nv = c->nv;
            d.stride = kh1_vertex_stride(d.vert);
            memcpy(&d.u, &k->d->u, sizeof d.u);
            { /* each draw's own: the pieces of a window or a texture sheet differ in their region only, with no new texture call */
                const KH1Sampler *s = &k->d->sampler;
                d.addr_u = s->u.addr; d.addr_v = s->v.addr; d.linear = s->linear;
                d.shade_u = s->u.shader; d.shade_v = s->v.shader;
                d.ulo = s->u.lo; d.uhi = s->u.hi; d.vlo = s->v.lo; d.vhi = s->v.hi;
            }
            {   /* a test: the picture is kept (draw.c dump) as soon as one is drawn with this texture register for the Nth picture (KH1_N3DS_CHIPTEX=hex:N) */
                static u32 lo, nth, seen, last; static int init; extern volatile int kh1_chip_want;
                if (!init) { const char *e = getenv("KH1_N3DS_CHIPTEX"), *q = e ? strchr(e, ':') : 0; init = 1; lo = e ? strtoul(e, 0, 16) : 0; nth = q ? strtoul(q + 1, 0, 10) : 1; }
                if (lo && d.tex >= 0 && d.tex < (s32)KH1_TEXCACHE_SLOTS && slot[d.tex].lo == lo && last != frame_no) { last = frame_no; if (++seen == nth) { kh1_chip_want = 1; lo = 0; } }
            }
            {   /* a test's list of one picture's draws, as tools/n3ds/frameview.c -l writes them (KH1_N3DS_LIST=vblank) */
                static unsigned long at; static int init; extern unsigned long kh1_host_frame(void);
                static u32 pic;
                if (!init) { const char *e = getenv("KH1_N3DS_LIST"); init = 1; at = e ? strtoul(e, 0, 10) : 0; }
                if (at && !pic && kh1_host_frame() >= at) pic = frame_no;
                if ((at && pic == frame_no) || gpu_report) {
                    const Kf3Pipe *p = &d.pipe;
                    u32 sum[4] = { 2166136261u, 2166136261u, 2166136261u, 2166136261u }, q, e;
                    s32 mid[3] = { 0, 0, 0 };
                    for (q = 0; q < c->nv && !k->lost && d.vert != KH1_VERT_PPP; q++) { /* its corners as they will be drawn: place, texture, colour; its matrices */
                        const u32 *v = (const u32 *)(k->xv ? (const u8 *)k->xv + 32 * (size_t)(k->xi32 == 1 ? ((const u32 *)(vb + (size_t)c->v0 * 32))[q] : k->xi32 == 2 ? ((const u16 *)(kh1_natjc_mem + k->xoff))[q] : k->xi[q]) : vb + ((size_t)c->v0 + q) * 32);
                        for (e = 0; e < 3; e++) { sum[0] = (sum[0] ^ v[e]) * 16777619u; sum[1] = (sum[1] ^ v[3 + e]) * 16777619u; }
                        sum[2] = (sum[2] ^ v[6]) * 16777619u;
                        if (!q) for (e = 0; e < 3; e++) mid[e] = (s32)((const f32 *)v)[e];
                    }
                    for (q = 0; q < c->nmat * 16u && !k->lost; q++) if (q >= k->mlo * 16u || !k->xv) sum[3] = (sum[3] ^ ((const u32 *)(ub + c->moff))[k->xv ? q - k->mlo * 16u : q]) * 16777619u;
                    fprintf(gpu_report ? gpu_report : stdout, "list: %u verts, vert %u, %u mats, cull %u | tex %d src %u tfx %u tcc %u | blend %u eq %u %u %u pre %d %d fix %u fetch %u mask %x | z %u%c | atest %u/%u/%u | fog %u %06x | rt %u kept %d xi32 %u lost %u | tex0 %08x %08x | corners %08x st %08x colours %08x matrices %08x place %d %d %d\n",
                           d.nv, d.vert, d.nmat, d.cull, d.tex, d.src, p->sh.tfx, p->sh.tcc, p->blend, p->eq, p->fs, p->fd, p->sh.pre_a, p->sh.pre_d, d.u.fix, p->sh.fetch, p->mask,
                           p->ztest, p->zwrite ? 'w' : '-', p->sh.discard, p->sh.atst, d.u.aref, p->sh.fog, d.u.fogcol, rt, k->xv != 0, k->xi32, k->lost, d.tex >= 0 && d.tex < (s32)KH1_TEXCACHE_SLOTS ? slot[d.tex].lo : 0, d.tex >= 0 && d.tex < (s32)KH1_TEXCACHE_SLOTS ? slot[d.tex].hi : 0,
                           sum[0], sum[1], sum[2], sum[3], mid[0], mid[1], mid[2]);
                }
            }
            if (d.tex >= (s32)KH1_TEXCACHE_SLOTS && loose_log) { /* a test's: who draws with a picture read out of the GS memory */
                static u32 n;
                const Kf3Pipe *p = &d.pipe;
                const f32 *v = (const f32 *)(vb + (size_t)c->v0 * 32);
                if (n++ % 40 == 0 && n < 1600) printf("kh1-loose: picture %u tex0 %08x %08x: %u verts vert %u mats %u tex %u tfx %u tcc %u fst %u blend %u eq %u %u %u fix %u mask %x z %u%c atest %u/%u/%u rt %u kept %d first %.1f %.1f %.1f colour %08x\n", frame_no,
                    loose[d.tex - KH1_TEXCACHE_SLOTS].lo, loose[d.tex - KH1_TEXCACHE_SLOTS].hi, d.nv, d.vert, d.nmat, p->sh.tex, p->sh.tfx, p->sh.tcc, p->sh.fst, p->blend, p->eq, p->fs, p->fd, d.u.fix, p->mask,
                    p->ztest, p->zwrite ? 'w' : '-', p->sh.discard, p->sh.atst, d.u.aref, rt, k->xv != 0, k->xv ? 0 : v[0], k->xv ? 0 : v[1], k->xv ? 0 : v[2], k->xv ? 0 : ((const u32 *)v)[6]);
            }
            if (d.vert == KH1_VERT_PPP) { /* an effect's mesh, placed by the chip (host/port/b3870mesh.c, mesh.v.pica) */
                if (!k->xv || !k->xi || k->xi32 || c->nmat != 4) { note("a mesh", c->nv, c->nmat); break; }
                dq_draw_kept(&d, pal, (const f32 *)(ub + c->moff), 0, k->xv, k->xi, 0, 0, 0, 0);
                break;
            }
            if (d.stride != 32 && !(k->xv && (d.stride == 16 || d.stride == KH1_VTX_LIT_STRIDE || d.stride == 52 || d.stride == 88 || d.stride == 104))) { note("a vertex form", d.vert, d.stride); break; } /* (the skinned shapes that stay: gpu.c) */
            if (k->xv && k->xi32 == 2) { /* a run of them whose joined list stays as well */
                dq_draw_kept(&d, pal, (const f32 *)(ub + c->moff), k->mlo, k->xv, kh1_natjc_mem + k->xoff, 0, k->byf, k->byc, k->xkeep == KH1_KEEP_JC ? k->xgen : 0);
                break;
            }
            if (k->xv) { /* a shape that stays (natdraw.h natvb): its own indices, or a joined draw's from the frame's memory */
                if (k->xi32 == 1 ? k->xspan > 65536 || c->v0 * 32 + c->nv * 4 > r->vring.head : k->xi32 || !k->xi) { note("a kept list", k->xspan, c->nv); break; }
                dq_draw_kept(&d, pal, (const f32 *)(ub + c->moff), k->mlo, k->xv, k->xi32 == 1 ? (const void *)(vb + (size_t)c->v0 * 32) : k->xi, k->xi32 == 1, k->byf, k->byc, 0);
                break;
            }
            dq_draw(&d, pal, (const f32 *)(ub + c->moff), vb + (size_t)c->v0 * 32);
            break;
        }
    }
    for (i = 0; i < KH1_CMD_TARGETS && !part; i++) /* a picture written straight to the display (nothing draws it there) */
        if (pend[i].rt == KH1_RT_DISPLAY && pend[i].n) { put_pending(i); shown = 1; shade = 0x808080; }
    if (copied || part) bare = 0;
    else if (shown && ++bare > 4) shade = 0x808080; /* (no copies are made here: nothing darkens this picture) */
    if (part) shown = 0;
    else {
        unsigned w, h;
        bool news;
        void *t = kh1_n3ds_movie_picture(&w, &h, &news);
        if (t) { dq_film(t, w, h); shown = 1; }
    }
    large_made();
    { /* A room's first picture names every piece of it alone (they are joined from the second on), and where that is more than the table holds, what comes last is
       * left out: Traverse Town's had no ground, nobody in it and no display (2026-12-30..2027-01-02, "lost 60").  Such a picture is not shown, the one before it
       * stays; twice at most, should every picture be one.  KH1_N3DS_HALFSHOWN=1, a test: as before */
        static u32 held;
        static int half = -1;
        if (half < 0) half = getenv("KH1_N3DS_HALFSHOWN") != NULL;
        if (!r->dropped || part) held = part ? held : 0;
        else if (shown && !half && held < 2) { held++; shown = 0; printf("kh1-n3ds: picture %u: not shown: %u draws had no place in it\n", frame_no, r->dropped); }
    }
    dq_end(shown, shade, shown ? beat() : 0);
    { /* the drawing thread has begun this one, so the chip is done with the picture two before it (queue.c): its vertices' memory is
       * the recorder's again (ring.h's third slot), and the shapes that stay it named may go */
        static u32 before, last;
        kh1_n3ds_list = 3;
        dq_begun();
        kh1_n3ds_list = 0;
        if (before) kh1_natvb_publish(before);
        before = last;
        if (r->xseq) last = r->xseq;
        { /* (KH1_N3DS_LATE=2: the picture before this one spoilt while the chip may still draw it, so a late test must show it) */
            static int spoil = -1;
            if (spoil < 0) spoil = getenv("KH1_N3DS_LATE") && atoi(getenv("KH1_N3DS_LATE")) == 2;
            if (spoil) memset(r->vring.base + (r->vring.cur + KH1_RING_FRAMES - 1) % KH1_RING_FRAMES * r->vring.slot, 0, 256 << 10);
        }
    }
    render_stats.frames++;
    render_stats.shown += shown;
    render_stats.draw_us += kh1_n3ds_us() - t0;
    if (shown) kh1_n3ds_shown(render_stats.shown);
}

/* the game reads a finished picture back (host/null/gsimage.c: the frozen background of its questions and menus): the
 * frame so far is drawn, then the target's pixels are copied from the chip, as host/vita/main.c gs_store does */
void kh1_n3ds_quiet(void) {
    if (kh1_gsq_on) {
        kh1_gsq_sync();
        if (kh1_gpuq_on) kh1_gpuq_wait();
    }
    dq_sync();
    gpu_wait();
}
static void w_part(const u32 *a, const u32 *d, u32 n) {
    (void)a; (void)d; (void)n;
    part = 1;
    kh1_pipes_frame();
    part = 0;
}
static void store(u32 psm, u32 sbp, u32 sbw, u32 sx, u32 sy, u32 w, u32 h, void *dst) {
    const KH1CmdRec *r;
    u32 i, page = sbp >> 5, gw = sbw * 64, id;
    f32 vw, kx = 0, ox = 0;
    int ok;
    if ((psm != KH1_PSMCT32 && psm != KH1_PSMCT24) || (sbp & 31) || !sbw || (id = kh1_target_id(page, sbw, KH1_PSMCT24)) == KH1_RT_OTHER) return;
    if (kh1_gsq_on) {
        { extern void kh1_natvb_flush(void); kh1_natvb_flush(); }
        kh1_gsq_put(w_part, 0, 0, 0, 0);
        kh1_gsq_sync();
        if (kh1_gpuq_on) kh1_gpuq_wait();
    } else w_part(0, 0, 0);
    r = kh1_pipes_recorder();
    for (i = 0; i < r->ntgt; i++)
        if ((r->tgt[i] >> 8 & 0xFFF) == page && (r->tgt[i] >> 20 & 63) == sbw) break;
    if (i == r->ntgt) { note("a store from a target not drawn", sbp, w << 16 | h); return; }
    vw = r->tsw[i];
    if (vw > (f32)gw) {
        if (!sx && w == gw) kx = vw / (f32)gw; /* the wide view squeezed into the PS2's columns */
        else ox = (vw - (f32)gw) * 0.5f;
    }
    dq_sync();
    ok = gpu_read(id == KH1_RT_DISPLAY ? -1 : (s32)i, psm == KH1_PSMCT24 ? 3 : 4, sx, sy, w, h, kx, ox, id == KH1_RT_DISPLAY ? 448 : 0, dst);
    if (!ok) memset(dst, 0, w * h * (psm == KH1_PSMCT24 ? 3 : 4)); /* (black, not what lies at that place of the PS2's own memory) */
    if (render_stats.stores++ < 24) printf("kh1-n3ds: picture %u read back: %u x %u at %u, %u of %04x: %s\n", frame_no, w, h, sx, sy, sbp, ok ? "done" : "FAILED");
}

int kh1_vita_gxm_ppp_ok = 1;                 /* b3870mesh.c asks for the program that draws them by this name */
extern int kh1_b3870_gpu, kh1_b3870_tri;
extern u32 kh1_natobj_reserve_mb;
extern int kh1_natvb_bydraw;
int kh1_n3ds_render_start(void) {
    if (!gpu_init()) return 0;
    by_calls = getenv("KH1_N3DS_CALLS") || getenv("KH1_N3DS_LIST") || getenv("KH1_N3DS_PASSES") || getenv("KH1_N3DS_LOOSELOG") || (gpu_log && gpu_log[0] == '2');
    kh1_cmd_light = !by_calls;
    kh1_pipes_gxm_count = 0;            /* the list, if any, is made here */
    kh1_texcache_budget = 1u << 19;     /* the recorder's own texels, a word each: 2 MiB, given back once taken (texthin) */
    if (!px_start((getenv("KH1_N3DS_PICTURES_KB") ? (u32)atoi(getenv("KH1_N3DS_PICTURES_KB")) : 8192u) << 10)) printf("kh1-n3ds: no memory of their own for the pictures\n");
    gpu_work = kh1_texcache_spare;
    loose_log = getenv("KH1_N3DS_LOOSELOG") != NULL;
    if (getenv("KH1_N3DS_HOG")) { void *hog = malloc((size_t)atoi(getenv("KH1_N3DS_HOG")) << 10); printf("kh1-n3ds: a test: %s KiB of the heap held back: %p\n", getenv("KH1_N3DS_HOG"), hog); }
    if (getenv("KH1_N3DS_PACK")) gpu_pack = atoi(getenv("KH1_N3DS_PACK"));
    if (getenv("KH1_N3DS_BESIDE")) gpu_beside = atoi(getenv("KH1_N3DS_BESIDE"));
    { extern int gpu_bodies; if (getenv("KH1_N3DS_BODIES")) gpu_bodies = atoi(getenv("KH1_N3DS_BODIES")); }
    if (getenv("KH1_N3DS_PARTS")) gpu_parts = atoi(getenv("KH1_N3DS_PARTS"));
    if (getenv("KH1_N3DS_DIRECT")) gpu_direct = atoi(getenv("KH1_N3DS_DIRECT"));
    { FILE *f = fopen("sdmc:/3ds/kh1/long.txt", "r"); if (f) { fclose(f); gpu_short = 0; printf("kh1-n3ds: long.txt is there: the long programs\n"); } } /* (draw.c: the chip stopped before) */
    if (getenv("KH1_N3DS_SHORT")) gpu_short = atoi(getenv("KH1_N3DS_SHORT"));
    if (getenv("KH1_N3DS_GLOW")) gpu_glow = atoi(getenv("KH1_N3DS_GLOW"));
    if (getenv("KH1_N3DS_SHARP")) gpu_sharp = atoi(getenv("KH1_N3DS_SHARP"));
    gpu_smooth = getenv("KH1_N3DS_SMOOTH") && atoi(getenv("KH1_N3DS_SMOOTH"));
    { extern bool queue_late; queue_late = getenv("KH1_N3DS_LATE") != NULL; } /* (queue.c: a test) */
    dq_start();
    { /* the shapes that stay (natvb): the PS2's own records are read once, not every frame */
        const char *e = getenv("KH1_N3DS_SHAPES_KB");
        /* 2026-12-29: 5.5 MiB, was 5.  They are kept in a ring, the oldest thrown out first, so what does not fit whole is made again whole, every picture:
         * three people close by in the Destiny Islands opening (their skins, 52 to 104 bytes a corner) did not, 13 pictures a second on the console */
        u32 kb = e ? (u32)atoi(e) : 5632;
        { /* the effects' meshes in a part of it (KH1_N3DS_MESHES=0: their corners worked out by the game's core, as before) */
            const char *m = getenv("KH1_N3DS_MESHES");
            kh1_b3870_gpu = kh1_b3870_tri = m ? atoi(m) : 1;
            kh1_natvb_bydraw = getenv("KH1_N3DS_BYDRAW") ? atoi(getenv("KH1_N3DS_BYDRAW")) : 1; /* a rigid part's colour and fog as the draw's */
            kh1_natobj_reserve_mb = 2; /* (theirs and the characters' whole parts; the rest is the map's) */
        }
        if (kb && (kh1_natvb_mem = gpu_alloc(kb << 10))) {
            kh1_natvb_bytes = kb << 10;
            kh1_natvb_fenced = 1;
        } else kh1_natvb = 0;
        printf("kh1-n3ds: shapes that stay: %u KiB %s\n", kb, kh1_natvb_mem ? "taken" : "none");
        if (kh1_natvb_mem) { /* and the map's joined lists (cmdbuf.c natjc) */
            const char *j = getenv("KH1_N3DS_LISTS_KB");
            kh1_natjc_bytes = (j ? (u32)atoi(j) : 1280u) << 10;
            if (!kh1_natjc_bytes || !(kh1_natjc_mem = gpu_alloc(kh1_natjc_bytes))) kh1_natjc_bytes = 0;
        }
    }
    if (getenv("KH1_N3DS_CLOCK")) kh1_vu1_clock = (u32 (*)(void))kh1_n3ds_us; /* the queues' own times: a call at every op, for tests */
    kh1_pipes_frame_hook = frame;
    kh1_gs_store_hook = store;
    return 1;
}

void *kh1_n3ds_ring(u32 bytes) {
    void *p = gpu_alloc(bytes);
    printf("kh1-n3ds: vertex ring: %u KiB %s\n", bytes >> 10, p ? "taken" : "REFUSED");
    return p;
}
