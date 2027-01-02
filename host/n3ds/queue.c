/* citro3d: Copyright (C) 2014-2018 fincs
 *
 * This software is provided 'as-is', without any express or implied warranty.  In no event will the authors be held liable for any damages arising from
 * the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose, including commercial applications, and to alter it and redistribute it freely,
 * subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software.  If you use this software in a
 *    product, an acknowledgment in the product documentation would be appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution. */
/* citro3d 1.7.1's render queue (source/renderqueue.c, Copyright (C) 2014-2018 fincs, zlib licence), ALTERED for this port; linked in place
 * of the library's own.  There a picture's list is begun once the chip is done with the picture before, so the chip rests while the
 * processor lists: 8 to 10 ms of a picture on a New 2DS XL.  Here each picture has a command list and a queue of its own, two in turn:
 * a picture is begun at once and given to the chip at its end, when the one before is drawn.
 * So while picture n is listed the chip may still draw n - 1, and is done with n - 2: what a picture uses (textures, vertices, lists)
 * stays as it is until the second picture after it has begun (gpu.c, render.c, ring.h's three slots).
 *
 * The beat (2026-12-30).  A picture was on the screen as soon as the chip was done with it, so one that took 45 ms after one that took 20 was seen as
 * just that: the beach on the console, 30 pictures a second over ten seconds and a third of them late.  Now the top screen has three buffers in turn,
 * and a picture is put on the screen when the one before has been seen for as many of the screen's own vblanks as the game has counted between the
 * two (queue_beat: two in the game, one in the title's menus).  What is done early waits, and a late one uses up that wait instead of being seen late:
 * main.c keeps the game's clock so that there is some.  The chip begins a picture when its buffer is off the screen, from the vblank's own call. */
#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "queue.h"

bool C3Di_SplitFrame(u32 **pBuf, u32 *pSize); /* the library's (base.c) */

#define ENTRIES 160 /* a picture's commands: its lists, copies and clears; twice where there is one for each eye */
typedef struct {
    gxCmdQueue_s q;
    gxCmdEntry_s entry[ENTRIES];
    u32 *cmd;
    volatile bool pending; /* given (or held), not drawn yet */
    volatile bool begun;   /* its queue is the system library's current one (unhook) */
    bool top, bottom, stereo;
    u32 nr;                /* the beat: which picture of the top screen's it is */
    TickCounter time;
} Picture;
static Picture pic[2], single; /* single: a copy or a clear with no picture open */
static unsigned at;            /* the one listed, or the next */
static Picture *kept;          /* queue_late */
unsigned queue_list_bytes = 512 * 1024;
bool queue_late;
void (*queue_between)(void);

static C3D_RenderTarget *firstTarget, *lastTarget, *linkedTarget[3];
static TickCounter cpuTime;
static volatile float drawn_ms;
static float usage, framerate = 60.0f, framerateCounter[2] = { 60.0f, 60.0f };
static u32 frameCounter[2];
static bool inFrame, listed; /* listed: pic[at] holds orders the chip has not been given */
static void (*frameEndCb)(void *);
static void *frameEndCbData;

static bool framerateLimit(int id) {
    framerateCounter[id] -= framerate;
    if (framerateCounter[id] <= 0.0f) { framerateCounter[id] += 60.0f; return true; }
    return false;
}
static void on_vblank(void);
static void onVBlank0(void *p) { (void)p; on_vblank(); if (framerateLimit(0)) frameCounter[0]++; }
static void onVBlank1(void *p) { (void)p; if (framerateLimit(1)) frameCounter[1]++; }

/* ---- the beat: pictures by their number.  Three hands: made (the drawing thread's), drawn, put and seen (the system library's event thread's) */
#define V_TICKS 4481136u /* the screen's vblank in ticks: 59.83 a second */
unsigned queue_beat;
QueueSeen queue_seen;
QueueLine queue_line[256];
volatile int queue_late_ms;
volatile unsigned queue_spare, queue_spares;
static u8 *top_fb[3], *right_fb[3]; /* (the right eye's: while the slider is up) */
static u32 top_mode, made;
static volatile u32 vb, drawn, put, seen, put_vb;
static volatile u64 vb_at;
static struct { u32 step, count; u64 done; const u8 *right; } of[4]; /* count: the beat it is counted by (step, but for KH1_N3DS_BEAT=0) */
static Picture *volatile waits; /* given, its buffer still on the screen */
static u64 waits_at;

static void put_next(void) {
    static u32 side, n, least = ~0u;
    while (put != drawn) {
        const u32 nr = put + 1, step = of[nr & 3].step, count = of[nr & 3].count, to = vb + 1, gap = to - put_vb;
        if (step && (s32)gap < (s32)step) break;
        side ^= 1;
        { const u8 *right = of[nr & 3].right; gspPresentBuffer(GSP_SCREEN_TOP, side, top_fb[nr % 3], right ? right : top_fb[nr % 3], GSP_SCREEN_WIDTH * 3, right ? (top_mode & ~(1u << 6)) | 1u << 5 : top_mode); }
        put_vb = to;
        put = nr;
        if (count) {
            const s64 w = (s64)(vb_at + V_TICKS - of[nr & 3].done);
            const u32 us = w > 0 ? (u32)((u64)w * 62575 >> 24) : 0;
            queue_seen.n++;
            queue_seen.late[gap <= count ? 0 : gap - count > 3 ? 3 : gap - count]++;
            queue_seen.spare_us += us;
            { QueueLine *l = &queue_line[queue_seen.n & 255]; l->gap = (u8)(gap > 255 ? 255 : gap); l->wait = (u8)(us / 1000 > 255 ? 255 : us / 1000); l->late = (s8)(queue_late_ms > 127 ? 127 : queue_late_ms < -127 ? -127 : queue_late_ms); } /* (tour.c) */
            if (us < least) least = us;
            if (++n == 48) { queue_spare = least; __dmb(); queue_spares++; n = 0; least = ~0u; }
        }
    }
}
static bool room(const Picture *p) { return !p->top || !of[p->nr & 3].step || (s32)(seen - (p->nr - 2)) >= 0; }
static void go(Picture *p);
static void waits_go(void) {
    Picture *p = waits;
    if (p && room(p) && __sync_bool_compare_and_swap(&waits, p, NULL)) go(p);
}
static void give(Picture *p) {
    if (room(p)) { go(p); return; }
    waits_at = svcGetSystemTick();
    __dmb();
    waits = p;
    __dmb();
    waits_go(); /* (the vblank may have come in between) */
}
/* (no vblank was told of for so long: the system has the screen, or keeps its events) */
static void waits_look(void) {
    if (waits && svcGetSystemTick() - waits_at > SYSCLOCK_ARM11 / 8) { seen = put = drawn; waits_go(); }
}
static void on_vblank(void) {
    vb_at = svcGetSystemTick();
    vb++;
    seen = put;
    put_next();
    waits_go();
}
static void top_set_up(void) {
    const u32 bytes = GSP_SCREEN_WIDTH * GSP_SCREEN_HEIGHT_TOP * 3;
    u8 *a = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL), *b;
    if (gfxGetScreenFormat(GFX_TOP) != GSP_BGR8_OES || gfxIs3D() || gfxIsWide()) return;
    gfxScreenSwapBuffers(GFX_TOP, false); /* (a is the one on the screen now, number 0) */
    b = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
    top_fb[2] = linearGetSize(a) >= bytes * 2 ? a + bytes : linearGetSize(b) >= bytes * 2 ? b + bytes : linearAlloc(bytes);
    if (a == b || !top_fb[2]) return;
    memset(top_fb[2], 0, bytes);
    GSPGPU_FlushDataCache(top_fb[2], bytes);
    top_fb[1] = b;
    top_mode = GSP_BGR8_OES | 1u << 6 | 1u << 8; /* (as gfxScreenSwapBuffers says it: no 3D, from the main memory) */
    top_fb[0] = a;
}

static void finished(gxCmdQueue_s *q) {
    Picture *p = q->user;
    if (p != &single) { osTickCounterUpdate(&p->time); drawn_ms = (float)osTickCounterRead(&p->time); }
    if (p->top && top_fb[0]) {
        of[p->nr & 3].done = svcGetSystemTick();
        drawn = p->nr;
        put_next();
    } else if (p->top) gfxScreenSwapBuffers(GFX_TOP, p->stereo);
    if (p->bottom) gfxScreenSwapBuffers(GFX_BOTTOM, false);
    p->top = p->bottom = false;
    __dmb();
    p->pending = false;
}
static void go(Picture *p) {
    osTickCounterStart(&p->time);
    if (p->q.numEntries) gxCmdQueueRun(&p->q);
    else p->pending = false;
    __dmb();
    p->begun = true;
}
static void kept_go(void) {
    Picture *p = kept;
    if (!p || pic[(p - pic) ^ 1].pending) return;
    kept = NULL;
    give(p);
}
/* no queue is the system library's current one any more (a command put in that one would go at once); not while the chip has one */
static void unhook(void) {
    Picture *o = &pic[at ^ 1];
    if (!o->pending || o == kept) gxCmdQueueStop(NULL);
    else if (__sync_bool_compare_and_swap(&waits, o, NULL)) { /* (out of the vblank's reach for as long) */
        gxCmdQueueStop(NULL);
        __dmb();
        waits = o;
        __dmb();
        waits_go();
    } else { /* the vblank's call has just taken it, on another core, and is about to begin it.  Until it has, the current queue is still the old one, this
              * picture's own: its first order would go to the chip at once, and the library, taking that for a running queue, would leave the other
              * picture out without a word: the chip "stopped" (2026-12-31, one start in thirty of build 50's first form; build 49 has the same gap) */
        while (o->pending && !o->begun) svcSleepThread(20000);
    }
}
/* A picture given a quarter of a second ago and not drawn: the log says how far the chip is with it, and one that was never begun is begun again.  The
 * library's gxCmdQueueRun comes back without a word while it takes a queue to be running (2026-12-31: a start in thirty stood still on the title) */
unsigned queue_again;
static void stuck_look(void) {
    static u64 since[2];
    static u32 told[2];
    int i;
    for (i = 0; i < 2; i++) {
        Picture *p = &pic[i];
        const u64 now = svcGetSystemTick();
        if (!p->pending || p == waits || p == kept) { since[i] = 0; told[i] = 0; continue; }
        if (!since[i]) { since[i] = now; continue; }
        if (now - since[i] < SYSCLOCK_ARM11 / 4) continue;
        since[i] = now;
        if (told[i]++ < 4) printf("kh1-queue: picture %lu (list %d, listing %u) stands: of %u orders %u sent, %u done; the other: pending %d, of %u %u sent, %u done; single: pending %d, of %u %u sent, %u done\n", p->nr, i, at, p->q.numEntries,
            p->q.curEntry, p->q.lastEntry, pic[i ^ 1].pending, pic[i ^ 1].q.numEntries, pic[i ^ 1].q.curEntry, pic[i ^ 1].q.lastEntry, single.pending, single.q.numEntries, single.q.curEntry, single.q.lastEntry);
        if (!p->q.curEntry && !p->q.lastEntry && p->q.numEntries) { queue_again++; go(p); }
    }
}
bool queue_free(void) {
    kept_go();
    waits_look();
    stuck_look();
    return !pic[at ^ 1].pending;
}
bool queue_drain(s64 ticks) {
    u64 t0 = svcGetSystemTick();
    while (pic[0].pending || pic[1].pending || single.pending) {
        kept_go();
        waits_look();
        stuck_look();
        if (ticks >= 0 && (s64)(svcGetSystemTick() - t0) > ticks) return false;
        svcSleepThread(50000);
    }
    return true;
}
void queue_state(char *out, size_t n) { /* (the log's, when the game stands still) */
    snprintf(out, n, "pictures: made %lu, drawn %lu, put %lu, seen %lu; vblanks %lu, the last %lu ms ago; the lists: %s %s, one waits for its buffer: %s", made, drawn, put, seen, vb,
             (u32)((svcGetSystemTick() - vb_at) * 62575 >> 24) / 1000, pic[0].pending ? "given" : "free", pic[1].pending ? "given" : "free", waits ? "yes" : "no");
}
bool queue_rests(void) { return !pic[0].pending && !pic[1].pending; }
float queue_usage(void) { return usage; }
void *queue_scratch(size_t n) {
    Picture *p = &pic[listed ? at ^ 1 : at];
    return inFrame || p->pending || single.pending || n > queue_list_bytes ? NULL : p->cmd;
}

void C3D_FrameSync(void) {
    u32 start[2] = { frameCounter[0], frameCounter[1] };
    do gspWaitForAnyEvent(); while (*(volatile u32 *)&frameCounter[0] == start[0] || *(volatile u32 *)&frameCounter[1] == start[1]);
}
u32 C3D_FrameCounter(int id) { return frameCounter[id]; }
void C3Di_RenderQueueEnableVBlank(void) {
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, onVBlank0, NULL, false);
    gspSetEventCallback(GSPGPU_EVENT_VBlank1, onVBlank1, NULL, false);
}
void C3Di_RenderQueueDisableVBlank(void) {
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, NULL, NULL, false);
    gspSetEventCallback(GSPGPU_EVENT_VBlank1, NULL, NULL, false);
}
static void set_up(Picture *p) {
    p->q.entries = p->entry;
    p->q.maxEntries = ENTRIES;
    gxCmdQueueSetCallback(&p->q, finished, p);
}
void C3Di_RenderQueueInit(void) {
    C3Di_RenderQueueEnableVBlank();
    set_up(&pic[0]);
    set_up(&pic[1]);
    set_up(&single);
    pic[0].cmd = linearAlloc(queue_list_bytes);
    pic[1].cmd = linearAlloc(queue_list_bytes);
    GX_BindQueue(&single.q);
    top_set_up();
}
static void C3Di_RenderTargetDestroy(C3D_RenderTarget *target);
void C3Di_RenderQueueExit(void) {
    C3D_RenderTarget *a, *next;
    int i;
    queue_drain(-1);
    GX_BindQueue(NULL);
    C3Di_RenderQueueDisableVBlank();
    for (i = 0; i < 3; i++) linkedTarget[i] = NULL;
    for (a = firstTarget; a; a = next) { next = a->next; C3Di_RenderTargetDestroy(a); }
    linearFree(pic[0].cmd);
    linearFree(pic[1].cmd);
}
void C3Di_RenderQueueWaitDone(void) { queue_drain(-1); }
float C3D_FrameRate(float fps) {
    float old = framerate;
    if (fps > 0.0f && fps <= 60.0f) framerate = framerateCounter[0] = framerateCounter[1] = fps;
    return old;
}

bool C3D_FrameBegin(u8 flags) {
    Picture *p = &pic[at];
    if (inFrame || !p->cmd) return false;
    if (flags & C3D_FRAME_SYNCDRAW) C3D_FrameSync();
    if (p->pending) return false; /* (never: C3D_FrameEnd waited for it) */
    inFrame = listed = true;
    osTickCounterStart(&cpuTime);
    unhook();
    gxCmdQueueClear(&p->q);
    GX_BindQueue(&p->q);
    GPUCMD_SetBuffer(p->cmd, queue_list_bytes / 4, 0);
    return true;
}
bool C3D_FrameDrawOn(C3D_RenderTarget *target) {
    if (!inFrame) return false;
    target->used = true;
    C3D_SetFrameBuf(&target->frameBuf);
    C3D_SetViewport(0, 0, target->frameBuf.width, target->frameBuf.height);
    return true;
}
void C3D_FrameSplit(u8 flags) {
    u32 *buf, size;
    if (inFrame && C3Di_SplitFrame(&buf, &size)) GX_ProcessCommandList(buf, size * 4, flags);
}
/* ---- a picture for each eye */
static unsigned eyes_from, eyes_to;
static bool eyes_two; /* the picture in hand has its left one on the way: the last transfer is the right one's */
bool queue_eyes_room(bool want) {
    const u32 bytes = GSP_SCREEN_WIDTH * GSP_SCREEN_HEIGHT_TOP * 3;
    int i;
    if (!top_fb[0]) return false;
    if (want == (right_fb[2] != NULL)) return want;
    if (want) {
        for (i = 0; i < 3; i++) if (!right_fb[i]) {
            if (!(right_fb[i] = linearAlloc(bytes))) return false; /* (the caller makes room and asks again) */
            memset(right_fb[i], 0, bytes);
            GSPGPU_FlushDataCache(right_fb[i], bytes);
        }
        return true;
    }
    for (i = 0; i < 4; i++) if (of[i].right) return false; /* (one of the last pictures still shows them) */
    for (i = 0; i < 3; i++) { linearFree(right_fb[i]); right_fb[i] = NULL; }
    return false;
}
unsigned queue_shown(void) { return seen; }
void queue_eyes_from(void) { C3D_FrameSplit(0); eyes_from = eyes_to = pic[at].q.numEntries; }
void queue_eyes_to(void) { C3D_FrameSplit(0); eyes_to = pic[at].q.numEntries; }
bool queue_eyes_turn(C3D_RenderTarget *screen, u32 *const *flip, unsigned n) {
    Picture *p = &pic[at];
    unsigned i, k = 0, all = 0;
    if (!inFrame || !right_fb[2]) return false;
    C3D_FrameSplit(0);
    for (i = eyes_from; i < eyes_to; i++) if ((p->entry[i].data[0] & 0xFF) == 1) all += p->entry[i].data[2] / 4;
    if (p->q.numEntries + (eyes_to - eyes_from) + 12 > ENTRIES || all + 8192 > gpuCmdBufSize) return false;
    { const u32 dim = GX_BUFFER_DIM((u32)screen->frameBuf.width, (u32)screen->frameBuf.height); GX_DisplayTransfer((u32 *)screen->frameBuf.colorBuf, dim, (u32 *)top_fb[(made + 1) % 3], dim, screen->transferFlags); }
    for (i = eyes_from; i < eyes_to; i++) {
        gxCmdEntry_s e = p->entry[i];
        const u32 kind = e.data[0] & 0xFF;
        if (kind == 1) {
            const u32 *s = (const u32 *)e.data[1], w = e.data[2] / 4;
            u32 *o = gpuCmdBuf;
            memcpy(o, s, w * 4);
            while (k < n && (flip[k] < s || flip[k] >= s + w)) k++; /* (in the order they were written) */
            for (; k < n && flip[k] >= s && flip[k] < s + w; k++) { o[flip[k] - s] ^= 0x80000000u; o[flip[k] - s + 2] ^= 0x80000000u; }
            gpuCmdBuf += w;
            gpuCmdBufSize -= w;
            gpuCmdBufOffset = 0;
            e.data[1] = (u32)o;
        } else if (kind != 2) continue; /* (a texture's move is made; a clear comes again) */
        gxCmdQueueAdd(&p->q, &e);
    }
    return eyes_two = true;
}
/* (KH1_N3DS_EYESPROOF, a test: the buffers on the screen are read twice; while the same picture is shown they must not change) */
void queue_eyes_proof(void) {
    static u8 *own;
    static unsigned n[2][4]; /* asked, another picture meanwhile, changed with it, changed without: torn */
    const u32 bytes = GSP_SCREEN_WIDTH * GSP_SCREEN_HEIGHT_TOP * 3;
    int e;
    if (!own && !(own = malloc(bytes))) return;
    for (e = 0; e < 2; e++) {
        const u32 s0 = seen;
        const u8 *fb = e ? of[s0 & 3].right : top_fb[s0 % 3];
        bool other, was;
        if (!fb) continue;
        GSPGPU_InvalidateDataCache(fb, bytes);
        memcpy(own, fb, bytes);
        GSPGPU_InvalidateDataCache(fb, bytes);
        was = memcmp(own, fb, bytes) != 0;
        __dmb();
        other = seen != s0;
        n[e][0]++; n[e][1] += other; n[e][2] += other && was; n[e][3] += !other && was;
        if (!other && was && n[e][3] < 20) printf("kh1-eyes: TORN: the %s eye's picture %lu changed while it was shown\n", e ? "right" : "left", s0);
    }
    if (n[0][0] % 50 == 0) printf("kh1-eyes: left: %u looks, %u with another picture meanwhile (%u changed), %u changed while shown; right: %u, %u (%u), %u\n", n[0][0], n[0][1], n[0][2], n[0][3], n[1][0], n[1][1], n[1][2], n[1][3]);
}
void C3D_FrameEnd(u8 flags) {
    extern u32 __ctru_linear_heap, __ctru_linear_heap_size;
    Picture *p = &pic[at];
    C3D_RenderTarget *t;
    int i;
    if (!inFrame) return;
    if (frameEndCb) frameEndCb(frameEndCbData);
    C3D_FrameSplit(flags);
    usage = (float)(gpuCmdBuf + gpuCmdBufOffset - p->cmd) * 4 / (float)queue_list_bytes;
    GPUCMD_SetBuffer(NULL, 0, 0);
    osTickCounterUpdate(&cpuTime);
    if (!(flags & GX_CMDLIST_FLUSH)) GSPGPU_FlushDataCache((void *)__ctru_linear_heap, __ctru_linear_heap_size);
    while (!queue_free()) svcSleepThread(50000);
    if (queue_between) {
        void (*f)(void) = queue_between;
        queue_between = NULL;
        inFrame = false;
        f();
        inFrame = true;
        unhook();
        GX_BindQueue(&p->q);
    }
    /* (from here on: the screen's other buffer is known only once the picture before has turned it) */
    p->stereo = false;
    for (i = 2; i >= 0; i--) {
        t = linkedTarget[i];
        if (!t || !t->used) continue;
        t->used = false;
        if (t->screen == GFX_TOP && top_fb[0]) {
            const u32 dim = GX_BUFFER_DIM((u32)t->frameBuf.width, (u32)t->frameBuf.height);
            p->nr = ++made;
            of[p->nr & 3].step = queue_beat == 3 ? 0 : queue_beat;
            of[p->nr & 3].count = queue_beat == 3 ? 2 : queue_beat;
            of[p->nr & 3].right = eyes_two ? right_fb[p->nr % 3] : NULL;
            GX_DisplayTransfer((u32 *)t->frameBuf.colorBuf, dim, (u32 *)(eyes_two ? right_fb : top_fb)[p->nr % 3], dim, t->transferFlags);
        } else
        C3D_FrameBufTransfer(&t->frameBuf, t->screen, t->side, t->transferFlags);
        if (t->screen == GFX_TOP) { p->top = true; if (t->side == GFX_RIGHT) p->stereo = true; }
        else if (t->screen == GFX_BOTTOM) p->bottom = true;
    }
    inFrame = false;
    eyes_two = false;
    GX_BindQueue(&single.q);
    p->begun = false;
    p->pending = true;
    listed = false;
    at ^= 1;
    if (queue_late) kept = p;
    else give(p);
}
void C3D_FrameEndHook(void (*hook)(void *), void *param) { frameEndCb = hook; frameEndCbData = param; }
float C3D_GetDrawingTime(void) { return drawn_ms; }
float C3D_GetProcessingTime(void) { return (float)osTickCounterRead(&cpuTime); }

/* ---- the targets, as they were ---- */
static bool addrIsVRAM(const void *p) { return (u32)p - OS_VRAM_VADDR < OS_VRAM_SIZE; }
static vramAllocPos addrGetVRAMBank(const void *p) { return (u32)p - OS_VRAM_VADDR < OS_VRAM_SIZE / 2 ? VRAM_ALLOC_A : VRAM_ALLOC_B; }
static void target_add(C3D_RenderTarget *t) {
    t->prev = lastTarget;
    t->next = NULL;
    if (lastTarget) lastTarget->next = t;
    if (!firstTarget) firstTarget = t;
    lastTarget = t;
}
static void *depth_room(size_t size, const void *color) { /* the other bank of the chip's memory first */
    vramAllocPos bank = addrGetVRAMBank(color);
    void *d = vramAllocAt(size, bank ^ VRAM_ALLOC_ANY);
    return d ? d : vramAllocAt(size, bank);
}
C3D_RenderTarget *C3D_RenderTargetCreate(int width, int height, GPU_COLORBUF colorFmt, C3D_DEPTHTYPE depthFmt) {
    GPU_DEPTHBUF real = GPU_RB_DEPTH16;
    void *depth = NULL, *color = vramAlloc(C3D_CalcColorBufSize(width, height, colorFmt));
    C3D_RenderTarget *t;
    if (!color) return NULL;
    if (C3D_DEPTHTYPE_OK(depthFmt)) {
        real = C3D_DEPTHTYPE_VAL(depthFmt);
        if (!(depth = depth_room(C3D_CalcDepthBufSize(width, height, real), color))) { vramFree(color); return NULL; }
    }
    if (!(t = calloc(1, sizeof *t))) { if (depth) vramFree(depth); vramFree(color); return NULL; }
    C3D_FrameBufAttrib(&t->frameBuf, width, height, false);
    C3D_FrameBufColor(&t->frameBuf, color, colorFmt);
    t->ownsColor = true;
    if (depth) { C3D_FrameBufDepth(&t->frameBuf, depth, real); t->ownsDepth = true; }
    target_add(t);
    return t;
}
C3D_RenderTarget *C3D_RenderTargetCreateFromTex(C3D_Tex *tex, GPU_TEXFACE face, int level, C3D_DEPTHTYPE depthFmt) {
    C3D_RenderTarget *t;
    if (!addrIsVRAM(tex->data) || !(t = calloc(1, sizeof *t))) return NULL;
    C3D_FrameBufTex(&t->frameBuf, tex, face, level);
    if (C3D_DEPTHTYPE_OK(depthFmt)) {
        GPU_DEPTHBUF real = C3D_DEPTHTYPE_VAL(depthFmt);
        void *depth = depth_room(C3D_CalcDepthBufSize(t->frameBuf.width, t->frameBuf.height, real), tex->data);
        if (!depth) { free(t); return NULL; }
        C3D_FrameBufDepth(&t->frameBuf, depth, real);
        t->ownsDepth = true;
    }
    target_add(t);
    return t;
}
static void C3Di_RenderTargetDestroy(C3D_RenderTarget *t) {
    if (t->ownsColor) vramFree(t->frameBuf.colorBuf);
    if (t->ownsDepth) vramFree(t->frameBuf.depthBuf);
    *(t->prev ? &t->prev->next : &firstTarget) = t->next;
    *(t->next ? &t->next->prev : &lastTarget) = t->prev;
    free(t);
}
void C3D_RenderTargetSetOutput(C3D_RenderTarget *target, gfxScreen_t screen, gfx3dSide_t side, u32 transferFlags) {
    int id = screen == GFX_BOTTOM ? 2 : side == GFX_RIGHT;
    if (linkedTarget[id]) { linkedTarget[id]->linked = false; if (!inFrame) queue_drain(-1); }
    linkedTarget[id] = target;
    if (target) { target->linked = true; target->transferFlags = transferFlags; target->screen = screen; target->side = side; }
}
void C3D_RenderTargetDelete(C3D_RenderTarget *t) {
    if (inFrame) svcBreak(USERBREAK_PANIC);
    if (t->linked) C3D_RenderTargetDetachOutput(t);
    else queue_drain(-1);
    C3Di_RenderTargetDestroy(t);
}

/* ---- a copy or a clear: in its place in the open picture, or alone, once all else is drawn, and waited for */
static void alone(void) { queue_drain(-1); unhook(); gxCmdQueueClear(&single.q); GX_BindQueue(&single.q); }
static void alone_go(void) { single.pending = true; go(&single); queue_drain(-1); }
void C3D_SyncDisplayTransfer(u32 *in, u32 indim, u32 *out, u32 outdim, u32 flags) {
    if (inFrame) { C3D_FrameSplit(0); GX_DisplayTransfer(in, indim, out, outdim, flags); return; }
    alone(); GX_DisplayTransfer(in, indim, out, outdim, flags); alone_go();
}
void C3D_SyncTextureCopy(u32 *in, u32 indim, u32 *out, u32 outdim, u32 size, u32 flags) {
    if (inFrame) { C3D_FrameSplit(0); GX_TextureCopy(in, indim, out, outdim, size, flags); return; }
    alone(); GX_TextureCopy(in, indim, out, outdim, size, flags); alone_go();
}
void C3D_SyncMemoryFill(u32 *a0, u32 v0, u32 *e0, u16 c0, u32 *a1, u32 v1, u32 *e1, u16 c1) {
    if (inFrame) { C3D_FrameSplit(0); GX_MemoryFill(a0, v0, e0, c0, a1, v1, e1, c1); return; }
    alone(); GX_MemoryFill(a0, v0, e0, c0, a1, v1, e1, c1); alone_go();
}
