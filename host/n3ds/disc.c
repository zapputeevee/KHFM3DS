/* The game's disc reads beside the game (host/null/plat_null.c PlatCdRead, as the Vita's cdasync).  The PS2's drive reads while the game goes on, and the
 * game's loader asks once a frame whether it is done.  Read at once, on the game's core, everything stood still meanwhile: 220 ms for the 1.6 MB the
 * game reads again after every room and every menu, and up to 2.3 s when the card was looking for free room for something else (console, build 31). */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3ds.h"

static LightEvent asked;
static void (*volatile job)(void);
static bool runs, tried;

/* One at a time at the card, and what if one never comes back.  2026-12-31, build 46, an hour in: the owner's console went black between two rooms.  By its log a
 * read of 240 sectors was asked for while the log's own write went to the card; the write ended, the read did not, and nothing more was written, not even
 * that the game stood still.  Why the card did not answer is not known.  So whoever uses it says who they are (kh1_n3ds_card), a watch that needs neither
 * the card nor the log looks four times a second (main.c), and after eight seconds (the slowest answer seen: 2.5) the user that stands still is left where it is:
 * the lock is a new one, and a read is done again by another thread through a file of its own.  Its clock is the watch's looks, which rest when the console does */
enum { TURNS = 4, GIVEN_UP = 0xFFFFFFFFu };
static LightLock image[TURNS] = { 1, 1, 1, 1 }; /* (1: free, what LightLock_Init writes) */
static volatile u32 turn, readers, looks, began, took;
static volatile int holder;
int kh1_n3ds_card_left; /* who was left behind last */
static __thread unsigned mine;
static void (*volatile asked_for)(void);
extern int kh1_cd_image_again(void);

/* when a file was last written, in seconds since 1970 by the console's own clock, 0 when it does not say (stat() tells no times here) */
long long kh1_n3ds_mtime(const char *path) {
    static const char *test; /* KH1_N3DS_NEWEST=03: a test's: the emulator has no dates */
    static int asked, said;
    const char *s = strrchr(path, '/');
    u64 t = 0;
    bool ok;
    if (!asked) { asked = 1; test = getenv("KH1_N3DS_NEWEST"); }
    ok = archive_getmtime(path, &t) == 0;
    if (test && s && s - path > 2) t = 1767225600u + (strncmp(s - 2, test, 2) ? 0 : 86400);
    if (said < 12) { said++; printf("kh1-mc: %s: written %llu%s\n", path, (unsigned long long)t, ok ? "" : " (no date)"); }
    return ok || test ? (long long)t : 0;
}

void kh1_n3ds_card(int who) { /* CARD_...: its turn; 0: done */
    if (!who) {
        if (mine == turn) holder = 0;
        LightLock_Unlock(&image[mine]);
        return;
    }
    for (;;) {
        const u32 t = turn;
        if (!LightLock_TryLock(&image[t])) {
            if (t == turn) { mine = t; took = looks; holder = who; return; }
            LightLock_Unlock(&image[t]);
        } else {
            kh1_n3ds_ends();
            svcSleepThread(200000);
        }
    }
}
void kh1_n3ds_cd_lock(bool take) { kh1_n3ds_card(take ? CARD_GAME : 0); }
u32 kh1_n3ds_cd_reader(void) { return readers; }
/* a read has ended: false, it was given up on and is another's by now */
bool kh1_n3ds_cd_ended(u32 reader) {
    for (;;) {
        const u32 b = began;
        if (reader != readers || b == GIVEN_UP) return false;
        if (__sync_bool_compare_and_swap(&began, b, 0)) return true;
    }
}
/* tests: KH1_N3DS_CDHANG=vblank:times, a read from then on never comes back, so many times; KH1_N3DS_LOGHANG=vblank, a write of the log */
void kh1_n3ds_card_hang(const char *name, unsigned long frame) {
    static unsigned long at[2]; static int left[2] = { -1, -1 };
    const int k = name[9] == 'L';
    if (left[k] < 0) { const char *s = getenv(name); left[k] = 0; if (s) { left[k] = 1; sscanf(s, "%lu:%d", &at[k], &left[k]); } }
    if (left[k] < 1 || frame < at[k]) return;
    left[k]--;
    for (;;) { kh1_n3ds_ends(); svcSleepThread(100000000); }
}

static void thread(void *p) {
    const u32 me = (u32)p;
    if (me) kh1_cd_image_again();
    for (;;) {
        void (*f)(void);
        LightEvent_WaitTimeout(&asked, 100000000);
        kh1_n3ds_ends();
        __dmb();
        if (me != readers) threadExit(0); /* (one that came back after all) */
        if (!(f = job)) continue;
        job = NULL;
        { static int slow = -1; if (slow < 0) slow = getenv("KH1_N3DS_CDSLOW") ? atoi(getenv("KH1_N3DS_CDSLOW")) : 0; if (slow) svcSleepThread(slow * 1000000ll); } /* (a test: each read that much later, as a slow card's) */
        f();
    }
}
/* f on the reader's thread; false: there is none (its caller reads itself).  One at a time: PlatCdRead sees to that.
 * KH1_N3DS_CDSYNC, and a test in step (KH1_N3DS_SMOOTH), read at once: the same moment in every run */
int kh1_n3ds_cd_go(void (*f)(void)) {
    if (!tried) {
        s32 prio = 0x30;
        tried = true;
        if (getenv("KH1_N3DS_CDSYNC") || getenv("KH1_N3DS_SMOOTH")) return 0;
        LightEvent_Init(&asked, RESET_ONESHOT);
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        /* the game's core, before the game: it only starts a read and notes its end, and sleeps in between */
        runs = kh1_n3ds_thread(thread, NULL, 16 * 1024, prio - 1, 0) != NULL;
        printf("kh1-n3ds: the disc's thread: %s\n", runs ? "runs" : "REFUSED");
    }
    if (!runs) return 0;
    asked_for = f;
    began = looks + 1;
    __dmb();
    job = f;
    __dmb();
    LightEvent_Signal(&asked);
    return 1;
}
/* four times a second.  0: all is well, 1: someone was left behind just now, 2: nothing helps, 3: slow.  q: what there is to say */
int kh1_n3ds_card_watch(char *q, size_t n) {
    static const char *const names[] = { "nobody", "the game", "the log", "the map", "the pause", "a save", "a film" };
    const u32 b = began;
    const int h = holder;
    const unsigned held = h ? looks - took : 0, waits = b && b != GIVEN_UP ? looks + 1 - b : 0;
    const unsigned enough = turn ? 16 : 32;
    looks++;
    if (h ? held < enough : waits < enough) {
        if ((h ? held : waits) < 20) return 0;
        snprintf(q, n, "card: %s for %u s", names[h], (h ? held : waits) / 4);
        return 3; /* (slow, no more than that yet) */
    }
    snprintf(q, n, "card: %s for %u s, a read for %u s, left behind %lu + %lu", names[h], held / 4, waits / 4, turn, readers);
    if (h == CARD_SAVE && held < 240) return 3; /* a save looks for room on the card, seconds each time: a minute's patience, and nobody is told to switch off meanwhile */
    if (turn + 1 >= TURNS || h == CARD_SAVE) return 2; /* (a save's step is never done twice) */
    kh1_n3ds_card_left = h;
    if (h && h != CARD_GAME) { holder = 0; __dmb(); turn++; return 1; }
    if (!b || b == GIVEN_UP) return 2; /* (the game's own thread, looking for a file) */
    if (!__sync_bool_compare_and_swap(&began, b, GIVEN_UP)) return 0; /* (it ended this moment) */
    holder = 0;
    readers++;
    __dmb();
    turn++;
    job = asked_for;
    __dmb();
    began = looks + 1;
    if (!kh1_n3ds_thread(thread, (void *)readers, 16 * 1024, 0x2F, 0)) return 2; /* (as the first: just before the game) */
    LightEvent_Signal(&asked);
    return 1;
}
/* the same for the memory card (host/port/mc_dir.c), a thread of its own: the disc is read while a save looks for room */
static LightEvent mc_asked;
static void (*volatile mc_job)(void);
static bool mc_runs, mc_tried;
static void mc_thread(void *p) {
    (void)p;
    for (;;) {
        void (*f)(void);
        LightEvent_WaitTimeout(&mc_asked, 100000000);
        __dmb();
        if ((f = mc_job)) { static int slow = -1; mc_job = NULL; if (slow < 0) slow = getenv("KH1_N3DS_MCSLOW") ? atoi(getenv("KH1_N3DS_MCSLOW")) : 0; if (slow) svcSleepThread(slow * 1000000ll); f(); } /* (what was asked is done before the app ends) */
        kh1_n3ds_ends();
    }
}
int kh1_n3ds_mc_go(void (*f)(void)) {
    if (!mc_tried) {
        s32 prio = 0x30;
        mc_tried = true;
        if (getenv("KH1_N3DS_CDSYNC") || getenv("KH1_N3DS_SMOOTH")) return 0;
        LightEvent_Init(&mc_asked, RESET_ONESHOT);
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        mc_runs = kh1_n3ds_thread(mc_thread, NULL, 24 * 1024, prio - 1, 0) != NULL;
        printf("kh1-n3ds: the memory card's thread: %s\n", mc_runs ? "runs" : "REFUSED");
    }
    if (!mc_runs) return 0;
    mc_job = f;
    __dmb();
    LightEvent_Signal(&mc_asked);
    return 1;
}
void kh1_n3ds_cd_rest(void) { kh1_n3ds_ends(); svcSleepThread(200000); }

void kh1_n3ds_sleep_us(unsigned us) { svcSleepThread((s64)us * 1000); }
