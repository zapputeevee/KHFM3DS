/* platform/pad.h on the 3DS, as host/vita/pad.c on the Vita: the console's buttons written in libpad2's layout, so the game's
 * own reader decodes them unchanged.  By place: A circle (confirms, as on this disc), B cross, X triangle, Y square; L and R
 * are L1 and R1, ZL and ZR L2 and R2; the C-Stick is the free camera (PlatCamStick). */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3ds.h"
/* platform/pad.h's bits (libpad2's), without the game's common.h, whose types clash with libctru's */
enum { P_SELECT = 1, P_START = 8, P_UP = 0x10, P_RIGHT = 0x20, P_DOWN = 0x40, P_LEFT = 0x80, P_L2 = 0x100, P_R2 = 0x200, P_L1 = 0x400,
       P_R1 = 0x800, P_TRIANGLE = 0x1000, P_CIRCLE = 0x2000, P_CROSS = 0x4000, P_SQUARE = 0x8000 };
static const struct { u32 key, bit; } map[] = {
    {KEY_SELECT, P_SELECT}, {KEY_START, P_START}, {KEY_DUP, P_UP}, {KEY_DRIGHT, P_RIGHT}, {KEY_DDOWN, P_DOWN}, {KEY_DLEFT, P_LEFT},
    {KEY_ZL, P_L2}, {KEY_ZR, P_R2}, {KEY_L, P_L1}, {KEY_R, P_R1}, {KEY_X, P_TRIANGLE}, {KEY_A, P_CIRCLE}, {KEY_B, P_CROSS}, {KEY_Y, P_SQUARE}};
static int cam_x, cam_y; /* -127 .. 127 */
/* The lower screen turns the camera too, as Kingdom Hearts 358/2 Days has it (the owner, 2027-01-02): a finger or the stylus moved over the map takes the
 * view along, so far as it goes and not at a speed, 0.7 degrees a dot across (the screen's width: 224) and 0.4 up and down; right and up as the C-Stick.
 * Half of what is still to come goes with each step, or the screen's own unrest of a dot would be seen.  The place a finger comes down at and the last one
 * before it leaves are often far off: a move counts only once the next reading still finds the finger there.  A touch that begins on the map's header or
 * its zoom keeps to them (fieldmap.c), one with SELECT to the report */
#define DRAG_X 0.0122173f
#define DRAG_Y 0.0069813f
static float drag_x, drag_y; /* radians still to turn */
static int drag_n;           /* readings of this touch; -1: not the camera's */
static bool drag_asked;      /* the camera looked since the last reading: in a scene or a menu nothing is saved up for later */
bool kh1_fieldmap_free(int x, int y); /* fieldmap.c: no button of the lower screen is there */
extern float D_002BBDFC;     /* the game's time step */
unsigned long kh1_host_frame(void);
static bool finger(touchPosition *p) { /* KH1_N3DS_DRAGAT=vblank:x:y:x:y:vblanks,.. a test's: from one place to another in so many */
    static const char *s;
    static bool asked_;
    if (!asked_) { asked_ = true; s = getenv("KH1_N3DS_DRAGAT"); }
    if (s) {
        unsigned long v, n;
        const unsigned long f = kh1_host_frame();
        int a, b, c, d;
        if (sscanf(s, "%lu:%d:%d:%d:%d:%lu", &v, &a, &b, &c, &d, &n) == 6 && n && f >= v) {
            if (f < v + n) { p->px = (u16)(a + (c - a) * (long)(f - v) / (long)n); p->py = (u16)(b + (d - b) * (long)(f - v) / (long)n); return true; }
            s = strchr(s, ','); if (s) s++;
        }
        return false;
    }
    if (!(hidKeysHeld() & KEY_TOUCH) || (hidKeysHeld() & KEY_SELECT)) return false;
    hidTouchRead(p);
    return true;
}
static void drag(void) { /* with each reading of the pad */
    static touchPosition was, next;
    touchPosition p;
    if (!drag_asked) drag_x = drag_y = 0;
    drag_asked = false;
    if (!finger(&p)) { drag_n = 0; return; }
    if (drag_n < 0) return;
    if (!drag_n && !kh1_fieldmap_free(p.px, p.py)) { drag_n = -1; return; }
    if (drag_n >= 3) { drag_x += (float)(next.px - was.px) * DRAG_X; drag_y -= (float)(was.py - next.py) * DRAG_Y; }
    if (drag_n < 3) drag_n++;
    was = next; next = p;
}

extern const char *kh1_vita_pad_script;
int kh1_script_PadGetState(int socket);
int kh1_script_PadGetButtonProfile(int socket, void *profile);
int kh1_script_PadRead(int socket, u8 *data);
void kh1_sceneskip_pad(u8 *data);
void kh1_sceneskip_pad_live(u8 *data, int live);
extern int kh1_scene_pause;

static int clamp(int v) { return v < -127 ? -127 : v > 127 ? 127 : v; }
/* 2027-01-01, a player's report (issue 1: Sora walks when the Circle Pad points to a corner): the game takes 60 of 127 off each of the stick's two numbers
 * before it asks how far it is pushed (src/pad/padread.c).  The DualShock's stick reaches nearly to both ends at once in a corner; the Circle Pad goes round in
 * a circle, 0.71 of each there, of which the game was left with 0.62 of a full push.  So the circle is drawn out to the square: the longer of the two gets
 * the whole way from the middle, straight on nothing changes */
static void stick_out(int dx, int dy, u8 *x, u8 *y) {
    const float ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy, m = ax > ay ? ax : ay, k = m > 0.0f ? __builtin_sqrtf(ax * ax + ay * ay) / m * (127.0f / 150.0f) : 0.0f;
    *x = (u8)(128 + clamp((int)(dx * k)));
    *y = (u8)(128 - clamp((int)(dy * k)));
}

int PlatDbcInit(void) { return 0; }
int PlatPadInit(int mode) { (void)mode; return 0; }
int PlatPadCreateSocket(void *param, void *addr) { (void)param; (void)addr; return 0; }
int PlatPadGetState(int socket) { return kh1_vita_pad_script ? kh1_script_PadGetState(socket) : 1; }
int PlatPadGetButtonProfile(int socket, void *profile) {
    u8 *p = profile;
    if (kh1_vita_pad_script) return kh1_script_PadGetButtonProfile(socket, profile);
    p[0] = p[1] = p[2] = p[3] = 0xFF;
    return 4;
}
int PlatVibSetActParam(int socket, int psize, u8 *profile, int dsize, void *data) {
    (void)socket; (void)psize; (void)profile; (void)dsize; (void)data;
    return 0;
}
/* full tilt: 2 degrees a step across, 1.5 up and down (host/vita/pad.c's) */
int kh1_n3ds_tour(u16 *b), kh1_n3ds_tour_cam(void); /* tour.c */
int PlatCamStick(float *yaw, float *pitch) {
    static bool toured;
    if (kh1_n3ds_tour_cam()) cam_x = kh1_n3ds_tour_cam(), cam_y = 0, toured = true;
    else if (toured) cam_x = cam_y = 0, toured = false; /* (under a script nothing else lets the stick go) */
    *yaw = (float)cam_x / 127.0f * 0.034906585f;
    *pitch = (float)cam_y / 127.0f * 0.026179939f;
    drag_asked = true;
    if (drag_x != 0 || drag_y != 0) {
        const float t = D_002BBDFC > 0.01f ? D_002BBDFC : 1; /* (the camera takes this times the step: a way is no speed) */
        const bool last = drag_x * drag_x + drag_y * drag_y < 4e-6f;
        const float x = last ? drag_x : drag_x * 0.5f, y = last ? drag_y : drag_y * 0.5f;
        *yaw += x / t; *pitch += y / t;
        drag_x -= x; drag_y -= y;
        return 1;
    }
    return cam_x || cam_y;
}
/* the player's own buttons, before the game has them: a film the story plays has no pause of its own, so START shows the scene's menu over it (scenemenu.h) and
 * holds it; the dark of a skipped scene ends when its script has, a film's when the film has */
extern volatile int kh1_sm_on, kh1_sm_at, kh1_sm_can, kh1_sm_black;
int kh1_movie_skippable(void), kh1_movie_skip(void), kh1_skip_running(void);
void kh1_movie_hold(int on);
unsigned long kh1_host_frame(void);
/* Kingdom Hearts II's pause from the owner's disc, when it is on the card (scenemenu.h): read as the menu opens, kept for a moment after it is gone */
extern const u8 *volatile kh1_k2;
void kh1_n3ds_sfx(const s16 *p, u32 n);
extern u64 kh1_sm_tick;
static u8 *k2_mem;
static unsigned long k2_gone;
/* Its place while a film is on: the film sets it aside before its own (movie.c), which take the memory to the last megabyte; the 388 KiB were refused then, and
 * the port's own drawing of the pause shown (2026-12-31) */
static u8 *k2_room;
static long k2_room_n;
static bool k2_keep;
void kh1_n3ds_k2_room(bool keep) { /* (the game's thread, as all of this) */
    k2_keep = keep;
    if (keep && !k2_room && !k2_mem) {
        FILE *f;
        kh1_n3ds_card(CARD_PAUSE);
        if ((f = fopen("sdmc:/3ds/kh1/kh2pause.bin", "rb"))) { fseek(f, 0, SEEK_END); k2_room_n = ftell(f); fclose(f); if (k2_room_n > 65536 && k2_room_n < 2 * 1024 * 1024) k2_room = malloc((size_t)k2_room_n); }
        kh1_n3ds_card(0);
    } else if (!keep && k2_room && k2_mem != k2_room) { free(k2_room); k2_room = NULL; }
}
static void k2_free(void) {
    if (k2_mem != k2_room || !k2_keep) { if (k2_mem == k2_room) k2_room = NULL; free(k2_mem); }
    k2_mem = NULL;
}
static void k2_take(void) {
    FILE *f;
    long n;
    kh1_sm_tick = svcGetSystemTick(); /* (what KH2 does so many frames after the button counts from here, not from the file's end) */
    k2_gone = 0;
    if (k2_mem) { kh1_k2 = k2_mem; return; }
    kh1_n3ds_card(CARD_PAUSE); /* (a scene or a film is being read from the card meanwhile: one at a time, disc.c) */
    if (!(f = fopen("sdmc:/3ds/kh1/kh2pause.bin", "rb"))) { kh1_n3ds_card(0); return; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 65536 && n < 2 * 1024 * 1024 && (k2_mem = k2_room && n <= k2_room_n ? k2_room : malloc((size_t)n))) {
        if (fread(k2_mem, 1, (size_t)n, f) != (size_t)n || memcmp(k2_mem, "KH2P", 4) || ((const u32 *)(const void *)k2_mem)[6] < 100) { /* (its first list behind all of its head) */ k2_free(); }
    }
    fclose(f);
    kh1_n3ds_card(0);
    if (!k2_mem) printf("kh1-n3ds: KH2's pause: not to be had\n");
    __dmb();
    kh1_k2 = k2_mem;
}
static void k2_give(unsigned long f) { /* once a frame: two seconds after the last of it */
    if (!k2_mem) return;
    if (kh1_sm_on) { k2_gone = 0; return; }
    if (!k2_gone) k2_gone = f;
    else if (f - k2_gone == 90) kh1_k2 = NULL;
    else if (f - k2_gone > 150) { kh1_n3ds_sfx(NULL, 0); k2_free(); k2_gone = 0; }
}
static bool k2_sound(s32 n) { /* the game's numbers: 6 a menu opens, 1 another line, 2 taken, 3 back, 4 refused */
    static const signed char which[7] = { -1, 1, 2, 3, 4, -1, 0 };
    const u32 *t;
    if (!k2_mem || n < 0 || n > 6 || which[n] < 0) return false;
    t = (const u32 *)(const void *)(k2_mem + ((const u32 *)(const void *)k2_mem)[12]) + which[n] * 2;
    if (!t[1]) return which[n] >= 3; /* (KH2 has none for going back: START closes it in silence) */
    kh1_n3ds_sfx((const s16 *)(const void *)(k2_mem + t[0]), t[1]);
    return true;
}
void func_0011d768(s32 n), func_001edba0(void); /* the game's menu sounds, and what is asked of the sound handed to its driver (once a frame of the game's: not in a pause) */
void kh1_n3ds_menu_sound(s32 n) { if (n == 6) k2_take(); if (!k2_sound(n)) { func_0011d768(n); func_001edba0(); } if (getenv("KH1_N3DS_LIVEPAD")) printf("kh1-n3ds: menu sound %ld at vblank %lu\n", (long)n, kh1_host_frame()); }
int kh1_n3ds_k2(void) { return k2_mem != NULL; }
static void own_pad(u8 *data) {
    static bool film, eat;
    static int was;
    static unsigned long dark_at;
    const int b = (u8)~data[0] | (u8)~data[1] << 8, hit = b & ~was;
    was = b;
    if (!film && (hit & 8) && kh1_movie_skippable()) {
        printf("kh1-n3ds: a film's pause, vblank %lu\n", kh1_host_frame());
        film = true;
        kh1_movie_hold(1);
        kh1_sm_at = 0; kh1_sm_can = 1;
        kh1_n3ds_menu_sound(6);
        kh1_sm_on = 1;
    } else if (film) {
        if (hit & 0x50) { kh1_sm_at ^= 1; kh1_n3ds_menu_sound(1); }
        if (hit & (k2_mem ? 0x2008 : 0x6008)) { /* (cross does nothing in KH2's) */
            const bool skip = (hit & 0x2000) && kh1_sm_at;
            film = false; eat = true;
            kh1_n3ds_menu_sound(hit & 0x2000 ? 2 : 3);
            kh1_sm_on = 0;
            kh1_movie_hold(0);
            printf("kh1-n3ds: a film's pause: %s, vblank %lu\n", skip ? "skip" : "go on", kh1_host_frame());
            if (skip && kh1_movie_skip()) { kh1_sm_black = 3; dark_at = kh1_host_frame(); }
        }
    }
    if (film || eat) { data[0] = data[1] = 0xFF; if (!film && !b) eat = false; }
    if (kh1_sm_black) {
        const unsigned long f = kh1_host_frame();
        if (kh1_sm_black == 1 && kh1_skip_running()) { kh1_sm_black = 2; dark_at = f; }
        else if (kh1_sm_black == 1) { if (!dark_at) dark_at = f; if (f - dark_at > 90) kh1_sm_black = 0; } /* (nothing to skip after all) */
        else if (kh1_sm_black == 2 ? !kh1_skip_running() : !kh1_n3ds_movie_on()) kh1_sm_black = 0;
        else if (f - dark_at > 1200) kh1_sm_black = 0; /* (never a screen that stays dark) */
    } else dark_at = 0;
    k2_give(kh1_host_frame());
    kh1_scene_pause = 0; /* (the Vita's own menu for it: not here) */
    kh1_sceneskip_pad_live(data, 1);
}
bool kh1_title_start(void); /* title.c: a touch of the title's logo */
int PlatPadRead(int socket, u8 *data) {
    circlePosition c, s;
    u32 held, b = 0;
    drag();
    if (kh1_vita_pad_script) {
        u16 tb = 0;
        int r = kh1_script_PadRead(socket, data);
        if (kh1_n3ds_tour(&tb)) {
            data[0] = (u8)~tb;
            data[1] = (u8)(~tb >> 8);
            data[2] = data[3] = data[4] = data[5] = 128;
            r = 6;
        }
        if (r == 6 && kh1_title_start()) data[0] &= (u8)~P_START, data[1] &= (u8)~(P_START >> 8);
        if (r == 6) { if (getenv("KH1_N3DS_LIVEPAD")) own_pad(data); else kh1_sceneskip_pad(data); } /* (LIVEPAD: a test's script as the player's own hand) */
        return r;
    }
    { void kh1_scene_watch(void); kh1_scene_watch(); }
    held = hidKeysHeld(); /* read once a frame (main.c kh1_n3ds_frame) */
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (held & map[i].key) b |= map[i].bit;
    if (kh1_title_start()) b |= P_START;
    hidCircleRead(&c);
    hidCstickRead(&s);
    cam_x = abs(s.dx) > 20 ? clamp(s.dx * 127 / 140) : 0;
    cam_y = abs(s.dy) > 20 ? clamp(-s.dy * 127 / 140) : 0;
    data[0] = (u8)~b;
    data[1] = (u8)(~b >> 8);
    data[2] = data[3] = 128;
    stick_out(c.dx, c.dy, &data[4], &data[5]);
    own_pad(data);
    return 6;
}
