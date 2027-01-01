/* 2027-01-01: what the processor waits for, from its own counters, for a console of the port's makers: only where the card has a file /3ds/kh1/perf.
 * The emulator gives every instruction the same time.  A console at 804 MHz needs 2.5 us for a bone that is 480 instructions: four cycles for
 * each.  Whether those go to the instructions' own memory, the data's, the page tables or the floating point unit's waits is only known here.
 * Each core has two counters and its cycles; the thread that works there reads them once a picture, and every 16 pictures they count something else. */
#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "n3ds.h"

static const struct { u8 event; const char *name; } ev[16] = {
    { PERFCOUNTEREVT_CORE_INST_EXECUTED, "instructions" }, { PERFCOUNTEREVT_CORE_INST_CACHE_MISS, "missed in the code's cache" },
    { PERFCOUNTEREVT_CORE_STALL_BY_LACK_OF_INST, "cycles without one" }, { PERFCOUNTEREVT_CORE_STALL_BY_DATA_HAZARD, "cycles for a number" },
    { PERFCOUNTEREVT_CORE_DATA_CACHE_READ, "reads" }, { PERFCOUNTEREVT_CORE_DATA_CACHE_READ_MISS, "missed" },
    { PERFCOUNTEREVT_CORE_DATA_CACHE_WRITE, "writes" }, { PERFCOUNTEREVT_CORE_DATA_CACHE_WRITE_MISS, "missed" },
    { PERFCOUNTEREVT_CORE_MAIN_TLB_MISS, "page walks" }, { PERFCOUNTEREVT_CORE_DATA_MICRO_TLB_MISS, "small table missed for data" },
    { PERFCOUNTEREVT_CORE_STALL_BY_LSU_FULL, "cycles with the store queue full" }, { PERFCOUNTEREVT_CORE_DATA_CACHE_LINE_EVICTION, "lines written back" },
    { PERFCOUNTEREVT_CORE_BRANCH_INST, "branches" }, { PERFCOUNTEREVT_CORE_BRANCH_MISS_PREDICTED, "guessed wrong" },
    { PERFCOUNTEREVT_CORE_FOLDED_INST_EXECUTED, "folded" }, { PERFCOUNTEREVT_CORE_INST_MICRO_TLB_MISS, "small table missed for code" } };
static int on = -1;
static struct { bool set; int who; unsigned pair, n; u32 last[3]; u64 sum[8][3]; } at[3];

static bool value(int reg, u32 *v) { u64 o = 0; if (R_FAILED(svcControlPerformanceCounter(&o, PERFCOUNTEROP_GET_VALUE, (u32)reg, 0))) return false; *v = (u32)o; return true; }
static bool choose(int c) {
    u64 o;
    unsigned k;
    for (k = 0; k < 2; k++)
        if (R_FAILED(svcControlPerformanceCounter(&o, PERFCOUNTEROP_SET_EVENT, PERFCOUNTERREG_CORE_COUNT_REG_0 + k, ev[at[c].pair * 2 + k].event))) return false;
    for (k = 0; k < 3; k++) if (!value(PERFCOUNTERREG_CORE_COUNT_REG_0 + (int)k, &at[c].last[k])) return false;
    return true;
}
static bool asked(void) { struct stat st; if (on < 0) on = !stat(KH1_DIR "/perf", &st); return on > 0; }
void kh1_perf_tick(int who) {
    static bool open;
    const int c = (int)svcGetProcessorID();
    u32 v[3];
    unsigned k;
    if (!on || c < 0 || c > 2) return;
    if (on < 0) { if (who || !asked()) return; }
    if (!open) {
        u64 o;
        Result r;
        if (who) return; /* (the game's thread opens them) */
        r = svcControlPerformanceCounter(&o, PERFCOUNTEROP_ENABLE, 0, 0);
        printf("kh1-perf: the processor's counters: %s (%08lx)\n", R_FAILED(r) ? "not given" : "open", r);
        if (R_FAILED(r)) { on = 0; return; }
        open = true;
    }
    if (!at[c].set) {
        at[c].who = who;
        at[c].set = true;
        if (!choose(c)) { printf("kh1-perf: core %d has none\n", c); on = 0; }
        return;
    }
    if (at[c].who != who) return;
    for (k = 0; k < 3; k++) if (!value(PERFCOUNTERREG_CORE_COUNT_REG_0 + (int)k, &v[k])) { on = 0; return; }
    for (k = 0; k < 3; k++) { at[c].sum[at[c].pair][k] += v[k] - at[c].last[k]; at[c].last[k] = v[k]; }
    if (++at[c].n % 16 == 0) { at[c].pair = (at[c].pair + 1) % 8; if (!choose(c)) on = 0; }
}
/* a line a core with every status line, all in thousandths of its cycles; a round of the eight pairs is 128 pictures, 4 s */
void kh1_perf_said(void) {
    static const char *const names[3] = { "the game", "the graphics side", "the drawing" };
    int c;
    unsigned k;
    if (on <= 0) return;
    for (c = 0; c < 3; c++) {
        if (!at[c].set) continue;
        printf("kh1-perf: core %d (%s), of 1000 cycles:", c, names[at[c].who % 3]);
        for (k = 0; k < 16; k++) { const u64 *s = at[c].sum[k / 2]; if (s[2]) printf("%s %s %.1f", k ? "," : "", ev[k].name, 1000.0 * (double)s[k & 1] / (double)s[2]); }
        printf("\n");
        memset(at[c].sum, 0, sizeof at[c].sum);
    }
}

/* and the memory itself, once as the game starts: a word of each of 256 pages over and over, so that they all lie in the cache and only the pages have to be
 * looked up (a table of small pages shows here, one of whole megabytes does not); a megabyte read line by line; a word at a time out of four */
/* The program's own memory, where the game's variables are: a megabyte of the PS2's, which nobody has written to yet, and which is left empty again.
 * (A megabyte of its own, as first written, was one less for the game on every console: the test with 2.5 MiB less stopped, 2027-01-01) */
extern u8 kh1_memmap[];
static u8 *unused(void) {
    u8 *p = (u8 *)(((u32)kh1_memmap + (8u << 20) + 4095) & ~4095u);
    unsigned i;
    for (i = 0; i < (1u << 20) / 4; i++) if (((const u32 *)(const void *)p)[i]) return NULL;
    return p;
}
static volatile u32 sink;
static unsigned pages(const u8 *p) { /* ns a look */
    u64 t;
    u32 s = 0;
    unsigned i, r;
    for (i = 0; i < 256; i++) s += *(const volatile u32 *)(const void *)(p + i * 4096 + (i & 127) * 32);
    t = svcGetSystemTick();
    for (r = 0; r < 64; r++) for (i = 0; i < 256; i++) s += *(const volatile u32 *)(const void *)(p + i * 4096 + (i & 127) * 32);
    t = svcGetSystemTick() - t;
    sink = s;
    return (unsigned)(t * 1000000000ull / SYSCLOCK_ARM11 / (64 * 256) * 1);
}
static unsigned lines(const u8 *p, unsigned bytes) { /* ns a line of 32 bytes, in order */
    u64 t = svcGetSystemTick();
    u32 s = 0;
    unsigned i;
    for (i = 0; i < bytes; i += 32) s += *(const volatile u32 *)(const void *)(p + i);
    t = svcGetSystemTick() - t;
    sink = s;
    return (unsigned)(t * 1000000000ull / SYSCLOCK_ARM11 / (bytes / 32));
}
static unsigned steps(u32 *p, unsigned words) { /* ns a step, each line's place read from the line before, in no order */
    u64 t;
    u32 a = 0;
    unsigned i, n = words / 8;
    for (i = 0; i < n; i++) p[i * 8] = ((i * 5 + 12345) % n) * 8;
    t = svcGetSystemTick();
    for (i = 0; i < 16384; i++) a = p[a];
    t = svcGetSystemTick() - t;
    sink = a;
    return (unsigned)(t * 1000000000ull / SYSCLOCK_ARM11 / 16384);
}
void kh1_perf_memory(void) {
    u8 *m, *l, *own;
    if (!asked()) return;
    own = unused();
    m = memalign(4096, 1 << 20);
    l = linearMemAlign(4 << 20, 4096);
    if (m && l && own) {
        memset(own, 1, 1 << 20); memset(m, 1, 1 << 20); memset(l, 1, 4 << 20);
        unsigned q[6]; /* (one after the other: what a printf is given has no order) */
        q[0] = pages(own); q[1] = pages(m); q[2] = pages(l);
        printf("kh1-perf: 256 pages looked at again and again: the program's %u ns a look, the heap's %u, the chip's %u\n", q[0], q[1], q[2]);
        q[0] = lines(m, 1 << 20); q[1] = lines(m, 1 << 20); q[2] = lines(l, 4 << 20); q[3] = lines(l, 4 << 20);
        printf("kh1-perf: a line of 32 bytes in order: 1 MiB %u ns, again %u, 4 MiB %u, again %u\n", q[0], q[1], q[2], q[3]);
        q[0] = steps((u32 *)l, 2048); q[1] = steps((u32 *)l, 16384); q[2] = steps((u32 *)l, 1 << 18); q[3] = steps((u32 *)m, 1 << 18); q[4] = steps((u32 *)own, 1 << 18); q[5] = steps((u32 *)l, 1 << 20);
        printf("kh1-perf: a step to a line anywhere: in 8 KiB %u ns, 64 KiB %u, 1 MiB %u, the heap's 1 MiB %u, the program's %u, 4 MiB %u\n", q[0], q[1], q[2], q[3], q[4], q[5]);
    }
    if (own) memset(own, 0, 1 << 20);
    free(m);
    if (l) linearFree(l);
}
