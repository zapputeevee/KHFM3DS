/* The lower screen at the title: its emblem floating and glowing and its prompt fading.  The pictures (title_pics.h) are
 * drawn by tools/n3ds/title/title.swift and packed by pack.py there.
 * The title (dktitle.x func_00f228c8): its logo, state 26, takes any button, so a touch is START there and the prompt shows; its menu, 27, is
 * the buttons', so it does not. */
#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3ds.h"
#include "title_pics.h"

/* the pictures: the program's own, or those of a file on the card (/3ds/kh1/title.bin, made by tools/n3ds/title/pack.py OUT.bin ..), read as the title begins
 * and let go with it */
enum { FILE_MOST = 256 * 1024 };
static struct { int steps, logo_x, logo_y, logo_w, logo_h, ask_x, ask_y, ask_w, ask_h, ask_r, ask_g, ask_b; } tp;
static const u8 *tp_whole, *tp_step[8], *tp_ask;
static u8 *tp_file;
static void pics_let_go(void) { free(tp_file); tp_file = NULL; tp_whole = NULL; }
static void pics(void) {
    FILE *f;
    long n = 0;
    int i;
    if (tp_whole) return;
    kh1_n3ds_card(CARD_MAP);
    if ((f = fopen("sdmc:/3ds/kh1/title.bin", "rb"))) {
        fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
        if (n > 256 && n < FILE_MOST && (tp_file = malloc((size_t)n + 64)) && fread(tp_file, 1, (size_t)n, f) != (size_t)n) { free(tp_file); tp_file = NULL; }
        fclose(f);
    }
    kh1_n3ds_card(0);
    if (tp_file) { /* "KHT1", the sum of all behind it, the 12 numbers, then where each part begins: whole, steps 1 to 7, the prompt */
        const u32 *h = (const u32 *)(const void *)tp_file;
        u32 sum = 0;
        bool ok = !memcmp(tp_file, "KHT1", 4);
        for (long k = 8; k < n; k++) sum = sum * 31 + tp_file[k];
        ok = ok && sum == h[1];
        if (ok) {
            memcpy(&tp, h + 2, sizeof tp);
            ok = tp.steps == 8 && tp.logo_x >= 0 && tp.logo_y >= 0 && tp.logo_w > 0 && tp.logo_h > 0 && tp.logo_x + tp.logo_w <= 320 && tp.logo_y + tp.logo_h <= 240 &&
                 tp.ask_x >= 0 && tp.ask_y >= 0 && tp.ask_w > 0 && tp.ask_h > 0 && tp.ask_x + tp.ask_w <= 320 && tp.ask_y + tp.ask_h <= 240;
            for (i = 0; i < 9; i++) ok = ok && h[14 + i] >= 92 && h[14 + i] < (u32)n;
        }
        if (ok) {
            tp_whole = tp_file + h[14];
            for (i = 1; i < 8; i++) tp_step[i] = tp_file + h[14 + i];
            tp_ask = tp_file + h[22];
            printf("kh1-n3ds: title: the card's own picture\n");
            return;
        }
        printf("kh1-n3ds: title: title.bin on the card is not whole, the program's own picture\n");
        free(tp_file); tp_file = NULL;
    }
    tp.steps = TITLE_STEPS; tp.logo_x = LOGO_X; tp.logo_y = LOGO_Y; tp.logo_w = LOGO_W; tp.logo_h = LOGO_H;
    tp.ask_x = ASK_X; tp.ask_y = ASK_Y; tp.ask_w = ASK_W; tp.ask_h = ASK_H; tp.ask_r = ASK_R; tp.ask_g = ASK_G; tp.ask_b = ASK_B;
    tp_whole = title_whole; tp_ask = title_ask;
    for (i = 1; i < TITLE_STEPS; i++) tp_step[i] = title_step[i];
}

enum { W = 320, H = 240 };
extern unsigned char kh1_memmap[];
extern const char *PlatOvlCurrent(void);
extern unsigned char *D_002E26A0[];

static u16 *whole, *step;     /* the first step, all of it; of the one shown, what differs (0: nothing) */
static u8 *ask;               /* how much of each pixel is the prompt's, 0 .. 15 */
static int step_is = -1, ask_was = -1;
static volatile int touched;  /* vblanks of START left to give */

static bool dim;
static u16 lit(u16 v) { return dim ? (u16)(v >> 1 & 0x7BEF) : v; }
static void unpack(const u8 *p, u8 *o, size_t n) { /* pack.py lz */
    u8 *end = o + n;
    unsigned f = 0, k = 8, l;
    while (o < end) {
        if (k == 8) { f = *p++; k = 0; }
        if (f >> k++ & 1) {
            unsigned v = p[0] << 8 | p[1];
            const u8 *from = o - (v & 4095) - 1;
            p += 2;
            l = (v >> 12) + 3;
            if (l == 18) l += *p++;
            while (l-- && o < end) *o++ = *from++;
        } else *o++ = *p++;
    }
}

void kh1_title_unpack(const u8 *p, u8 *o, size_t n) { unpack(p, o, n); } /* (scenemenu.h) */
int kh1_title_state(void) { /* 0: not the title */
    const char *o = PlatOvlCurrent();
    return o && !strcmp(o, "dktitle.x") ? *(volatile s32 *)(kh1_memmap + 0xF2C708 - 0x6A0000) + 1 : 0;
}
/* the title, from the start of the game or the way back to it until there is a room */
bool kh1_title_now(void) {
    static bool title = true;
    static int rooms = -1; /* KH1_N3DS_ROOMS=1: a test that goes into a room straight from the title, whose program stays the current one */
    if (rooms < 0) rooms = getenv("KH1_N3DS_ROOMS") != NULL;
    if (kh1_title_state() && !(rooms && D_002E26A0[0])) title = true;
    else if (D_002E26A0[0]) title = false;
    return title;
}
/* the buttons the lower screen presses (pad.c): START for a moment after a touch of the logo */
bool kh1_title_start(void) {
    if (!touched) return false;
    touched--;
    return true;
}

/* the picture without its prompt, 320 x 240 in rows: the field map's where a room has no chart (fieldmap.c) */
void kh1_title_into(u16 *pixels) { pics(); unpack(tp_whole, (u8 *)pixels, W * H * 2); if (!whole) pics_let_go(); }

void kh1_title_leave(void) {
    free(whole); free(step); free(ask);
    pics_let_go();
    whole = step = NULL;
    ask = NULL;
    step_is = ask_was = -1;
}

/* 20 times a second, on the writer's thread (fieldmap.c); tap: a new touch.  false: no memory for it */
bool kh1_title_tick(bool tap) {
    const int at = kh1_title_state();
    const bool logo = at == 26 + 1;
    static int was;
    if (at != was && (at == 27 || at == 28 || was == 27)) { extern unsigned long kh1_host_frame(void); printf("kh1-n3ds: title: %s, vblank %lu\n", logo ? "the logo" : at == 28 ? "the menu" : "on its way", kh1_host_frame()); }
    was = at;
    const u32 ms = (u32)osGetTime();
    /* (ease-in-out, there and back: 3.8 s the emblem, 1.9 s the prompt) */
    const float a = 0.5f - 0.5f * cosf((float)(ms % 3800) / 3800.0f * 6.2831853f), b = 0.5f + 0.5f * cosf((float)(ms % 1900) / 1900.0f * 6.2831853f);
    const bool film = kh1_n3ds_movie_on(); /* at half its light, and still: the film has the time */
    const int s = film ? 0 : (int)(a * (tp.steps - 1) + 0.5f), q = logo && !film ? (int)((0.35f + 0.65f * b) * 32.0f + 0.5f) : 0;
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    const bool first = !whole, all = first || film != dim;
    int x, y;
    if (tap && logo) { touched = 6; printf("kh1-n3ds: title: touched\n"); }
    if (!fb) return true;
    if (first) {
        pics();
        whole = malloc(W * H * 2);
        step = malloc(tp.logo_w * tp.logo_h * 2);
        ask = malloc(tp.ask_w * tp.ask_h);
        if (!whole || !step || !ask) { kh1_title_leave(); return false; }
        unpack(tp_whole, (u8 *)whole, W * H * 2);
        unpack(tp_ask, ask, tp.ask_w * tp.ask_h);
    }
    if (s == step_is && q == ask_was && !all) return true;
    if (all) {
        dim = film;
        for (x = 0; x < W; x++) for (y = 0; y < H; y++) fb[x * H + H - 1 - y] = lit(whole[y * W + x]);
    }
    if (s != step_is || all) {
        if (s) unpack(tp_step[s], (u8 *)step, tp.logo_w * tp.logo_h * 2);
        else memset(step, 0, tp.logo_w * tp.logo_h * 2);
        for (x = 0; x < tp.logo_w; x++) for (y = 0; y < tp.logo_h; y++) {
            const u16 v = step[y * tp.logo_w + x];
            fb[(x + tp.logo_x) * H + H - 1 - (y + tp.logo_y)] = lit(v ? v : whole[(y + tp.logo_y) * W + x + tp.logo_x]);
        }
    }
    for (x = 0; x < tp.ask_w; x++) for (y = 0; y < tp.ask_h; y++) { /* the prompt over whatever of the glow is there */
        const int px = x + tp.ask_x, py = y + tp.ask_y, m = ask[y * tp.ask_w + x] * q;
        const bool in = px >= tp.logo_x && px < tp.logo_x + tp.logo_w && py >= tp.logo_y && py < tp.logo_y + tp.logo_h;
        u16 v = in ? step[(py - tp.logo_y) * tp.logo_w + px - tp.logo_x] : 0;
        if (!v) v = whole[py * W + px];
        if (m) {
            int r = (v >> 11) * 255 / 31, g = (v >> 5 & 63) * 255 / 63, c = (v & 31) * 255 / 31;
            r += (tp.ask_r - r) * m / 480; g += (tp.ask_g - g) * m / 480; c += (tp.ask_b - c) * m / 480;
            v = (u16)((r >> 3) << 11 | (g >> 2) << 5 | c >> 3);
        }
        fb[px * H + H - 1 - py] = lit(v);
    }
    step_is = s;
    ask_was = q;
    GSPGPU_FlushDataCache(fb, W * H * 2);
    return true;
}
