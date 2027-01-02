/* Kingdom Hearts Final Mix on the New 3DS: the start-up, the top screen, the clean exit (host/n3ds/README.md).
 *
 * The game runs in the same runner as the checked PC and ARM11 builds (host/null/main.c, its main renamed kh1_host_main);
 * this file opens the screens and the log, checks the memory and the disc image, sets the runner's switches and starts it.
 * Each frame's draw list goes to the graphics chip (render.c, gpu.c); at each of the game's vblanks host/null/main.c calls
 * kh1_n3ds_frame, which keeps the pace and answers HOME and POWER. */
#include <3ds.h>
#include <malloc.h>
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/fade.h"
#include "draw.h"
#include "queue.h"
#include "n3ds.h"
#include "render.h"

#define MIB (1024u * 1024u)
/* what the graphics chip reads: textures (gpu.c, 11 MiB), shapes that stay (4), two frames of other vertices (4.5), its command
 * lists */
static void sampled(void);
extern u32 kh1_gsq_cur_fn;
extern volatile u32 kh1_n3ds_list;
static volatile u32 *where_tls[3];
#ifdef KH1_N3DS_RECORD /* (the counting build is 5 MiB larger, and the kept copies had no room) */
u32 __ctru_linear_heap_size = 18 * MIB;
#else
u32 __ctru_linear_heap_size = 24 * MIB + MIB / 2; /* (every MiB here is one less for malloc: at 25 the game's own uploads were refused 144 KiB, 555 times in two minutes on the console, build 25) */
#endif
extern u32 __ctru_linear_heap;
/* The New 3DS has a second large mode, 178 MB (host/n3ds/app.rsf says which one is asked for; tools/n3ds/package.sh packs the other one with BIG=1, a test).
 * What the kernel lets this program have beyond the 124 MB goes to the graphics, but for a quarter: in Oogie's Manor the room's textures
 * are more than fit, and every picture made some of them anew (7 to 13 ms).  Before anything else runs (ctru_init.c): only the kernel's calls here */
unsigned big_kib; /* the graphics' part of it, 0 in the 124 MB mode */
void __real___system_allocateHeaps(void);
void __wrap___system_allocateHeaps(void) {
    Handle lim = 0;
    ResourceLimitType what = RESLIMIT_COMMIT;
    s64 most = 0, now = 0;
    if (R_SUCCEEDED(svcGetResourceLimit(&lim, CUR_PROCESS_HANDLE))) {
        if (R_FAILED(svcGetResourceLimitLimitValues(&most, lim, &what, 1)) || R_FAILED(svcGetResourceLimitCurrentValues(&now, lim, &what, 1))) most = now = 0;
        svcCloseHandle(lim);
    }
    if (most - now > (s64)(80 * MIB)) { /* (56 in the 124 MB mode) */
        big_kib = (unsigned)((most - now - (s64)(56 * MIB)) / 4 * 3 >> 20) << 10;
        __ctru_linear_heap_size += big_kib << 10;
    }
    __real___system_allocateHeaps();
}
u32 __stacksize__ = 1 * MIB;

int kh1_host_main(int argc, char **argv);
extern const char *kh1_vita_pad_script; /* host/null/pad.c */

static PrintConsole con;
static char log_buf[16 * 1024];
static u64 t_start, t_last, t_log;
static bool unpaced;         /* a button script: as fast as it goes */
static bool skip_fast;       /* so too the rest of a scene that is skipped */
#define SECOND ((s64)SYSCLOCK_ARM11)            /* signed: libctru's is unsigned, and -SYSCLOCK_ARM11 a large positive number */
#define FRAME_TICKS (SECOND * 100 / 5994)       /* the game's vblank, 59.94 Hz */
static unsigned long fr_last;
static size_t heap_most;

static bool straight; /* (below) */
extern int gpu_flat_room, gpu_whole;
extern unsigned gpu_whole_n;
unsigned gpu_small_now(bool flat);
extern unsigned gpu_flat_small, gpu_flat_opened, gpu_flat_again; /* gpu.c: the display's textures made smaller, or not at all, for want of room */
static volatile bool log_lost; /* a write of the log never came back: no more of them (the watch, below) */
static volatile bool stopping; /* stop() has the lower screen */
/* The log lies over an old one: the room it needs is its file's already.  Growing, each 16 KiB of it had the card's whole table of free places read on
 * the console, 2.3 s in which nobody else got anything from the card (23 times in a session of six minutes, build 31).  At its end it goes on after
 * its first 48 KiB, over the oldest lines; where it ends is said there.  Tests (env.txt) and a card with no old log yet: a new file, as it grows */
#define LOG_HEAD (48 * 1024)
#define LOG_END "\n=== the log ends here, lap %-3u; what follows is older ===\n"
static long log_room, log_at;
static unsigned log_lap;
static void log_put(const char *s, size_t n) {
    const int fd = fileno(stdout);
    char end[96];
    int k;
    if (log_lost) return;
    if (!log_room) { if (write(fd, s, n) < 0) { } return; }
    k = snprintf(end, sizeof end, LOG_END, log_lap);
    while (n) {
        const long left = log_room - k - log_at;
        const size_t m = left <= 0 ? 0 : n < (size_t)left ? n : (size_t)left;
        if (m && write(fd, s, m) < 0) return;
        log_at += (long)m; s += m; n -= m;
        if (n) { log_at = LOG_HEAD; log_lap++; k = snprintf(end, sizeof end, LOG_END, log_lap); lseek(fd, log_at, SEEK_SET); }
    }
    if (write(fd, end, (size_t)k) < 0) { }
    lseek(fd, log_at, SEEK_SET);
}
/* the logs of the last runs stay, as log_1_ago.txt and on (a stopped chip's is read after the next start); the largest of the older three is written over */
static void log_open(void) {
    char a[64], z[64];
    struct stat st;
    int i, to, old = 0;
    if (stat(KH1_DIR "/env.txt", &st))
        for (i = 4; i > 1; i--) {
            snprintf(a, sizeof a, KH1_DIR "/log_%d_ago.txt", i);
            if (!stat(a, &st) && st.st_size > log_room && st.st_size >= 4 * LOG_HEAD) { log_room = (long)st.st_size; old = i; }
        }
    if (old) {
        snprintf(a, sizeof a, KH1_DIR "/log_%d_ago.txt", old);
        remove(KH1_DIR "/log_next.txt");
        if (rename(a, KH1_DIR "/log_next.txt")) { old = 0; log_room = 0; }
    }
    if (!old) remove(KH1_DIR "/log_4_ago.txt");
    for (to = i = old ? old : 4; i > 0; i = --to) { /* (its place is filled by the ones after it) */
        snprintf(z, sizeof z, KH1_DIR "/log_%d_ago.txt", to);
        if (i > 1) snprintf(a, sizeof a, KH1_DIR "/log_%d_ago.txt", i - 1);
        else snprintf(a, sizeof a, KH1_LOG);
        rename(a, z);
    }
    if (old && (rename(KH1_DIR "/log_next.txt", KH1_LOG) || !freopen(KH1_LOG, "r+", stdout))) { old = 0; log_room = 0; }
    if (!old && !freopen(KH1_LOG, "w", stdout)) fprintf(stderr, "\n The SD card cannot be written.\n");
}
void kh1_n3ds_quit(int code) {
    extern void __appExit(void), (*__system_retAddr)(void);
    static bool once;
    if (once) for (;;) svcSleepThread(1000000000);
    once = true;
    printf("kh1-n3ds: closing (%d): %u pictures, heap at most %u KiB\n", code, render_stats.shown, (unsigned)(heap_most >> 10));
    fflush(stdout);
    { extern void kh1_mc_rest(void); kh1_mc_rest(); } /* (a save's step under way is ended first) */
    kh1_n3ds_movie_stop();
    { int left = kh1_n3ds_threads_end(); straight = true; printf("kh1-n3ds: closing: threads still there: %d\n", left); fflush(stdout); }
    if (!gpu_stopped) gpu_wait_done(); /* (the chip ends the picture it has: the HOME Menu draws with it next) */
    printf("kh1-n3ds: closing: the chip rests\n"); fflush(stdout);
    kh1_n3ds_audio_stop();
    printf("kh1-n3ds: closing: the sound is off\n"); fflush(stdout);
#ifdef KH1_N3DS_RECORD /* tools/n3ds/profiled.py: the branches' counts to the card */
    { extern void __gcov_dump(void); __gcov_dump(); }
    printf("kh1-n3ds: closing: the counts are written\n"); fflush(stdout);
#endif
    gfxExit();
    printf("kh1-n3ds: closing: the screens are given back\n"); fflush(stdout);
    if (!log_lost) fclose(stdout);
    /* libctru's own end (__libctru_exit) but for giving the heap back, which the process's end does: a thread that would not end has
     * its stack in it.  aptExit leaves the last word to the HOME Menu (APT_CloseApplication) to __system_retAddr: without it the
     * system waits for a game that is gone */
    __appExit();
    if (__system_retAddr) __system_retAddr();
    svcExitProcess();
}

static void stop(const char *title, const char *text) __attribute__((noreturn));

/* the lower screen: a plain message until it has its own design (KH1 3DS - screen layout) */
bool kh1_fieldmap_on(void), kh1_fieldmap_tick(void); /* fieldmap.c */
void kh1_fieldmap_off(void), kh1_fieldmap_start(void), kh1_fieldmap_fps(float f), kh1_fieldmap_keep(const char *path);
static bool kh1_fieldmap_there;
static void say(int row, const char *fmt, ...) {
    if (kh1_fieldmap_on()) return;
    char s[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\x1b[%d;1H%s\x1b[K", row, s); /* stdout is the log */
    gfxFlushBuffers();
}

#define BUILD "Beta 4.1 (build 64.1)" /* on the lower screen, and the log's first line */
static void texts(void) { /* the text screen, but for its numbers */
    say(2, " Kingdom Hearts Final Mix 3D\x1b[3;1H " BUILD);
    say(10, " A attack / confirm    B jump / back");
    say(11, " START pause    D-pad choose an answer");
    say(12, " C-Stick, or slide on this screen: camera");
    say(13, " L + R + START + SELECT: close");
    say(15, kh1_fieldmap_there ? " Something looks wrong? Hold SELECT and" : " Something looks wrong? Hold SELECT and tap:");
    say(16, kh1_fieldmap_there ? " tap: the picture is saved on the card." : " the picture is saved on the card.");
    if (kh1_fieldmap_there) say(19, " Tap the top of this screen for the map.");
}

void kh1_n3ds_say(int row, const char *s) { say(row, "%s", s); }

/* the game asked for data past the end of the disc image: a shortened one, for tests */
void kh1_n3ds_disc_end(void) {
    stop("The disc image is cut short", " This part of the game is missing from\n /3ds/kh1/kh1.iso. Please copy the whole\n image to the SD card again.");
}

/* the disc is none this build knows (host/port/lang.c): said plainly.  Comes back if it is to be tried all the same, which is only asked when it has the
 * game's own shape and nothing but its code is unknown, as another build of a patch is */
void kh1_fieldmap_back(void);
void kh1_n3ds_disc_refused(void) {
    extern int kh1_disc_tryable;
    extern char kh1_disc_id[];
    const bool map = kh1_fieldmap_there;
    if (!kh1_disc_tryable)
        stop("This disc image does not work", " It is another game, another version, or\n the file is damaged.\n\n Needed: Kingdom Hearts Final Mix for\n the PS2 (Japan, SLPS-25198), with or\n without the English fan patch.\n The Western and the HD versions do not\n work.\n\n Details: /3ds/kh1/log.txt");
    stopping = true;
    printf("kh1-n3ds: an unknown version of the disc (%s): asked whether to try it\n", kh1_disc_id);
    fflush(stdout);
    kh1_fieldmap_off();
    fprintf(stderr, "\x1b[2J\x1b[3;2H\x1b[33mThis version is not known\x1b[0m\n\n It is Kingdom Hearts Final Mix, with a\n patch this port has never seen.\n\n Tested: the English fan patch of\n 2026-02-26 (ISOMaker). Also known: its\n v2.001, the Japanese original, the\n Portuguese and the Spanish patch.\n\n \x1b[32mA\x1b[0m      try it anyway (may have faults)\n \x1b[32mSTART\x1b[0m  close\n\n Please tell us this number, so that we\n can add it:\n\n \x1b[36m%s\x1b[0m", kh1_disc_id);
    for (;;) {
        u32 k;
        if (!aptMainLoop()) kh1_n3ds_quit(1);
        gspWaitForVBlank();
        gfxFlushBuffers();
        gfxSwapBuffers();
        hidScanInput();
        k = hidKeysDown();
        if (k & KEY_START) kh1_n3ds_quit(1);
        if (k & KEY_A) break;
    }
    printf("kh1-n3ds: it is tried\n");
    fprintf(stderr, "\x1b[2J");
    stopping = false;
    if (map) kh1_fieldmap_back();
}

/* newlib's assert (the port's own checks); its object also holds __assert, which the game defines */
void __assert_func(const char *file, int line, const char *func, const char *what) {
    printf("kh1-n3ds: %s:%d %s: %s\n", file, line, func ? func : "", what);
    stop("The game stopped", " A check failed. Please keep the log:\n /3ds/kh1/log.txt");
}

/* a problem the player can fix: said plainly, then back to the HOME Menu */
static void stop(const char *title, const char *text) {
    stopping = true;
    printf("kh1-n3ds: stopped: %s\n", title);
    fflush(stdout);
    kh1_fieldmap_off();
    fprintf(stderr, "\x1b[2J\x1b[3;2H\x1b[33m%s\x1b[0m\n\n%s\n\n Press START to close.", title, text);
    while (aptMainLoop()) {
        gspWaitForVBlank();
        gfxFlushBuffers();
        gfxSwapBuffers();
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
    }
    kh1_n3ds_quit(1);
}

static unsigned shot_want[16], shot_count;
static void shots_load(void) {
    FILE *f = fopen(KH1_SHOTS, "r");
    if (!f) return;
    while (shot_count < 16 && fscanf(f, "%u", &shot_want[shot_count]) == 1) shot_count++;
    fclose(f);
}
/* a picture asked for in shots.txt: the first one handed to the chip from that vblank on */
static unsigned keep_n;
static volatile unsigned rested_us; /* the game's core with nothing to do until the next vblank */
static unsigned long now_frame;
void kh1_n3ds_shot(unsigned long at) { shot_want[0] = (unsigned)at; shot_count = shot_count ? shot_count : 1; }
void kh1_n3ds_tour_note(unsigned us, const unsigned side[4], unsigned tris, unsigned draws); /* tour.c */
static struct { unsigned n[5], most, last; unsigned long at; } pace; /* the time from one picture to the next: to 36, 50, 67, 100 ms, longer; the longest */
/* what each side did in a picture, all of them and those past two vblanks, and which was the busiest of the late ones: the log's answer to "what held it up" */
static struct { unsigned n, by[4]; float ms, side[4]; } did[2];
static void did_note(unsigned us, const unsigned side[4]) {
    const float v[4] = { side[3] / 1000.0f, side[0] / 1000.0f, side[1] / 1000.0f, C3D_GetDrawingTime() };
    int k, w, i;
    if (us > 100000) return; /* (a load, a pause) */
    for (w = 0; w < (us > 36000 ? 2 : 1); w++) {
        did[w].n++;
        did[w].ms += us / 1000.0f;
        for (k = 0, i = 1; i < 4; i++) if (v[i] > v[k]) k = i;
        did[w].by[k]++;
        for (i = 0; i < 4; i++) did[w].side[i] += v[i];
    }
}
static void did_say(void) {
    int w;
    for (w = 0; w < 2; w++) if (did[w].n) printf("kh1-n3ds: %s pictures: %u, %.1f ms each; the game %.1f ms, the graphics side %.1f, the drawing thread %.1f, the chip %.1f; the longest was the game's in %u, the graphics side's %u, the drawing's %u, the chip's %u\n",
        w ? "late" : "all", did[w].n, did[w].ms / did[w].n, did[w].side[0] / did[w].n, did[w].side[1] / did[w].n, did[w].side[2] / did[w].n, did[w].side[3] / did[w].n, did[w].by[0], did[w].by[1], did[w].by[2], did[w].by[3]);
    memset(did, 0, sizeof did);
}
void kh1_n3ds_shown(unsigned n) {
    unsigned now = kh1_n3ds_us(), d = now - pace.last;
    (void)n;
    if (pace.last) {
        {
            extern volatile unsigned kh1_gsq_us_busy, kh1_gsq_us_wait;
            extern unsigned dq_us_busy;
            static unsigned w[4];
            const unsigned c[4] = { kh1_gsq_us_busy, dq_us_busy, kh1_gsq_us_wait, rested_us }, idle = c[2] - w[2] + c[3] - w[3], side[4] = { c[0] - w[0], c[1] - w[1], c[2] - w[2], d > idle ? d - idle : 0 };
            memcpy(w, c, sizeof w);
            kh1_n3ds_tour_note(d, side, gpu_stats.was_tris, gpu_stats.was_draws);
            did_note(d, side);
        }
        pace.n[d <= 36000 ? 0 : d <= 50500 ? 1 : d <= 67500 ? 2 : d <= 100500 ? 3 : 4]++;
        if (d > pace.most) { pace.most = d; pace.at = now_frame; }
        { /* KH1_N3DS_EACH: a test's line for every picture past 36 ms */
            static int each = -1;
            if (each < 0) each = getenv("KH1_N3DS_EACH") != NULL;
            if (each) { /* what each core did since the picture before: ms */
                extern void kh1_n3ds_late(bool slow);
                kh1_n3ds_late(d > 36000 && d < 100000);
                extern volatile unsigned kh1_gsq_us_busy, kh1_gsq_us_wait;
                extern u32 kh1_cmd_natjc_made;
                extern unsigned dq_us_busy, dq_us_wait;
                static unsigned w[8];
                const unsigned c[8] = { kh1_gsq_us_busy, kh1_gsq_us_wait, dq_us_busy, dq_us_wait, gpu_stats.build_us, gpu_stats.pack_us, kh1_cmd_natjc_made, (unsigned)render_stats.uploads };
                if (d > 36000) printf("kh1-n3ds: slow %lu %.1f | graphics side %.1f, the game waited for it %.1f | drawing %.1f, waited for %.1f, textures %.1f, packing %.1f | lists made %u, pictures taken %u, %u triangles %u draws\n", (unsigned long)now_frame, d / 1000.0,
                    (c[0] - w[0]) / 1000.0, (c[1] - w[1]) / 1000.0, (c[2] - w[2]) / 1000.0, (c[3] - w[3]) / 1000.0, (c[4] - w[4]) / 1000.0, (c[5] - w[5]) / 1000.0, c[6] - w[6], c[7] - w[7], gpu_stats.tris, gpu_stats.draws);
                if (d < 100000) { static float all[3]; static unsigned n; all[0] += (c[0] - w[0]) / 1000.0f; all[1] += (c[2] - w[2]) / 1000.0f; all[2] += d / 1000.0f; if (++n % 100 == 0) printf("kh1-each: %u pictures: graphics side %.2f ms, drawing %.2f, a picture %.2f\n", n, all[0] / n, all[1] / n, all[2] / n); }
                memcpy(w, c, sizeof w);
            }
        }
    }
    pace.last = now;
    for (unsigned i = 0; i < shot_count && !keep_n; i++)
        if (shot_want[i] && now_frame >= shot_want[i]) {
            keep_n = shot_want[i]; /* kept before the next picture: the frame is still open here */
            shot_want[i] = 0;
        }
}
/* what the top screen shows now, from the memory its hardware reads (the 3D target can be right and the screen black) */
/* a table most runs never touch, named for the first time (host/include/platform/lazy.h) */
void *kh1_lazy_take(void **p, unsigned long n) {
    *p = calloc(1, n);
    printf("kh1-n3ds: a table of %lu KiB is wanted after all: %s\n", n >> 10, *p ? "taken" : "NO ROOM");
    if (!*p) { fflush(stdout); abort(); }
    return *p;
}

static u8 *screen_grab(u32 side) { /* 400 rows of 240 dots, a copy; side: 0x400468 the left eye's two places, 0x400494 the right one's */
    u32 at[4] = { 0, 0, 0, 0 }, form = 0, stride = 0, pa;
    const u8 *p;
    u8 *own;
    int x, again = 0;
    u32 nr;
once_more: /* (read while the next picture took its place, a copy is half of each: a test's right eye, 2027-01-01) */
    nr = queue_shown();
    GSPGPU_ReadHWRegs(side, at, 8);
    GSPGPU_ReadHWRegs(0x400478, &at[2], 4);
    GSPGPU_ReadHWRegs(0x400470, &form, 4);
    GSPGPU_ReadHWRegs(0x400490, &stride, 4);
    pa = at[at[2] & 1];
    printf("kh1-n3ds: the screen: %08lx %08lx, shown %lu, form %08lx, stride %lu\n", at[0], at[1], at[2] & 1, form, stride);
    if (pa >= 0x18000000 && pa < 0x18600000) p = (const u8 *)(pa + 0x07000000);
    else if (pa >= 0x20000000) p = (const u8 *)((u32)__ctru_linear_heap + (pa - osConvertVirtToPhys((void *)__ctru_linear_heap)));
    else return NULL;
    if ((form & 7) != 1 || stride < 720 || !(own = malloc(720 * 400))) return NULL; /* RGB8 */
    GSPGPU_InvalidateDataCache(p, stride * 400);
    for (x = 0; x < 400; x++) memcpy(own + x * 720, p + (u32)x * stride, 720);
    if (queue_shown() != nr && again++ < 6) { free(own); goto once_more; }
    if (again) printf("kh1-n3ds: the screen: read %d times%s\n", again + (again < 7), again < 7 ? "" : ", and never in one piece");
    return own;
}
static bool screen_save(const char *path, u8 *p) {
    FILE *f = p ? fopen(path, "wb") : NULL;
    int x, y;
    u8 row[400 * 3];
    if (!f) { free(p); return false; }
    fprintf(f, "P6\n400 240\n255\n");
    for (y = 0; y < 240; y++) {
        for (x = 0; x < 400; x++) {
            const u8 *q = p + x * 720 + (239 - y) * 3;
            row[x * 3] = q[2]; row[x * 3 + 1] = q[1]; row[x * 3 + 2] = q[0];
        }
        fwrite(row, 1, sizeof row, f);
    }
    fclose(f);
    free(p);
    return true;
}
bool kh1_n3ds_screen(const char *path) { /* (at once, both eyes: the card is slow, and the next picture would come in between) */
    u32 form = 0;
    u8 *l, *r = NULL;
    const char *dot = strrchr(path, '.');
    GSPGPU_ReadHWRegs(0x400470, &form, 4);
    l = screen_grab(0x400468);
    if (form & 0x20 && dot && dot - path < 100) r = screen_grab(0x400494);
    if (r) { char right[128]; snprintf(right, sizeof right, "%.*s_r%s", (int)(dot - path), path, dot); screen_save(right, r); }
    return screen_save(path, l);
}
/* a test's look at a pause (KH1_N3DS_PAUSESHOT=1), whose pictures are none of the game's: src/game/pause.c, once a pass */
void kh1_n3ds_pause_shot(s32 kind) {
    static int on = -1, n, was = -1;
    char path[64];
    if (on < 0) on = getenv("KH1_N3DS_PAUSESHOT") != NULL;
    if (!on) return;
    if (kind != was) { printf("kh1-n3ds: pause: kind %d, line %d, a scene %d, at vblank %lu\n", kind & 15, kind >> 4 & 15, kind >> 8, now_frame); was = kind; }
    { /* KH1_N3DS_SE2PLAY=1: the system's sounds 0 to 12 one after the other, 45 passes each */
        static int k = -1, at;
        extern void kh1_n3ds_menu_sound(s32 n);
        if (k < 0) k = getenv("KH1_N3DS_SE2PLAY") != NULL;
        if (k && kind >> 8 && at++ % 45 == 0 && at / 45 < 13) kh1_n3ds_menu_sound(at / 45);
    }
    if (!(kind >> 8) || (++n != 2 && n != 4 && n % 14) || n > 84) return;
    snprintf(path, sizeof path, KH1_DIR "/pause_%02d.ppm", n);
    kh1_n3ds_screen(path);
}
bool kh1_n3ds_keeps(void) { return keep_n != 0; }
void kh1_n3ds_keep(void) { /* on the thread that draws */
    char path[64];
    if (!keep_n) return;
    snprintf(path, sizeof path, KH1_DIR "/shot_%05u.ppm", keep_n);
    printf("kh1-n3ds: %s picture %u\n", gpu_keep(path) ? "kept" : "could not keep", keep_n);
    fflush(stdout);
    keep_n = 0;
}

unsigned kh1_n3ds_us(void) { return (unsigned)(svcGetSystemTick() * 62575 >> 24); } /* 268.1 ticks a microsecond, with no division */

/* the game's own speed, 59.94 vblanks a second: early, it waits; late, it is slow (nothing is left out yet) */
static u64 t_zero;         /* when frame 0 would have been, by the clock */
static s64 v_ticks = FRAME_TICKS;
static s64 behind(void) { return (s64)(svcGetSystemTick() - t_zero) - (s64)now_frame * v_ticks; }
/* The beat (queue.c): the screen shows a picture every so many of its own vblanks, 59.83 a second, so the game counts by the same.  How far ahead of the
 * screen it is decides what a late picture costs.  Behind by more than two vblanks it is not caught up (the screen takes no more than its beat), up to that
 * it is, and those make the wait that hides the next late one; and where no picture of the last 48 waited less than SPARE_US the game's clock goes back a
 * little, so that what is pressed is not seen later than it must be.  KH1_N3DS_BEAT=0: as before, each picture as soon as it is drawn */
#define SPARE_US 33000u
static bool beat_on = true;
bool kh1_n3ds_beats(void) { return beat_on && !unpaced && !kh1_n3ds_movie_on(); }
unsigned kh1_n3ds_beats_not(void) { return !beat_on && !unpaced && !kh1_n3ds_movie_on() ? 3 : 0; }
#include "sixty.h"
static void clock_by_screen(s64 late) {
    static unsigned was;
    if (late > 2 * v_ticks) t_zero += (u64)(late - 2 * v_ticks);
    if (queue_spares != was) {
        const unsigned us = queue_spare;
        was = queue_spares;
        /* (66 ms is all there can be, however far ahead the game is: then in larger steps) */
        if (us > SPARE_US) t_zero += (u64)(us > 60000 ? 16000 : (us - SPARE_US) / 2 + 500) * (u64)SECOND / 1000000;
    }
}

/* (KH1_N3DS_WAITS=0: not) who waited for whom since the last line, by reason and, for the queue, by the caller */
static void who_waits(void) {
    extern int kh1_wp_on;
    extern const char *const kh1_wp_names[];
    void kh1_wp_take(int thread, unsigned *us, unsigned *asleep, unsigned *n);
    int kh1_wp_sites_take(int reason, unsigned *site, unsigned *us, unsigned *n, int max);
    unsigned us[16], as[16], n[16], site[12], i, t;
    if (getenv("KH1_N3DS_WAITS") && !strcmp(getenv("KH1_N3DS_WAITS"), "0")) return;
    if (!kh1_wp_on) { kh1_wp_on = 1; return; }
    for (t = 0; t < 4; t++) {
        kh1_wp_take((int)t, us, as, n);
        for (i = 0; i < 13; i++) if (us[i] > 2000) printf("kh1-n3ds: waits: thread %u, %s: %.0f ms in %u\n", t, kh1_wp_names[i], us[i] / 1000.0, n[i]);
    }
    n[0] = (unsigned)kh1_wp_sites_take(0, site, us, n + 1, 12);
    for (i = 0; i < n[0]; i++) if (us[i] > 2000) printf("kh1-n3ds: waits: for the queue at %08x: %.0f ms in %u\n", site[i], us[i] / 1000.0, n[1 + i]);
}
/* ---- the lower screen's numbers and the log, off the game's core: they took 4 to 5 % of it on the console, all at once every 5 seconds.  A
 * thread of the drawing's core that runs when the drawing does not writes them, and carries the log's text to the card */
static volatile unsigned long report_at;
static bool writer_on;
static void who_waits(void);
static void report(unsigned long frame) {
    static RenderStats was;
    static unsigned build_was;
    u64 now = svcGetSystemTick();
    double s = (double)(now - t_last) / SYSCLOCK_ARM11;
    RenderStats r = render_stats;
    unsigned n = r.shown - was.shown, k = n ? n : 1;
    size_t used = (size_t)mallinfo().uordblks;
    if (used > heap_most) heap_most = used;
    kh1_fieldmap_fps((float)(n / s));
    say(5, " %.1f pictures a second (%.0f%% speed)", n / s, (double)(frame - fr_last) / s / 0.5994);
    say(6, " A picture: %.1f ms, chip %.1f ms", s * 1000 / k, (double)(r.gpu_us - was.gpu_us) / k / 1000);
    say(7, " %u triangles, %u draws", gpu_stats.tris, gpu_stats.batches);
    say(8, " Memory %u MB, graphics %lu MB free", (unsigned)(used / MIB), linearSpaceFree() / MIB);
    if (frame % 300 == 0 || now - t_log > 5ull * SYSCLOCK_ARM11 || frame == 60) {
        t_log = now;
        if (getenv("KH1_N3DS_SKINLOG")) { /* a test's: the skinned runs (vu1_draw.h nd_13): kept ones found, and why others are not */
            extern u32 kh1_vu1_nd13_hits, kh1_vu1_nd13_hits_sk[6], kh1_vu1_nd13_cacheable, kh1_natvb_sk_made[6], kh1_vu1_nd13_why[8], kh1_vu1_nd13_maxb[9], kh1_vu1_nd13_back[3], kh1_vu1_nd13_runs;
            printf("kh1-n3ds: skin at %lu: runs worked out %lu, kept ones %lu (2 bones %lu, 4 %lu, 5 %lu), could be kept %lu, made %lu %lu %lu; why not: bones %lu, tok %lu, stream %lu, matrix %lu, slot %lu, no words %lu, other words %lu, empty %lu; most bones 1:%lu 2:%lu 3:%lu 4:%lu 5:%lu 6:%lu 7:%lu 8:%lu; to the program %lu %lu %lu\n",
                   frame, kh1_vu1_nd13_runs, kh1_vu1_nd13_hits, kh1_vu1_nd13_hits_sk[1], kh1_vu1_nd13_hits_sk[2], kh1_vu1_nd13_hits_sk[5], kh1_vu1_nd13_cacheable, kh1_natvb_sk_made[1], kh1_natvb_sk_made[2], kh1_natvb_sk_made[5],
                   kh1_vu1_nd13_why[0], kh1_vu1_nd13_why[1], kh1_vu1_nd13_why[2], kh1_vu1_nd13_why[3], kh1_vu1_nd13_why[4], kh1_vu1_nd13_why[5], kh1_vu1_nd13_why[6], kh1_vu1_nd13_why[7],
                   kh1_vu1_nd13_maxb[1], kh1_vu1_nd13_maxb[2], kh1_vu1_nd13_maxb[3], kh1_vu1_nd13_maxb[4], kh1_vu1_nd13_maxb[5], kh1_vu1_nd13_maxb[6], kh1_vu1_nd13_maxb[7], kh1_vu1_nd13_maxb[8],
                   kh1_vu1_nd13_back[0], kh1_vu1_nd13_back[1], kh1_vu1_nd13_back[2]);
        }
        printf("kh1-n3ds: vblank %lu at %.1f s: %.1f pictures a second, %.2f ms each (list %.2f, hand over %.2f: texels %.2f, textures %.2f, wait %.2f, chip %.2f), "
               "%u triangles, %u draws in %u, %u skipped, %u copied, %u bent (%u beside), %u kept (%u unseen, %u short), %u textures %u + %u KiB (%u%% of the screen from the fast, %u moves; %u built), cmd %.0f%%, texels %u KiB, "
               "missing %u, lost %u, shrunk %u (the display's %u, on the screen now %u and %u of the scene's, made again %u and %u, its room opened %u times), stores %u, puts %u, blits %u, heap %u KiB, linear free %lu KiB\n", frame, (double)(now - t_start) / SYSCLOCK_ARM11, n / s, s * 1000 / k,
               (r.list_us - was.list_us) / 1000.0 / k, (r.draw_us - was.draw_us) / 1000.0 / k, (r.take_us - was.take_us) / 1000.0 / k,
               (gpu_stats.build_us - build_was) / 1000.0 / k, (r.wait_us - was.wait_us) / 1000.0 / k,
               (r.gpu_us - was.gpu_us) / 1000.0 / k, gpu_stats.tris, gpu_stats.draws, gpu_stats.batches, gpu_stats.skipped, gpu_stats.copied, gpu_stats.skinned, gpu_stats.beside, gpu_stats.kept, gpu_stats.unseen, gpu_stats.shorts,
               gpu_stats.textures, gpu_stats.tex_kib, gpu_stats.vram_kib, gpu_stats.fast, gpu_stats.moves, gpu_stats.built, gpu_stats.cmdbuf * 100, r.held >> 10, r.missing, r.lost, gpu_stats.shrunk, gpu_flat_small, gpu_small_now(true), gpu_small_now(false), gpu_flat_again, gpu_whole_n, gpu_flat_opened, r.stores, r.puts, r.blits,
               (unsigned)(used >> 10), linearSpaceFree() >> 10);
        {
            static unsigned shown_was;
            unsigned pics = r.shown - shown_was ? r.shown - shown_was : 1;
            extern volatile unsigned kh1_gsq_us_busy, kh1_gsq_us_wait, kh1_gpuq_us_busy, kh1_gpuq_us_wait;
            static unsigned w[4];
            bool all = true; /* (what follows is 1.7 KiB a second: every 16 KiB the card is asked for room, and on a full one that has held up everything else
                              * that reads from it for two seconds at a time.  So all of it when there is something to explain, and once a minute) */
            {
                static unsigned quiet;
                static int test = -1;
                unsigned a = pace.n[0] + pace.n[1] + pace.n[2] + pace.n[3] + pace.n[4];
                if (test < 0) test = kh1_vita_pad_script != NULL || getenv("KH1_N3DS_FULLLOG") != NULL;
                if (!test && (kh1_n3ds_movie_on() || (pace.n[0] * 100 >= a * 95 && ++quiet % 12))) all = false;
                else quiet = 0;
                { char ab_[200]; gpu_ab(ab_, sizeof ab_); if (ab_[0]) printf("kh1-n3ds: %s\n", ab_); }
                if (a) printf("kh1-n3ds: pace: of %u pictures %u in time (%.0f%%), to 50 ms %u, 67 ms %u, 100 ms %u, longer %u; the slowest %.0f ms at vblank %lu\n", a, pace.n[0], 100.0 * pace.n[0] / a, pace.n[1], pace.n[2], pace.n[3],
                              pace.n[4], pace.most / 1000.0, pace.at);
        did_say();
        if (kh1_sixty) {
            static unsigned was_[5];
            unsigned q_[5];
            for (int i_ = 0; i_ < 5; i_++) { q_[i_] = kh1_sixty_steps[i_] - was_[i_]; was_[i_] += q_[i_]; }
            printf("kh1-n3ds: up to 60: steps of one vblank %u, of two %u, of three %u, of four %u; at the game's own beat %u\n", q_[0], q_[1], q_[2], q_[3], q_[4]);
        }
                memset(pace.n, 0, sizeof pace.n);
                pace.most = 0;
                {
                    static QueueSeen was;
                    const QueueSeen s = queue_seen;
                    const unsigned n = s.n - was.n;
                    if (n) printf("kh1-n3ds: on the screen: of %u pictures %u on the beat (%.0f%%), a vblank late %u, two %u, more %u; done %.1f ms before they were seen, the least of late %.1f\n", n, s.late[0] - was.late[0],
                                  100.0 * (s.late[0] - was.late[0]) / n, s.late[1] - was.late[1], s.late[2] - was.late[2], s.late[3] - was.late[3], (s.spare_us - was.spare_us) / 1000.0 / n, queue_spare / 1000.0);
                    was = s;
                }
            }
            if (!all) goto brief;
            unsigned v[4] = { kh1_gsq_us_busy, kh1_gsq_us_wait, kh1_gpuq_us_busy, kh1_gpuq_us_wait };
            extern unsigned kh1_natvb_evict;
            extern size_t px_used;
            extern u32 kh1_cmd_hi, kh1_vu1_ndr_runs[21], kh1_vu1_ndr_back[21], kh1_vu1_ndr_chip;
            printf("kh1-n3ds: the most a picture took: vertices %u of %u KiB (%u refused), matrices %u of %u KiB (%u refused); shapes that stay: %u freed; old textures that made way: %u; the pictures' memory: %u KiB; textures compressed %u (%u ms in %u goes), not for it would show %u; commands %u; pictures read out of the GS memory %u, %u the same again; no TEX0s %u; the scenes' program P7: %u drawn, %u of them cut by the chip, %u by the program\n",
                   r.v_hi >> 10, r.v_room >> 10, r.v_over, r.u_hi >> 10, r.u_room >> 10, r.u_over, kh1_natvb_evict, r.madeway, (unsigned)(px_used >> 10), gpu_stats.packed, gpu_stats.pack_us / 1000, gpu_stats.pack_calls, gpu_stats.poor, (unsigned)kh1_cmd_hi, r.loose, r.loose_same, r.insane, (unsigned)kh1_vu1_ndr_runs[7], (unsigned)kh1_vu1_ndr_chip, (unsigned)kh1_vu1_ndr_back[7]);
            { /* the kept shapes' store (host/port/natdraw.c) and the map's cells (natgrid.c): full, their pieces are read anew every picture */
                extern u32 kh1_natvb_used(void), kh1_natvb_ring_bytes(void), kh1_natvb_entries(void), kh1_natvb_entries_cap(void), kh1_natvb_cpu_used(void), kh1_natvb_cpu_cap(void);
                extern u32 kh1_natvb_made, kh1_natvb0_made, kh1_natvb3_made, kh1_natvb_noroom, kh1_natvb_noroom_why[4], kh1_natgrid_resets, kh1_natgrid_replayed, kh1_natgrid_walked, kh1_natgrid_hidden, kh1_natgrid_gone, kh1_natgrid_unkept, kh1_natgrid_notready, kh1_natgrid_sort2_n[2], kh1_vu1_nd23_back[2][2];
                static u32 was[17];
                u32 now[17] = { kh1_natvb_made, kh1_natvb0_made, kh1_natvb3_made, kh1_natvb_noroom, kh1_natvb_noroom_why[0], kh1_natvb_noroom_why[1], kh1_natvb_noroom_why[2], kh1_natgrid_resets,
                                kh1_natgrid_replayed, kh1_natgrid_walked, kh1_natgrid_hidden, kh1_natgrid_gone, kh1_vu1_nd23_back[0][0] + kh1_vu1_nd23_back[1][0], kh1_natgrid_unkept, kh1_natgrid_notready, kh1_natgrid_sort2_n[0], kh1_natgrid_sort2_n[1] };
                u32 i, k[17];
                for (i = 0; i < 17; i++) k[i] = now[i] - was[i], was[i] = now[i];
                { extern u32 nd_once_n[2]; static u32 o[2]; printf("kh1-n3ds: kept at first sight: %u plain, %u foggy or see-through\n", nd_once_n[0] - o[0], nd_once_n[1] - o[1]); o[0] = nd_once_n[0]; o[1] = nd_once_n[1]; }
                printf("kh1-n3ds: kept shapes: %u of %u KiB, %u of %u pieces, notes %u of %u KiB; new %u + %u + %u; no room %u (chip's %u, notes %u, pieces %u); the map's cells: %u replayed, %u walked (%u cut, %u gone, %u not kept, %u not ready), foggy ones %u sorted, %u in order, %u starts over; pieces for the PS2's program %u\n",
                       kh1_natvb_used() >> 10, kh1_natvb_ring_bytes() >> 10, kh1_natvb_entries(), kh1_natvb_entries_cap(), kh1_natvb_cpu_used() >> 10, kh1_natvb_cpu_cap() >> 10,
                       k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[8], k[9], k[10], k[11], k[13], k[14], k[15], k[16], k[7], k[12]);
            }
            {
                extern u32 kh1_cmd_natjc_ops, kh1_cmd_natjc_hits, kh1_cmd_natjc_made, kh1_cmd_natjc_stale, kh1_cmd_natjc_noroom, kh1_cmd_natjc_used, kh1_cmd_natjc_entries;
                static u32 was[5];
                u32 now[5] = { kh1_cmd_natjc_ops, kh1_cmd_natjc_hits, kh1_cmd_natjc_made, kh1_cmd_natjc_stale, kh1_cmd_natjc_noroom };
        { /* the triangles that cannot show (gpu.c trim) */
            extern int gpu_trim;
            extern unsigned gpu_trim_n[8];
            { extern float gpu_chip_would; extern bool gpu_trim_auto; printf("kh1-n3ds: trim: %s; the last picture whole would take the chip %.1f ms\n", gpu_trim_auto ? "by the chip's time" : "by the count", gpu_chip_would); }
            if (gpu_trim) printf("kh1-n3ds: trim: %u pictures, %u pieces, %u triangles looked at: outside %u, turned away %u, between the pixels %u; no room %u; %.2f ms a picture\n", gpu_trim_n[0], gpu_trim_n[1], gpu_trim_n[2], gpu_trim_n[3], gpu_trim_n[4], gpu_trim_n[5], gpu_trim_n[6], gpu_trim_n[7] / 1000.0 / (gpu_trim_n[0] ? gpu_trim_n[0] : 1));
            { extern unsigned gpu_trim_why[8][2];
              if (gpu_trim) printf("kh1-n3ds: trim: not looked at: small %u/%u, no table %u/%u, too many a picture %u/%u, between two bones %u, alone %u; of %u parts; summed again %u/%u; checked %u, dropped wrongly %u\n", gpu_trim_why[0][0], gpu_trim_why[0][1], gpu_trim_why[1][0], gpu_trim_why[1][1], gpu_trim_why[2][0], gpu_trim_why[2][1], gpu_trim_why[3][0], gpu_trim_why[3][1], gpu_trim_why[5][0], gpu_trim_why[4][0], gpu_trim_why[4][1], gpu_trim_why[6][0], gpu_trim_why[7][0]);
              memset(gpu_trim_why, 0, sizeof gpu_trim_why); }
            { extern unsigned gpu_near_n[8]; const unsigned n_ = gpu_trim_n[0] ? gpu_trim_n[0] : 1;
              extern int gpu_near;
              if (gpu_near) printf("kh1-n3ds: corners near the chip: a picture %u named there, %u not, %u of small pieces; %u pieces copied, %u times no room; compared %u, not the same %u\n",
                                   gpu_near_n[0] / n_, gpu_near_n[1] / n_, gpu_near_n[2] / n_, gpu_near_n[3], gpu_near_n[4], gpu_near_n[5], gpu_near_n[6]);
              memset(gpu_near_n, 0, sizeof gpu_near_n); }
            { extern unsigned gpu_trim_kind[2][4]; const unsigned n_ = gpu_trim_n[0] ? gpu_trim_n[0] : 1;
              if (gpu_trim) printf("kh1-n3ds: trim: a picture: land %u pieces, %u triangles, %u left out, %.2f ms; bodies %u, %u, %u, %.2f\n", gpu_trim_kind[0][0] / n_, gpu_trim_kind[0][1] / n_, gpu_trim_kind[0][2] / n_, gpu_trim_kind[0][3] / 1000.0 / n_,
                                   gpu_trim_kind[1][0] / n_, gpu_trim_kind[1][1] / n_, gpu_trim_kind[1][2] / n_, gpu_trim_kind[1][3] / 1000.0 / n_);
              memset(gpu_trim_kind, 0, sizeof gpu_trim_kind); }
            memset(gpu_trim_n, 0, sizeof gpu_trim_n);
        }
                printf("kh1-n3ds: joined lists: %u runs, %u found, %u made, %u stale, %u without room; %u lists, %u KiB\n", now[0] - was[0], now[1] - was[1], now[2] - was[2], now[3] - was[3], now[4] - was[4],
                       kh1_cmd_natjc_entries, kh1_cmd_natjc_used >> 10);
                {
                    extern u32 kh1_cmd_jcn_n[4], kh1_cmd_jct_n[4];
                    static u32 jw[4], tw[4];
                    printf("kh1-n3ds: the map's ops: %u of one record, with no list; the others found by the op before's %u, by their words %u, made %u; lists moved %u (%u KiB), let go %u, thrown out %u\n", kh1_cmd_jcn_n[0] - jw[0], kh1_cmd_jcn_n[1] - jw[1], kh1_cmd_jcn_n[2] - jw[2], kh1_cmd_jcn_n[3] - jw[3],
                           kh1_cmd_jct_n[0] - tw[0], (kh1_cmd_jct_n[1] - tw[1]) >> 10, kh1_cmd_jct_n[2] - tw[2], kh1_cmd_jct_n[3] - tw[3]);
                    memcpy(jw, kh1_cmd_jcn_n, sizeof jw);
                    memcpy(tw, kh1_cmd_jct_n, sizeof tw);
                    {
                        extern u32 kh1_cmd_mats_shared, kh1_cmd_clut_left, kh1_pipes_mapfolds;
                        static u32 mw[3];
                        { /* (ovr/motion.c, ik.c, natch.c) */
                            extern u32 kh1_ovr_mo_passes, kh1_ovr_mo_curves, kh1_ovr_ik_bones, kh1_ovr_ik_plain, kh1_natch_midn[4], kh1_natvb_welded[2], kh1_ovr_cs_n[2];
                            static u32 was[10];
                            const u32 now[10] = { kh1_ovr_mo_passes, kh1_ovr_mo_curves, kh1_ovr_ik_bones, kh1_ovr_ik_plain, kh1_natch_midn[0], kh1_natch_midn[1], kh1_natvb_welded[0], kh1_natvb_welded[1], kh1_ovr_cs_n[0], kh1_ovr_cs_n[1] };
                            printf("kh1-n3ds: motion: %u passes, %u curves, %u bones (%u plain); the map's blocks: %u told by their middle, %u asked (%u differ); its corners: %u, kept as %u; turns %u, %u of them new\n", now[0] - was[0], now[1] - was[1], now[2] - was[2], now[3] - was[3],
                                   now[4] - was[4], now[5] - was[5], kh1_natch_midn[3], now[6] - was[6], now[7] - was[7], now[8] - was[8], now[9] - was[9]);
                            { extern u32 kh1_natobj_welded[2]; printf("kh1-n3ds: the bodies' corners: %u, kept as %u\n", kh1_natobj_welded[0], kh1_natobj_welded[1]); { extern u32 kh1_natobj_ordered[4]; printf("kh1-n3ds: the bodies' triangles in the chip's order: %u of %u shapes; corners worked out %u, before %u\n", kh1_natobj_ordered[1], kh1_natobj_ordered[0], kh1_natobj_ordered[3], kh1_natobj_ordered[2]); } }
                            memcpy(was, now, sizeof was);
                            { /* (ovr/ik.c, mdl.c: the old way for a sixteenth of the time) */
                                extern struct { unsigned long long t; u32 n; } kh1_bone_ab[4];
                                #define BONE_NS(i) (kh1_bone_ab[i].n ? (double)kh1_bone_ab[i].t * 1e9 / SYSCLOCK_ARM11 / kh1_bone_ab[i].n : 0.0)
                                printf("kh1-n3ds: a bone moved: %.0f ns the new way (%u), %.0f the old (%u); made ready for the picture: %.0f the new way (%u), %.0f the old (%u)\n",
                                       BONE_NS(1), kh1_bone_ab[1].n, BONE_NS(0), kh1_bone_ab[0].n, BONE_NS(3), kh1_bone_ab[3].n, BONE_NS(2), kh1_bone_ab[2].n);
                            }
                            {
                                extern u32 kh1_natobj_tab_n[3];
                                static u32 g[3];
                                printf("kh1-n3ds: the list of parts: %u places taken, %u given to another part, %u found none\n", kh1_natobj_tab_n[0], kh1_natobj_tab_n[1] - g[1], kh1_natobj_tab_n[2] - g[2]);
                                memcpy(g, kh1_natobj_tab_n, sizeof g);
                            }
                        }
                        printf("kh1-n3ds: the map's matrices: folded %u times, %u draws share a place; palettes bound with no command %u\n", kh1_pipes_mapfolds - mw[0], kh1_cmd_mats_shared - mw[1], kh1_cmd_clut_left - mw[2]);
                        mw[0] = kh1_pipes_mapfolds, mw[1] = kh1_cmd_mats_shared, mw[2] = kh1_cmd_clut_left;
                    }
                }
                memcpy(was, now, sizeof was);
                { /* people and things of several matrices beside the picture (gpu.c body_beside) */
                    extern unsigned gpu_body_n[5]; static unsigned bw[5]; unsigned bn[5], bi;
                    for (bi = 0; bi < 5; bi++) { const unsigned v = gpu_body_n[bi]; bn[bi] = v - bw[bi]; bw[bi] = v; }
                    printf("kh1-n3ds: bodies: %u draws asked, %u beside the picture; boxes worked out %u, all over again %u; no longer right %u\n", bn[0], bn[1], bn[2], bn[3], bn[4]);
                }
                { /* why the map's cells are gone through one by one: natgrid.c's list kept for the same cells (P0's), or none */
                    extern u32 kh1_natgrid_kind_n[3][2], kh1_natgrid_memo_hits, kh1_natgrid_memo_cells, kh1_natgrid_memo_made, kh1_natgrid_memo_miss[4], kh1_natgrid_memo_chk, kh1_natgrid_memo_bad;
                    static u32 kw[13];
                    u32 kn[13] = { kh1_natgrid_kind_n[0][0], kh1_natgrid_kind_n[0][1], kh1_natgrid_kind_n[1][0], kh1_natgrid_kind_n[1][1], kh1_natgrid_kind_n[2][0], kh1_natgrid_kind_n[2][1],
                                   kh1_natgrid_memo_hits, kh1_natgrid_memo_cells, kh1_natgrid_memo_made, kh1_natgrid_memo_miss[0], kh1_natgrid_memo_miss[1], kh1_natgrid_memo_miss[2], kh1_natgrid_memo_miss[3] }, ki;
                    for (ki = 0; ki < 13; ki++) { const u32 v = kn[ki]; kn[ki] -= kw[ki]; kw[ki] = v; }
                    printf("kh1-n3ds: the map's cells one by one: plain %u (%u items), foggy %u (%u), see-through %u (%u); by a kept list: %u lists, %u cells; made %u; no list %u, stale %u, words changed %u, not ready or too near %u%s\n",
                           kn[0], kn[1], kn[2], kn[3], kn[4], kn[5], kn[6], kn[7], kn[8], kn[9], kn[10], kn[11], kn[12], kh1_natgrid_memo_chk ? kh1_natgrid_memo_bad ? "; CHECKED, SOME DIFFER" : "; checked, all the same" : "");
                }
                { extern u32 kh1_natgrid_p3_n[4]; static u32 pw[4]; printf("kh1-n3ds: see-through pieces of the map: %u, %u runs as the game sends them, %u handed on, %u pairs looked at closely\n", kh1_natgrid_p3_n[0] - pw[0], kh1_natgrid_p3_n[1] - pw[1], kh1_natgrid_p3_n[2] - pw[2], kh1_natgrid_p3_n[3] - pw[3]); memcpy(pw, kh1_natgrid_p3_n, sizeof pw); }
            }
            { extern void kh1_natobj_log(void); kh1_natobj_log(); } /* the characters' parts drawn whole (host/port/natobj.c) */
            { /* the characters' parts joined ahead (host/null/pipes.c natbjoin) */
                extern u32 kh1_pipes_bj_chains, kh1_pipes_bj_packets, kh1_pipes_bj_draws, kh1_pipes_bj_made, kh1_pipes_bj_remade, kh1_pipes_bj_no[4], kh1_pipes_bj_resets, kh1_cmd_natbjk_put, kh1_cmd_natbjk_gone, kh1_cmd_natbjk_noroom;
                static u32 was[13];
                u32 i, k[13], now[13] = { kh1_pipes_bj_chains, kh1_pipes_bj_packets, kh1_pipes_bj_draws, kh1_pipes_bj_made, kh1_pipes_bj_remade, kh1_pipes_bj_no[0], kh1_pipes_bj_no[1], kh1_pipes_bj_no[2], kh1_pipes_bj_no[3], kh1_pipes_bj_resets,
                                kh1_cmd_natbjk_put, kh1_cmd_natbjk_gone, kh1_cmd_natbjk_noroom };
                for (i = 0; i < 13; i++) k[i] = now[i] - was[i], was[i] = now[i];
                printf("kh1-n3ds: characters: %u chains of %u parts in %u draws; %u made, %u again; not joined %u + %u + %u + %u; %u starts over; lists %u written, %u taken back, %u without room\n", k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7], k[8], k[9], k[10], k[11], k[12]);
            }
            extern unsigned dq_us_busy, dq_us_chip, dq_us_wait;
            static unsigned dw[3];
            printf("kh1-n3ds: the drawing thread since the last line, ms a picture: busy %.2f, of it the chip's %.2f; waited for %.2f\n", (dq_us_busy - dw[0]) / 1000.0 / pics,
                   (dq_us_chip - dw[1]) / 1000.0 / pics, (dq_us_wait - dw[2]) / 1000.0 / pics);
            {
                extern int kh1_spu2_voices_on(void);
                static unsigned sw[4];
                unsigned nt = kh1_n3ds_snd_ticks - sw[2] ? kh1_n3ds_snd_ticks - sw[2] : 1;
                printf("kh1-n3ds: sound: %u steps, of real time the driver %.1f%%, the mix %.1f%%; %d voices, %u gaps\n", kh1_n3ds_snd_ticks - sw[2],
                       (kh1_n3ds_snd_us[0] - sw[0]) / (nt * 41.6667), (kh1_n3ds_snd_us[1] - sw[1]) / (nt * 41.6667), kh1_spu2_voices_on(), kh1_n3ds_snd_late - sw[3]);
                printf("kh1-n3ds: sound: its steps by core: %u %u %u, its own thread %u\n", kh1_n3ds_snd_by[0], kh1_n3ds_snd_by[1], kh1_n3ds_snd_by[2], kh1_n3ds_snd_by[3]);
                memset(kh1_n3ds_snd_by, 0, sizeof kh1_n3ds_snd_by);
                kh1_n3ds_audio_prof(kh1_n3ds_snd_ticks - sw[2]);
                sw[0] = kh1_n3ds_snd_us[0]; sw[1] = kh1_n3ds_snd_us[1]; sw[2] = kh1_n3ds_snd_ticks; sw[3] = kh1_n3ds_snd_late;
            }
            shown_was = r.shown;
            dw[0] = dq_us_busy; dw[1] = dq_us_chip; dw[2] = dq_us_wait;
            printf("kh1-n3ds: since the last line: the graphics core busy %.0f ms, the game waited for it %.0f ms\n", (v[0] - w[0]) / 1000.0, (v[1] - w[1]) / 1000.0);
            memcpy(w, v, sizeof w);
        }
        if (0) {
brief:      fflush(stdout);
            t_last = now;
            fr_last = frame;
            was = r;
            build_was = gpu_stats.build_us;
            return;
        }
#ifdef KH1_N3DS_TIMING
        { extern void kh1_time_report(unsigned); kh1_time_report(k); }
#endif
        who_waits();
        sampled();
        fflush(stdout);
    }
    t_last = now;
    fr_last = frame;
    was = r;
    build_was = gpu_stats.build_us;
}
#define TEXT (128u * 1024)
static char *text;
static volatile u32 text_w, text_r;
static LightLock text_lock;
static unsigned slow_ms, slow_at, slow_n; /* a write the card took its time over */
static bool straight = true; /* the text goes to the card at once: before the thread runs, after it has ended, and in tests */
static void text_out(void) {
    while (text_r != text_w) {
        u32 w = text_w, a = text_r % TEXT, n = w - text_r;
        if (n > TEXT - a) n = TEXT - a;
        if (!straight && n > 32 * 1024) n = 32 * 1024; /* (the game's own reading comes in between) */
        __dmb();
        {
            static u32 all;
            static unsigned said;
            const unsigned t0 = kh1_n3ds_us();
            unsigned ms;
            /* never at the same moment as the game's own reading (disc.c): the owner's console stood still between two such writes, as a room's
             * enemies were read (2026-12-31, build 46, an hour in); whether it was that is not proven */
            const bool turns = !straight;
            if (turns) { kh1_n3ds_card(CARD_LOG); kh1_n3ds_card_hang("KH1_N3DS_LOGHANG", now_frame); }
            log_put(text + a, n);
            if (turns) kh1_n3ds_card(0);
            ms = (kh1_n3ds_us() - t0) / 1000;
            all += n;
            slow_ms = ms > 250 && said < 60 ? (said++, ms) : slow_ms; /* (said by the thread's loop: here it would be written by what it is about) */
            if (ms > 250) slow_at = all, slow_n = n;
        }
        text_r += n;
    }
}
static _ssize_t text_in(struct _reent *re, void *c, const char *s, size_t n) {
    (void)re; (void)c;
    if (straight) { if (text) text_out(); log_put(s, n); return (_ssize_t)n; }
    LightLock_Lock(&text_lock);
    if (n > TEXT - (text_w - text_r)) { LightLock_Unlock(&text_lock); return (_ssize_t)n; } /* (more than the card takes: that much is not in the log) */
    for (size_t i = 0, k; i < n; i += k) {
        u32 a = text_w % TEXT;
        k = n - i < TEXT - a ? n - i : TEXT - a;
        memcpy(text + a, s + i, k);
        __dmb();
        text_w += k;
    }
    LightLock_Unlock(&text_lock);
    return (_ssize_t)n;
}
static void writer(void *p) {
    unsigned long done = 0;
    unsigned late = 0;
    (void)p;
    while (!kh1_n3ds_closing) {
        unsigned long f = report_at;
        if (f != done) report(done = f);
        if (kh1_fieldmap_tick()) { fprintf(stderr, "\x1b[2J"); texts(); }
        { /* KH1_N3DS_TAPAT=vblank:x:y,..: and its taps on it */
            extern void kh1_fieldmap_tap(int x, int y);
            static const char *s; static bool asked;
            unsigned long v; int x, y;
            if (!asked) { asked = true; s = getenv("KH1_N3DS_TAPAT"); }
            if (s && sscanf(s, "%lu:%d:%d", &v, &x, &y) == 3 && now_frame >= v) { kh1_fieldmap_tap(x, y); s = strchr(s, ','); if (s) s++; }
        }
        { /* KH1_N3DS_LOWERAT=vblank,vblank..: a test's look at the lower screen */
            static const char *s; static bool asked;
            if (!asked) { asked = true; s = getenv("KH1_N3DS_LOWERAT"); }
            if (s && *s && now_frame >= strtoul(s, NULL, 10)) {
                char path[64];
                snprintf(path, sizeof path, KH1_DIR "/lower_%05lu.ppm", strtoul(s, NULL, 10));
                kh1_fieldmap_keep(path);
                s = strchr(s, ',');
                if (s) s++;
            }
        }
        { /* while a film plays the card is the film's: its sound is its clock, and stops when the reading does */
            const u32 have = text_w - text_r;
            if (kh1_n3ds_movie_on() ? have >= TEXT * 3 / 4 : have >= 8192 || (have && ++late >= 10)) { text_out(); late = 0; }
        }
        { /* the game has not come to its next vblank for four seconds, and nobody took the screen from it: what everybody does, while there is still someone to write it down */
            static unsigned long stood;
            static u64 since;
            static bool said;
            if (now_frame != stood || dq_resting()) { stood = now_frame; since = svcGetSystemTick(); said = false; }
            else if (!said && stood && svcGetSystemTick() - since > 4ull * SYSCLOCK_ARM11) {
                char q[320];
                said = true;
                queue_state(q, sizeof q);
                printf("kh1-n3ds: THE GAME STANDS STILL at vblank %lu; the drawing thread's step %lu, the graphics side at %08lx.%lu; %s\n", stood, kh1_n3ds_phase, *(volatile u32 *)&kh1_gsq_cur_fn, (u32)kh1_n3ds_list, q);
                for (int k = 0; k < 3; k++) if (where_tls[k]) printf("kh1-n3ds: core %d last entered %08lx from %08lx\n", k, where_tls[k][20], where_tls[k][21]);
                sampled();
                fflush(stdout);
                text_out();
            }
        }
        if (slow_ms) { printf("kh1-n3ds: the card took %u ms over %u bytes of the log, %u KiB into it\n", slow_ms, slow_n, slow_at >> 10); slow_ms = 0; }
        svcSleepThread(50000000);
    }
}
/* The watch: a thread that needs neither the card nor the log.  A build before it went black between two rooms and left no word why (2026-12-31).  It has the
 * card's lock looked after (disc.c), and says on the lower screen, and in stuck.txt, that something stands still: each such word by a thread of its own, for
 * the card may be what does not answer */
void kh1_fieldmap_hide(bool h);
static void teller(void *p) {
    FILE *f;
    kh1_n3ds_card(CARD_LOG);
    if ((f = fopen(KH1_DIR "/stuck.txt", "a"))) { fputs(p, f); fclose(f); }
    kh1_n3ds_card(0);
    printf("kh1-n3ds: %s", (const char *)p);
}
static void tell(const char *what, const char *q) {
    static char told[4][480];
    static unsigned n;
    if (n == 4) return;
    snprintf(told[n], sizeof told[n], "%s at vblank %lu: %s\n", what, now_frame, q);
    kh1_n3ds_thread(teller, told[n++], 16 * 1024, 0x2F, 1);
}
static volatile bool keeping; /* a picture's report goes to the card: up to 50 s, the game waits for it */
static void watch(void *p) {
    static char q[400];
    unsigned long stood = 0;
    unsigned still = 0;
    int shown = 0;
    (void)p;
    while (!kh1_n3ds_closing) {
        extern int kh1_n3ds_card_left;
        extern volatile unsigned kh1_n3ds_report;
        int k = kh1_n3ds_card_watch(q, sizeof q), want;
        if (now_frame != stood || !now_frame || dq_resting() || stopping || keeping || kh1_n3ds_report) { stood = now_frame; still = 0; } else still++;
        if (k == 1) { if (kh1_n3ds_card_left == CARD_LOG) log_lost = true; tell("the card stood still, and was gone round", q); }
        want = stopping ? 0 : k == 2 || still >= (k == 3 ? 240 : 40) ? 2 : k == 3 ? 1 : 0;
        if (want == 2 && shown != 2) {
            size_t n;
            if (k != 2) snprintf(q, sizeof q, "not the card");
            n = strlen(q);
            n += (size_t)snprintf(q + n, sizeof q - n, "; step %lu, %08lx.%lu; ", kh1_n3ds_phase, *(volatile u32 *)&kh1_gsq_cur_fn, (u32)kh1_n3ds_list);
            for (int c = 0; c < 3 && n < sizeof q - 40; c++) if (where_tls[c]) n += (size_t)snprintf(q + n, sizeof q - n, "%d: %08lx<%08lx ", c, where_tls[c][20], where_tls[c][21]);
            if (n < sizeof q - 60) queue_state(q + n, sizeof q - n);
            tell("the game stands still", q);
        }
        if (want != shown) {
            shown = want;
            kh1_fieldmap_hide(want != 0);
            if (want == 1) fprintf(stderr, "\x1b[2J\x1b[3;2HOne moment: the SD card is slow\n to answer.");
            else if (want == 2) fprintf(stderr, "\x1b[2J\x1b[3;2H\x1b[33mThe game stands still\x1b[0m\n\n %s\n\n Please take a photo of this screen.\n Then hold POWER to switch off.\n\n At vblank %lu\n %s",
                                        k == 2 ? "The SD card no longer answers." : "It is not the SD card.", now_frame, q);
            else { fprintf(stderr, "\x1b[2J"); texts(); }
            gfxFlushBuffers();
            if (want && getenv("KH1_N3DS_WATCHSHOT")) kh1_fieldmap_keep(want == 1 ? KH1_DIR "/watch_1.ppm" : KH1_DIR "/watch_2.ppm"); /* (a test: the card is well then) */
        }
        svcSleepThread(250000000);
    }
}
static void writer_start(void) {
    s32 prio = 0x30;
    if (getenv("KH1_N3DS_FLUSH") || !(text = malloc(TEXT))) return;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    LightLock_Init(&text_lock);
    fflush(stdout);
    straight = false;
    kh1_n3ds_core1();
    writer_on = kh1_n3ds_thread(writer, NULL, 32 * 1024, prio + 8, 1) != NULL;
    if (!writer_on) writer_on = kh1_n3ds_thread(writer, NULL, 32 * 1024, prio + 8, 2) != NULL; /* (the graphics side's: it runs when that waits) */
    if (!writer_on) straight = true;
    else { extern void kh1_fieldmap_marker(void *); kh1_n3ds_thread(kh1_fieldmap_marker, NULL, 8 * 1024, prio + 7, 1); } /* Sora's key on the lower screen */
    printf("kh1-n3ds: the log's thread: %s\n", writer_on ? "runs" : "REFUSED");
}

/* KH1_N3DS_FRAIL=vblank: a test's: from there every enemy on the field gets the game's own death event, one each 20 vblanks (as host/vita/keys/keys_game.c
 * killat=): a fight's real end, soon */
extern u8 D_002C64A0[];
extern u8 *kh1_player_now __asm__("D_002E26A0");
void func_00157a30(void *, int, int);
static void tireless(void) { /* KH1_N3DS_TIRELESS=vblank: a test's: from there he does not fall */
    u8 *st = kh1_player_now ? *(u8 **)(kh1_player_now + 0x6c) : NULL;
    if (st && *(s32 *)(st + 0x40) > 0 && *(s32 *)(st + 0x40) < 1000 && *(s32 *)(st + 0x3c) > 0) *(s32 *)(st + 0x3c) = *(s32 *)(st + 0x40) = 900; /* (more than any one hit takes) */
    for (unsigned i = 1; i < 3; i++) { /* nor do his friends, and they do not run out of magic (Ursula's cauldron is stunned by theirs) */
        u8 *f = (&kh1_player_now)[i], *fs = f ? *(u8 **)(f + 0x6c) : NULL;
        if (!fs || *(s32 *)(fs + 0x40) <= 0 || *(s32 *)(fs + 0x3c) <= 0) continue;
        if (*(s32 *)(fs + 0x40) < 1000) *(s32 *)(fs + 0x3c) = *(s32 *)(fs + 0x40) = 900;
        if (*(s32 *)(fs + 0x44) < *(s32 *)(fs + 0x48)) *(s32 *)(fs + 0x44) = *(s32 *)(fs + 0x48);
    }
}
static int hit_of(void) { /* KH1_N3DS_HITOF=n: each hit takes n (a boss whose parts have their own life in his own program and fall one by one: Oogie's Manor) */
    static int of = -1;
    if (of < 0) of = getenv("KH1_N3DS_HITOF") ? atoi(getenv("KH1_N3DS_HITOF")) : 0;
    return of;
}
static const u8 *foe(void) { /* (the tests') who is fought: a boss before the others, the strongest first; NULL: nobody */
    const u8 *best = NULL;
    s32 most = 0;
    static int only = -1; /* KH1_N3DS_FOEKIND=kind: nobody but those (a boss no blow reaches stands before his parts) */
    if (only == -1) only = getenv("KH1_N3DS_FOEKIND") ? atoi(getenv("KH1_N3DS_FOEKIND")) : 0; /* (-2: none of those no blow reaches now) */
    for (unsigned i = 0; i < 64; i++) {
        const u8 *a = D_002C64A0 + i * 0x4B0, *st, *info;
        u64 fl;
        memcpy(&fl, a + 0x370, 8);
        if ((fl & 0x300000000ull) != 0x100000000ull || (fl >> 37 & 3) != 2) continue;
        st = *(u8 *const *)(a + 0x6c); info = *(u8 *const *)(a + 0x130);
        if (!st || !info || (*(const u32 *)a & 0x200) || *(const u16 *)(info + 0x4c) < 10 || (*(const s32 *)(st + 0x3c) <= 0 && !hit_of())) continue;
        if (only < -1 ? (*(const u32 *)a & 0x40) != 0 : only > 0 && *(const u16 *)(info + 0x4c) != only) continue;
        if (*(const s32 *)(st + 0x40) > most) { most = *(const s32 *)(st + 0x40); best = a; }
    }
    return best;
}
/* whose skeleton is this (mdl.c's, plat_null.c's word of a broken model): its place among the characters, what kind it is, its marks */
void kh1_n3ds_whose(const void *o) {
    unsigned i, k, n = 0;
    for (i = 0; i < 96u; i++) {
        const u32 *a = (const u32 *)(const void *)(D_002C64A0 + i * 0x4B0);
        const u8 *info = (const u8 *)a[0x130 / 4], *st = (const u8 *)a[0x6C / 4];
        for (k = 0; k < (0x4B0u / 4) && a[k] != (u32)o && (u32)&a[k] != (u32)o; k++) ;
        if (k == (0x4B0u / 4)) continue;
        n++;
        printf("kh1-whose: %p is character %u's (at %x): kind %d, flags %08lx, marks %08lx%08lx, life %ld, at %.0f %.0f %.0f\n", o, i, k * 4, info ? (int)*(const u16 *)(info + 0x4C) : -1, (unsigned long)a[0],
               (unsigned long)a[0x374 / 4], (unsigned long)a[0x370 / 4], st ? (long)*(const s32 *)(st + 0x3C) : -1L, (double)((const float *)a)[4], (double)((const float *)a)[5], (double)((const float *)a)[6]);
    }
    if (!n) printf("kh1-whose: %p is no character's\n", o);
}
static void frail(unsigned long frame) {
    static u32 last[64];
    if (!kh1_player_now) return;
    tireless();
    { extern s32 D_0037A378; if (D_0037A378) return; } /* (not in a scene: a boss who is still being shown does not hear it) */ /* (and he does not fall himself) */
    if (getenv("KH1_N3DS_ONEHIT")) { /* (then only: beside him, now and then) */
        extern void kh1_n3ds_beside(const float *);
        static int near = -1;
        const u8 *a;
        if (near < 0) near = getenv("KH1_N3DS_FRAILNEAR") != NULL;
        if (near && frame % 600 == 0 && !foe()) for (unsigned i = 0; i < 64; i++) { /* nobody to fight: who is there? */
            const u8 *b = D_002C64A0 + i * 0x4B0, *st = *(u8 *const *)(b + 0x6c), *info = *(u8 *const *)(b + 0x130);
            const float *q = (const float *)(b + 0x10);
            u64 fl;
            memcpy(&fl, b + 0x370, 8);
            if (*(const u32 *)b && info) printf("kh1-test: frame %lu: figure %u: kind %u, flags %08lx, marks %08lx%08lx, %ld of %ld, at %.0f %.0f %.0f\n", frame, i, *(const u16 *)(info + 0x4c), *(const u32 *)b, (u32)(fl >> 32), (u32)fl, st ? *(const s32 *)(st + 0x3c) : -1, st ? *(const s32 *)(st + 0x40) : -1, (double)q[0], (double)q[1], (double)q[2]);
        }
        { /* nobody left for 5 s: back to where he stood when the fight began (the next ones come when he is there) */
            extern void kh1_n3ds_back(int);
            static unsigned long seen, back;
            if (near && foe()) { if (!seen) kh1_n3ds_back(0); seen = frame; }
            else if (near && seen && frame > seen + 300 && frame > back + 600) { back = frame; kh1_n3ds_back(1); printf("kh1-test: frame %lu: he is put back to where he began\n", frame); }
        }
        if (near && frame % 60 == 0 && (a = foe())) { /* by turns at his feet and where the lock-on aims (src/game/cmdmenu.c): of a giant no blow reaches the one from the other */
            extern float func_0012ec88(s32, s32);
            extern void kh1_n3ds_reach(const float *, float);
            float v[4] __attribute__((aligned(16)));
            const unsigned k = frame / 60 % 4;
            if (!k) kh1_n3ds_beside((const float *)(a + 0x10));
            else { func_0012ec88((s32)a, (s32)v); if (v[0] == v[0] && v[1] == v[1] && v[2] == v[2] && fabsf(v[0]) < 1e5f && fabsf(v[1]) < 1e5f && fabsf(v[2]) < 1e5f) kh1_n3ds_reach(v, k == 1 ? 60.0f : k == 2 ? 120.0f : 20.0f); }
        }
        return;
    }
    if (frame % 20) return;
    for (unsigned i = 0; i < 64; i++) {
        u8 *a = D_002C64A0 + i * 0x4B0, *st, *info;
        u64 fl;
        memcpy(&fl, a + 0x370, 8);
        if ((fl & 0x300000000ull) != 0x100000000ull || (fl >> 37 & 3) != 2) continue;
        st = *(u8 **)(a + 0x6c); info = *(u8 **)(a + 0x130);
        if (!st || !info || (*(u32 *)a & 0x200) || *(u16 *)(info + 0x4c) < 10) continue;
        if (*(s32 *)(st + 0x3c) <= 0 && last[i] && frame - last[i] < (*(s32 *)(st + 0x40) > 100 ? 1500u : 300u)) continue; /* (a boss needs his time to fall) */
        { /* KH1_N3DS_FRAILHIT=1: no death event, but the next hit is his last */
            static int hit = -1;
            if (hit < 0) hit = getenv("KH1_N3DS_FRAILHIT") != NULL;
            if (hit && *(s32 *)(st + 0x40) >= 100 && *(s32 *)(st + 0x3c) > 0 && frame % 300 == 0) { extern void kh1_n3ds_beside(const float *); static int near = -1; if (near < 0) near = getenv("KH1_N3DS_FRAILNEAR") != NULL; if (near) kh1_n3ds_beside((const float *)(a + 0x10)); } /* (he is put next to a boss; seldom: only the last hit of a combination fells one) */
            if (hit) { if (*(s32 *)(st + 0x3c) > 1 && !getenv("KH1_N3DS_ONEHIT")) { printf("kh1-test: frame %lu: enemy %u (kind %u, %ld of %ld) down to 1\n", frame, i, *(u16 *)(info + 0x4c), *(s32 *)(st + 0x3c), *(s32 *)(st + 0x40)); *(s32 *)(st + 0x3c) = 1; } continue; }
        }
        printf("kh1-test: frame %lu: enemy %u (kind %u, %ld of %ld) gets its death event\n", frame, i, *(u16 *)(info + 0x4c), *(s32 *)(st + 0x3c), *(s32 *)(st + 0x40));
        last[i] = (u32)frame;
        *(s32 *)(st + 0x3c) = 0;
        *(u32 *)(a + 0x88) |= 0x10; /* (fallen: what a last hit leaves, src/obj/hitreact.nostrict.c func_001550a0) */
        func_00157a30(a, 2, 0);
        return;
    }
}
/* KH1_N3DS_ONEHIT=vblank: a test's: from there the first real hit that lands on an enemy is his last, by the game's own way from there on: his fall, what
 * his script makes of it, the scene after it.  KH1_N3DS_ONEHITTO=n: only until the world's story counter is at n (Clayton's fight: 83, its second part) */
extern int kh1_story_at;
int kh1_test_hit(void *actor, int v) {
    static unsigned long from = 1;
    static int to = -1;
    const u8 *a = actor, *st = *(u8 *const *)(a + 0x6c), *info = *(u8 *const *)(a + 0x130);
    if (from == 1) from = getenv("KH1_N3DS_ONEHIT") ? strtoul(getenv("KH1_N3DS_ONEHIT"), NULL, 10) : 0;
    if (to < 0) to = getenv("KH1_N3DS_ONEHITTO") ? atoi(getenv("KH1_N3DS_ONEHITTO")) : 0;
    if (!from || now_frame < from || !st || !info || *(const u16 *)(info + 0x4c) < 10 || (to && kh1_story_at >= to)) return v;
    if (hit_of()) { printf("kh1-test: frame %lu: kind %u, %ld of %ld: a hit of %d counts %d\n", now_frame, *(const u16 *)(info + 0x4c), *(const s32 *)(st + 0x3c), *(const s32 *)(st + 0x40), -v, hit_of()); return -hit_of(); }
    if (*(const s32 *)(st + 0x3c) <= 0) return v;
    printf("kh1-test: frame %lu: kind %u, %ld of %ld: a hit of %d is his last\n", now_frame, *(const u16 *)(info + 0x4c), *(const s32 *)(st + 0x3c), *(const s32 *)(st + 0x40), -v);
    return -*(const s32 *)(st + 0x3c);
}
volatile int kh1_snd_nowait; /* KH1_N3DS_SNDNOWAIT=vblank: until then a script does not wait for its sounds (src/sound/sndctl.c): a route recorded without sound */
#include "nanwatch.h"
#include "mtxtest.h"
void kh1_n3ds_frame(unsigned long frame) {
    now_frame = frame;
    { extern void kh1_heap_look(unsigned long), kh1_slot_look(unsigned long); kh1_heap_look(frame); kh1_slot_look(frame); }
    if (frame == 30 && getenv("KH1_N3DS_MTXTEST")) mtx_test();
    nw_frame(frame);
    {
        static unsigned long until = 1;
        if (until == 1) until = getenv("KH1_N3DS_SNDNOWAIT") ? strtoul(getenv("KH1_N3DS_SNDNOWAIT"), NULL, 10) : 0;
        kh1_snd_nowait = frame < until;
    }
    {
        static unsigned long from = 1;
        if (from == 1) from = getenv("KH1_N3DS_FRAIL") ? strtoul(getenv("KH1_N3DS_FRAIL"), NULL, 10) : 0;
        if (from && frame >= from) frail(frame);
    }
    {
        static unsigned long from = 1;
        if (from == 1) from = getenv("KH1_N3DS_TIRELESS") ? strtoul(getenv("KH1_N3DS_TIRELESS"), NULL, 10) : 0;
        if (from && frame >= from) tireless();
    }
    { /* KH1_N3DS_SCRIPT=vblank:number: a test's: the room's script of that number is started as a wire on the floor starts it (src/vm/script_vm.nostrict.c): what the player has to
       * use something for, two lamps or a bell */
        static unsigned long at = 1;
        static int n;
        extern s32 D_0037A378;
        extern void func_001c4808(s32, s32);
        if (at == 1) { const char *e = getenv("KH1_N3DS_SCRIPT"); char *c; at = e ? strtoul(e, &c, 10) : 0; n = e && *c == ':' ? atoi(c + 1) : 0; }
        if (at && n && frame >= at && kh1_player_now && !D_0037A378) { printf("kh1-test: frame %lu: script %d is started\n", frame, n); func_001c4808(0, n); at = 0; }
    }
    { /* KH1_N3DS_USE=vblank:id: a test's: the thing of that id is used, as by the player who stands before it and presses the button (func_001c48c8, kind 0); again each 60 until a scene begins */
        static unsigned long at = 1;
        static int id;
        extern s32 D_0037A378;
        extern void func_001c48c8(s32, u32, s32 *);
        if (at == 1) { const char *e = getenv("KH1_N3DS_USE"); char *c; at = e ? strtoul(e, &c, 10) : 0; id = e && *c == ':' ? atoi(c + 1) : 0; }
        if (at && id && frame >= at && kh1_player_now) {
            if (D_0037A378) at = 0;
            else if ((frame - at) % 60 == 0) { printf("kh1-test: frame %lu: %08x is used\n", frame, (unsigned)id); func_001c48c8(id, 0, NULL); }
        }
    }
    { /* KH1_N3DS_PUTAT=vblank:x,y,z: a test's: he is put there, once (before someone he is to talk to) */
        static unsigned long at = 1;
        static float q[3];
        extern void kh1_n3ds_put_at(float, float, float);
        if (at == 1) { const char *e = getenv("KH1_N3DS_PUTAT"); if (!e || sscanf(e, "%lu:%f,%f,%f", &at, &q[0], &q[1], &q[2]) != 4) at = 0; }
        if (at && frame >= at && kh1_player_now) { printf("kh1-test: frame %lu: he is put at %d %d %d\n", frame, (int)q[0], (int)q[1], (int)q[2]); kh1_n3ds_put_at(q[0], q[1], q[2]); at = 0; }
    }
    { /* KH1_N3DS_TELL=vblank:thing:message,..: what one thing in the room tells another, told by the test at that time (Ursula's cauldron, which wants forty points of magic) */
        extern int func_00137330(int to, int from, int what), func_00123488(int id);
        static const char *at; static int on = -1;
        if (on < 0) { at = getenv("KH1_N3DS_TELL"); on = at != NULL; }
        while (on && at && *at) {
            char *c; const unsigned long v = strtoul(at, &c, 10); long id, what; int who;
            if (*c != ':') { at = NULL; break; }
            if (frame < v || !kh1_player_now) break;
            id = strtol(c + 1, &c, 10); what = *c == ':' ? strtol(c + 1, &c, 10) : 0;
            who = func_00123488((int)id);
            printf("kh1-test: frame %lu: %08lx is told %ld%s\n", frame, (unsigned long)id, what, who ? "" : ": it is not there");
            if (who) func_00137330(who, 0, (int)what);
            at = *c == ',' ? c + 1 : NULL;
        }
    }
    { /* KH1_N3DS_TOPOINTS=1: to each place the room's script measures his distance to (sceneskip.c), one each 150 vblanks, until a scene begins; again after 20 s without one */
        static int on = -1;
        static unsigned long quiet;
        static int at;
        extern s32 D_0037A378, kh1_test_point[24][3];
        extern int kh1_test_npoint;
        extern void kh1_n3ds_put_at(float, float, float);
        if (on < 0) on = getenv("KH1_N3DS_TOPOINTS") != NULL;
        if (on && frame > 2850 && kh1_player_now) {
            if (D_0037A378) quiet = frame + 1200;
            else if (frame >= quiet && frame % 150 == 0 && kh1_test_npoint && !foe()) {
                const int i = at++ % kh1_test_npoint;
                printf("kh1-test: frame %lu: he is taken to %d %d\n", frame, (int)kh1_test_point[i][0], (int)kh1_test_point[i][1]);
                kh1_n3ds_put_at((float)kh1_test_point[i][0], (float)kh1_test_point[i][1], (float)kh1_test_point[i][2]);
            }
        }
    }
    { /* a scene that is skipped runs to its end in the dark (scenemenu.h): as fast as it goes, not at the speed it would be seen at */
        extern volatile int kh1_sm_black;
        if (!skip_fast && !unpaced && kh1_sm_black == 2) skip_fast = unpaced = true;
        else if (skip_fast && kh1_sm_black != 2) { skip_fast = unpaced = false; t_zero = svcGetSystemTick() - (u64)((s64)frame * v_ticks); }
    }
    if (unpaced && !skip_fast) { /* KH1_N3DS_PACEDFROM=vblank: a test's script as fast as it goes until then, at the game's own speed from there (a scene and its sounds) */
        static unsigned long from = 1;
        if (from == 1) from = getenv("KH1_N3DS_PACEDFROM") ? strtoul(getenv("KH1_N3DS_PACEDFROM"), NULL, 10) : 0;
        if (from && frame >= from) { unpaced = false; t_zero = svcGetSystemTick() - (u64)((s64)frame * v_ticks); printf("kh1-n3ds: vblank %lu: at the game's own speed from here\n", frame); }
    }
    if (gpu_stopped) for (int i = 0; i < 100 && !dq_boxed; i++) svcSleepThread(100000000); /* its last picture goes to the card first (draw.c) */
    if (gpu_stopped) stop("The graphics chip stopped", " Please keep the log for a report:\n /3ds/kh1/log.txt\n\n Hold POWER to turn the console off.");
    if (!unpaced || kh1_n3ds_movie_on()) { /* (a film keeps its own time) */
        s64 late = behind();
        if (kh1_n3ds_beats()) { clock_by_screen(late); late = behind(); }
        queue_late_ms = (int)(late * 1000 / SECOND);
        if (late > SECOND / 4 || late < -SECOND) t_zero = svcGetSystemTick() - (u64)((s64)frame * v_ticks); /* not caught up */
        else {
            const unsigned t0 = kh1_n3ds_us();
            while (late < -(s64)SECOND / 500 && kh1_n3ds_idle(0)) late = behind(); /* (time for a step of the sound, audio.c) */
            if (late < 0) svcSleepThread(-late * 1000000000ll / SECOND);
            rested_us += kh1_n3ds_us() - t0;
        }
    }
    { extern void kh1_tasks_rest(void); kh1_tasks_rest(); }
    if (frame % 2 == 0) kh1_perf_tick(0);
    if (!aptMainLoop()) kh1_n3ds_quit(0);
    hidScanInput();
    if ((hidKeysHeld() & (KEY_L | KEY_R | KEY_START | KEY_SELECT)) == (KEY_L | KEY_R | KEY_START | KEY_SELECT)) kh1_n3ds_quit(0);
    { /* START ends a film (the PS2 lets the title's two be skipped, not the story's: a kindness to whoever starts the game often) */
        extern int kh1_movie_skippable(void), kh1_movie_skip(void);
        if (kh1_n3ds_movie_on() && (hidKeysDown() & KEY_START) && kh1_movie_skippable()) kh1_movie_skip();
    }
    { /* a tap: a report of the next picture (render.c), its number the first free one */
        static unsigned next, shown;
        extern volatile unsigned kh1_n3ds_report;
        static unsigned long at = 1; /* KH1_N3DS_REPORTAT=vblank,vblank..: a test's taps */
        static const char *more;
        if (at == 1) { more = getenv("KH1_N3DS_REPORTAT"); at = more ? strtoul(more, NULL, 10) : 0; }
        while (at && frame > at) { more = more ? strchr(more, ',') : NULL; at = more ? strtoul(++more, NULL, 10) : 0; }
        /* (SELECT held, always: where there is no map any touch did it, and the game stood still for as long as the card took: the owner's Gummi flight, build 42) */
        if (((hidKeysDown() & KEY_TOUCH && hidKeysHeld() & KEY_SELECT) || (at && frame == at)) && !kh1_n3ds_report && next < 99) {
            struct stat st;
            char path[64];
            do snprintf(path, sizeof path, KH1_DIR "/report_%02u.txt", ++next); while (next < 99 && !stat(path, &st));
            say(18, " Saving picture %u ...                 ", next);
            shown = next;
            snprintf(path, sizeof path, KH1_DIR "/report_%02u_screen.ppm", next);
            keeping = true;
            kh1_n3ds_screen(path);
            kh1_n3ds_report = next;
            keeping = false;
        } else if (shown && !kh1_n3ds_report) {
            say(18, " Picture %u is saved on the SD card.     ", shown);
            shown = 0;
        }
    }
    if (getenv("KH1_N3DS_ZEROSAT") && frame == strtoul(getenv("KH1_N3DS_ZEROSAT"), NULL, 10)) { /* a test's list of the tables nothing was ever written to: a byte for each 256 of .bss */
        extern u8 __bss_start__[], __bss_end__[];
        FILE *z = fopen(KH1_DIR "/zeros.bin", "wb");
        const u32 *p = (const u32 *)(((u32)__bss_start__ + 255) & ~255u);
        u32 i;
        if (z) {
            fwrite(&p, 4, 1, z);
            for (; p + 64 <= (const u32 *)__bss_end__; p += 64) {
                u32 any = 0;
                for (i = 0; i < 64; i++) any |= p[i];
                fputc(any != 0, z);
            }
            fclose(z);
        }
    }
#ifdef KH1_N3DS_RECORD
    { extern void __gcov_reset(void); if (getenv("KH1_N3DS_RECORDFROM") && frame == strtoul(getenv("KH1_N3DS_RECORDFROM"), NULL, 10)) __gcov_reset(); }
#endif
    if (getenv("KH1_N3DS_HANGAT") && frame == strtoul(getenv("KH1_N3DS_HANGAT"), NULL, 10)) for (;;) svcSleepThread(100000000); /* a test of the log's words about a game that stands still */
    if (getenv("KH1_N3DS_QUITAT") && frame == strtoul(getenv("KH1_N3DS_QUITAT"), NULL, 10)) kh1_n3ds_quit(0); /* a test's way out */
    { /* KH1_N3DS_EYESPROOF=n: every n-th time from vblank 2600 on */
        static int every = -1;
        static unsigned k;
        if (every < 0) every = getenv("KH1_N3DS_EYESPROOF") ? atoi(getenv("KH1_N3DS_EYESPROOF")) : 0;
        if (every > 0 && ++k > 1200 && k % (unsigned)every == 0) queue_eyes_proof();
    }
    { /* KH1_N3DS_SCREENAT=vblank,vblank..: a test's look at the screen itself */
        static const char *s; static bool asked;
        if (!asked) { asked = true; s = getenv("KH1_N3DS_SCREENAT"); }
        if (s && *s && frame >= strtoul(s, NULL, 10)) {
            char path[64];
            snprintf(path, sizeof path, KH1_DIR "/screen_%05lu.ppm", strtoul(s, NULL, 10));
            printf("kh1-n3ds: %s the screen at %lu\n", kh1_n3ds_screen(path) ? "kept" : "could not keep", strtoul(s, NULL, 10));
            fflush(stdout);
            s = strchr(s, ',');
            if (s) s++;
        }
    }
    if (frame % 60 == 0) { if (writer_on) report_at = frame; else report(frame); }
}

/* (KH1_N3DS_SAMPLE=0: not) which step the graphics side is in, looked at 600 times a second from this core (the queue notes the
 * function it calls: addr2line on out/n3ds/kh1-arm names it).  A line with every status line */
extern u32 kh1_gsq_cur_fn;
extern volatile u32 kh1_n3ds_list;
static struct { u32 fn, ph; unsigned n; } seen[64];
static unsigned phases[10];
/* where the game, the graphics side and the drawing are: each function's mark (tools/n3ds/where.py) in its thread's own page */
typedef struct { u32 fn, from, n; } Where;
static Where where[3][1024];
static volatile u32 *where_tls[3];
static u32 where_all[3], where_lost[3];
/* the same for the graphics side by the step it is in: which functions a costly step spends its time in */
static struct { u32 step, fn, from, n; } in_step[2048];
void kh1_n3ds_where_me(int k) { if (!where_tls[k]) { ((u32 *)getThreadLocalStorage())[20] = 0; where_tls[k] = getThreadLocalStorage(); } }
extern u32 kh1_task_top, kh1_task_in; /* the game's tasks (src/util/proc.c) */
static struct { u32 top, in; unsigned n; } task_seen[128];
static unsigned task_all;
static void task_look(void) {
    const u32 a = *(volatile u32 *)&kh1_task_top, b = *(volatile u32 *)&kh1_task_in;
    unsigned i;
    task_all++;
    for (i = 0; i < 128 && task_seen[i].n && (task_seen[i].top != a || task_seen[i].in != b); i++) ;
    if (i < 128) { task_seen[i].top = a; task_seen[i].in = b; task_seen[i].n++; }
}
static void task_said(void) {
    unsigned i, j;
    printf("kh1-n3ds: the game's tasks, of %u looks:", task_all);
    for (j = 0; j < 40; j++) {
        unsigned b = 0;
        for (i = 1; i < 128; i++) if (task_seen[i].n > task_seen[b].n) b = i;
        if (task_seen[b].n * 500 < task_all || !task_seen[b].n) break;
        printf(" %lx/%lx:%.1f", task_seen[b].top, task_seen[b].in, 100.0 * task_seen[b].n / task_all);
        task_seen[b].n = 0;
    }
    printf("\n");
    memset(task_seen, 0, sizeof task_seen);
    task_all = 0;
}
/* and the game's by the task it is in (a marked build's) */
#ifdef KH1_N3DS_MARKED
enum { IN_TASK = 2048 };
#else
enum { IN_TASK = 8 }; /* (never asked: 32 KiB more for the game) */
#endif
static struct { u32 top, fn, from, n; } in_task[IN_TASK];
static void task_where(u32 f, u32 l) {
    const u32 s = *(volatile u32 *)&kh1_task_top;
    u32 h = (f * 2654435761u ^ s * 2246822519u ^ l * 3266489917u) >> 21, i;
    for (i = 0; i < 24; i++) {
        const u32 a = (h + i) & (IN_TASK - 1);
        if (!in_task[a].n) { in_task[a].top = s; in_task[a].fn = f; in_task[a].from = l; }
        if (in_task[a].top == s && in_task[a].fn == f && in_task[a].from == l) { in_task[a].n++; break; }
    }
}
static void task_where_said(void) {
    unsigned i, j, t;
    for (t = 0; t < 7; t++) { /* (the seven that take the most) */
        struct { u32 top, n; } sum[64] = { { 0, 0 } };
        unsigned most = 0, all;
        for (i = 0; i < IN_TASK; i++) if (in_task[i].n) { for (j = 0; j < 63 && sum[j].n && sum[j].top != in_task[i].top; j++) ; sum[j].top = in_task[i].top; sum[j].n += in_task[i].n; }
        for (j = 1; j < 64; j++) if (sum[j].n > sum[most].n) most = j;
        if (sum[most].n < 20) break;
        all = sum[most].n;
        printf("kh1-n3ds: in task %08lx, %u looks:", sum[most].top, all);
        for (j = 0; j < 400; j++) {
            unsigned b = IN_TASK;
            for (i = 0; i < IN_TASK; i++) if (in_task[i].n && in_task[i].top == sum[most].top && (b == IN_TASK || in_task[i].n > in_task[b].n)) b = i;
            if (b == IN_TASK) break;
            if (j < 90) printf(" %lx<%lx:%lu", in_task[b].fn, in_task[b].from, in_task[b].n);
            in_task[b].n = 0;
        }
        printf("\n");
        for (i = 0; i < IN_TASK; i++) if (in_task[i].top == sum[most].top) in_task[i].n = 0;
    }
    memset(in_task, 0, sizeof in_task);
}
static void where_look(void) {
    unsigned k, i;
    for (k = 0; k < 3; k++) {
        u32 f, l, h;
        if (!where_tls[k] || !(f = where_tls[k][20])) continue;
        l = where_tls[k][21];
        h = (f * 2654435761u ^ l * 2246822519u) >> 22;
        where_all[k]++;
        for (i = 0; i < 24; i++) {
            Where *w = &where[k][(h + i) & 1023];
            if (!w->n) { w->fn = f; w->from = l; }
            if (w->fn == f && w->from == l) { w->n++; break; }
        }
        where_lost[k] += i == 24;
        if (!k) task_where(f, l);
        if (k == 1) {
            const u32 s = *(volatile u32 *)&kh1_gsq_cur_fn;
            if (s) for (h = (f * 2654435761u ^ s * 2246822519u ^ l * 3266489917u) >> 21, i = 0; i < 24; i++) {
                const u32 a = (h + i) & 2047;
                if (!in_step[a].n) { in_step[a].step = s; in_step[a].fn = f; in_step[a].from = l; }
                if (in_step[a].step == s && in_step[a].fn == f && in_step[a].from == l) { in_step[a].n++; break; }
            }
        }
    }
}
/* (KH1_N3DS_EACH, a test: the same, of the pictures that came late alone) */
typedef struct { u32 ring[512][5]; struct { u32 a, b, n; } seen[4][512]; volatile unsigned at; unsigned from; } Late;
static Late *late;
static void late_look(u32 step) {
    u32 *r = late->ring[late->at & 511];
    r[0] = step;
    r[1] = where_tls[1] ? where_tls[1][20] : 0; r[2] = where_tls[1] ? where_tls[1][21] : 0;
    r[3] = where_tls[2] ? where_tls[2][20] : 0; r[4] = where_tls[2] ? where_tls[2][21] : 0;
    late->at++;
}
static void late_add(int t, u32 a, u32 b) {
    unsigned i, h = (a * 2654435761u ^ b * 2246822519u) >> 23;
    for (i = 0; i < 512; i++) {
        unsigned k = (h + i) & 511;
        if (!late->seen[t][k].n) { late->seen[t][k].a = a; late->seen[t][k].b = b; }
        if (late->seen[t][k].a == a && late->seen[t][k].b == b) { late->seen[t][k].n++; return; }
    }
}
void kh1_n3ds_late(bool slow) {
    unsigned to;
    if (!late) return;
    to = late->at;
    if (slow && to - late->from < 500) for (; late->from != to; late->from++) {
        const u32 *r = late->ring[late->from & 511];
        late_add(0, r[0], 0); late_add(1, r[1], r[2]); late_add(2, r[3], r[4]); late_add(3, r[0], r[1]);
    }
    late->from = to;
}
static void late_said(void) {
    unsigned t, i, j;
    for (t = 0; t < 4; t++) {
        printf("kh1-late %u:", t);
        for (j = 0; j < 110; j++) {
            unsigned b = 0;
            for (i = 1; i < 512; i++) if (late->seen[t][i].n > late->seen[t][b].n) b = i;
            if (!late->seen[t][b].n) break;
            printf(" %lx<%lx:%lu", late->seen[t][b].a, late->seen[t][b].b, late->seen[t][b].n);
            late->seen[t][b].n = 0;
        }
        printf("\n");
        memset(late->seen[t], 0, sizeof late->seen[t]);
    }
}
static void where_said(void) {
    if (late) late_said();
    if (where_all[0]) task_where_said();
    unsigned k, i, j;
    for (k = 0; k < 3; k++) {
        if (!where_all[k]) continue;
        printf("kh1-n3ds: where %u: %lu looks, %lu lost:", k, where_all[k], where_lost[k]);
        for (j = 0; j < 160; j++) { /* (50 named half of the game's core in the owner's crowd scene: it is spread over hundreds) */
            unsigned b = 0;
            for (i = 1; i < 1024; i++) if (where[k][i].n > where[k][b].n) b = i;
            if (where[k][b].n < 2) break;
            printf(" %lx<%lx:%lu", where[k][b].fn, where[k][b].from, where[k][b].n);
            where[k][b].n = 0;
        }
        printf("\n");
        memset(where[k], 0, sizeof where[k]);
        where_all[k] = where_lost[k] = 0;
    }
}
static void sampler(void *p) {
    (void)p;
    while (!kh1_n3ds_closing) {
        where_look();
        task_look();
        u32 f = *(volatile u32 *)&kh1_gsq_cur_fn, ph = kh1_n3ds_list;
        if (late) late_look(f);
        phases[kh1_n3ds_phase % 10]++;
        unsigned i;
        for (i = 0; i < 64 && seen[i].fn && (seen[i].fn != f || seen[i].ph != ph); i++) ;
        if (i < 64) { seen[i].fn = f; seen[i].ph = ph; seen[i].n++; }
        svcSleepThread(1700000);
    }
}
static void sampled(void) {
    kh1_perf_said();
    static bool on, asked;
    unsigned i, j, all = 0;
    if (!asked) {
        asked = true;
        on = !getenv("KH1_N3DS_SAMPLE") || strcmp(getenv("KH1_N3DS_SAMPLE"), "0");
        if (on && getenv("KH1_N3DS_EACH")) late = calloc(1, sizeof *late);
        if (on) kh1_n3ds_thread(sampler, NULL, 4096, 0x18, 0);
    }
    if (!on) return;
    for (i = 0; i < 64; i++) all += seen[i].n;
    if (!all) return;
    task_said();
    printf("kh1-n3ds: the graphics side's steps:");
    for (j = 0; j < 14; j++) {
        unsigned b = 0;
        for (i = 1; i < 64; i++) if (seen[i].n > seen[b].n) b = i;
        if (seen[b].n * 200 < all) break;
        printf(" %08lx.%lu %.1f%%", seen[b].fn, seen[b].ph, 100.0 * seen[b].n / all);
        seen[b].n = 0;
    }
    printf("\nkh1-n3ds: of %u looks; the drawing thread: idle %.1f%%, chip %.1f, handing over %.1f, textures %.1f, state %.1f, matrices %.1f, calls %.1f, flushes %.1f\n", all, 100.0 * phases[0] / all, 100.0 * phases[2] / all,
           100.0 * phases[3] / all, 100.0 * phases[4] / all, 100.0 * phases[5] / all, 100.0 * phases[6] / all, 100.0 * phases[7] / all, 100.0 * phases[8] / all);
    memset(phases, 0, sizeof phases);
    for (i = 0; i < 64; i++) seen[i].n = 0;
    for (j = 0; j < 4; j++) { /* the four costliest steps: their functions, of each a hundred */
        static struct { u32 step, n; } sum[48];
        unsigned b = 0, k, t;
        if (!j) for (memset(sum, 0, sizeof sum), i = 0; i < 2048; i++) if (in_step[i].n) {
            for (k = 0; k < 47 && sum[k].n && sum[k].step != in_step[i].step; k++) ;
            sum[k].step = in_step[i].step; sum[k].n += in_step[i].n;
        }
        for (k = 1; k < 48; k++) if (sum[k].n > sum[b].n) b = k;
        if (sum[b].n < 40) break;
        printf("kh1-n3ds: in step %08lx, %lu looks:", sum[b].step, sum[b].n);
        for (t = 0; t < 20; t++) {
            int m = -1;
            for (i = 0; i < 2048; i++) if (in_step[i].n && in_step[i].step == sum[b].step && (m < 0 || in_step[i].n > in_step[m].n)) m = (int)i;
            if (m < 0 || in_step[m].n * 100 < sum[b].n) break;
            printf(" %lx<%lx:%.1f", in_step[m].fn, in_step[m].from, 100.0 * in_step[m].n / sum[b].n);
            in_step[m].n = 0;
        }
        printf("\n");
        sum[b].n = 0;
    }
    memset(in_step, 0, sizeof in_step);
    { /* the 2D overlay's packets since the last line */
        extern u32 kh1_dma_grec_n[5], kh1_pipes_gr_runs, kh1_pipes_gr_prims, kh1_gs_spr_calls;
        static u32 was[7];
        const u32 now[7] = { kh1_dma_grec_n[0], kh1_dma_grec_n[1], kh1_dma_grec_n[2], kh1_pipes_gr_runs, kh1_pipes_gr_prims, kh1_gs_spr_calls, 0 };
        { extern u32 kh1_low_n; static u32 low; if (kh1_low_n != low) printf("kh1-n3ds: the scripts asked %lu times for somebody who is not there\n", low = kh1_low_n); }
        { /* (the distortion models' triangles, and what the PS2 programs beside the usual ones hand over, in all so far) */
            extern u32 kh1_dma_tri_n[2], kh1_vu1_ndr_qw[21];
            { extern u32 kh1_gsmem_run_n[4], kh1_gsmem_cp_n, kh1_gsmem_cp_px; extern unsigned gpu_fades[3], gpu_lasts[2], gpu_eyes[3]; if (gpu_eyes[0]) printf("kh1-n3ds: 3D: %u pictures for two eyes, %u with no room for the second; the slider %.2f\n", gpu_eyes[0], gpu_eyes[1], (double)osGet3DSliderState()); printf("kh1-n3ds: palettes mixed, in all so far: %u; draws by the combiner %u, not %u, textures made for them %u; runs: sprites %lu, copies %lu, textures read %lu, blocks %lu; local copies %lu of %lu pixels; the picture shown last: kept %u times, drawn %u\n", kh1_fade_n, gpu_fades[0], gpu_fades[1], gpu_fades[2],
                (unsigned long)kh1_gsmem_run_n[0], (unsigned long)kh1_gsmem_run_n[1], (unsigned long)kh1_gsmem_run_n[2], (unsigned long)kh1_gsmem_run_n[3], (unsigned long)kh1_gsmem_cp_n, (unsigned long)kh1_gsmem_cp_px, gpu_lasts[0], gpu_lasts[1]); }
            printf("kh1-n3ds: distortion triangles %lu, %lu of them the quick way; qwords by program: P5 %lu P6 %lu P7 %lu P8 %lu P16 %lu P19 %lu P20 %lu\n", (unsigned long)kh1_dma_tri_n[0],
                   (unsigned long)kh1_dma_tri_n[1], (unsigned long)kh1_vu1_ndr_qw[5], (unsigned long)kh1_vu1_ndr_qw[6], (unsigned long)kh1_vu1_ndr_qw[7], (unsigned long)kh1_vu1_ndr_qw[8],
                   (unsigned long)kh1_vu1_ndr_qw[16], (unsigned long)kh1_vu1_ndr_qw[19], (unsigned long)kh1_vu1_ndr_qw[20]);
            extern u32 kh1_vu0rn_b8198_kind[7], kh1_vu0rn_b8198_drawn, kh1_vu0rn_b8198_quick[2];
            printf("kh1-n3ds: effects' shapes, in all so far: calls by kind %lu %lu %lu %lu %lu %lu, parts %lu, drawn %lu; the short way %lu, handed over %lu\n", (unsigned long)kh1_vu0rn_b8198_kind[0], (unsigned long)kh1_vu0rn_b8198_kind[1],
                   (unsigned long)kh1_vu0rn_b8198_kind[2], (unsigned long)kh1_vu0rn_b8198_kind[3], (unsigned long)kh1_vu0rn_b8198_kind[4], (unsigned long)kh1_vu0rn_b8198_kind[5], (unsigned long)kh1_vu0rn_b8198_kind[6],
                   (unsigned long)kh1_vu0rn_b8198_drawn, (unsigned long)kh1_vu0rn_b8198_quick[0], (unsigned long)kh1_vu0rn_b8198_quick[1]);
        }
        printf("kh1-n3ds: the 2D's packets: blocks %lu, qwords %lu, steps %lu, runs %lu, shapes %lu, sprites %lu\n", now[0] - was[0], now[1] - was[1], now[2] - was[2], now[3] - was[3], now[4] - was[4], now[5] - was[5]);
        memcpy(was, now, sizeof was);
    }
    where_said();
}

/* malloc and calloc, in front of newlib's (the link's --wrap): a large block, or a refused one, is a line in the log with the
 * address that asked, so the memory's owners are known (addr2line on out/n3ds/kh1-arm) */
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
static void *noted(void *p, size_t n, void *from) {
    if (!p) { /* the same one refused over and over: its first three, then one line in 256 (the log is on the card, and the card is slow) */
        static struct { void *from; unsigned n; } r[32];
        unsigned i;
        for (i = 0; i < 31 && r[i].from && r[i].from != from; i++) ;
        if (r[i].from != from) { r[i].from = from; r[i].n = 0; }
        if (++r[i].n > 3 && r[i].n % 256) return p;
        if (r[i].n > 3) printf("kh1-n3ds: heap: refused %u times so far for %p\n", r[i].n, from);
    }
    if (!p) { extern volatile int gpu_trim_back; gpu_trim_back++; } /* (of any size: when it gets scarce, it is the small ones that come by the hundred) */
    if (n >= 256 * 1024 || !p) printf("kh1-n3ds: heap: %u KiB %s for %p\n", (unsigned)(n >> 10), p ? "taken" : "REFUSED", from);
    return p;
}
/* The system library's lists of the free linear and video memory have no lock.  The log's line about the memory (report: linearSpaceFree) walked one of them
 * while the drawing thread changed it, and the console stopped at address 0x25: the owner's builds 47 and 49, 2026-12-30 and 31, in play, both crash reports
 * the same (MemPool::GetFreeSpace).  So one at a time: every call from here, from the library's own drawing and from the films (the link's --wrap) */
static RecursiveLock chip_mem = { 1, 0, 0 }; /* (1: open.  Used before main as well) */
#define ONE_AT_A_TIME(type, name, args, given) \
    type __real_##name args; \
    type __wrap_##name args { type r; RecursiveLock_Lock(&chip_mem); r = __real_##name given; RecursiveLock_Unlock(&chip_mem); return r; }
ONE_AT_A_TIME(void *, linearAlloc, (size_t n), (n))
ONE_AT_A_TIME(void *, linearMemAlign, (size_t n, size_t a), (n, a))
ONE_AT_A_TIME(u32, linearSpaceFree, (void), ())
ONE_AT_A_TIME(size_t, linearGetSize, (void *p), (p))
ONE_AT_A_TIME(void *, vramAlloc, (size_t n), (n))
ONE_AT_A_TIME(void *, vramAllocAt, (size_t n, vramAllocPos at), (n, at))
ONE_AT_A_TIME(u32, vramSpaceFree, (void), ())
void __real_linearFree(void *p);
void __wrap_linearFree(void *p) { RecursiveLock_Lock(&chip_mem); __real_linearFree(p); RecursiveLock_Unlock(&chip_mem); }
void __real_vramFree(void *p);
void __wrap_vramFree(void *p) { RecursiveLock_Lock(&chip_mem); __real_vramFree(p); RecursiveLock_Unlock(&chip_mem); }

/* the port's and the game's abort(): newlib's ends the process under the other threads, the end of the log unwritten: an exception
 * screen that names a thread that did nothing (the way to the Gummi Ship, build 38) */
void __wrap_abort(void) {
    printf("kh1-n3ds: abort() called from %p; heap %u KiB in use, %u free in it\n", __builtin_return_address(0), (unsigned)mallinfo().uordblks >> 10, (unsigned)mallinfo().fordblks >> 10);
    stop("The game stopped", " Please keep the log:\n /3ds/kh1/log.txt");
}
/* KH1_N3DS_HEAPLESS=KiB, a test: so much less memory from the start */
static void heap_less(void) {
    int n = getenv("KH1_N3DS_HEAPLESS") ? atoi(getenv("KH1_N3DS_HEAPLESS")) : 0;
    for (; n > 0 && __real_malloc(16 * 1024 - 8); n -= 16) ;
}
/* A block set aside for what the game cannot go on without (a task's stack, a table): what is only kept to save work (gsimage.c's copies, the pictures'
 * texels past their arena) took the heap to its last block, and the next to ask ended the game (console, build 39: the Gummi flight's first picture).
 * A request that finds nothing gets it; while it is gone the kept things are refused, which makes them shrink, until it can be set aside again.
 * (Builds 42 and 43 asked for 512 KiB free in one piece at every copy: after the flight the heap was in smaller pieces, 3 MiB of them, and in
 * Wonderland every small copy was refused for the rest of the session: the owner's log, 29,000 times)
 * Nor 256 KiB in one piece, always: with 1.9 MiB free and none of it that long, all that is kept was given up and refused for 5,000 pictures, 100,000
 * times, until the next area (the emulator with 2.5 MiB less, nine runs in sixteen of builds 54 to 60; the Gummi flight up to a fifth slower).  So when the
 * kept things have shrunk to nothing and it still cannot be had, blocks of 64 KiB do, two at least: what the game cannot go on without is no longer than
 * that.  The long one again as soon as there is room */
#define SPARE_BIT (64u << 10)
static void *spare, *spare_bit[4];
static size_t spare_n;
static unsigned spare_bits, spare_short, spare_look; /* blocks there; refusals one after the other; asks since the long one was last looked for */
static LightLock spare_lock;
static bool spare_on;
static bool spare_set(void) { /* (under the lock) */
    static const u32 size[3] = { 512u << 10, 384u << 10, 256u << 10 };
    unsigned i;
    if (spare) return true;
    if (spare_bits < 2 || ++spare_look >= 1024) { /* (each look is three walks through the free pieces) */
        spare_look = 0;
        for (i = 0; !spare && i < 3; i++) if ((spare = __real_malloc(size[i]))) spare_n = size[i];
        if (spare) {
            if (spare_bits) printf("kh1-n3ds: heap: set aside in one piece again, %u KiB\n", (unsigned)(spare_n >> 10));
            while (spare_bits) free(spare_bit[--spare_bits]);
            spare_short = 0;
            return true;
        }
    }
    if (spare_bits >= 2) return true;
    if (++spare_short < 300) return false; /* (two small copies go at every refusal, there are 256: then there is no more to come) */
    while (spare_bits < 4 && (spare_bit[spare_bits] = __real_malloc(SPARE_BIT))) spare_bits++;
    if (spare_bits < 2) return false;
    spare_short = 0;
    printf("kh1-n3ds: heap: no long piece for the block set aside: %u of 64 KiB instead\n", spare_bits);
    return true;
}
static void spare_start(void) { LightLock_Init(&spare_lock); spare_on = true; spare_set(); }
/* (the block itself is handed over, cut to size.  Until build 60 it was given back and asked for again, and now and then another thread's small request lay
 * in it by then: "gone", for what cannot do without) */
static void *spare_give(size_t n) {
    void *p = NULL, *q;
    size_t had = 0;
    if (!spare_on) return NULL;
    LightLock_Lock(&spare_lock);
    if (spare && n <= spare_n) { p = spare; had = spare_n; spare = NULL; }
    else if (!spare && spare_bits && n <= SPARE_BIT) { p = spare_bit[--spare_bits]; had = SPARE_BIT; }
    if (p && had - n >= 1024 && (q = realloc(p, n ? n : 1))) p = q; /* (shorter: it stays where it is) */
    if (p) printf("kh1-n3ds: heap: the block set aside is opened for %u KiB, %u of 64 KiB left\n", (unsigned)(n >> 10), spare_bits);
    LightLock_Unlock(&spare_lock);
    return p;
}
void *kh1_n3ds_keep_alloc(unsigned long n) {
    bool there;
    LightLock_Lock(&spare_lock);
    there = spare_set();
    LightLock_Unlock(&spare_lock);
    return noted(there ? __real_malloc(n) : NULL, n, __builtin_return_address(0));
}
void *__wrap_malloc(size_t n) {
    void *p = __real_malloc(n);
    if (!p) p = spare_give(n);
    return noted(p, n, __builtin_return_address(0));
}
void *__wrap_calloc(size_t n, size_t m) {
    void *p = __real_calloc(n, m);
    if (!p && (p = spare_give(n * m))) memset(p, 0, n * m);
    return noted(p, n * m, __builtin_return_address(0));
}

/* /3ds/kh1/env.txt: NAME=VALUE lines for the runner's switches (host/null/main.c), for tests */
static void env_file(void) {
    char l[256];
    FILE *f = fopen(KH1_DIR "/env.txt", "r");
    if (!f) return;
    while (fgets(l, sizeof l, f)) {
        char *v = strchr(l, '=');
        l[strcspn(l, "\r\n")] = 0;
        if (!v || strncmp(l, "KH1_", 4)) continue;
        *v++ = 0;
        setenv(l, v, 1);
        printf("kh1-n3ds: env.txt: %s=%s\n", l, v);
        if (!strcmp(l, "KH1_N3DS_FLUSH")) setvbuf(stdout, log_buf, _IOLBF, sizeof log_buf); /* every line on the card at once */
    }
    fclose(f);
}

int main(void) {
    bool is_new = false;
    struct stat st;
    gfxInitDefault();
    consoleInit(GFX_BOTTOM, &con);
    consoleDebugInit(debugDevice_CONSOLE); /* stderr to the lower screen; stdout becomes the log */
    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    for (int i = 0; i < 2; i++) {
        memset(gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL), 0, 400 * 240 * 3);
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    mkdir("sdmc:/3ds", 0777);
    mkdir(KH1_DIR, 0777);
    kh1_n3ds_where_me(0);
    log_open();
    setvbuf(stdout, log_buf, _IOFBF, sizeof log_buf);
    stdout->_write = text_in;
    APT_CheckNew3DS(&is_new);
    { extern bool gpu_no_depth; u8 model = 0; if (R_SUCCEEDED(cfguInit())) { if (R_SUCCEEDED(CFGU_GetSystemModel(&model))) gpu_no_depth = model == CFG_MODEL_2DS || model == CFG_MODEL_N2DSXL; cfguExit(); } }
    osSetSpeedupEnable(true);
    u32 region = osGetMemRegionSize(MEMREGION_APPLICATION);
    printf("kh1-n3ds: " BUILD "\n");
    printf("kh1-n3ds: new %d, layout %u, application region %lu KiB, heap %lu KiB, linear free %lu KiB\n", is_new,
           (unsigned)OS_KernelConfig->app_memtype, region >> 10, envGetHeapSize() >> 10, linearSpaceFree() >> 10);
    if (big_kib) { gpu_tex_budget += (big_kib - 1024) << 10; printf("kh1-n3ds: the 178 MB mode: %u KiB more for the graphics\n", big_kib); }
    kh1_perf_memory();
    if (!is_new) stop("A New 3DS is needed", " This game needs a New 3DS, New 3DS XL\n or New 2DS XL.");
    if (region < 120 * MIB)
        stop("Not enough memory", " Turn the console completely off, then\n open the game straight from the\n HOME Menu.");
    if (stat(KH1_ISO, &st))
        stop("Your disc image is missing", " Copy it to the SD card as\n /3ds/kh1/kh1.iso");
    texts();
    if (!stat(KH1_PAD, &st)) kh1_vita_pad_script = KH1_PAD;
    hidScanInput();
    if ((hidKeysHeld() & (KEY_L | KEY_R)) == (KEY_L | KEY_R) || !remove(KH1_DIR "/tour/start")) { /* the speed test (tour.c): its rooms and its way to a save are on the card */
        static char list[2048];
        FILE *f = fopen(KH1_DIR "/tour/rooms.txt", "r");
        size_t n = f ? fread(list, 1, sizeof list - 1, f) : 0;
        if (f) fclose(f);
        if (n && !stat(KH1_DIR "/tour/pad.txt", &st)) {
            list[strcspn(list, "\r\n")] = 0;
            setenv("KH1_N3DS_TOUR", list, 1);
            setenv("KH1_N3DS_PACED", "1", 1);
            kh1_vita_pad_script = KH1_DIR "/tour/pad.txt";
        }
    }
    shots_load();
    mkdir(KH1_DIR "/mc0", 0777);
    setenv("KH1_HOST_CD", "go", 1);
    setenv("KH1_HOST_SND", "iop", 1);     /* the disc's own sound driver (audio.c) */
    kh1_n3ds_audio_init();
    setenv("KH1_HOST_ISO", KH1_ISO, 1);
    setenv("KH1_HOST_MC", KH1_DIR "/mc0", 1);
    setenv("KH1_HOST_FRAMES", "4000000000", 1);
    setenv("KH1_HOST_QUIET", "1", 1);
    setenv("KH1_HOST_TRACE", "2", 1);     /* the packets walked, */
    setenv("KH1_HOST_VITALIKE", "1", 1);  /* drawn as the Vita's port draws, */
    setenv("KH1_HOST_VU1", "1", 1);       /* the 3D too, */
    setenv("KH1_HOST_NATIVE", "1", 1);    /* its vertices placed by the graphics chip */
    setenv("KH1_HOST_NATVB", "2", 1);     /* shapes kept where the chip reads them (render.c), */
    setenv("KH1_HOST_NATVBIXM", "0", 1);  /* their indices read there too: it is ordinary memory here, */
    setenv("KH1_HOST_NATSYNC", "0", 1);
    setenv("KH1_HOST_NATBJOIN", "1", 1);  /* a character's parts joined ahead, their lists kept beside the map's (natjc, below) */
    setenv("KH1_HOST_NATOBJ", "2", 1);    /* a character's part drawn whole from its bones (natobj.c), but the lit and the skinned ones, */
    setenv("KH1_HOST_NATOBJ12", "0", 1);  /* which gpu.v.pica has no program for */
    setenv("KH1_HOST_NATOBJ13", "2", 0);  /* the skinned ones too (natobj.c no_skp_build) */
    setenv("KH1_HOST_NATVB12", "0", 1);
    setenv("KH1_HOST_NATVB13", "2", 1);  /* a skinned part kept with its bones, 2, 4 or 5 a corner, and bent as it is drawn (gpu.c skinned) */
    setenv("KH1_HOST_NATP23CHIP", "1", 1); /* the chip cuts at the near plane itself: nothing is worked out for the pieces that cross it, */
    setenv("KH1_HOST_NATP0NEAR", "0", 1);  /* the plain ones' either */
    setenv("KH1_HOST_NATJC", "1", 1);     /* the map's joined lists kept from picture to picture (render.c), */
    setenv("KH1_HOST_NATJCMAP", "7", 1);  /* (seven eighths the map's: most characters' parts are drawn whole, NATOBJ) */
    setenv("KH1_HOST_NATJCEXT", "0", 1);  /* whole ones only: they are 16-bit here, the frame's own joins 32 until they are drawn */
    setenv("KH1_HOST_NATJCB", "0", 1);
    setenv("KH1_HOST_NATBJK", "1", 1);
    setenv("KH1_HOST_NATMAP", "0", 1);    /* (it draws from them) */
    setenv("KH1_HOST_SRCTEX", "0", 1);    /* one texture cache, */
    setenv("KH1_HOST_CLUTSRC", "0", 1);   /* palettes copied when sent: the menu font's source is used again for something else */
    setenv("KH1_HOST_TEXREFUSE", "0", 1); /* asked again when it had no room */
    setenv("KH1_HOST_GPUQ", "1", 1);      /* the graphics side of a frame on the third core (threads.c): */
    setenv("KH1_HOST_GSWORKER", "0", 1);  /* the GS packets, the recorder and render.c in one thread, */
    setenv("KH1_HOST_GSQ", "1048576", 1); /* fed through a queue of 1 MiB, */
    setenv("KH1_HOST_NATPOOL", "1048576", 1); /* the 3D's records by reference, 1 MiB */
    setenv("KH1_HOST_NATMATS", "21", 1);  /* as many matrices a draw as the chip's shader holds (gpu.c) */
    setenv("KH1_HOST_WIDE", "400:240", 1);
    env_file();
    spare_start();
    heap_less();
    gpu_log = getenv("KH1_N3DS_TEXLOG");
    { extern int gpu_near; extern unsigned gpu_near_kib; if (getenv("KH1_N3DS_NEAR")) gpu_near = atoi(getenv("KH1_N3DS_NEAR")); if (getenv("KH1_N3DS_NEARKB")) gpu_near_kib = (unsigned)atoi(getenv("KH1_N3DS_NEARKB")); }
    { extern int gpu_trim; extern bool gpu_trim_auto; extern int gpu_chip_as; if (getenv("KH1_N3DS_TRIM")) { gpu_trim = atoi(getenv("KH1_N3DS_TRIM")); gpu_trim_auto = false; } if (getenv("KH1_N3DS_CHIPAS")) gpu_chip_as = atoi(getenv("KH1_N3DS_CHIPAS")); }
    gpu_sums = getenv("KH1_N3DS_SUMS") ? atoi(getenv("KH1_N3DS_SUMS")) : 0;
    { extern int gpu_oldmove; extern unsigned gpu_tex_budget; gpu_oldmove = getenv("KH1_N3DS_OLDMOVE") != NULL; { extern int gpu_body_new, gpu_body_old; gpu_body_new = getenv("KH1_N3DS_BODYNEW") != NULL; gpu_body_old = getenv("KH1_N3DS_BODYOLD") != NULL; } if (getenv("KH1_N3DS_WHOLE")) gpu_whole = atoi(getenv("KH1_N3DS_WHOLE")); if (getenv("KH1_N3DS_FLATROOM")) gpu_flat_room = atoi(getenv("KH1_N3DS_FLATROOM")); { extern int gpu_flat_keep; if (getenv("KH1_N3DS_FLATKEEP")) gpu_flat_keep = atoi(getenv("KH1_N3DS_FLATKEEP")); } if (getenv("KH1_N3DS_TEXBUDGET")) gpu_tex_budget = (unsigned)atoi(getenv("KH1_N3DS_TEXBUDGET")) << 10; }
    { extern int gpu_corners; gpu_corners = getenv("KH1_N3DS_CORNERS") != NULL; }
    { extern int gpu_layers; if (getenv("KH1_N3DS_LAYERS")) gpu_layers = atoi(getenv("KH1_N3DS_LAYERS")); }
    { extern int gpu_text; if (getenv("KH1_N3DS_TEXT")) gpu_text = atoi(getenv("KH1_N3DS_TEXT")); }
    { extern s32 kh1_big_text; if (getenv("KH1_N3DS_BIGTEXT")) kh1_big_text = atoi(getenv("KH1_N3DS_BIGTEXT")); }
    if (getenv("KH1_N3DS_FAKESTOP")) gpu_fake_stop = (unsigned)atoi(getenv("KH1_N3DS_FAKESTOP"));
    if (getenv("KH1_N3DS_LISTKB")) gpu_list_kib = (unsigned)atoi(getenv("KH1_N3DS_LISTKB"));
    if (getenv("KH1_N3DS_LOD")) gpu_lod = (float)atof(getenv("KH1_N3DS_LOD"));
    if (!kh1_n3ds_render_start()) stop("Not enough graphics memory", " Turn the console completely off, then\n open the game straight from the\n HOME Menu.");
    if (!kh1_vita_pad_script || getenv("KH1_N3DS_MOVIES")) kh1_n3ds_movie_init(); /* (the tests' button scripts count on films that end at once) */
    { extern int kh1_snd_follow_hold; if (getenv("KH1_N3DS_FOLLOW")) kh1_snd_follow_hold = atoi(getenv("KH1_N3DS_FOLLOW")); } /* 0: the music's hand-over as the driver has it (snd.c) */
    { extern unsigned long kh1_scene_signal; kh1_scene_signal = getenv("KH1_N3DS_BOSSDEAD") ? strtoul(getenv("KH1_N3DS_BOSSDEAD"), NULL, 10) : 0; }
    unpaced = kh1_vita_pad_script != NULL && !getenv("KH1_N3DS_PACED");
    beat_on = !getenv("KH1_N3DS_BEAT") || atoi(getenv("KH1_N3DS_BEAT"));
    sixty_start();
    if (beat_on) v_ticks = 4481136;
    t_zero = t_start = t_last = svcGetSystemTick();
    fflush(stdout);
    static char *argv[] = {"kh1", NULL};
    { extern volatile int kh1_cmd_tint_ready; kh1_cmd_tint_ready = !getenv("KH1_N3DS_TINT") || atoi(getenv("KH1_N3DS_TINT")); } /* the script's filter by the graphics chip (host/ovr/screentint.c) */
    if (!getenv("KH1_N3DS_TOUR") || getenv("KH1_N3DS_LOWERAT")) kh1_fieldmap_start(); /* (the speed test says there how far it is) */
    kh1_fieldmap_there = kh1_fieldmap_on();
    writer_start();
    kh1_n3ds_thread(watch, NULL, 12 * 1024, 0x18, 0);
    int r = kh1_host_main(1, argv);
    stop(r == 2 ? "This is not a disc image" : "The game could not start", r == 2 ? " /3ds/kh1/kh1.iso cannot be read as one.\n It may be packed (.zip, .7z, .chd) or\n not fully copied.\n\n Needed: an .iso of Kingdom Hearts Final\n Mix for the PS2 (Japan, SLPS-25198)." : " The log says why: /3ds/kh1/log.txt");
}
