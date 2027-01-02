/* The port's draw list on the 3DS's graphics chip (PICA200), with citro3d.
 *
 * A draw arrives as the Vita's GPU renderer takes it (kf3.h: the pipeline, the sampler, the matrices and 32-byte
 * vertices).  The chip has no fragment programs and no palettes, so:
 *
 *   colour    the GS's modulate is texel x colour / 0x80: one combiner stage with its x2 scale
 *   alpha     textures hold alpha with 0x80 as 1.0, so the same stage gives As / 0x80, which blending wants
 *   fog       F is a coordinate into a 256-texel ramp on the second texture unit; the next stage mixes FOGCOL by it
 *   regions   REGION_CLAMP and REGION_REPEAT are cut out as textures of their own, for the chip's own clamp and repeat
 *   matrices  22 fit beside the other constants, so a draw naming more is cut into runs that name at most 22
 *   depth     the GS's: larger is nearer, 24 bits, cleared to 0
 *
 * Approximate, on purpose: a blend whose source alpha is above 1.0, a mask of single colour bits, and colours follow
 * the perspective where the GS goes straight across the screen. */
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "n3ds.h"
#include "gpu.h"
#include "queue.h"
#include "etc1.h"
#include "texmake.h"
#include "gpu_shbin.h" /* tools/n3ds/shader.py */
#include "platform/fade.h"

#ifndef VERT_MAX
#define VERT_MAX 6144u   /* vertices a frame that are copied (cut runs, or a list not in the chip's memory) */
#endif
#define TEX_MAX 512u
#define MATS 21u
#define TARGETS 32u
#define SW 400u           /* the 3D target on this console: the top screen's own size */
#define SH 240u
#define XFER_FLAGS (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
                    GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
                    GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

typedef struct { float x, y, z, s, t, q; u8 rgba[4]; u8 f, mi, pad[2]; } Vert;
_Static_assert(sizeof(Vert) == 32, "KH1GpuVert");

typedef struct { u16 start, size, full, mode; } Axis; /* the texels start .. start + size - 1; mode 1 clamp, 0 repeat */
typedef struct {
    C3D_Tex t;
    unsigned src, gen, used;  /* the source and which of its pictures; the frame that last drew it */
    u32 pal;                  /* an indexed one's palette, as a hash */
    Axis u, v;
    u8 alpha;                 /* the alpha of a texture without one (TEXA's TA0), else 0 */
    u8 flat;                  /* a 2D picture: no smaller copies */
    u8 vram;                  /* moved to the chip's own memory */
    u8 judged;                /* its compressed form is made, or would show */
    u8 named;                 /* in the report being made */
    unsigned made;            /* the frame it was made in */
    unsigned moved;           /* the frame it was moved to where it lies, 0: made there */
    u32 bytes;                /* 0: a free entry */
    float su, sv, ou, ov;
    u8 raw, full;             /* asked for with the PS2's own alphas (glow); it has them: some are over 0x80 */
    float heat, now;          /* its share of the screen, in pixels: followed slowly (below 0: not weighed yet), and of the picture being weighed */
    bool small; /* made at half its size or less, for want of room */
    u32 whole;  /* what it takes whole, */
    unsigned ask; /* and not before this picture */
} Tex;
typedef struct { u16 w, h; u8 fmt; bool texa, known; unsigned gen; const void *px; u32 has[8]; unsigned over; } Src; /* w 0: none; known: has, the palette entries an indexed one names */

GpuStats gpu_stats;
unsigned gpu_list_kib = 1536;
int gpu_tex_drop, gpu_mips = 1, gpu_slow; /* gpu_slow: every texture the long way (a test's compare) */
float gpu_lod = -1.0f;
unsigned gpu_tex_budget = 13u << 20;
int gpu_pack = 1;
int gpu_glow = 1; /* 0: no light over 1, as before (KH1_N3DS_GLOW=0) */
int gpu_text = 1; /* 0: letters where and as the game puts them (KH1_N3DS_TEXT=0) */
int gpu_sharp = 1; /* 0: effects from the smaller copies too (KH1_N3DS_SHARP=0) */

static Src src[GPU_SOURCES];
/* KH1_N3DS_SUMS=1, a test (2026-12-31, junk behind the portraits, a menu's title missing): the texels as they were handed over, asked again as a texture is
 * made of them; and each texture's own words, asked again in turn while it is kept */
int gpu_sums;
static u32 src_sum[GPU_SOURCES], *tex_sum;
static const void **tex_at;
static unsigned sums_n[4]; /* textures made, of changed texels; textures asked again, changed */
static u32 fold(const u32 *p, unsigned bytes) { u32 h = bytes; unsigned i; for (i = 0; i < bytes / 4; i++) h = (h ^ p[i]) * 0x01000193u ^ h >> 13; return h; }
uint32_t gpu_sum(const void *px, unsigned w, unsigned h, unsigned fmt) {
    const unsigned a = (w + 7u) & ~7u;
    return fold(px, a * h * (fmt == GPU_SRC_RGBA8 ? 8 : fmt == GPU_SRC_A1B5G5R5 ? 4 : fmt == GPU_SRC_P8 ? 2 : 1) / 2);
}
void gpu_source_sum(unsigned id, uint32_t sum) { if (id < GPU_SOURCES) src_sum[id] = sum; }
const void *(*gpu_fetch)(unsigned id);
u32 *(*gpu_work)(void);
#define PALS (GPU_PALETTES + KH1_FADE_PALS) /* (the game's, and those it mixes) */
static u32 (*pals)[256], pal_hash[PALS];
static u8 pal_over[PALS]; /* an alpha over 0x80 in it */
static Tex *tex;
static u32 *work;         /* a texture being made, RGBA8: 512 x 512 at most */
/* ---- the graphics library's calls that every draw makes, written straight into the command list when it has nothing else to send.  At each draw it looks
 * through the 192 values of both shaders for changed ones and adds a command at a time, 10 us on the console and 500 draws in a close-up's picture; what
 * the chip is sent is the same, word for word (citro3d's texture.c, buffers.c, uniforms.c, drawElements.c).  Whatever else changed is the library's to
 * send, as before: its own flags say so, and for the shader's values ours (KH1_N3DS_DIRECT=0: all of it is) */
int gpu_direct = 1;
extern u32 __C3D_Context[];
#define LIB_FLAGS __C3D_Context[8] /* bit 0 there is a frame, bit 1 something was drawn, the rest what is to be sent */
#define LIB_BASE __C3D_Context[16] /* the vertices' and indices' places count from here */
#define LIB_UNITS __C3D_Context[68]
static bool values_wait;           /* a shader's value given to the library and not sent yet */
static inline bool lib_quiet(void) { return gpu_direct && !values_wait && (LIB_FLAGS & ~2u) == 1u; }
static inline u32 *words(unsigned n) { u32 *o = gpuCmdBuf + gpuCmdBufOffset; gpuCmdBufOffset += n; return o; }
static void vec(int at, float x, float y, float z, float w) {
    if (lib_quiet()) {
        const float v[4] = { w, z, y, x };
        u32 *o = words(6), f[4];
        memcpy(f, v, 16);
        o[0] = 0x80000000u | (u32)at;
        o[1] = GPUCMD_HEADER(0u, 0xFu, GPUREG_VSH_FLOATUNIFORM_CONFIG);
        o[2] = f[0];
        o[3] = GPUCMD_HEADER(0u, 0xFu, GPUREG_VSH_FLOATUNIFORM_DATA) | 3u << 20;
        o[4] = f[1]; o[5] = f[2];
        o = words(2);
        o[0] = f[3];
        o[1] = 0;
        return;
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, at, x, y, z, w);
    values_wait = true;
}
static void tex_bind(int unit, C3D_Tex *t) {
    if (!unit && lib_quiet() && !(t->param & 0x70000000u) && (LIB_UNITS & 1) && !(LIB_UNITS & 0x10000)) {
        u32 *o = words(10);
        o[0] = t->border;
        o[1] = 0x800F0081u | 4u << 20;
        o[2] = t->dim; o[3] = t->param; o[4] = t->lodParam;
        o[5] = osConvertVirtToPhys(t->data) >> 3;
        o[6] = t->fmt; o[7] = 0x000F008Eu;
        o[8] = LIB_UNITS; o[9] = 0x000B0080u;
        return;
    }
    C3D_TexBind(unit, t);
}
static int again = -1; /* (below: the picture's draws once more, for the chip's time alone) */
enum { A_ALL, A_CORNER, A_TINY, A_THREE, A_WAYS };
static void elements(int n, const void *idx) {
    if (again == A_THREE) n = 3;
    if (lib_quiet() && (LIB_FLAGS & 2)) {
        static const u32 as[30] = { 0x300, 0x0002025E, 1, 0x000F025F, 0, 0x000F0227, 0, 0x000F0228, 0, 0x000F022A, 0x100, 0x00020229, 0x100, 0x00020253,
                                    0, 0x00010245, 1, 0x000F022F, 1, 0x00010245, 0, 0x00020229, 0, 0x00020253, 1, 0x000F0231, 0, 0x0008025E, 0, 0x0008025E };
        u32 *o = words(30);
        memcpy(o, as, sizeof as);
        o[4] = (osConvertVirtToPhys(idx) - LIB_BASE) | 0x80000000u; /* (16-bit ones) */
        o[6] = (u32)n;
        return;
    }
    C3D_DrawElements(GPU_TRIANGLES, n, C3D_UNSIGNED_SHORT, idx);
    values_wait = false;
}
static void arrays(int first, int n) { if (again == A_THREE) n = 3; C3D_DrawArrays(GPU_TRIANGLES, first, n); values_wait = false; }
static void strip(int n, const void *idx) { C3D_DrawElements(GPU_TRIANGLE_STRIP, n, C3D_UNSIGNED_SHORT, idx); values_wait = false; }
/* where the corners lie: one place, or two side by side (the library's own note of it kept, so that what it sends later is right) */
static void corners(const void *a, unsigned stride, unsigned parts, u32 order, const void *b, unsigned stride2, unsigned parts2, u32 order2) {
    const bool quiet = lib_quiet();
    C3D_BufInfo *i = quiet ? (C3D_BufInfo *)(void *)&__C3D_Context[16] : C3D_GetBufInfo();
    const int had = i->bufCount;
    BufInfo_Init(i);
    BufInfo_Add(i, a, (ptrdiff_t)stride, (int)parts, order);
    if (b) BufInfo_Add(i, b, (ptrdiff_t)stride2, (int)parts2, order2);
    if (quiet) {
        const unsigned two = had > 1 || b, n = two ? 6 : 3;
        const u32 *s = &i->buffers[0].offset;
        u32 *o = words(two ? 8 : 4), k;
        o[0] = s[0];
        o[1] = 0x800F0203u | (n - 1) << 20;
        for (k = 1; k < n; k++) o[k + 1] = s[k];
        if (two) o[7] = 0;
    }
}
#define C3D_FVUnifSet(shader, at, x, y, z, w) vec(at, x, y, z, w)
#define C3D_TexBind(unit, t) tex_bind(unit, t)
#define C3D_DrawElements(kind, n, type, idx) elements(n, idx)
#define C3D_DrawArrays(kind, first, n) arrays(first, n)

/* ---- a picture for each eye (2027-01-01).  Every 3D draw of the game has a clip z of 1 and the distance as its w, and what it places itself (sparks) has 1 over the
 * distance as its z.  So the shader's row for x, (1, 0, -E C, E), moves a thing by E (1 - C / distance): nothing at the distance C, E at the horizon, with no
 * instruction more.  C and E follow the scene (eye_fit).  The left eye's is sent, where it was is kept, and the right eye's list is a copy of it with the signs turned (queue.c).  The menus and
 * whatever asks for no depth stay on the screen */
static bool eyes;            /* this picture is two */
static bool short_now;
static float eye_far, eye_at = 400.0f, eye_fixed;
float gpu_eye_look[3];
static int eye_deep = -1;    /* what the shader's row is now: 1 by depth, 0 flat, -1 as aim left it */
static u32 *eye_word[4096];
static unsigned eye_n;
unsigned gpu_eyes[3];        /* pictures for two eyes, of them with no room for the second; draws moved */
bool gpu_no_depth;           /* a 2DS: its screen shows one picture, whatever the slider's place in memory says (main.c) */
static void eye_row(int deep) {
    u32 *o;
    union { float f; u32 u; } w, z;
    if (deep && eye_n == 4096) deep = 0;
    if (eye_deep == deep) return;
    eye_deep = deep;
    w.f = deep ? -eye_far : 0;
    z.f = deep ? eye_far * eye_at : 0;
    C3D_FVUnifDirty[GPU_VERTEX_SHADER][VSH_FVEC_sx] = false; /* (the library's own would come after it) */
    o = words(8);
    o[0] = 0x80000000u | (u32)VSH_FVEC_sx;
    o[1] = GPUCMD_HEADER(0u, 0xFu, GPUREG_VSH_FLOATUNIFORM_CONFIG);
    o[2] = w.u;
    o[3] = GPUCMD_HEADER(0u, 0xFu, GPUREG_VSH_FLOATUNIFORM_DATA) | 3u << 20;
    o[4] = z.u; o[5] = 0; o[6] = 0x3F800000u; o[7] = 0;
    if (deep) { eye_word[eye_n++] = o + 2; gpu_eyes[2]++; }
}

static unsigned ntex, tex_bytes, vram_bytes, gens;
static C3D_Tex moved[2][8];  /* the copies left behind in main memory, until the chip has read them */
static unsigned nmoved[2];
static DVLB_s *dvlb;
static void form(bool mesh);
enum { SHORT_NONE, SHORT_V, SHORT_C, SHORT_S, SHORT_M, SHORT_L, SHORT_T, SHORTS };
static shaderProgram_s short_prog[SHORTS]; /* fastv, fastc, fasts, fastm, fastl, fastt.v.pica */
static shaderProgram_s prog, mesh_prog, map_prog, lit_prog; /* gpu.v.pica; mesh.v.pica; map.v.pica */
static C3D_RenderTarget *screen;
/* a target's texture; w x h as the game has it, pw x ph as drawn here */
static struct { C3D_RenderTarget *rt; C3D_Tex t; unsigned w, h, pw, ph, used, wait, fails; bool flat, screen; } off[TARGETS]; /* used: the picture that last drew or showed it; wait: no try for its room before that one */
/* The picture shown last, once the next one is drawn over it: the game lays it over the new one, turned a little and see-through (src/gfx/sceneeff.c
 * func_00102da8: the blur after a boss's last blow, dreams, the finale), or holds it still.  Left out until 2027-01-01 (a player: "no blur after beating a boss"):
 * the one place there is had the new picture in it by then.  As long as it is asked for, the chip copies each finished picture to main memory before it begins
 * the next (its own had no half megabyte to spare in a fight): the first picture that asks finds none yet.  KH1_N3DS_LAST=0, a test: left out, as before */
static int last_on = -1;
static C3D_Tex shown_tex;
static bool last_there;
static unsigned last_want, last_made, last_wait; /* the picture that asked for it last; the one it is of; no try for its room before this one */
unsigned gpu_lasts[2]; /* copies made, draws of them */
static bool target_room; /* one found none: the longest unused of the others goes before the next picture (target_give) */
static int main_tgt = -1;
/* (trim, below) */
int gpu_trim = 14000; /* in pictures of so many triangles and more (the chip has done with fewer in time); KH1_N3DS_TRIM=n, a test; 0 never */
volatile int gpu_trim_back; /* how often the game was refused a block lately: then trim's memory goes back (main.c) */
static unsigned trim_leave, trim_again, trim_since;
unsigned gpu_trim_gone;
unsigned gpu_trim_n[8]; /* pictures, pieces, triangles looked at, outside, turned away, between the pixels, no room, us */
static unsigned trim_out, trim_was;
static bool trim_now, zoomed;
/* When it is worth it (2027-01-02).  From 14,000 triangles on it cost the drawing's thread 8 to 12 ms a picture, and at the beach more pictures came late for
 * that than without.  The owner's console has the chip done with 20,000 triangles in 14 ms and with 30,000 in 21 in the mean (2,273 lines of its logs), with
 * a picture's 33 to do it in.  So the chip's own time is asked: what it took for how many lately, and by that what this picture would take whole.
 * KH1_N3DS_TRIM=n as before, from n triangles on; KH1_N3DS_CHIPAS=n, a test: as if the chip took n ns a triangle (the emulator's takes none) */
bool gpu_trim_auto = true;
int gpu_chip_as;
static struct { float ms, tris; } chip_lately[2]; /* of pictures for one eye, for two */
float gpu_chip_would;  /* ms, this picture whole (the log's) */
enum { TRIM_ON_MS = 24, TRIM_OFF_MS = 20, TRIM_LEAST = 12000 };
static bool trim_wanted(bool two, unsigned tris, unsigned whole) {
    static bool on;
    const float ms = gpu_chip_as ? (float)tris * (float)gpu_chip_as * 1e-6f + 2.3f : C3D_GetDrawingTime();
    if (tris > 4000 && ms > 0 && ms < 120) { /* (the time is of a picture or two before: in the mean it comes to the same) */
        const float k = chip_lately[two].tris > 0 ? 0.1f : 1;
        chip_lately[two].ms += (ms - chip_lately[two].ms) * k;
        chip_lately[two].tris += ((float)tris - chip_lately[two].tris) * k;
    }
    gpu_chip_would = chip_lately[two].tris > 0 ? chip_lately[two].ms * (float)whole / chip_lately[two].tris : 0;
    on = whole >= (two ? TRIM_LEAST / 2 : TRIM_LEAST) && gpu_chip_would > (on ? TRIM_OFF_MS : TRIM_ON_MS);
    return on;
}
static bool near_unwanted; /* a target found no room in the chip's memory: the corners there give way (near_turn) */
static void *near_there_;  /* (near_mem, below) */
static bool near_makes_room; /* textures are being put out for them: none goes in */
static int gpu_trim_wrong; /* KH1_N3DS_TRIMWRONG=1, a test: the other side left out, which must show */
static unsigned trim_idle;
unsigned gpu_trim_why[8][2]; /* pieces not looked at and their triangles: small, a joined list too young, so many a picture, several matrices, no room, another target; 6: checked, 7: dropped wrongly (KH1_N3DS_TRIMCHECK) */
static int trim_check;
static u32 tp_made;
unsigned gpu_trim_kind[2][4]; /* the land (and whatever hangs on one matrix), the bodies: pieces, triangles, left out, us */
int gpu_trim_bodies = 1; /* KH1_N3DS_TRIMBODIES=0, a test: bodies drawn whole */
static unsigned tp_kept_on;
static void trim_give(void);
static bool trim_there(void); /* its memory is taken */
static int over_tgt = -1;
static C3D_Tex ramp;
static Vert *vbuf[2], *vb;
static const Vert *ring;
static size_t ring_n;
static Vert *spare, *spare_at, *spare_end; /* the rest of the frame's own vertex memory: cut runs go there first */
static const void *bound;
static unsigned vn, frame;
static unsigned cur_tgt;
static bool aimed;        /* a target has begun in this frame */
static Kf3Draw last;
static bool last_ok, last_tex;
static u8 glow, last_glow; /* the draw is multiplied out by the combiner (lights): 1, 2 with a texture of the PS2's own alphas */
static const uint16_t *ready_idx; /* a kept draw's corners by number, for ready */
static const float *ready_mats; static unsigned ready_mlo; /* and its matrices, the scroll among them */
#define MATS_HELD 21
static bool sent_ok[MATS_HELD];

void *gpu_alloc(size_t bytes) { return linearAlloc(bytes); }

/* ---- textures ---- */

static const u8 morton[64] = {
    0, 1, 4, 5, 16, 17, 20, 21, 2, 3, 6, 7, 18, 19, 22, 23, 8, 9, 12, 13, 24, 25, 28, 29, 10, 11, 14, 15, 26, 27, 30, 31,
    32, 33, 36, 37, 48, 49, 52, 53, 34, 35, 38, 39, 50, 51, 54, 55, 40, 41, 44, 45, 56, 57, 60, 61, 42, 43, 46, 47, 58, 59, 62, 63 };

/* rows top first, w and h multiples of 8, into the chip's 8 x 8 tiles */
static void encode(const u32 *in, unsigned w, unsigned h, GPU_TEXCOLOR fmt, void *out) {
    unsigned x, y, i;
    for (y = 0; y < h; y += 8)
        for (x = 0; x < w; x += 8) {
            unsigned tile = (y * w + x * 8);
            for (i = 0; i < 64; i++) {
                u32 c = in[(y + i / 8) * w + x + i % 8], r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255, a = c >> 24;
                unsigned at = tile + morton[i];
                if (fmt == GPU_RGBA8) ((u32 *)out)[at] = r << 24 | g << 16 | b << 8 | a;
                else if (fmt == GPU_RGB565) ((u16 *)out)[at] = (u16)(r >> 3 << 11 | g >> 2 << 5 | b >> 3);
                else ((u16 *)out)[at] = (u16)(r >> 3 << 11 | g >> 3 << 6 | b >> 3 << 1 | a >> 7); /* GPU_RGBA5551 */
            }
        }
}

/* half the size, each texel the mean of four; colour weighed by alpha so clear texels do not darken edges */
static u32 over[1025]; /* 2^32 / a, rounded up: s * over[a] >> 32 is s / a for every s <= 256 * a (the processor has no division) */
static inline u32 div_by(u32 s, u32 a) { return (u32)((u64)s * over[a] >> 32); }
static u32 mean(const u32 c[4]) {
    u32 a = 0, s[3] = { 0, 0, 0 };
    unsigned k;
    if (c[0] == c[1] && c[0] == c[2] && c[0] == c[3]) return c[0]; /* (what the rest gives) */
    if ((c[0] & c[1] & c[2] & c[3]) >> 24 == 255) { /* all solid, the usual: the same answer without the divisions */
        u32 rb = 0, g = 0;
        for (k = 0; k < 4; k++) { rb += c[k] & 0xFF00FF; g += c[k] >> 8 & 255; }
        rb += 0x20002;
        return (rb >> 2 & 0xFF00FF) | (g + 2) >> 2 << 8 | 0xFF000000u;
    }
    for (k = 0; k < 4; k++) {
        u32 m = (c[k] >> 24) + 1;
        a += m;
        s[0] += (c[k] & 255) * m; s[1] += (c[k] >> 8 & 255) * m; s[2] += (c[k] >> 16 & 255) * m;
    }
    return div_by(s[0] + a / 2, a) | div_by(s[1] + a / 2, a) << 8 | div_by(s[2] + a / 2, a) << 16 | ((a - 2) / 4) << 24;
}
static void halve(u32 *px, unsigned w, unsigned h) {
    unsigned x, y;
    for (y = 0; y < h / 2; y++)
        for (x = 0; x < w / 2; x++) {
            u32 c[4] = { px[2 * y * w + 2 * x], px[2 * y * w + 2 * x + 1], px[(2 * y + 1) * w + 2 * x], px[(2 * y + 1) * w + 2 * x + 1] };
            px[y * (w / 2) + x] = mean(c);
        }
}

static unsigned pow2(unsigned n) {
    unsigned p = 8;
    while (p < n) p *= 2;
    return p;
}

static Axis axis(unsigned n, unsigned shade, unsigned addr, unsigned lo, unsigned hi) {
    Axis a = { 0, (u16)n, (u16)n, (u16)addr };
    if (shade == 1 && hi >= lo && hi < n) { a.start = (u16)lo; a.size = (u16)(hi - lo + 1); a.mode = 1; }
    if (shade == 2 && !(lo & (lo + 1)) && lo + hi < n) { a.start = (u16)hi; a.size = (u16)(lo + 1); a.mode = 0; }
    return a;
}

/* (KH1_N3DS_SUMS=1, a test: what was done with the chip's main memory, to say who had the place of a texture that is not what it was made as) */
static struct { const u8 *at; u32 bytes; unsigned frame; char what; u16 who; } *ev_;
static unsigned ev_n;
static void ev(char what, const void *at, u32 bytes, const Tex *t) {
    if (!gpu_sums || (!ev_ && !(ev_ = calloc(2048, sizeof *ev_)))) return;
    ev_[ev_n & 2047].at = at; ev_[ev_n & 2047].bytes = bytes; ev_[ev_n & 2047].frame = frame; ev_[ev_n & 2047].what = what; ev_[ev_n++ & 2047].who = t ? (u16)(t - tex) : 0xFFFF;
}
static void ev_of(const u8 *at, u32 bytes, unsigned since) {
    unsigned i, n = 0;
    for (i = ev_n > 2048 ? ev_n - 2048 : 0; i < ev_n; i++) { const u8 *a = ev_[i & 2047].at; if ((int)(ev_[i & 2047].frame - since) >= -2 && a < at + bytes + 65536 && at < a + ev_[i & 2047].bytes + 65536 && n++ < 70) printf("kh1-sums:     since: picture %u: %c, texture %d, %p, %lu bytes\n", ev_[i & 2047].frame, ev_[i & 2047].what, (s16)ev_[i & 2047].who, a, ev_[i & 2047].bytes); }
    n = 0;
    for (i = ev_n > 2048 ? ev_n - 2048 : 0; i < ev_n; i++) { const u8 *a = ev_[i & 2047].at; if (a < at + bytes && at < a + ev_[i & 2047].bytes && n++ < 40) printf("kh1-sums:     picture %u: %c, texture %d, %p, %lu bytes\n", ev_[i & 2047].frame, ev_[i & 2047].what, (s16)ev_[i & 2047].who, a, ev_[i & 2047].bytes); }
}
static u32 *bit_sum; /* of each texture's first 4 KiB: 32 parts of 128 bytes, the sum and the first word */
static u32 *part_sum; /* of each texture's first 64 pieces of 4 KiB */
static void drop(Tex *t) {
    if (!t->bytes) return;
    ev(t->vram ? 'v' : 'D', t->t.data, t->bytes, t); /* let go */
    C3D_TexDelete(&t->t);
    *(t->vram ? &vram_bytes : &tex_bytes) -= t->bytes;
    t->bytes = 0;
}

/* the chip may still draw the picture before this one (queue.c): what that one used stays, unless it is waited for */
static bool chip_free(void);
/* 2026-12-31 (junk in place of Alice's face in the Queen's court, behind the portraits, a menu's title gone; each now and then, for as long as the texture was
 * kept): a texture is moved by the chip, in its turn among the draws (move, below), up to two pictures after it was asked for.  One moved out to main memory
 * is by then the longest unused of all, so with little room it was let go in the very same picture, another was made in its place, and the copy landed on
 * that one.  So: none is let go before its copy is made */
static bool may_go(const Tex *t) {
    extern int gpu_oldmove;
    if (!gpu_oldmove && t->moved && frame - t->moved < 2 && (t->moved == frame || !queue_free())) return false;
    return frame - t->used >= 2 || (t->used != frame && queue_free());
}
int gpu_oldmove; /* KH1_N3DS_OLDMOVE=1, a test: let go all the same, as before */
static unsigned moved_kept; /* (gpu_sums: how often that would have been) */
/* the longest unused goes, never one this frame draws */
static bool evict(bool vram) {
    Tex *o = NULL;
    unsigned i;
    for (i = 0; i < ntex; i++)
        if (tex[i].bytes && tex[i].vram == vram && tex[i].used != frame && (!o || (int)(tex[i].used - o->used) < 0)) {
            if (tex[i].moved && tex[i].moved == frame) { moved_kept++; if (!gpu_oldmove) continue; } /* (its copy is still to come) */
            o = &tex[i];
        }
    if (!o || (!may_go(o) && !chip_free())) return false;
    drop(o);
    return true;
}
/* Room for a new texture (2027-01-01).  With a room's pictures a little more than fit (Oogie's Manor), the longest unused was one of the picture before: it
 * went, this picture made it anew, in full and not yet compressed (four times the size), and that pushed out the next.  7 ms a picture, 30 at worst, and the
 * command menu, drawn last, had no boxes.  So what the last two pictures drew with stays: a new one of the scene's is made smaller instead, which ends the
 * round; the compressing then frees the room, and it is made whole (texture_, below).  The display's own may push out one of the scene's */
static int keep_used = -1; /* on since 2027-01-02 (the manor, three runs each: pictures more than two vblanks late 31 before, 13 with it, the slowest 263 ms and 145; five other fights the
                            * same, no texture other than it was made); KH1_N3DS_KEEPUSED=0, a test: the longest unused goes, as before */
static bool old_goes(unsigned age, bool scene) {
    Tex *o = NULL;
    unsigned i;
    for (i = 0; i < ntex; i++)
        if (tex[i].bytes && !tex[i].vram && tex[i].used != frame && frame - tex[i].used >= age && !(scene && tex[i].flat) && (!o || (int)(tex[i].used - o->used) < 0) &&
            !(tex[i].moved && tex[i].moved == frame && !gpu_oldmove)) o = &tex[i];
    if (!o || (!may_go(o) && !chip_free())) return false;
    drop(o);
    return true;
}
static bool make_room(bool flat) {
    if (keep_used < 0) { const char *e = getenv("KH1_N3DS_KEEPUSED"); keep_used = !e || atoi(e); }
    if (!keep_used) return evict(false);
    return old_goes(3, false) || (flat && (old_goes(1, true) || evict(false)));
}

/* Which textures lie in the chip's own memory (VRAM): it reads them there in a fraction of the time (chiptest on the console: a picture of 20.6 ms is
 * one of 15.4 with most of them there), and it holds a third of a room's.  So the ones that cover the most of the screen: in a Halloween Town
 * picture 8 of 59 cover 87 % of it, two of 512 x 256 more than half.  (Before 2026-12-29 they went as they were made and never one over 256 KiB:
 * those two stayed in the slow memory for good, with 1.6 MiB of the fast one empty.)
 * Every 8th picture each draw's area is guessed from a few of its triangles (warm), and a texture's share of the screen follows that slowly.  What a
 * place in there is worth: that share x its bytes a texel / its size.  The best one outside goes in, copied by the chip before it draws; with no room
 * for it, ones worth less than half as much come out to main memory first (their place is free two pictures later, when the chip is done with it).
 * One there that nothing has drawn for 60 pictures leaves (that memory is the targets' first: kept full of old textures, the last scene of
 * the Dive found no room for its pictures) */
static Tex *drawn;       /* the texture of the draw being made ready, NULL none */
static Tex *fade_with;   /* its other texture, where a wall fades from one palette to another (faded, below), NULL none */
static unsigned fade_by; /* and that one's share, 0 to 255 */
static bool weigh;       /* this picture's draws are weighed */
static unsigned settled; /* no more moves before this picture */
static unsigned flat_missed; /* the picture that last had one of the display's textures small or missing (flat_again, below) */
int gpu_whole = 1; /* KH1_N3DS_WHOLE=0, a test: the scene's stay small, as before */
unsigned gpu_whole_n;
static unsigned whole_at;
static unsigned drawn_n, dark_at; /* how many textures this picture has drawn with; the last picture with next to none: a room was being loaded, or a film was on */
/* too little room, and just arrived.  Only then: later on in a room what is out of sight for a moment (the camera turns) was let go and made again, 30 at once */
static bool tight(void) { return flat_missed && frame - flat_missed < 30 && dark_at && frame - dark_at < 90; }
/* A room has just come in (2027-01-01).  The chip's memory was full of the room before's pictures for its first two seconds: they stayed for 60 pictures, and the
 * new ones had to be 30 old to go in.  On the console the chip took 32 ms for 22,600 triangles then, with a third of the screen from the fast memory, and 26 to 16
 * with the same view later (the cliff, Clayton's fight): so what nothing has drawn since the loading screen leaves at once, and the new ones go in as soon as
 * they are made and weighed.
 * OFF (2027-01-01) but for KH1_N3DS_ARRIVE=1, a test: with it a texture now and then held something else than it was made as (KH1_N3DS_SUMS=1: in three of four
 * runs of Oogie's Manor, in none of two without it; an object of the Bizarre Room came out black once, a command menu had no boxes), and why is not found yet */
enum { ARRIVE = 90, ARRIVE_KIB = 768 };
static int arrive_on = -1;
static unsigned arrived_out, arrived_in, arrived_kib;
static bool arriving(void) {
    if (arrive_on < 0) arrive_on = getenv("KH1_N3DS_ARRIVE") ? atoi(getenv("KH1_N3DS_ARRIVE")) : 0;
    return arrive_on && dark_at && frame != dark_at && frame - dark_at < ARRIVE;
}
static float worth(const Tex *t) {
    const float b = t->t.fmt == GPU_RGBA8 ? 4 : t->t.fmt == GPU_ETC1A4 || t->t.fmt == GPU_A8 ? 1 : 2;
    return t->heat * b / (float)t->bytes;
}
static void warm(Tex *t, const Kf3Draw *d, const float *mats, unsigned mlo, const Vert *v, const uint16_t *idx) {
    const unsigned n = d->nv / 3, k = n < 10 ? n : 10;
    float sum = 0;
    unsigned i, j;
    for (i = 0; i < k; i++) {
        const unsigned at = (n * i / k) * 3;
        float x[3], y[3], x0 = 400, x1 = 0, y0 = 240, y1 = 0, a, box;
        for (j = 0; j < 3; j++) {
            const Vert *q = v + (idx ? idx[at + j] : at + j);
            if (d->nmat) {
                const float *m = mats + ((q->mi & 63) - mlo) * 16;
                float w = m[12] * q->x + m[13] * q->y + m[14] * q->z + m[15];
                if (w < 1e-4f) w = 1e-4f; /* (behind the eye: far off, on its side) */
                w = 1 / w;
                x[j] = ((m[0] * q->x + m[1] * q->y + m[2] * q->z + m[3]) * w + 1) * 200;
                y[j] = ((m[4] * q->x + m[5] * q->y + m[6] * q->z + m[7]) * w + 1) * 120;
            } else { x[j] = q->x * 0.625f; y[j] = q->y * (240.0f / 448); }
            if (x[j] < x0) x0 = x[j];
            if (x[j] > x1) x1 = x[j];
            if (y[j] < y0) y0 = y[j];
            if (y[j] > y1) y1 = y[j];
        }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > 400) x1 = 400;
        if (y1 > 240) y1 = 240;
        if (x1 <= x0 || y1 <= y0) continue;
        a = ((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) / 2;
        if (a < 0) a = -a;
        box = (x1 - x0) * (y1 - y0);
        sum += a < box ? a : box;
    }
    if (k) t->now += sum * (float)n / (float)k;
    if (fade_with && t == drawn) fade_with->now = t->now; /* (the chip reads both) */
}
/* (KH1_N3DS_MOVECHECK=1, a test: each texture moved, compared with what it was two pictures later; =2 none is moved) */
static int movecheck = -1;
static struct { Tex *t; void *at, *from; unsigned frame, bytes; u32 sum, first, before, head; bool in; } mc_[32];
static unsigned mc_n;
static u32 mc_sum(const u32 *p, unsigned bytes) { u32 h = bytes; unsigned i; for (i = 0; i < bytes / 4; i++) h = (h ^ p[i]) * 0x01000193u ^ h >> 13; return h; }
static void mc_look(void) {
    unsigned i, k = 0;
    for (i = 0; i < mc_n; i++) {
        if (frame - mc_[i].frame < 3) { mc_[k++] = mc_[i]; continue; }
        if (mc_[i].t->bytes == mc_[i].bytes && mc_[i].t->t.data == mc_[i].at) {
            u32 h;
            GSPGPU_InvalidateDataCache(mc_[i].at, mc_[i].bytes);
            h = mc_sum(mc_[i].at, mc_[i].bytes);
            if (h != mc_[i].sum) { /* never arrived, or written over since; and how far it is right */
                const u32 *p = mc_[i].at;
                unsigned same = 0, w;
                for (w = 0; w < mc_[i].bytes / 4 && mc_sum(p, (w + 1) * 4) == 0; w++) same++;
                printf("kh1-move: the place %p from %p: %s; its first word before the copy %08lx, now %08lx, should be %08lx; level 0 %s\n", mc_[i].at, mc_[i].from, h == mc_[i].before ? "AS BEFORE THE COPY" : "something else", mc_[i].head, p[0], mc_[i].first,
                       p[0] == mc_[i].head ? "as before" : "changed");
            }
            printf("kh1-move: picture %u: texture %d (%u x %u, %u bytes, form %d, %d smaller) %s: %s; first words %08lx was %08lx\n", mc_[i].frame, (int)(mc_[i].t - tex), mc_[i].t->t.width, mc_[i].t->t.height, mc_[i].bytes, mc_[i].t->t.fmt, mc_[i].t->t.maxLevel,
                   mc_[i].in ? "in" : "out", h == mc_[i].sum ? "the same" : "DIFFERENT", ((u32 *)mc_[i].at)[0], mc_[i].first);
        }
    }
    mc_n = k;
}
/* A raw copy of a texture with its smaller sizes.  The emulator (Azahar) does one that is a whole number of its rows of tiles with its own graphics card, and
 * takes the place copied to for one with smaller sizes of its own: 10,752 bytes of a 32 x 128 became 14,112, and what lay behind it was written over (found
 * 2027-01-01, KH1_N3DS_SUMS=3).  In two parts, the last of 16 bytes, neither is a whole row, and it copies them as the console does: byte for byte.
 * Only there: the console gets the one copy it always got */
static int in_parts = -1; /* KH1_N3DS_COPYWHOLE=1, a test: as before there too */
static void raw_copy(const void *from, void *to, u32 bytes) {
    if (in_parts < 0) { s64 v = 0; in_parts = !getenv("KH1_N3DS_COPYWHOLE") && R_SUCCEEDED(svcGetSystemInfo(&v, 0x20000, 0)) && v > 0; printf("kh1-n3ds: textures are copied %s (%ld)\n", in_parts ? "in two parts: an emulator" : "whole", (long)v); } /* (1 Citra, 2 Azahar, 0 a console) */
    if (in_parts && bytes > 32) {
        C3D_SyncTextureCopy((u32 *)from, 0, (u32 *)to, 0, bytes - 16, GX_TRANSFER_RAW_COPY(1));
        C3D_SyncTextureCopy((u32 *)(void *)((u8 *)(uintptr_t)from + bytes - 16), 0, (u32 *)(void *)((u8 *)to + bytes - 16), 0, 16, GX_TRANSFER_RAW_COPY(1));
    } else C3D_SyncTextureCopy((u32 *)from, 0, (u32 *)to, 0, bytes, GX_TRANSFER_RAW_COPY(1));
}
/* (KH1_N3DS_SUMS=3, a test: each copy out of the fast memory once more, to a place of its own with a pattern behind it: how far does it reach) */
enum { REACH = 48 << 10 };
static struct { u32 *at; u32 bytes, sum; unsigned frame; u16 w, h, form, lv; } reach_[4];
static unsigned reach_n[3];
static void reach_ask(const C3D_Tex *t, u32 bytes) {
    unsigned i, k;
    for (i = 0; i < 4 && reach_[i].at; i++) ;
    if (i == 4 || !(reach_[i].at = linearAlloc(bytes + REACH))) return;
    for (k = 0; k < (bytes + REACH) / 4; k++) reach_[i].at[k] = 0xA5C3A5C3u;
    GSPGPU_FlushDataCache(reach_[i].at, bytes + REACH);
    raw_copy(t->data, reach_[i].at, bytes);
    reach_[i].bytes = bytes; reach_[i].frame = frame; reach_[i].w = t->width; reach_[i].h = t->height; reach_[i].form = (u16)t->fmt; reach_[i].lv = t->maxLevel;
}
static void reach_look(void) {
    unsigned i, k, n, last;
    for (i = 0; i < 4; i++) if (reach_[i].at && frame - reach_[i].frame >= 3) {
        const u32 *p = reach_[i].at + reach_[i].bytes / 4;
        GSPGPU_InvalidateDataCache(reach_[i].at, reach_[i].bytes + REACH);
        for (k = n = last = 0; k < REACH / 4; k++) if (p[k] != 0xA5C3A5C3u) { n++; last = k + 1; }
        for (k = 0; k < reach_[i].bytes / 4 && reach_[i].at[k] == 0xA5C3A5C3u; k++) ;
        reach_n[0]++; reach_n[1] += n != 0; reach_n[2] += k == reach_[i].bytes / 4;
        if (n ? reach_n[1] < 40 : reach_n[0] < 120) printf("kh1-reach: picture %u: %u x %u, form %u, %u smaller: %lu bytes asked, %lu written\n", frame, reach_[i].w, reach_[i].h, reach_[i].form, reach_[i].lv, reach_[i].bytes, reach_[i].bytes + last * 4);
        linearFree(reach_[i].at); reach_[i].at = NULL;
    }
    if (frame % 200 == 0) printf("kh1-reach: picture %u: %u copies looked at, %u reached too far, %u never came\n", frame, reach_n[0], reach_n[1], reach_n[2]);
}
static bool move(Tex *t, bool in) { /* (the old copy goes when the chip has read it: moved) */
    C3D_Tex v;
    unsigned *n = &nmoved[frame & 1];
    if (movecheck < 0) movecheck = getenv("KH1_N3DS_MOVECHECK") ? atoi(getenv("KH1_N3DS_MOVECHECK")) : 0;
    if (movecheck == 2) return false;
    if (*n >= 8 || !C3D_TexInitWithParams(&v, NULL, (C3D_TexInitParams){ t->t.width, t->t.height, t->t.maxLevel, t->t.fmt, GPU_TEX_2D, in })) return false;
    if (!in) GSPGPU_InvalidateDataCache(v.data, t->bytes); /* (what the processor still held of that place would be written over the copy later) */
    { u32 before = 0, head = 0;
    if (movecheck == 1) { before = mc_sum(v.data, t->bytes); head = *(u32 *)v.data; }
    if (!in && gpu_sums == 3) reach_ask(&t->t, t->bytes);
    raw_copy(t->t.data, v.data, t->bytes);
    if (movecheck == 1 && mc_n < 32) { mc_[mc_n].before = before; mc_[mc_n].head = head; mc_[mc_n].from = t->t.data; } }
    t->moved = frame;
    v.param = t->t.param;
    v.border = t->t.border;
    v.lodParam = t->t.lodParam;
    if (movecheck == 1 && mc_n < 32) {
        GSPGPU_InvalidateDataCache(t->t.data, t->bytes);
        mc_[mc_n].t = t; mc_[mc_n].at = v.data; mc_[mc_n].frame = frame; mc_[mc_n].bytes = t->bytes; mc_[mc_n].in = in; mc_[mc_n].first = *(u32 *)t->t.data; mc_[mc_n++].sum = mc_sum(t->t.data, t->bytes);
    }
    ev(in ? 'I' : 'V', t->t.data, t->bytes, t); ev(in ? 'w' : 'O', v.data, t->bytes, t); /* read from; written to by the chip */
    moved[frame & 1][(*n)++] = t->t;
    t->t = v;
    t->vram = in;
    gpu_stats.moves++;
    *(in ? &tex_bytes : &vram_bytes) -= t->bytes;
    *(in ? &vram_bytes : &tex_bytes) += t->bytes;
    return true;
}
/* (the one being put into the compressed form: gpu_pack_some, below) */
static struct { Tex *of; void *from; unsigned made, at, blocks; C3D_Tex to; } job;
static void sums_look(void) { /* eight a picture; one moved or packed since is another place, and is let be */
    static unsigned at;
    unsigned k;
    if (!tex_sum || !tex_at) return;
    for (k = 0; k < 8 && ntex; k++) {
        Tex *t = &tex[at++ % ntex];
        const unsigned i = (unsigned)(t - tex);
        if (!t->bytes || t->vram || t->t.data != tex_at[i] || !tex_sum[i] || (t->moved && frame - t->moved < 4)) continue;
        sums_n[2]++;
        GSPGPU_InvalidateDataCache(t->t.data, t->bytes);
        if (fold(t->t.data, t->bytes) != tex_sum[i]) {
            unsigned j;
            if (sums_n[3]++ < 60) printf("kh1-sums: picture %u: texture %u (source %u, %u x %u, form %d, made in %u, last drawn in %u) at %p, %lu bytes, is not what it was made as\n", frame, i, t->src, t->t.width, t->t.height, (int)t->t.fmt, t->made, t->used, t->t.data, t->bytes);
            if (sums_n[3] < 20) {
                printf("kh1-sums:   4 KiB pieces that changed:");
                if (part_sum) for (j = 0; j < 64 && j * 4096 < t->bytes; j++) { const u32 *p = (const u32 *)(const void *)((const u8 *)t->t.data + j * 4096); if (fold(p, t->bytes - j * 4096 < 4096 ? t->bytes - j * 4096 : 4096) != part_sum[i * 64 + j]) printf(" %u (%08lx %08lx %08lx)", j, p[0], p[1], p[512 < (t->bytes - j * 4096) / 4 ? 512 : 0]); }
                if (bit_sum) { printf("; of the first 4 KiB, by 128 bytes, was<now:"); for (j = 0; j < 32 && j * 128 < t->bytes; j++) { const u32 *p = (const u32 *)(const void *)((const u8 *)t->t.data + j * 128); if (fold(p, 128) != bit_sum[i * 64 + j * 2]) printf(" %u(%08lx<%08lx)", j, bit_sum[i * 64 + j * 2 + 1], p[0]); } printf("; the page ends at part %u", (unsigned)((4096 - ((u32)t->t.data & 4095)) / 128)); }
                printf("; moved %u, judged %d, the job's %p of texture %d\n", t->moved, t->judged, job.of ? job.to.data : NULL, job.of ? (int)(job.of - tex) : -1);
                ev_of(t->t.data, t->bytes, t->made);
            }
            for (j = 0; j < ntex; j++) if (j != i && tex[j].bytes && (u8 *)tex[j].t.data < (u8 *)t->t.data + t->bytes && (u8 *)t->t.data < (u8 *)tex[j].t.data + tex[j].bytes) printf("kh1-sums:   texture %u (source %u, made in %u) lies over it: %p, %lu bytes\n", j, tex[j].src, tex[j].made, tex[j].t.data, tex[j].bytes);
            tex_sum[i] = 0;
        }
    }
    if (frame % 600 == 0) printf("kh1-sums: picture %u: %u textures made of known texels, %u of changed ones; %u asked again, %u changed; %u times one just moved was not let go\n", frame, sums_n[0], sums_n[1], sums_n[2], sums_n[3], moved_kept);
}
static void settle(void) {
    if (gpu_sums) sums_look();
    if (gpu_sums == 3) reach_look();
    if (drawn_n <= 8) dark_at = frame;
    drawn_n = 0;
    unsigned i, k, out;
    C3D_Tex *left = moved[frame & 1]; /* (what the picture before the last left: the chip has read it) */
    for (i = 0; i < nmoved[frame & 1]; i++) { ev('F', left[i].data, left[i].size, NULL); C3D_TexDelete(&left[i]); }
    nmoved[frame & 1] = 0;
    if (movecheck == 1) mc_look();
    if (weigh) for (i = 0; i < ntex; i++) if (tex[i].bytes) { /* (the picture before was weighed) */
        tex[i].heat = tex[i].heat < 0 ? tex[i].now : tex[i].heat * 0.7f + tex[i].now * 0.3f;
        tex[i].now = 0;
    }
    if (weigh) {
        float all = 1, fast = 0;
        for (i = 0; i < ntex; i++) if (tex[i].bytes && tex[i].heat > 0) { all += tex[i].heat; if (tex[i].vram) fast += tex[i].heat; }
        gpu_stats.fast = (unsigned)(fast * 100 / all);
    }
    const bool fresh = arriving();
    { /* (the log's: how soon the new room's are in there) */
        const unsigned at = frame - dark_at;
        if (dark_at && (at == 1 || at == 24 || at == 48 || at == 96 || at == 192)) {
            if (at == 1) arrived_out = arrived_in = arrived_kib = 0;
            else printf("kh1-n3ds: %u pictures after the dark: %u%% of the screen from the fast memory; %u of the room before's let go at once, %u went in early (%u KiB)\n", at, gpu_stats.fast, arrived_out, arrived_in, arrived_kib);
        }
    }
    weigh = (frame & (fresh ? 3 : 7)) == 0;
    for (i = 0; i < ntex; i++) if (tex[i].bytes && tex[i].vram) {
        const bool old = fresh && frame - dark_at > 4 && (int)(tex[i].used - dark_at) <= 0; /* (not drawn since the dark) */
        if ((old || frame - tex[i].used > (tight() ? 4u : 60u)) && may_go(&tex[i])) { arrived_out += old; drop(&tex[i]); }
    }
    /* (just arrived, and too little room: the room before's pictures leave the chip's memory at once, and the new ones do not wait to go in.  They lay there for 60
     * pictures with 3 MiB, while the display went without its words: First District, 2026-12-31) */
    if ((!tight() && (int)(frame - settled) < 0) || near_makes_room) return;
    unsigned kib = 0;
    for (k = 0; k < (tight() || fresh ? 6u : 2u) && kib < ARRIVE_KIB; k++) {
        Tex *in = NULL;
        for (i = 0; i < ntex; i++) {
            Tex *t = &tex[i];
            if (t->bytes && !t->vram && t->judged && frame - t->used <= 2 && frame - t->made >= (tight() || fresh ? 3u : 30u) && t->heat > 100 && t->bytes <= 1u << 20 && (!in || worth(t) > worth(in))) in = t;
        }
        if (!in) return;
        if (move(in, true)) { kib += in->bytes >> 10; if (fresh) { arrived_in++; arrived_kib += in->bytes >> 10; } continue; }
        for (out = 0; out < in->bytes; ) {
            Tex *o = NULL;
            for (i = 0; i < ntex; i++) if (tex[i].bytes && tex[i].vram && (!o || worth(&tex[i]) < worth(o))) o = &tex[i];
            if (!o || worth(o) * 2 > worth(in)) break;
            out += o->bytes;
            if (!move(o, false)) { if (!may_go(o)) break; drop(o); } /* (no room outside: made again when it is asked for) */
        }
        settled = frame + (out || fresh ? 3 : 30); /* (its place is there then; nothing worth less: another time) */
        return;
    }
}

/* Pictures with a soft alpha into the chip's compressed form, a quarter of the room, where nothing of it shows: the sea of Destiny Islands is
 * two pictures of 512 x 256 with 15 steps each, 20 MiB as RGBA8 with their smaller copies, and each step pushed another out and was made
 * again.  They are made as before; the drawing thread, when it has nothing else to do, then goes over one a few blocks at a time and
 * puts the small one in its place between two pictures.  Some blocks are made first and read back as the chip will: below 40 dB in
 * colour or 36 in alpha it stays as it is, and its palette and size are noted.  About half of every world's pass */
static u32 poor[128];
static unsigned npoor;
static bool same_job(void) { return job.of->bytes && job.of->t.data == job.from && job.of->made == job.made && !job.of->judged; }
static bool pack_some(unsigned us, bool open);
bool gpu_pack_some(unsigned us, bool open) { /* (nothing to do, the usual: no clock read) */
    unsigned i, t0;
    bool more;
    if (!gpu_pack || !tex) return false;
    if (job.of ? open && job.at == job.blocks : 0) return false;
    for (i = 0; i < ntex && !job.of; i++) if (tex[i].bytes && !tex[i].judged && !tex[i].vram) break;
    if (!job.of && i == ntex) return false;
    t0 = kh1_n3ds_us();
    more = pack_some(us, open);
    gpu_stats.pack_us += kh1_n3ds_us() - t0;
    gpu_stats.pack_calls++;
    return more;
}
static bool pack_some(unsigned us, bool open) {
    const unsigned t0 = kh1_n3ds_us();
    unsigned i;
    if (job.of && !same_job()) { ev('X', job.to.data, job.to.size, NULL); C3D_TexDelete(&job.to); job.of = NULL; } /* (it went, or was made anew) */
    if (!job.of) {
        Tex *o = NULL;
        u32 key, colour = 0, alpha = 0, looked = 0, b[4];
        for (i = 0; i < ntex; i++) /* the largest, of those the latest */
            if (tex[i].bytes && !tex[i].judged && !tex[i].vram && (!o || tex[i].bytes > o->bytes || (tex[i].bytes == o->bytes && (int)(tex[i].made - o->made) > 0))) o = &tex[i];
        if (!o) return false;
        key = o->pal ^ (u32)o->t.width << 12 ^ o->t.height ^ (u32)o->u.start << 22 ^ (u32)o->v.start << 3;
        for (i = 0; i < 128; i++) if (poor[i] == key) { o->judged = 1; return true; }
        job.blocks = o->bytes / 64;
        for (i = 0; i < o->t.width * o->t.height / 16u; i += job.blocks > 4096 ? 29 : 13, looked++) {
            const u32 *p = (const u32 *)o->t.data + i * 16;
            etc1a4_blocks(p, 1, b);
            etc1a4_error(p, b, &colour, &alpha);
        }
        if (colour / 48 > looked * 6 || alpha / 16 > looked * 16) { /* 255 squared over 10 ^ 4.0 and 3.6 */
            poor[npoor++ % 128] = key;
            o->judged = 1;
            gpu_stats.poor++;
            return true;
        }
        if (!C3D_TexInitMipmap(&job.to, o->t.width, o->t.height, GPU_ETC1A4)) return false; /* (no room this time) */
        ev('P', job.to.data, (u32)C3D_TexCalcTotalSize(job.to.size, job.to.maxLevel), o);
        job.of = o;
        job.from = o->t.data;
        job.made = o->made;
        job.at = 0;
    }
    while (job.at < job.blocks) {
        const unsigned n = job.blocks - job.at < 32 ? job.blocks - job.at : 32;
        if (kh1_n3ds_us() - t0 >= us) return true;
        etc1a4_blocks((const u32 *)job.from + job.at * 16, n, (u32 *)job.to.data + job.at * 4); /* (the smaller sizes follow, each in its order: the same places, by quarters) */
        job.at += n;
    }
    if (open || nmoved[frame & 1] >= 8) return false; /* (the picture being listed has its address) */
    C3D_TexFlush(&job.to);
    job.to.param = job.of->t.param;
    job.to.border = job.of->t.border;
    job.to.lodParam = job.of->t.lodParam;
    ev('Q', job.to.data, (u32)C3D_TexCalcTotalSize(job.to.size, job.to.maxLevel), job.of);
    moved[frame & 1][nmoved[frame & 1]++] = job.of->t;
    tex_bytes -= job.of->bytes;
    job.of->t = job.to;
    job.of->bytes = (u32)C3D_TexCalcTotalSize(job.to.size, job.to.maxLevel);
    tex_bytes += job.of->bytes;
    job.of->judged = 1;
    job.of = NULL;
    gpu_stats.packed++;
    return true;
}

/* The display's own room.  With the room's textures up to the last KiB (the Lotus Forest, the Queen's court, the First District) the command menu's boxes, its
 * title and Sora's face, made last in a picture, got none: made at half their size (the title a smear), or, 64 rows and fewer, not at all (the owner's log,
 * 2026-12-30: 430 such draws at one arrival).  So a piece is set aside for the flat ones, and set aside again when there is room */
enum { FLAT_ROOM = 256 << 10 };
static void *flat_room;
unsigned gpu_flat_small, gpu_flat_opened, gpu_flat_again;
int gpu_flat_room = 1; /* KH1_N3DS_FLATROOM=0, a test: none, as before */
static bool flat_open(bool flat, unsigned w, unsigned h) {
    if (!flat || !flat_room || w * h > 256 * 128) return false;
    ev('r', flat_room, FLAT_ROOM, NULL);
    linearFree(flat_room);
    flat_room = NULL;
    gpu_flat_opened++;
    return true;
}
static void flat_again(void) {
    /* While the display goes without, whatever has not been drawn for a tenth of a second makes way at once; else what has not been for a third, one at a time */
    const bool now = tight();
    const unsigned rest = now ? 3 : 20;
    unsigned i, k;
    if (flat_room || !gpu_flat_room || (!now && frame % 4)) return;
    for (k = now ? 6 : 1; ; k--) {
        Tex *o = NULL;
        if ((flat_room = linearAlloc(FLAT_ROOM))) { ev('R', flat_room, FLAT_ROOM, NULL); break; }
        if (!k) return;
        for (i = 0; i < ntex; i++) if (tex[i].bytes && !tex[i].vram && frame - tex[i].used >= rest && may_go(&tex[i]) && (!o || (int)(tex[i].used - o->used) < 0)) o = &tex[i];
        if (!o) return;
        drop(o);
    }
    if (now) printf("kh1-n3ds: picture %u: the display has its room again, %u pictures after; %lu KiB free\n", frame, frame - flat_missed, (unsigned long)(linearSpaceFree() >> 10));
}

/* A room's first picture makes all its textures at once, not yet compressed, and the display, drawn last, found 18 KiB: half a second without the command menu and
 * the faces (Traverse Town, come to from another world; 2027-01-02).  So in a room's first three seconds the scene leaves it this much: one of the scene's that
 * would take it is made smaller, as where there is no room at all, and made whole later on.  The smallest are always made */
int gpu_flat_keep = 1536; /* KiB (768 left the faces out still, 2,560 made 37 of the scene's small for long); KH1_N3DS_FLATKEEP, a test: 0 as before */
unsigned gpu_flat_kept;
static bool leaves_room(bool flat, unsigned w, unsigned h, GPU_TEXCOLOR fmt) {
    const u32 bytes = w * h * (fmt == GPU_RGBA8 ? 4u : 2u) * 4 / 3;
    if (flat || !gpu_flat_keep || !dark_at || frame - dark_at >= 90 || bytes <= (22u << 10) || linearSpaceFree() >= bytes + ((u32)gpu_flat_keep << 10)) return true;
    gpu_flat_kept++;
    return false;
}

unsigned gpu_small_now(bool flat) { unsigned i, n = 0; for (i = 0; i < ntex; i++) n += tex[i].bytes && tex[i].small && !tex[i].flat == !flat && frame - tex[i].used < 4; return n; } /* (the log's) */

/* between frames: textures of pictures that were replaced, then the longest unused past the budget */
static void tidy(void) {
    unsigned i;
    flat_again();
    for (i = 0; i < ntex; i++)
        if (tex[i].bytes && tex[i].gen != src[tex[i].src].gen && may_go(&tex[i])) drop(&tex[i]);
    while (tex_bytes > gpu_tex_budget && make_room(false)) ;
    while (ntex && !tex[ntex - 1].bytes) ntex--;
}

static u32 scale_alpha(u32 c, u32 alpha) { /* 0x80 as 1.0 */
    u32 a = alpha ? alpha : c >> 24;
    a = a >= 128 ? 255 : (a * 255 + 64) / 128;
    return (c & 0xFFFFFF) | a << 24;
}

/* the part of a large 2D picture that a draw shows, in steps of 64 texels, as a clamped region (the title's 512 x 512
 * pictures are mostly empty) */
static Axis part(Axis a, float lo, float hi) {
    int n = a.full, x0 = (int)(lo * (float)n) - 1, x1 = (int)(hi * (float)n) + 1;
    if (a.size != a.full || lo < -0.01f || hi > 1.01f) return a;
    x0 = x0 < 0 ? 0 : x0 / 64 * 64;
    x1 = x1 > n ? n : (x1 + 63) / 64 * 64;
    if (x1 > n) x1 = n;
    if (x1 - x0 < 64 || pow2((unsigned)(x1 - x0)) >= (unsigned)n) return a;
    return (Axis){ (u16)x0, (u16)(x1 - x0), (u16)n, 1 };
}

static bool workspace(void) {
    if (gpu_work) work = gpu_work();
    else if (!work) work = malloc(512 * 512 * 4);
    return work != NULL;
}

static Tex *texture_(const Kf3Draw *d, int pal, const Vert *in);
static volatile u8 lost[GPU_SOURCES];
static bool letter_small(const Kf3Draw *d, const Vert *in);
/* A wall that fades from one palette to another (platform/fade.h): its texture in the one and in the other, which stay, and by how much the combiner is to
 * mix them, instead of a texture made for this picture alone.  Both palettes must have been named before (one that is another every picture would be two made
 * for one).  KH1_N3DS_FADE=0, a test: made every time, as before */
static int fade_on = -1;
unsigned gpu_fades[3]; /* draws of a mixed palette: by the combiner; its palettes new, or no room; textures made for them */
static Tex *faded(const Kf3Draw *d, int pal, const Vert *in) {
    const KH1Fade *f;
    Tex *two[2];
    unsigned k, hash, at[2], by;
    if (fade_on < 0) fade_on = getenv("KH1_N3DS_FADE") ? atoi(getenv("KH1_N3DS_FADE")) : 1;
    if (!fade_on || pal < 0 || (unsigned)pal >= GPU_PALETTES || d->tex < 0 || (unsigned)d->tex >= GPU_SOURCES || src[d->tex].fmt != GPU_SRC_P8) return NULL;
    f = &kh1_fades[pal_hash[pal] % KH1_FADES];
    if (f->hash != pal_hash[pal]) return NULL;
    at[0] = f->a; at[1] = f->b; by = f->by;
    __sync_synchronize();
    if (f->hash != pal_hash[pal] || at[0] >= KH1_FADE_PALS || at[1] >= KH1_FADE_PALS || by > 128) return NULL;
    for (k = 0; k < 2; k++) {
        const KH1FadePal *p = &kh1_fade_pals[at[k]];
        hash = p->hash;
        if (!hash || p->seen < 2) { gpu_fades[1]++; return NULL; }
        if (pal_hash[GPU_PALETTES + at[k]] != hash) {
            gpu_palette(GPU_PALETTES + at[k], (const uint32_t *)p->col);
            if (pal_hash[GPU_PALETTES + at[k]] != hash) { gpu_fades[1]++; return NULL; } /* (another was being written there) */
        }
    }
    for (k = 0; k < 2; k++) {
        const unsigned was = gpu_stats.built;
        if (!(two[k] = texture_(d, (int)(GPU_PALETTES + at[k]), in))) { gpu_fades[1]++; return NULL; }
        gpu_fades[2] += gpu_stats.built - was;
    }
    if (two[0]->full || two[1]->full || two[0]->t.width != two[1]->t.width || two[0]->t.height != two[1]->t.height) { gpu_fades[1]++; return NULL; }
    fade_with = two[1];
    fade_by = (by * 255 + 64) / 128;
    gpu_fades[0]++;
    return two[0];
}
static Tex *texture(const Kf3Draw *d, int pal, const Vert *in) {
    unsigned was = gpu_stats.built;
    u64 t0 = svcGetSystemTick();
    Tex *t = kh1_fade_n ? faded(d, pal, in) : NULL;
    if (!t) t = texture_(d, pal, in);
    if (gpu_stats.built != was) {
        unsigned us = (unsigned)((svcGetSystemTick() - t0) * 1000 / (SYSCLOCK_ARM11 / 1000));
        gpu_stats.build_us += us;
        if (us > 5000 && gpu_log && gpu_log[0] && t)
            printf("kh1-n3ds: picture %u: slow texture: %u us: source %d (%u x %u, form %u, %s), %u x %u, format %d\n", frame, us, (int)d->tex,
                   src[d->tex].w, src[d->tex].h, src[d->tex].fmt, src[d->tex].px ? "kept" : "from the GS memory", t->t.width, t->t.height, (int)t->t.fmt);
        if (us > 5000 && gpu_log && gpu_log[0] && t && pal >= 0 && (unsigned)pal < GPU_PALETTES && src[d->tex].fmt == GPU_SRC_P4) {
            unsigned q;
            printf("palette of %d:", (int)d->tex);
            for (q = 0; q < 16; q++) printf(" %08lx", pals[pal][q]);
            printf(" used %04lx hash %08lx\n", src[d->tex].has[0], pal_hash[pal]);
        }
    }
    return t;
}
/* a test's (KH1_N3DS_TEXUSE): each picture's textures, as records of 6 words, for replaying against other memory sizes */
static void use_note(const Tex *t, bool made) {
    static FILE *o;
    static int on = -1;
    u32 r[6];
    if (on < 0) on = getenv("KH1_N3DS_TEXUSE") && (o = fopen("/3ds/kh1/texuse.bin", "wb")) != NULL;
    if (!on) return;
    r[0] = frame; r[1] = t->src << 16 | (t->gen & 0xFFFF); r[2] = t->pal ^ (u32)t->alpha << 8 ^ t->flat;
    r[3] = (u32)t->u.start << 16 ^ t->u.size ^ (u32)t->v.start << 20 ^ (u32)t->v.size << 8 ^ (u32)t->u.mode << 30 ^ (u32)t->v.mode << 31;
    r[4] = t->bytes; r[5] = (u32)t->t.fmt | (u32)made << 8 | (u32)t->t.width << 9 | (u32)t->t.height << 20;
    fwrite(r, 4, 6, o);
    if (frame % 64 == 0) fflush(o);
}
/* The GS's alpha goes to 0xFF, and 0x80 is 1: what adds its light (Cs x As + Cd) may add it twice over, and the game's effects do: a sword's trail, sparks,
 * magic, a lamp's glow.  The chip's blender knows no factor over 1, and with every alpha held to 1 they came out half as bright (2026-12-29).  Such a
 * draw is multiplied out by the combiner instead, colour x alpha x 2 held to 1 as the GS holds its sum, and added as it is.  Its texture then keeps
 * the PS2's alphas (Tex full), for as 0x80 = 1 they are held already.  With Cd x (1 - As) the same, that factor held to 0 */
static bool lights(const Kf3Draw *d) {
    const Kf3Pipe *p = &d->pipe;
    return p->blend && p->fs == 1 && p->sh.pre_a == 3 && p->sh.pre_d == 2 && p->sh.csel == 0 && p->sh.fetch == 0 && gpu_glow;
}
/* a draw's texture that could not be made, and so nothing of it drawn: each reason and picture told of once (2026-12-31: a window's letters missing on the
 * console, and its log had no word of it) */
static void unmade(const char *why, const Kf3Draw *d, int pal) {
    static struct { const char *why; int tex; } said[48];
    static unsigned n, all;
    const Src *s = d->tex >= 0 && (unsigned)d->tex < GPU_SOURCES ? &src[d->tex] : NULL;
    unsigned i;
    all++;
    for (i = 0; i < n; i++) if (said[i].why == why && said[i].tex == d->tex) return;
    if (n == 48) return;
    said[n].why = why; said[n++].tex = d->tex;
    printf("kh1-n3ds: picture %u: a texture not made: %s (source %d, %u x %u, form %u, palette %d, %u corners; %u textures, %lu KiB free; %u such draws so far)\n",
           frame, why, d->tex, s ? s->w : 0, s ? s->h : 0, s ? s->fmt : 0, pal, (unsigned)d->nv, ntex, (unsigned long)(linearSpaceFree() >> 10), all);
    {
        u32 k[2][2] = { { 0 } }, c[2] = { 0 };
        for (i = 0; i < ntex; i++) if (tex[i].bytes && !tex[i].vram) { k[tex[i].flat][tex[i].used == frame] += tex[i].bytes; c[tex[i].flat] += tex[i].used == frame; }
        printf("kh1-n3ds:   in main memory: the scene's %lu KiB in %lu of this picture and %lu KiB of others, the display's %lu in %lu and %lu\n", (unsigned long)(k[0][1] >> 10), (unsigned long)c[0], (unsigned long)(k[0][0] >> 10), (unsigned long)(k[1][1] >> 10), (unsigned long)c[1], (unsigned long)(k[1][0] >> 10));
    }
}
static Tex *texture_(const Kf3Draw *d, int pal, const Vert *in) {
    static u32 lut[256];
    static u16 found[256], *q;
    Src *s;
    Axis u, v;
    unsigned i, x, y, w, h, lv, levels;
    u32 all = 0xFF000000u, hash = 0;
    u8 alpha, flat = d->pipe.sh.fst, raw, full = 0;
    Tex *t = NULL;
    bool half = true, indexed;
    GPU_TEXCOLOR fmt;
    const void *px;
    if (d->tex < 0 || (unsigned)d->tex >= GPU_SOURCES || !src[d->tex].w) { unmade("no such picture", d, pal); return NULL; }
    s = &src[d->tex];
    const bool lesser = flat && gpu_text && letter_small(d, in); /* (letters made smaller: with smaller copies) */
    indexed = s->fmt == GPU_SRC_P8 || s->fmt == GPU_SRC_P4;
    if (indexed) {
        if (pal < 0 || (unsigned)pal >= PALS) { unmade("no palette", d, pal); return NULL; }
        hash = pal_hash[pal];
    }
    raw = lights(d) && d->pipe.sh.tcc && (indexed ? pal_over[pal] : s->fmt == GPU_SRC_RGBA8 && !s->texa && s->over == s->gen + 1);
    u = axis(s->w, d->shade_u, d->addr_u, d->ulo, d->uhi);
    v = axis(s->h, d->shade_v, d->addr_v, d->vlo, d->vhi);
    alpha = s->texa ? (u8)(d->u.ta0 ? d->u.ta0 : 1) : 0;
    if (flat && in && s->w * s->h >= 256 * 256 && d->nv <= 600) {
        float u0 = in[0].s, u1 = u0, v0 = in[0].t, v1 = v0;
        for (i = 1; i < d->nv; i++) {
            if (in[i].s < u0) u0 = in[i].s;
            if (in[i].s > u1) u1 = in[i].s;
            if (in[i].t < v0) v0 = in[i].t;
            if (in[i].t > v1) v1 = in[i].t;
        }
        u = part(u, u0, u1);
        v = part(v, v0, v1);
    }
    /* An effect that shows a small corner of a large sheet, another sheet every few pictures (the foam at Destiny Islands, Atlantica's bubbles): 128 x 64
     * of 512 x 256.  Whole, each was 21 ms to make and 700 KiB to keep, a third of the beach's time, and pushed the others out of memory
     * (2026-12-29).  Only where an eighth or less is asked for: the rest are read all over */
    else if (!flat && in && ready_idx && s->w * s->h >= 512 * 256 && d->nv <= 600 && u.size == u.full && v.size == v.full) {
        const bool map = d->vert >= KF3_VERT_MAP && d->vert < KF3_VERT_MAP + 7;
        float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
        for (i = 0; i < d->nv; i++) {
            const Vert *c = &in[ready_idx[i]];
            float x = c->s, y = c->t;
            if (map) { /* (its scroll is the chip's to add: map.v.pica) */
                const float *r = ready_mats + ((int)(c->mi & 63) - (int)ready_mlo) * 16 + (5 + c->pad[0]) * 4;
                x += r[0]; y += r[1];
            }
            if (x < u0) u0 = x;
            if (x > u1) u1 = x;
            if (y < v0) v0 = y;
            if (y > v1) v1 = y;
        }
        if (u1 - u0 < 1 && v1 - v0 < 1) {
            const Axis pu = part(u, u0, u1), pv = part(v, v0, v1);
            if (pow2(pu.size) * pow2(pv.size) * 8 <= pow2(u.size) * pow2(v.size)) { u = pu; v = pv; }
        }
    }
    /* where this one was found last: looking through all 150 cost 16 us a draw on the console, 8 ms of a close-up's picture (2026-12-29) */
    q = &found[((unsigned)d->tex * 31u ^ hash ^ hash >> 11 ^ u.start >> 2 ^ (unsigned)v.start << 1 ^ (unsigned)u.size >> 4 ^ raw) & 255];
    for (i = *q < ntex ? 0 : 1; i <= ntex; i++) {
        Tex *e = &tex[i ? i - 1 : *q];
        if (e->bytes && e->src == (unsigned)d->tex && e->gen == s->gen && e->pal == hash && !memcmp(&e->u, &u, sizeof u) &&
            !memcmp(&e->v, &v, sizeof v) && e->alpha == alpha && e->raw == raw && (e->flat == (flat && !lesser) || !gpu_mips)) {
            if (e->small && flat) flat_missed = frame;
            if (e->small && flat && flat_room && frame - e->made >= 2) { e->small = false; e->gen = s->gen - 1; gpu_flat_again++; continue; } /* (there is room by now: made anew, whole; this one goes with those of old pictures, tidy) */
            /* the scene's as well, with room to spare, one in eight pictures (a large one is some ms to make): they stayed so until the next room */
            if (e->small && !flat && gpu_whole && !tight() && frame - whole_at >= 8 && (int)(frame - e->ask) >= 0 && linearSpaceFree() >= (1u << 20) + e->bytes * 4) {
                /* only if it is sure to come out whole: a megabyte free, but in pieces, and it was made small again, 17 ms of work each time */
                void *there = linearAlloc(e->whole);
                whole_at = frame;
                if (there) { linearFree(there); e->small = false; e->gen = s->gen - 1; gpu_whole_n++; continue; }
                e->ask = frame + 40;
            }
            /* no such megabyte, but pictures nobody has seen for two seconds: one of them goes */
            else if (e->small && !flat && gpu_whole && keep_used > 0 && !tight() && frame - whole_at >= 8 && (int)(frame - e->ask) >= 0) {
                whole_at = frame;
                if (!old_goes(60, false)) e->ask = frame + 40;
            }
            *q = (u16)(e - tex);
            if (e->used != frame) { e->used = frame; drawn_n++; use_note(e, false); }
            return e;
        }
        if (!e->bytes && !t) t = e;
    }
    if (!t) {
        if (ntex == TEX_MAX) { unmade("no place left in the list", d, pal); return NULL; }
        t = &tex[ntex++];
        t->bytes = 0;
    }
    w = pow2(u.size);
    h = pow2(v.size);
    if (w > 1024 || h > 1024 || w * h > 512 * 512) { unmade("too large", d, pal); return NULL; }
    if (!workspace()) { unmade("no work room", d, pal); return NULL; }
    px = s->px ? s->px : gpu_fetch ? gpu_fetch((unsigned)d->tex) : NULL;
    if (!px) { lost[d->tex] = 1; unmade("its texels are gone", d, pal); return NULL; }
    if (gpu_sums && s->px && src_sum[d->tex]) {
        const u32 now = gpu_sum(px, s->w, s->h, s->fmt);
        sums_n[0]++;
        if (now != src_sum[d->tex] && sums_n[1]++ < 60) printf("kh1-sums: picture %u: source %d (%u x %u, form %u, its picture %u) at %p is not what was handed over: %08lx, was %08lx\n", frame, d->tex, s->w, s->h, s->fmt, s->gen, px, now, src_sum[d->tex]);
    }
    t->small = false;
    t->su = (float)u.full / (float)w;
    t->sv = -(float)v.full / (float)h;           /* rows are stored top first, which the chip counts from 1 down */
    t->ou = u.mode && u.size != u.full ? -(float)u.start / (float)w : 0;
    t->ov = 1.0f + (v.mode && v.size != v.full ? (float)v.start / (float)h : 0);
    if (indexed) for (i = 0; i < (s->fmt == GPU_SRC_P4 ? 16u : 256u); i++) lut[i] = scale_alpha(pals[pal][i], 0);
    if (!gpu_tex_drop && !gpu_slow) { /* texmake.c's way: the long way's texels, to the bit, in a fifth of its time */
        static u16 cx[1024];
        static const u8 *ry[1024];
        const unsigned across = (s->w + 7u) & ~7u, bytes = s->fmt == GPU_SRC_P4 ? across / 2 : s->fmt == GPU_SRC_P8 ? across : s->fmt == GPU_SRC_RGBA8 ? across * 4 : across * 2;
        const TmShape shape = { w, h, cx, ry };
        unsigned what = 3; /* tm_read's bits */
        for (x = 0; x < w; x++) cx[x] = (u16)(u.start + (u.mode ? (x < u.size ? x : u.size - 1u) : x % u.size));
        for (y = 0; y < h; y++) ry[y] = (const u8 *)px + (v.start + (v.mode ? (y < v.size ? y : v.size - 1u) : y % v.size)) * bytes;
        if (indexed) {
            if (!s->known || !s->px) { tm_has(px, bytes * s->h, s->fmt == GPU_SRC_P4, s->has); s->known = true; } /* once a picture, whatever its palettes */
            if (raw) { /* (of the colours it uses) */
                for (i = 0; i < 256 && !full; i++) full = (s->has[i >> 5] >> (i & 31) & 1) && pals[pal][i] > 0x80FFFFFFu;
                if (full) memcpy(lut, pals[pal], sizeof lut);
            }
            for (i = 0; i < 256; i++) if (s->has[i >> 5] >> (i & 31) & 1 && lut[i] >> 24 != 255) what &= lut[i] >> 24 ? 0 : 2;
        } else {
            what = tm_read(&shape, s->fmt == GPU_SRC_A1B5G5R5, alpha, raw, work);
            if (what & 4) s->over = s->gen + 1; /* (asked for as it is from the next draw on) */
            if (raw) full = 1;
        }
        fmt = what & 1 ? GPU_RGB565 : what & 2 ? GPU_RGBA5551 : GPU_RGBA8;
        while (!(x = !leaves_room(flat, w, h, fmt) ? false : gpu_mips && (!flat || lesser) ? C3D_TexInitMipmap(&t->t, (u16)w, (u16)h, fmt) : C3D_TexInit(&t->t, (u16)w, (u16)h, fmt)) && (make_room(flat) || flat_open(flat, w, h))) ;
        if (x) {
            const int form = what & 1 ? TM_565 : what & 2 ? TM_5551 : TM_RGBA8;
            if (indexed) tm_indexed(&shape, s->fmt == GPU_SRC_P4, lut, form, t->t.maxLevel + 1u, t->t.data, work);
            else tm_words(w, h, form, t->t.maxLevel + 1u, t->t.data, work);
            goto made;
        }
    }
    for (y = 0; y < h; y++) {
        unsigned sy = v.start + (v.mode ? (y < v.size ? y : v.size - 1u) : y % v.size);
        u32 *o = work + y * w;
        const u8 *row8 = (const u8 *)px + (s->fmt == GPU_SRC_P4 ? sy * ((s->w + 7u) / 8 * 8 / 2) : sy * ((s->w + 7u) & ~7u));
        for (x = 0; x < w; x++) {
            unsigned sx = u.start + (u.mode ? (x < u.size ? x : u.size - 1u) : x % u.size);
            u32 c;
            if (s->fmt == GPU_SRC_P8) c = lut[row8[sx]];
            else if (s->fmt == GPU_SRC_P4) c = lut[sx & 1 ? row8[sx / 2] >> 4 : row8[sx / 2] & 15];
            else if (s->fmt == GPU_SRC_RGBA8) {
                c = ((const u32 *)px)[sy * ((s->w + 7u) & ~7u) + sx];
                if (c > 0x80FFFFFFu) s->over = s->gen + 1; /* (asked for as it is from the next draw on) */
                if (raw) full = 1; else c = scale_alpha(c, alpha);
            }
            else {
                u32 p = ((const u16 *)px)[sy * ((s->w + 7u) & ~7u) + sx];
                c = (p & 31) << 3 | (p >> 5 & 31) << 11 | (p >> 10 & 31) << 19;
                c = scale_alpha(c, p >> 15 ? 128 : alpha);
            }
            all &= c;
            if (c + 0x01000000u >= 0x02000000u) half = false; /* neither 0 nor 255 */
            o[x] = c;
        }
    }
    if (gpu_tex_drop && !flat && w * h > 128 * 128 && w > 8 && h > 8) { halve(work, w, h); w /= 2; h /= 2; }
    fmt = all >> 24 == 255 ? GPU_RGB565 : half ? GPU_RGBA5551 : GPU_RGBA8;
    while (!(!leaves_room(flat, w, h, fmt) ? false : gpu_mips && (!flat || lesser) ? C3D_TexInitMipmap(&t->t, (u16)w, (u16)h, fmt) : C3D_TexInit(&t->t, (u16)w, (u16)h, fmt)))
        if (!make_room(flat) && !flat_open(flat, w, h)) { /* no room at all: a smaller copy rather than none */
            if (!t->small) t->whole = w * h * (fmt == GPU_RGBA8 ? 4u : 2u) * 4 / 3 + 1024;
            t->small = true; t->ask = frame + 40;
            if (flat) { gpu_flat_small++; flat_missed = frame; }
            if (w <= 32 || h <= 32) { unmade("no room, and small already", d, pal); return NULL; }
            halve(work, w, h);
            w /= 2;
            h /= 2;
            gpu_stats.shrunk++;
        }
    levels = t->t.maxLevel + 1u;
    for (lv = 0; lv < levels; lv++) {
        u32 size;
        encode(work, w >> lv, h >> lv, fmt, C3D_Tex2DGetImagePtr(&t->t, (int)lv, &size));
        if (lv + 1 < levels) halve(work, w >> lv, h >> lv);
    }
made:
    levels = t->t.maxLevel + 1u;
    fmt = t->t.fmt;
    t->bytes = (u32)C3D_TexCalcTotalSize(t->t.size, t->t.maxLevel);
    C3D_TexFlush(&t->t);
    /* the 3D target is smaller than the PS2's picture: always filtered, or a point-sampled picture would lose lines */
    C3D_TexSetFilter(&t->t, GPU_LINEAR, GPU_LINEAR);
    if (levels > 1) {
        C3D_TexSetFilterMipmap(&t->t, gpu_smooth ? GPU_LINEAR : GPU_NEAREST); /* (the blend of two sizes is a sixth to a quarter of the chip's time: chiptest on the console) */
        C3D_TexSetLodBias(&t->t, gpu_lod); /* the small screen: a face two texels a pixel keeps its eyes */
    }
    C3D_TexSetWrap(&t->t, u.mode ? GPU_CLAMP_TO_EDGE : GPU_REPEAT, v.mode ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
    t->src = (unsigned)d->tex;
    t->gen = s->gen;
    t->pal = hash;
    t->used = t->made = frame;
    drawn_n++;
    t->moved = 0;
    t->vram = 0;
    t->heat = -1; t->now = 0;
    t->judged = t->t.fmt != GPU_RGBA8 || !t->t.maxLevel || !gpu_pack || t->t.width * t->t.height < 64 * 64;
    t->u = u; t->v = v; t->alpha = alpha; t->flat = flat && !lesser; t->raw = raw; t->full = full;
    tex_bytes += t->bytes;
    if (gpu_sums) {
        if (!tex_sum) { tex_sum = calloc(TEX_MAX, 4); tex_at = calloc(TEX_MAX, sizeof *tex_at); }
        if (tex_sum && tex_at) { tex_sum[t - tex] = fold(t->t.data, t->bytes); tex_at[t - tex] = t->t.data; }
        ev('M', t->t.data, t->bytes, t);
        if (!bit_sum) bit_sum = calloc(TEX_MAX * 64, 4);
        if (bit_sum) { unsigned k_; for (k_ = 0; k_ < 32 && k_ * 128 < t->bytes; k_++) { const u32 *p_ = (const u32 *)(const void *)((const u8 *)t->t.data + k_ * 128); bit_sum[(t - tex) * 64 + k_ * 2] = fold(p_, 128); bit_sum[(t - tex) * 64 + k_ * 2 + 1] = p_[0]; } }
        if (!part_sum) part_sum = calloc(TEX_MAX * 64, 4);
        if (part_sum) { unsigned k_; for (k_ = 0; k_ < 64 && k_ * 4096 < t->bytes; k_++) part_sum[(t - tex) * 64 + k_] = fold((const u32 *)(const void *)((const u8 *)t->t.data + k_ * 4096), t->bytes - k_ * 4096 < 4096 ? t->bytes - k_ * 4096 : 4096); }
    }
    use_note(t, true);
    if (gpu_log && gpu_log[0]) {
        static unsigned n;
        if (frame % 64 < 2 && n++ < 400) printf("kh1-n3ds: picture %u: texture made: source %u picture %u palette %08lx, %u x %u of %u x %u, format %d, %s\n", frame, t->src, t->gen, t->pal, w, h, s->w, s->h, fmt, flat ? "flat" : "3D");
    }
    { /* a test's: each texture once, as made, for measuring the smaller forms */
        static int dump = -1;
        if (dump < 0) dump = getenv("KH1_N3DS_TEXDUMP") != NULL;
        if (dump) {
            char name[96];
            FILE *o;
            snprintf(name, sizeof name, "/3ds/kh1/td/%u_%u_%08lx_%u_%u_%u_%u_%u.bin", t->src, t->gen, t->pal, t->u.start, t->v.start, w, h, (unsigned)fmt);
            if ((o = fopen(name, "rb")) || (o = fopen(name, "wb"))) { fseek(o, 0, SEEK_END); if (!ftell(o)) { u32 n; void *p = C3D_Tex2DGetImagePtr(&t->t, 0, &n); fwrite(p, 1, n, o); } fclose(o); }
        }
    }
    if (gpu_log && gpu_log[0] && t->t.fmt == GPU_ETC1A4)
        printf("kh1-pack: picture %u source %u of %u palette %08lx u %u+%u/%u.%u v %u+%u/%u.%u alpha %u, held %u + %u KiB\n", frame, t->src, t->gen, t->pal, u.start, u.size, u.full, u.mode, v.start, v.size, v.full, v.mode, alpha, tex_bytes >> 10, vram_bytes >> 10);
    gpu_stats.built++;
    gpu_stats.built_kib += t->bytes >> 10;
    return t;
}

void gpu_source_spent(unsigned id) { if (id < GPU_SOURCES) src[id].px = NULL; }
bool gpu_lost(unsigned id) { return id < GPU_SOURCES && lost[id]; }
void gpu_source(unsigned id, unsigned w, unsigned h, unsigned fmt, bool texa, const void *px) {
    if (id < GPU_SOURCES) lost[id] = 0;
    if (id < GPU_SOURCES) src[id] = (Src){ (u16)w, (u16)h, (u8)fmt, texa, false, ++gens, px, { 0 } };
}

const void *gpu_source_of(unsigned id, uint32_t s[5], uint32_t *bytes) {
    const Src *o = &src[id];
    unsigned w = (o->w + 7u) & ~7u;
    if (id >= GPU_SOURCES || !o->w) return NULL;
    s[0] = id; s[1] = o->w; s[2] = o->h; s[3] = o->fmt; s[4] = o->texa;
    *bytes = w * o->h * (o->fmt == GPU_SRC_RGBA8 ? 8 : o->fmt == GPU_SRC_A1B5G5R5 ? 4 : o->fmt == GPU_SRC_P8 ? 2 : 1) / 2;
    return o->px ? o->px : gpu_fetch ? gpu_fetch(id) : NULL;
}
const uint32_t *gpu_palette_of(unsigned id) { return pals[id]; }

void gpu_palette(unsigned id, const uint32_t *col) {
    unsigned i;
    if (id >= PALS) return;
    memcpy(pals[id], col, 1024);
    pal_over[id] = 0;
    for (i = 0; i < 256; i++) if (pals[id][i] > 0x80FFFFFFu) { pal_over[id] = 1; break; }
    pal_hash[id] = kh1_pal_hash((const unsigned *)pals[id]);
}

void gpu_sources_clear(void) {
    unsigned i;
    for (i = 0; i < ntex; i++) drop(&tex[i]);
    ntex = 0;
    memset(src, 0, sizeof src);
}

/* ---- the frame ---- */

bool gpu_init(void) {
    unsigned i;
    u8 *r;
    for (unsigned a = 1; a <= 1024; a++) over[a] = a == 1 ? 0xFFFFFFFFu : (u32)(((1ull << 32) + a - 1) / a);
    queue_list_bytes = gpu_list_kib * 1024 / 2; /* (two lists, queue.c's) */
    if (!C3D_Init(4096)) return false;
    tex = calloc(TEX_MAX, sizeof *tex);
    pals = calloc(PALS, sizeof *pals);
    vbuf[0] = linearAlloc(VERT_MAX * sizeof(Vert));
    vbuf[1] = linearAlloc(VERT_MAX * sizeof(Vert));
    screen = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    if (!tex || !pals || !vbuf[0] || !vbuf[1] || !screen || !C3D_TexInit(&ramp, 256, 8, GPU_A8)) return false;
    C3D_RenderTargetSetOutput(screen, GFX_TOP, GFX_LEFT, XFER_FLAGS);
    r = ramp.data;
    for (i = 0; i < 256 * 8; i++) r[i / 64 * 64 + morton[i % 64]] = (u8)(i / 64 * 8 + i % 8);
    C3D_TexFlush(&ramp);
    C3D_TexSetFilter(&ramp, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&ramp, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    dvlb = DVLB_ParseFile((u32 *)gpu_shbin, sizeof gpu_shbin);
    shaderProgramInit(&prog);
    shaderProgramSetVsh(&prog, &dvlb->DVLE[0]);
    shaderProgramInit(&mesh_prog);
    shaderProgramSetVsh(&mesh_prog, &dvlb->DVLE[1]);
    shaderProgramInit(&map_prog);
    shaderProgramSetVsh(&map_prog, &dvlb->DVLE[2]);
    { int i; for (i = SHORT_V; i < SHORTS; i++) { shaderProgramInit(&short_prog[i]); shaderProgramSetVsh(&short_prog[i], &dvlb->DVLE[2 + i]); } }
    shaderProgramInit(&lit_prog);
    shaderProgramSetVsh(&lit_prog, &dvlb->DVLE[dvlb->numDVLE - 1]); /* (lit.v.pica: the last, tools/n3ds/shader.py) */
    C3D_BindProgram(&prog);
    form(false);
    return true;
}

void gpu_exit(void) {
    if (gpu_stopped) return; /* closing it would wait for it */
    gpu_sources_clear();
    C3D_Fini();
}

bool gpu_stopped;
unsigned gpu_fake_stop;
const char *gpu_log;
/* the picture before is drawn, so this one may go; a chip that stopped is found out, not waited for */
unsigned gpu_waited; /* us */
static bool chip_free(void) {
    u64 t0 = svcGetSystemTick();
    unsigned was = kh1_n3ds_phase;
    if (gpu_stopped) return false;
    if (gpu_fake_stop && frame >= gpu_fake_stop) { gpu_stopped = true; return false; }
    kh1_n3ds_phase = 2;
    while (!queue_free()) {
        if (svcGetSystemTick() - t0 > 3ull * SYSCLOCK_ARM11) { gpu_stopped = true; break; }
        if (!kh1_n3ds_idle(1)) svcSleepThread(50000);
    }
    kh1_n3ds_phase = was;
    gpu_waited += (unsigned)((svcGetSystemTick() - t0) * 62575 >> 24);
    return !gpu_stopped;
}
static bool open_frame(void) { return !gpu_stopped && C3D_FrameBegin(0); }

/* the target longest unused gives its room to one that found none; no picture is open here (the library stops the console otherwise), and it waits
 * for the chip to end those it has */
static void target_give(void) {
    unsigned i;
    int o = -1;
    target_room = false;
    for (i = 0; i < TARGETS; i++)
        if (off[i].rt && (int)i != main_tgt && (int)i != over_tgt && frame - off[i].used > 120 && (o < 0 || (int)(off[i].used - off[o].used) < 0)) o = (int)i;
    if (o < 0) return;
    printf("kh1-n3ds: target %d (%u x %u, unused for %u pictures) gives its room\n", o, off[o].w, off[o].h, frame - off[o].used);
    C3D_RenderTargetDelete(off[o].rt);
    C3D_TexDelete(&off[o].t);
    memset(&off[o], 0, sizeof off[o]);
}

/* a picture has just been begun, nothing is in it: the one before still lies in the 3D target */
static void last_keep(void) {
    const int m = main_tgt;
    if (!last_want || frame - last_want > 30 || m < 0 || !off[m].rt || (int)(frame - last_wait) < 0) return;
    if (last_there && (shown_tex.width != off[m].t.width || shown_tex.height != off[m].t.height)) return;
    if (!last_there) {
        while (!(last_there = C3D_TexInit(&shown_tex, off[m].t.width, off[m].t.height, GPU_RGBA8)) && evict(false)) ;
        if (!last_there) {
            last_wait = frame + 30;
            printf("kh1-n3ds: picture %u: no room to keep the picture shown last\n", frame);
            return;
        }
        C3D_TexSetFilter(&shown_tex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&shown_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        GSPGPU_FlushDataCache(shown_tex.data, shown_tex.size); /* (nothing of ours over it later) */
        printf("kh1-n3ds: picture %u: the picture shown last is kept (%u KiB), for a draw that lays it over the next\n", frame, (unsigned)(shown_tex.size >> 10));
    }
    C3D_SyncTextureCopy(off[m].t.data, 0, shown_tex.data, 0, shown_tex.size, GX_TRANSFER_RAW_COPY(1));
    last_made = frame;
    gpu_lasts[0]++;
}

/* the slider: none of it costs anything while it is down.  KH1_N3DS_STEREO=0..1, a test: as if it stood there; KH1_N3DS_STEREOAT=distance of what lies on the screen */
extern void C3Di_DirtyUniforms(GPU_SHADER_TYPE type);
/* What lies on the screen itself.  A fixed distance (400, Beta 3) left Sora and the room at nearly the same depth in play, and in a scene's close-up the faces
 * came 30 dots and more out of the screen (issue 3, on a New 3DS XL).  So: half as far as what the camera looks at, the world a window's depth behind the glass;
 * and never much behind the nearest character's nearest bone, whatever a scene's camera says it looks at.  It follows softly, and at once where the picture
 * changes to another camera */
static void eye_fit(void) {
    static unsigned last;
    const float look = gpu_eye_look[0], near_ = gpu_eye_look[1];
    float want = look > 1 && look < 100000 ? look * 0.5f : 200;
    if (near_ > 0 && near_ * 1.25f < want) want = near_ * 1.25f;
    want = want < 24 ? 24 : want > 2400 ? 2400 : want;
    if (eye_fixed > 0) eye_at = eye_fixed;
    else if (gpu_eye_look[2] > 0 || frame - last > 2) eye_at = want;
    else eye_at += (want - eye_at) * (want < eye_at ? 0.3f : 0.1f);
    last = frame;
    {   /* a test: KH1_N3DS_EYELOG=1 */
        static int say = -1;
        static unsigned n;
        if (say < 0) say = getenv("KH1_N3DS_EYELOG") != NULL;
        if (say && (n++ % 30 == 0 || gpu_eye_look[2] > 0)) printf("kh1-n3ds: picture %u: 3D: the camera looks %.0f far, the nearest stands at %.0f, on the screen lies %.0f%s\n", frame, look, near_, eye_at, gpu_eye_look[2] > 0 ? " (another camera)" : "");
    }
}
bool gpu_eyes_on(void) { return eyes; }
static bool eyes_want(void) {
    static float test = -2;
    static unsigned down;
    float s;
    if (test < -1) { const char *e = getenv("KH1_N3DS_STEREO"), *a = getenv("KH1_N3DS_STEREOAT"); test = e ? (float)atof(e) : -1; if (a && atof(a) > 1) eye_fixed = (float)atof(a); }
    s = test >= 0 ? test : gpu_no_depth ? 0 : osGet3DSliderState();
    if (!(s > 0.02f)) { if (++down > 120) queue_eyes_room(false); return false; }
    down = 0;
    while (!queue_eyes_room(true)) if (!evict(false)) return false;
    eye_fit();
    eye_far = (s > 1 ? 1 : s) * 0.026f; /* (10.4 dots of the screen between the two at the horizon) */
    return true;
}
static void ab_turn(void);
static void near_turn(void);
static bool now_ok; /* the shader holds the draw's own colour and fog as the short programs take them */
bool gpu_frame_begin(bool vsync) {
    if (target_room) target_give();
    if (last_there && frame - last_want > 60) { C3D_TexDelete(&shown_tex); last_there = false; } /* (nobody asks for it any more) */
    if (vsync) C3D_FrameSync();
    if (!open_frame()) return false;
    last_keep();
    frame++;
    ab_turn();
    near_turn();
    tidy();
    settle();
    vb = vbuf[frame & 1];
    vn = 0;
    now_ok = false;
    memset(sent_ok, 0, sizeof sent_ok);
    eye_n = 0;
    eye_deep = -1;
    if ((eyes = eyes_want())) { /* the list is to stand for itself: all the library keeps is sent anew, as after HOME */
        gpu_eyes[0]++;
        short_now = false; /* (the short programs put a corner down by its matrix alone and know no shift) */
        queue_eyes_from();
        LIB_FLAGS |= 0xFC005FFCu | (__C3D_Context[70] ? 1u << 23 : 0) | (__C3D_Context[71] ? 1u << 24 : 0) | (__C3D_Context[72] ? 1u << 25 : 0);
        C3Di_DirtyUniforms(GPU_VERTEX_SHADER);
        values_wait = true;
    }
    memset(&C3D_FVUnifDirty[GPU_VERTEX_SHADER][VSH_FVEC_mats], 0, MATS * 4 * sizeof(bool)); /* (after HOME the library would send its own, never set) */
    ring = NULL;
    bound = NULL;
    last_ok = aimed = false;
    gpu_stats.was_tris = gpu_stats.tris; gpu_stats.was_draws = gpu_stats.draws; /* (a whole picture's) */
    trim_was = gpu_stats.tris + trim_out; /* (what it would have been) */
    trim_now = gpu_trim_auto ? trim_wanted(eyes, gpu_stats.tris, trim_was) : gpu_trim && trim_was >= (unsigned)gpu_trim / (eyes ? 2 : 1); /* (each is drawn twice for two eyes) */
    trim_out = 0;
    tp_made = tp_kept_on = 0;
    /* (one or two are a room's loading, with or without this; not at once: the pictures on their way to the chip name its lists) */
    if (gpu_trim_back >= 6 && trim_there() && !trim_leave) { trim_leave = 4; gpu_trim_back = 0; }
    if (frame % 64 == 0) gpu_trim_back = 0;
    if (trim_leave) {
        trim_now = false;
        if (!--trim_leave) { /* again in ten seconds; each time it had it for less than a minute, twice as long */
            static unsigned wait = 300;
            wait = frame - trim_since > 1800 ? 300 : wait < 4800 ? wait * 2 : wait;
            trim_give();
            trim_again = frame + wait;
            gpu_trim_gone++;
            printf("kh1-n3ds: picture %u: trim: its memory goes back, the game wants some; again in %u pictures\n", frame, wait);
        }
    }
    if (trim_now) trim_idle = 0;
    else if (trim_there() && ++trim_idle == 1800) trim_give(); /* (a minute without need of it: its 700 KiB go back) */
    gpu_trim_n[0] += trim_now;
    gpu_stats.draws = gpu_stats.batches = gpu_stats.tris = gpu_stats.skipped = gpu_stats.copied = gpu_stats.beside = gpu_stats.shorts = gpu_stats.unseen = gpu_stats.kept = gpu_stats.skinned = gpu_stats.built = gpu_stats.built_kib = 0;
    C3D_TexBind(1, &ramp);
    return true;
}

void gpu_vertices(const void *base, size_t n, size_t room) {
    ring = base;
    ring_n = n;
    spare = spare_at = (Vert *)((uintptr_t)base + (n + 31) / 32 * 32);
    spare_end = (Vert *)((uintptr_t)base + room / 32 * 32);
    if (spare_end < spare) spare_end = spare;
}

/* n vertices of the renderer's own for this frame */
static Vert *cut_room(unsigned n) {
    Vert *o = NULL;
    if (spare_at + n <= spare_end) { o = spare_at; spare_at += n; }
    else if (vn + n + 6 * 8 <= VERT_MAX) { o = vb + vn; vn += n; } /* (some left for the picture's own copies) */
    return o;
}

static void feed(const void *base) {
    if (bound == base) return;
    corners(base, sizeof(Vert), 4, 0x3210, NULL, 0, 0, 0);
    bound = base;
}

int gpu_trial;
bool gpu_smooth;
bool gpu_trying; /* (chiptest/main.c) */
static void aim(unsigned tgt) {
    cur_tgt = tgt;
    eye_deep = -1;
    last_ok = false;
    C3D_FrameDrawOn(off[tgt].rt);
    C3D_SetViewport(0, 0, off[tgt].pw, off[tgt].ph);
    { /* a test's magnifier, KH1_N3DS_ZOOM=x,y,k: the 400 by 240 picture's (x, y) in its middle, k times as large (k up to 4) */
        static int zx = -1, zy, zk = 0;
        if (zx < 0) { const char *e = getenv("KH1_N3DS_ZOOM"); if (!e || sscanf(e, "%d,%d,%d", &zx, &zy, &zk) != 3) zx = zk = 0; }
        zoomed = zk > 1;
        if (zk > 1 && off[tgt].pw * off[tgt].ph >= 60000) {
            const int W = off[tgt].pw, H = off[tgt].ph;
            C3D_SetViewport((u32)(W / 2 - zx * W * zk / 400) & 0x3FF, (u32)(H / 2 - (240 - zy) * H * zk / 240) & 0x3FF, (u32)(W * zk), (u32)(H * zk));
        }
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_sx, gpu_trial == TRIAL_FLAT ? 0 : 1, 0, 0, 0); /* (flat: every triangle a point, nothing to fill) */
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_sy, 0, gpu_trial == TRIAL_FLAT ? 0 : 1, 0, 0);
}

bool gpu_target(unsigned tgt, unsigned rt, unsigned w, unsigned h, bool clear) {
    if (tgt < TARGETS && rt == KF3_RT_DISPLAY) { off[tgt].w = w; off[tgt].h = h; off[tgt].screen = true; return false; } /* the finished picture: the 3D target's own */
    if (tgt >= TARGETS || !w || w > 1024 || h > 1024 || (rt != KF3_RT_MAIN && rt != KF3_RT_OFFSCREEN && rt != KF3_RT_SLOT && rt != KF3_RT_MOVIE && rt != KF3_RT_ZCOLOR && !(rt == KF3_RT_OTHER && w <= 256 && h <= 256))) return false; /* (the last: who speaks in the Gummi Ship's windows, 128 x 128) */
    if (off[tgt].rt && (off[tgt].w != w || off[tgt].h != h)) { /* another size in the same place (the menu's background: 320 x 192) */
        if (rt == KF3_RT_MAIN && (int)tgt == main_tgt) { off[tgt].w = w; off[tgt].h = h; }
        else if (w <= off[tgt].t.width && h <= off[tgt].t.height) { off[tgt].w = off[tgt].pw = w; off[tgt].h = off[tgt].ph = h; }
        else return false;
    }
    if (!off[tgt].rt) {
        /* (the Z area as a picture, ZCOLOR: the 3D target copied there and drawn back moved a little, over a grid or whole: Atlantica's sway, a lens.
         * Left out until 2026-12-29: that water stood still) */
        const bool whole = rt == KF3_RT_MAIN || rt == KF3_RT_MOVIE || rt == KF3_RT_ZCOLOR;
        unsigned pw = whole ? SW : w, ph = whole ? SH : h;
        unsigned tw = pow2(rt == KF3_RT_SLOT && pw < 512 ? 512 : pw); /* (the captures' slot: any of their sizes; no depth) */
        static unsigned said;
        const bool flat = rt == KF3_RT_SLOT || rt == KF3_RT_MOVIE || rt == KF3_RT_ZCOLOR;
        if ((int)(frame - off[tgt].wait) < 0) return false;
        /* In the chip's own memory, its depth too, or not at all: the chip draws nowhere else (main memory was tried here, for nothing, and not given
         * back: a megabyte or two a picture).  Old textures make way, and before the next picture a target long unused (target_give) */
        for (;;) {
            if (near_there_ && vramSpaceFree() < (u32)tw * pow2(ph) * 8) near_unwanted = true;
            if (C3D_TexInitVRAM(&off[tgt].t, (u16)tw, (u16)pow2(ph), GPU_RGBA8)) {
                if (flat) off[tgt].rt = C3D_RenderTargetCreateFromTex(&off[tgt].t, GPU_TEXFACE_2D, 0, -1);
                else off[tgt].rt = C3D_RenderTargetCreateFromTex(&off[tgt].t, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH24);
                if (off[tgt].rt) break;
                C3D_TexDelete(&off[tgt].t);
            }
            if (!evict(true)) {
                memset(&off[tgt].t, 0, sizeof off[tgt].t);
                off[tgt].wait = frame + (off[tgt].fails++ ? 30 : 2); /* (2: once another has given its room) */
                target_room = true;
                if (said++ < 40) printf("kh1-n3ds: picture %u: no room for target %u, %u x %u (kind %u): %lu KiB of the chip's memory free\n", frame, tgt, w, h, rt, (u32)vramSpaceFree() >> 10);
                return false;
            }
        }
        if (said++ < 60) printf("kh1-n3ds: picture %u: target %u: %u x %u (kind %u), %u KiB; %lu KiB of the chip's memory free\n", frame, tgt, w, h, rt, (unsigned)(off[tgt].t.size >> 10), (u32)vramSpaceFree() >> 10);
        C3D_TexSetFilter(&off[tgt].t, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&off[tgt].t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        off[tgt].flat = flat;
        off[tgt].fails = 0;
        off[tgt].w = w; off[tgt].h = h; off[tgt].pw = pw; off[tgt].ph = ph;
        if (rt == KF3_RT_MAIN) main_tgt = (int)tgt;
        clear = true;
    }
    /* The texture slot's page as a picture (the shadows' copies, the menu's background): the game draws the part it wants and has the
     * sampler hold to that part (REGION_CLAMP), for the rest of the page holds anything, its textures mostly.  Here the sampler holds to
     * the target's edges only, so the rest must be nothing: what an earlier use left there (a dream's floor, a menu's background) came out
     * on every patch of ground a shadow falls on */
    if (rt == KF3_RT_SLOT) clear = true;
    off[tgt].used = frame;
    if (clear) C3D_RenderTargetClear(off[tgt].rt, off[tgt].flat ? C3D_CLEAR_COLOR : C3D_CLEAR_ALL, 0, 0);
    aim(tgt);
    aimed = true;
    return true;
}

static void scissor(const Kf3Draw *d) {
    int w = (int)off[cur_tgt].w, h = (int)off[cur_tgt].h, pw = (int)off[cur_tgt].pw, ph = (int)off[cur_tgt].ph;
    int x0 = d->sx0, y0 = d->sy0, x1 = d->sx1, y1 = d->sy1;
    if (x0 <= 0 && y0 <= 0 && x1 >= w && y1 >= h) { C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0); return; }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)(x0 * pw / w), (u32)(y0 * ph / h), (u32)((x1 * pw + w - 1) / w), (u32)((y1 * ph + h - 1) / h));
}

int gpu_layers = 1; /* KH1_N3DS_LAYERS, a test: 0 depths as they come */
static void state(const Kf3Draw *d, bool textured) {
    static const GPU_BLENDFACTOR bf[6] = { GPU_ZERO, GPU_ONE, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_DST_ALPHA, GPU_ONE_MINUS_DST_ALPHA };
    static const GPU_TESTFUNC af[8] = { GPU_NEVER, GPU_ALWAYS, GPU_LESS, GPU_LEQUAL, GPU_EQUAL, GPU_GEQUAL, GPU_GREATER, GPU_NOTEQUAL };
    static const GPU_TESTFUNC inv[8] = { GPU_ALWAYS, GPU_NEVER, GPU_GEQUAL, GPU_GREATER, GPU_NOTEQUAL, GPU_LESS, GPU_LEQUAL, GPU_EQUAL };
    const Kf3Pipe *p = &d->pipe;
    const Kf3Shader *k = &p->sh;
    const int mixed = textured && fade_with ? 1 : 0; /* (the first step mixes the two textures, the others come one later) */
    const GPU_TEVSRC texel = mixed ? GPU_PREVIOUS : GPU_TEXTURE0;
    C3D_TexEnv *e = C3D_GetTexEnv(mixed);
    const bool grey = k->tfx == 6; /* (cmdbuf.c TINT_GREY_TFX: the 3D picture's green in all three, for the script's filter: host/ovr/screentint.c) */
    int i, decal = (k->tfx & 3) == 1 || grey;
    u32 write = (u32)(p->mask & 15) | (p->zwrite ? GPU_WRITE_DEPTH : 0);
    if (mixed) {
        C3D_TexEnv *o = C3D_GetTexEnv(0);
        C3D_TexEnvInit(o);
        C3D_TexEnvSrc(o, C3D_RGB, GPU_TEXTURE2, GPU_TEXTURE0, GPU_CONSTANT); /* (the first x the third + the second x (1 - the third)) */
        C3D_TexEnvFunc(o, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvSrc(o, C3D_Alpha, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvColor(o, fade_by * 0x010101u | 0xFF000000u);
    }
    C3D_TexEnvInit(e);
    if (textured && decal) {
        C3D_TexEnvSrc(e, C3D_RGB, texel, 0, 0);
        if (grey) C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_G, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR);
    }
    else if (textured) {
        C3D_TexEnvSrc(e, C3D_RGB, texel, GPU_PRIMARY_COLOR, 0);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_2);
    } else C3D_TexEnvSrc(e, C3D_RGB, GPU_PRIMARY_COLOR, 0, 0);
    if (textured && k->tcc && decal) C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE0, 0, 0);
    else {
        if (textured && k->tcc) {
            C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
            C3D_TexEnvFunc(e, C3D_Alpha, GPU_MODULATE);
        } else C3D_TexEnvSrc(e, C3D_Alpha, GPU_PRIMARY_COLOR, 0, 0);
        C3D_TexEnvScale(e, C3D_Alpha, glow == 1 ? GPU_TEVSCALE_1 : GPU_TEVSCALE_2); /* (here 0xFF is 1 for the next steps) */
        if (glow == 2 && !(textured && k->tcc)) C3D_TexEnvScale(e, C3D_Alpha, GPU_TEVSCALE_1);
    }
    e = C3D_GetTexEnv(mixed + 1);
    C3D_TexEnvInit(e);
    if (k->fog && gpu_trial != TRIAL_NO_FOG) {
        C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_TEXTURE1);
        C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvColor(e, d->u.fogcol | 0xFF000000u);
    }
    for (i = mixed + 2; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    if (glow) {
        e = C3D_GetTexEnv(mixed + 2);
        C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_PREVIOUS, 0);
        C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA, 0);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_2);
        C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvScale(e, C3D_Alpha, GPU_TEVSCALE_2);
    }

    if (p->blend) {
        GPU_BLENDFACTOR s = bf[p->fs < 6 ? p->fs : 1], t = bf[p->fd < 6 ? p->fd : 0];
        GPU_BLENDEQUATION q = p->eq == 1 ? GPU_BLEND_SUBTRACT : p->eq == 2 ? GPU_BLEND_REVERSE_SUBTRACT : GPU_BLEND_ADD;
        if (k->pre_a == 3 && k->pre_d == 2 && p->fs == 1) { /* Cs x C / 0x80: the chip's own source factor */
            if (k->csel == 2) {
                u32 f = d->u.fix >= 128 ? 255 : d->u.fix * 255 / 128;
                C3D_BlendingColor(f << 24);
                s = GPU_CONSTANT_ALPHA;
            } else s = glow ? GPU_ONE : GPU_SRC_ALPHA;
        } else if (p->fs == 1 && k->fetch != 1 && k->pre_a == 2 && k->pre_d == 2) s = GPU_ZERO; /* no colour of its own, it only darkens what is there: the pool of
            * darkness under Darkside's fist, the black smoke of a blow (issue 4: both were pale, their colour added) */
        else if (p->fs == 1 && k->fetch != 1 && k->pre_a == 1 && k->pre_d == 3 && k->csel != 1) { /* Cs x (0x80 - C) / 0x80 */
            if (k->csel == 2) C3D_BlendingColor((d->u.fix >= 128 ? 255u : d->u.fix * 255u / 128) << 24);
            s = k->csel == 2 ? GPU_ONE_MINUS_CONSTANT_ALPHA : GPU_ONE_MINUS_SRC_ALPHA;
        }
        if (k->fetch == 1 || (k->csel == 1 && k->pre_a != 2) || !(p->fs == 1 && ((k->pre_a == 2 && (k->pre_d == 2 || k->pre_d == 3)) || (k->pre_a == 3 && k->pre_d == 2) || (k->pre_a == 1 && k->pre_d == 3)))) {
            static u32 told[8]; /* a rule of the GS's the chip is not given as it is: said once each */
            static unsigned ntold;
            const u32 rule = k->pre_a | (u32)k->pre_d << 3 | (u32)k->csel << 6 | (u32)(k->fetch == 1) << 8 | (u32)p->fs << 9 | (u32)p->fd << 12 | (u32)p->eq << 15 | (u32)(k->fetch == 1 ? k->fabcd : 0) << 18;
            unsigned j;
            for (j = 0; j < ntold && told[j] != rule; j++) ;
            if (j == ntold && ntold < 8) { told[ntold++] = rule; printf("kh1-n3ds: picture %u: a blending the chip has no like of: source %d %d of %u, factors %u %u, kind %u, by reading %u %02x fix %u, %u corners, form %u\n", frame, k->pre_a - 2, k->pre_d - 2, k->csel, p->fs, p->fd, p->eq, k->fetch == 1, k->fabcd, d->u.fix, d->nv, d->vert); }
        }
        C3D_AlphaBlend(q, GPU_BLEND_ADD, s, t, GPU_ONE, GPU_ZERO);
    } else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);

    /* DATE: drawn only where the picture's own alpha is 0x80 or more (1 here).  The chip cannot test that, and the programs that would copy it to the
     * stencil are not its own (left out above); but what draws over all that is there can be weighed by that alpha, which is the same where it is all
     * or nothing: who speaks in the Gummi Ship's windows, held to his ring */
    if (p->stencil == 1 && (!p->blend || (p->fs == 1 && p->fd == 0 && !p->eq))) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_DST_ALPHA, GPU_ONE_MINUS_DST_ALPHA, GPU_ONE, GPU_ZERO);
    if (off[cur_tgt].flat) C3D_DepthTest(false, GPU_ALWAYS, (GPU_WRITEMASK)(p->mask & 15));
    else C3D_DepthTest(true, p->ztest == 2 ? GPU_GEQUAL : p->ztest == 3 ? GPU_GREATER : p->ztest == 0 ? GPU_NEVER : GPU_ALWAYS, (GPU_WRITEMASK)write);
    /* What lies flat on something solid (the hearts on the Queen's banner, a mark on a wall) is a tenth of a depth's step nearer or not at all, and the
     * GS gives it to whoever comes later.  The chip reckons each triangle's depths with 16 bits, so here the wall won in stripes: the solid goes back by a
     * 4096th of its depth (at 400 a tenth of a unit, Sora is 150 high), what is mixed in stays.  Nothing goes past 1, and half a step keeps the last one */
    if (!gpu_layers) C3D_DepthMap(true, -1.0f, 0.0f);
    else if (p->blend && p->ztest == 2) C3D_DepthMap(true, -65535.0f / 65536, 2.5f / 16777216);
    else C3D_DepthMap(true, -4095.0f / 4096, 0.5f / 16777216);
    if (k->discard) {
        u32 r = (d->u.aref * 255 + 64) / 128;
        if (d->u.aref >= 126 && k->atst != 4 && k->atst != 7) r -= 2; /* "solid or not": what the chip makes of 0x80 may be 252 to 255 */
        C3D_AlphaTest(true, k->discard == 1 ? af[k->atst & 7] : inv[k->atst & 7], (int)(r > 255 ? 255 : r));
    } else C3D_AlphaTest(false, GPU_ALWAYS, 0);
    if (gpu_trial == TRIAL_NO_BLENDING) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    if (gpu_trial == TRIAL_NO_TESTS) { C3D_AlphaTest(false, GPU_ALWAYS, 0); C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR); }
    C3D_CullFace(!d->nmat || d->cull == 0 ? GPU_CULL_NONE : d->cull == 1 ? GPU_CULL_BACK_CCW : GPU_CULL_FRONT_CCW);
    scissor(d);
    if (gpu_trial == TRIAL_ONE_PIXEL) C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 1, 1);
    if (again >= 0) C3D_DepthTest(true, GPU_NEVER, 0);
    if (again == A_CORNER) C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 8, 8);
}

/* the command list's room: the library ends the app when a list is full (GPUCMD_Add's svcBreak), so a draw that might not fit
 * is left out.  A draw takes at most its matrices (420 words), the state and the call (300); the frame's end needs its own */
static bool list_room(void) { return gpuCmdBufSize - gpuCmdBufOffset > 6144; }

static float sent[MATS][16]; /* what the shader holds: a matrix sent again unchanged is a third of the list */
/* a matrix into the shader's memory, written straight into the command list: through C3D_FVUnif each is copied twice and
 * looked for again among all the values at the draw.  (The library never holds these: gpu_frame_begin) */
static void matrix(unsigned at, const float *m) {
    const u32 *s = (const u32 *)(const void *)m;
    u32 *o;
    unsigned r;
    u32 *t = (u32 *)(void *)sent[at];
    if (sent_ok[at] && t[3] == s[3] && t[7] == s[7] && t[0] == s[0] && !memcmp(t, s, 64)) return; /* (the place first: what differs most) */
    for (r = 0; r < 16; r += 4) { const u32 a = s[r], b = s[r + 1], c = s[r + 2], e = s[r + 3]; t[r] = a; t[r + 1] = b; t[r + 2] = c; t[r + 3] = e; }
    sent_ok[at] = true;
    o = gpuCmdBuf + gpuCmdBufOffset;
    o[0] = 0x80000000u | (u32)(VSH_FVEC_mats + (int)at * 4); /* (32-bit floats from this register on) */
    o[1] = GPUCMD_HEADER(0u, 0xFu, GPUREG_VSH_FLOATUNIFORM_CONFIG);
    o[2] = s[3];
    o[3] = GPUCMD_HEADER(0u, 0xFu, GPUREG_VSH_FLOATUNIFORM_DATA) | 15u << 20;
    o[4] = s[2]; o[5] = s[1]; o[6] = s[0];
    for (r = 1; r < 4; r++) { u32 *q = o + 3 + r * 4; q[0] = s[r * 4 + 3]; q[1] = s[r * 4 + 2]; q[2] = s[r * 4 + 1]; q[3] = s[r * 4]; }
    o[19] = 0; /* (a command is an even number of words) */
    gpuCmdBufOffset += 20;
}

static shaderProgram_s *used = &prog;
static void use(shaderProgram_s *p) {
    if (used == p) return;
    used = p;
    C3D_BindProgram(p);
}

static void run(const void *base, unsigned first, unsigned n) {
    if (!n) return;
    kh1_n3ds_phase = 7;
    use(&prog);
    feed(base);
    C3D_DrawArrays(GPU_TRIANGLES, (int)first, gpu_trial == TRIAL_ONE_TRIANGLE ? 3 : (int)n);
    kh1_n3ds_phase = 3;
    gpu_stats.batches++;
    gpu_stats.tris += n / 3;
}

/* cut_room's: from whichever memory they lie in (few changes of the vertices' address) */
static void run_own(const Vert *v, unsigned n) {
    if (v >= vb && v < vb + VERT_MAX) run(vb, (unsigned)(v - vb), n);
    else run(spare, (unsigned)(v - spare), n);
}

void gpu_flush(const void *p, size_t n) {
    u32 was = kh1_n3ds_phase;
    kh1_n3ds_phase = 8;
    GSPGPU_FlushDataCache(p, (u32)n);
    kh1_n3ds_phase = was;
}

/* the texture, its place and the chip's state for a draw; false: nothing to draw with */
static bool ready(const Kf3Draw *d, int pal, const Vert *in);
static bool left_out(const Kf3Draw *d, const char *why);
static bool list_room(void);
static void run_own(const Vert *v, unsigned n);

/* a draw that names more matrices than the shader holds: its triangles copied in runs of at most MATS matrices, renumbered;
 * idx: 16-bit indices into in, none: in order.  mats: from matrix mlo on */
static void cut(const Kf3Draw *d, const float *mats, unsigned mlo, const Vert *in, const uint16_t *idx) {
    Vert *own = cut_room(d->nv);
    s8 at[64];
    unsigned n = 0, i, j, first = 0, o = 0;
    if (!own) { left_out(d, "the cut shapes' room"); return; }
    memset(at, -1, sizeof at);
    for (i = 0; i + 3 <= d->nv; i += 3) {
        const Vert *v[3];
        unsigned need = 0;
        for (j = 0; j < 3; j++) {
            v[j] = &in[idx ? idx[i + j] : i + j];
            if (at[v[j]->mi & 63] < 0) need++;
        }
        if (n + need > MATS) { if (!list_room()) { left_out(d, "the command list is full"); return; } run_own(own + first, o - first); first = o; n = 0; memset(at, -1, sizeof at); }
        for (j = 0; j < 3; j++) {
            unsigned m = v[j]->mi & 63;
            if (at[m] < 0) { matrix(n, mats + (m - mlo) * 16); at[m] = (s8)n++; }
            own[o] = *v[j];
            own[o].mi = (u8)((v[j]->mi & 0xC0) | (u8)at[m]);
            o++;
        }
    }
    gpu_stats.copied += d->nv;
    run_own(own + first, o - first);
}

/* the same for corners that lie in the picture's own memory, a triangle after another: renumbered where they are, no copy (the Destiny Islands
 * opening asked for 25,000 copies a picture, more than there is room for: Sora's hair and shoes were left out).  A corner's own number stays
 * in its spare bytes (0xC5 the mark) for a draw of the same corners again */
static void cut_there(const Kf3Draw *d, const float *mats, Vert *v) {
    const unsigned at0 = (unsigned)(v - (const Vert *)ring);
    s8 at[64];
    unsigned n = 0, i, j, first = 0;
    memset(at, -1, sizeof at);
    for (i = 0; i + 3 <= d->nv; i += 3) {
        unsigned need = 0, m[3];
        for (j = 0; j < 3; j++) {
            Vert *c = v + i + j;
            if (c->pad[1] != 0xC5) { c->pad[0] = c->mi; c->pad[1] = 0xC5; }
            m[j] = c->pad[0] & 63;
            if (at[m[j]] < 0) need++;
        }
        if (n + need > MATS) { if (!list_room()) { left_out(d, "the command list is full"); return; } run(ring, at0 + first, i - first); first = i; n = 0; memset(at, -1, sizeof at); }
        for (j = 0; j < 3; j++) {
            if (at[m[j]] < 0) { matrix(n, mats + m[j] * 16); at[m[j]] = (s8)n++; }
            v[i + j].mi = (u8)((v[i + j].pad[0] & 0xC0) | (u8)at[m[j]]);
        }
    }
    run(ring, at0 + first, i - first);
}

/* the chip reads one or the other form of vertex */
static void form(bool mesh) {
    C3D_AttrInfo *a = C3D_GetAttrInfo();
    unsigned i;
    AttrInfo_Init(a);
    if (mesh) {
        for (i = 0; i < 4; i++) AttrInfo_AddLoader(a, (int)i, GPU_FLOAT, 3);
        AttrInfo_AddLoader(a, 4, GPU_FLOAT, 2);
        AttrInfo_AddLoader(a, 5, GPU_UNSIGNED_BYTE, 4);
        AttrInfo_AddLoader(a, 6, GPU_UNSIGNED_BYTE, 4);
    } else {
        AttrInfo_AddLoader(a, 0, GPU_FLOAT, 3);
        AttrInfo_AddLoader(a, 1, GPU_FLOAT, 3);
        AttrInfo_AddLoader(a, 2, GPU_UNSIGNED_BYTE, 4);
        AttrInfo_AddLoader(a, 3, GPU_UNSIGNED_BYTE, 4);
    }
}

/* an effect's mesh (the sea, a waterfall: mesh.v.pica), its squares' corners placed and tested by the chip.  mats: the payload's 16 rows */
static void draw_mesh(const Kf3Draw *d, int pal, const float *mats, const void *verts, const uint16_t *idx) {
    float rows[64];
    C3D_BufInfo *b;
    unsigned i;
    if (d->nmat != 4) { left_out(d, "a mesh without its rows"); return; }
    if (!ready(d, pal, NULL)) return;
    memcpy(rows, mats, sizeof rows);
    rows[48] /= 4096; rows[49] /= 4096; rows[50] = 1.0f / 4096; rows[51] = 0; /* (the scroll and the texture words' unit) */
    C3D_CullFace(GPU_CULL_NONE);
    last_ok = false;
    for (i = 0; i < 4; i++) matrix(i, rows + i * 16);
    use(&mesh_prog);
    form(true);
    b = C3D_GetBufInfo();
    BufInfo_Init(b);
    BufInfo_Add(b, verts, 64, 7, 0x6543210);
    C3D_DrawElements(GPU_TRIANGLES, gpu_trial == TRIAL_ONE_TRIANGLE ? 3 : (int)d->nv, C3D_UNSIGNED_SHORT, idx);
    form(false);
    bound = NULL;
    kh1_n3ds_phase = 3;
    gpu_stats.draws++;
    gpu_stats.batches++;
    gpu_stats.tris += d->nv / 3;
    gpu_stats.kept += d->nv / 3;
}

/* a Gummi model that stays, lit by the chip (lit.v.pica).  mats: the projection, the light, then a row a material and one a scroll (natdraw.c) */
static bool lit_over; /* its alpha is over 0x80 somewhere (ready's glow) */
static void draw_lit(const Kf3Draw *d, int pal, const float *mats, const void *verts, const uint16_t *idx) {
    C3D_AttrInfo *a;
    C3D_BufInfo *b;
    unsigned i;
    if (d->nmat < 4 || d->nmat > MATS) { left_out(d, "a lit shape's rows"); return; }
    for (lit_over = false, i = 12; i < d->nmat * 4u && !lit_over; i++) lit_over = mats[i * 4 + 3] * mats[47] > 128.5f;
    if (!ready(d, pal, NULL)) return;
    kh1_n3ds_phase = 6;
    for (i = 0; i < d->nmat; i++) matrix(i, mats + i * 16);
    kh1_n3ds_phase = 7;
    use(&lit_prog);
    a = C3D_GetAttrInfo();
    AttrInfo_AddLoader(a, 4, GPU_FLOAT, 3);
    b = C3D_GetBufInfo();
    BufInfo_Init(b);
    BufInfo_Add(b, verts, 44, 5, 0x43210);
    C3D_DrawElements(GPU_TRIANGLES, gpu_trial == TRIAL_ONE_TRIANGLE ? 3 : (int)d->nv, C3D_UNSIGNED_SHORT, idx);
    form(false);
    bound = NULL;
    kh1_n3ds_phase = 3;
    gpu_stats.draws++;
    gpu_stats.batches++;
    gpu_stats.tris += d->nv / 3;
    gpu_stats.kept += d->nv / 3;
}

static bool short_now;
static bool sound(const float *m);
/* ---- a skinned shape that stays (natdraw.h "GPU-skinned P13 entries": Sora's own skin, the faces of the close-ups): a corner is up to five bones'
 * places of it, each weighed already, and their matrices' numbers (platform/vertex.h KH1GpuVertSk, Sk4, Sk5: 52, 88, 104 bytes).  The PS2's program
 * sums matrix x place over the bones.  Here every matrix is first brought to the first one's space, once a draw (what is left is a turn and a
 * move, 3 rows), each corner summed there, and the shape drawn by the one program with that first matrix: no limit on the bones, and
 * nothing new for the chip.  Worked out by nd13_core before, stream and all, every picture: half the game's core in the Destiny Islands
 * opening */
typedef struct { float x, y, z, w, s, t, q; u8 rgba[4], f, mi, mi2, mi3; float b2[4], b3[4], b4[4]; u8 mi4, mi5, pad[2]; float b5[4]; } SkVert;
_Static_assert(sizeof(SkVert) == 104, "KH1GpuVertSk5");
static bool invert(const float *m, double o[16]) {
    double a[4][8];
    int i, j, k;
    for (i = 0; i < 4; i++) for (j = 0; j < 8; j++) a[i][j] = j < 4 ? (double)m[i * 4 + j] : j - 4 == i;
    for (i = 0; i < 4; i++) {
        int p = i;
        double f;
        for (j = i + 1; j < 4; j++) if (__builtin_fabs(a[j][i]) > __builtin_fabs(a[p][i])) p = j;
        if (!(__builtin_fabs(a[p][i]) > 1e-30)) return false;
        if (p != i) for (k = 0; k < 8; k++) { double t = a[i][k]; a[i][k] = a[p][k]; a[p][k] = t; }
        f = 1.0 / a[i][i];
        for (k = 0; k < 8; k++) a[i][k] *= f;
        for (j = 0; j < 4; j++) if (j != i && a[j][i] != 0) { f = a[j][i]; for (k = i; k < 8; k++) a[j][k] -= f * a[i][k]; }
    }
    for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) o[i * 4 + j] = a[i][j + 4];
    return true;
}

/* A skinned shape wholly beside the picture is not bent and not drawn: in a close-up that is most of a body.  A corner's place is a mean of where each of
 * its bones would put it, so it lies among them: if every bone's box (its corners' places as that bone holds them) is on the wrong side of the same edge,
 * so is the shape.  The boxes are found once and kept by where the shape lies, with three of its corners to know it by */
int gpu_beside = 1; /* KH1_N3DS_BESIDE=0: all are bent */
#define BOX_SHAPES 1024u
#define BOX_BONES 6144u
typedef struct { float c[3], e[3]; u32 bone; } BoneBox;
typedef struct { const u8 *at; u32 n, sum; u16 first, bones; } BoxShape;
static BoxShape box_shape[BOX_SHAPES];
static BoneBox *box_bone;
static unsigned box_n, box_shapes;
static u32 box_sum(const u8 *v, unsigned n, unsigned size) {
    const u32 *a = (const u32 *)(const void *)v, *b = (const u32 *)(const void *)(v + n / 2 * size), *c = (const u32 *)(const void *)(v + (n - 1) * size);
    u32 h = size;
    unsigned i;
    for (i = 0; i < 13; i++) h = (h ^ a[i]) * 0x01000193u ^ (h >> 15), h = (h ^ b[i]) * 0x01000193u ^ (h >> 13), h = (h ^ c[i]) * 0x01000193u;
    return h;
}
static const BoxShape *box_of(const u8 *v, unsigned n, unsigned size) {
    const u32 sum = box_sum(v, n, size);
    unsigned k = ((u32)(uintptr_t)v >> 2 ^ n * 0x9E3779B1u >> 7) % BOX_SHAPES, i, j, tries;
    BoxShape *s;
    float lo[64][3], hi[64][3];
    u64 has = 0;
    for (tries = 0; tries < 8 && box_shape[k].at; tries++, k = (k + 1) % BOX_SHAPES)
        if (box_shape[k].at == v && box_shape[k].n == n) { if (box_shape[k].sum == sum) return &box_shape[k]; break; }
    if (!box_bone && !(box_bone = malloc(BOX_BONES * sizeof *box_bone))) { gpu_beside = 0; return NULL; }
    if (tries == 8 || box_n + 64 > BOX_BONES || box_shapes > BOX_SHAPES * 3 / 4) { /* full: all over again */
        memset(box_shape, 0, sizeof box_shape);
        box_n = box_shapes = 0;
        k = ((u32)(uintptr_t)v >> 2 ^ n * 0x9E3779B1u >> 7) % BOX_SHAPES;
    }
    for (i = 0; i < n; i++) {
        const SkVert *c = (const SkVert *)(v + i * size);
        const float *p[5] = { &c->x, c->b2, c->b3, c->b4, c->b5 };
        const u8 m[5] = { c->mi, c->mi2, c->mi3, size > 52 ? c->mi4 : 0, size > 88 ? c->mi5 : 0 };
        const unsigned bones = size > 88 ? 5 : size > 52 ? 4 : 2;
        for (j = 0; j < bones; j++) {
            const unsigned b = m[j] & 63;
            unsigned a;
            float r;
            if (p[j][3] == 0) continue;
            if (p[j][3] < 0) return NULL; /* (no mean then) */
            r = 1.0f / p[j][3];
            for (a = 0; a < 3; a++) {
                const float x = p[j][a] * r;
                if (!(has >> b & 1) || x < lo[b][a]) lo[b][a] = x;
                if (!(has >> b & 1) || x > hi[b][a]) hi[b][a] = x;
            }
            has |= 1ull << b;
        }
    }
    s = &box_shape[k];
    if (!s->at) box_shapes++;
    s->at = v; s->n = n; s->sum = sum; s->first = (u16)box_n; s->bones = 0;
    for (i = 0; i < 64; i++) if (has >> i & 1) {
        BoneBox *b = &box_bone[box_n++];
        for (j = 0; j < 3; j++) { b->c[j] = (hi[i][j] + lo[i][j]) * 0.5f; b->e[j] = (hi[i][j] - lo[i][j]) * 0.5f; }
        b->bone = i;
        s->bones++;
    }
    return s;
}
static bool beside(const Kf3Draw *d, const float *mats, unsigned mlo, const u8 *v, unsigned n) {
    const BoxShape *s;
    unsigned all = 15, i, p;
    if (!gpu_beside || !(s = box_of(v, n, d->stride)) || !s->bones) return false;
    for (i = 0; i < s->bones && all; i++) {
        const BoneBox *b = &box_bone[s->first + i];
        const float *m;
        if (b->bone < mlo || b->bone >= d->nmat) return false;
        m = mats + (b->bone - mlo) * 16;
        for (p = 0; p < 4; p++) if (all >> p & 1) { /* x < -w, x > w, y < -w, y > w */
            const float *q = m + (p >> 1) * 4, *w = m + 12;
            float g = p & 1 ? -1.0f : 1.0f, a0 = w[0] + g * q[0], a1 = w[1] + g * q[1], a2 = w[2] + g * q[2], a3 = w[3] + g * q[3];
            float most = a0 * b->c[0] + a1 * b->c[1] + a2 * b->c[2] + a3 + __builtin_fabsf(a0) * b->e[0] + __builtin_fabsf(a1) * b->e[1] + __builtin_fabsf(a2) * b->e[2];
            if (!(most < 0)) all &= ~(1u << p);
        }
    }
    return all != 0;
}

static unsigned by, own_by;       /* the draw's own fog (0x100 | F) and colour in place of its vertices', and what the chip was told last */
static void skinned(const Kf3Draw *d, const float *mats, unsigned mlo, const u8 *verts, const uint16_t *idx) {
    static float to[64][12]; /* each matrix in the first one's space, its three rows */
    const unsigned size = d->stride;
    unsigned lo = 0xFFFF, hi = 0, i, j, k, n, first;
    bool each;
    double inv[16];
    Vert *own;
    for (i = 0; i < d->nv; i++) { const unsigned v = idx[i]; if (v < lo) lo = v; if (v > hi) hi = v; }
    n = hi - lo + 1;
    if (d->nv < 3 || d->nmat > 64) return;
    /* corners far apart in memory (a chain whose parts were kept at different times): one after another as they are drawn.  Left out until
     * 2026-12-29: a piece of Riku's face in the Destiny Islands opening */
    each = n > d->nv * 2 + 64;
    if (each) n = d->nv;
    else if (beside(d, mats, mlo, verts + lo * size, n)) { gpu_stats.beside += n; return; }
    first = ((const SkVert *)(verts + (each ? idx[0] : lo) * size))->mi & 63;
    if (first < mlo || first >= d->nmat || !invert(mats + (first - mlo) * 16, inv)) { left_out(d, "a skin's first bone"); return; }
    if (!(own = cut_room(n + (lo && !each ? (d->nv * 2 + 31) / 32 : 0)))) { left_out(d, "the skins' room"); return; }
    for (i = mlo; i < d->nmat; i++) {
        const float *m = mats + (i - mlo) * 16;
        for (j = 0; j < 3; j++) for (k = 0; k < 4; k++)
            to[i][j * 4 + k] = (float)(inv[j * 4] * m[k] + inv[j * 4 + 1] * m[4 + k] + inv[j * 4 + 2] * m[8 + k] + inv[j * 4 + 3] * m[12 + k]);
    }
    for (i = 0; i < n; i++) {
        const SkVert *v = (const SkVert *)(verts + (each ? idx[i] : lo + i) * size);
        __builtin_prefetch((const u8 *)v + 4 * size); /* (a corner is three lines of the cache or four, each fetched from main memory) */
        __builtin_prefetch((const u8 *)v + 4 * size + 32);
        const float *m = to[v->mi & 63];
        float x = v->x, y = v->y, z = v->z, w = v->w, all = w;
        float X = m[0] * x + m[1] * y + m[2] * z + m[3] * w, Y = m[4] * x + m[5] * y + m[6] * z + m[7] * w, Z = m[8] * x + m[9] * y + m[10] * z + m[11] * w;
#define BONE(b, at) if ((w = v->b[3]) != 0) { m = to[v->at & 63]; x = v->b[0]; y = v->b[1]; z = v->b[2]; all += w; \
            X += m[0] * x + m[1] * y + m[2] * z + m[3] * w; Y += m[4] * x + m[5] * y + m[6] * z + m[7] * w; Z += m[8] * x + m[9] * y + m[10] * z + m[11] * w; }
        BONE(b2, mi2)
        if (size > 52) {
            BONE(b3, mi3)
            BONE(b4, mi4)
            if (size > 88) { BONE(b5, mi5) if (v->b5[3] == 1.0f && v->b5[0] == 0 && v->b5[1] == 0 && v->b5[2] == 0) all = 1.0f; } /* (several bones' share in one slot: host/port/natdraw.c skp_make) */
        }
#undef BONE
        if (all < 0.999f || all > 1.001f) { const float f = all > 0 ? 1.0f / all : 1.0f; X *= f; Y *= f; Z *= f; } /* (their weights are 1 together, but for a stray one) */
        own[i].x = X; own[i].y = Y; own[i].z = Z;
        own[i].s = v->s; own[i].t = v->t; own[i].q = v->q;
        memcpy(own[i].rgba, v->rgba, 4);
        own[i].f = v->f;
        own[i].mi = v->mi & 0xC0;
        own[i].pad[0] = own[i].pad[1] = 0;
    }
    if (lo && !each) { uint16_t *o = (uint16_t *)(void *)(own + n); for (i = 0; i < d->nv; i++) o[i] = (uint16_t)(idx[i] - lo); idx = o; }
    matrix(0, mats + (first - mlo) * 16);
    kh1_n3ds_phase = 7;
    if (each) { run_own(own, n); gpu_stats.skinned += n; return; }
    feed(own);
    use(&prog);
    C3D_DrawElements(GPU_TRIANGLES, gpu_trial == TRIAL_ONE_TRIANGLE ? 3 : (int)d->nv, C3D_UNSIGNED_SHORT, idx);
    kh1_n3ds_phase = 3;
    gpu_stats.batches++;
    gpu_stats.tris += d->nv / 3;
    gpu_stats.skinned += n;
}

/* ---- the same in the form the game's side packs it now (natdraw.c skp_make says how it lies): each place once, with the bones it has.  A picture's bent
 * places go to its own memory, 16 bytes a corner (x, y, z and the four small numbers the program wants), and the corners' S, T, Q stay where they are: the
 * chip reads the two side by side.  A draw may name several entries, joined; each is found by its corners' own numbers, and one beside the picture is
 * neither bent nor drawn */
#define KH1_VTX_SKP 16u /* platform/vertex.h KH1_VTX_SKP_STRIDE */
#define SK_ENTS 64u
#define SK_SPAN 4096u
typedef struct { unsigned lo, n; const u32 *w; bool seen; } SkEnt;
static struct {
    const float *mats; unsigned mlo, nmat;
    int first;             /* the bone whose space all are brought to, -1 none yet */
    double inv[16];
    float to[64][12];
    u64 have;
} skb;
static bool sk_first(unsigned b) {
    if (b < skb.mlo || b >= skb.nmat || !invert(skb.mats + (b - skb.mlo) * 16, skb.inv)) return false;
    skb.first = (int)b;
    skb.have = 0;
    return true;
}
static const float *sk_bone(unsigned b) {
    float *t = skb.to[b & 63];
    unsigned j, k;
    b &= 63;
    if (skb.have >> b & 1) return t;
    skb.have |= 1ull << b;
    if (b < skb.mlo || b >= skb.nmat) { memset(t, 0, 48); return t; }
    {
        const float *m = skb.mats + (b - skb.mlo) * 16;
        const double *inv = skb.inv;
        for (j = 0; j < 3; j++) for (k = 0; k < 4; k++)
            t[j * 4 + k] = (float)(inv[j * 4] * m[k] + inv[j * 4 + 1] * m[4 + k] + inv[j * 4 + 2] * m[8 + k] + inv[j * 4 + 3] * m[12 + k]);
    }
    return t;
}
static bool sk_beside(const u32 *w, const float *mats, unsigned mlo, unsigned nmat) {
    unsigned all = 15, i, p, n = w[1] & 0xFFFF;
    const u32 *x = w + 4;
    if (!gpu_beside || !n) return false;
    for (i = 0; i < n && all; i++, x += 7) {
        const float *c = (const float *)(const void *)(x + 1), *e = c + 3, *m;
        if (x[0] < mlo || x[0] >= nmat) return false;
        m = mats + (x[0] - mlo) * 16;
        for (p = 0; p < 4; p++) if (all >> p & 1) {
            const float *q = m + (p >> 1) * 4, *v = m + 12, g = p & 1 ? -1.0f : 1.0f;
            const float a0 = v[0] + g * q[0], a1 = v[1] + g * q[1], a2 = v[2] + g * q[2], a3 = v[3] + g * q[3];
            if (!(a0 * c[0] + a1 * c[1] + a2 * c[2] + a3 + __builtin_fabsf(a0) * e[0] + __builtin_fabsf(a1) * e[1] + __builtin_fabsf(a2) * e[2] < 0)) all &= ~(1u << p);
        }
    }
    return all != 0;
}
static bool sk_bend(const SkEnt *s, u32 *o) { /* true: the short program will do for it */
    u32 far = 0;
    static float at[256][4];
    const u32 *w = s->w, *x = w + 4 + (w[1] & 0xFFFF) * 7;
    const u8 *px = (const u8 *)(w + w[2]);
    unsigned runs = w[1] >> 16, rest = w[3] & 0x7FFF, i, k = 0;
    const u32 tail = (w[3] >> 24) << 8; /* f 0, the matrix 0 with its flag */
    for (; runs; runs--) {
        const float *m = sk_bone(*x & 63);
        unsigned n = *x++ >> 16;
        for (; n; n--, x += 3) {
            const float *p = (const float *)(const void *)x, a = p[0], b = p[1], c = p[2];
            float *t = at[k++ & 255];
            __builtin_prefetch(x + 24);
            t[0] = m[0] * a + m[1] * b + m[2] * c + m[3];
            t[1] = m[4] * a + m[5] * b + m[6] * c + m[7];
            t[2] = m[8] * a + m[9] * b + m[10] * c + m[11];
            memcpy(t + 3, &tail, 4);
        }
    }
    for (; rest; rest--) {
        const u32 code = *x++;
        unsigned n = code & 7;
        const u32 five = n == 5 ? *x++ : 0;
        float *t = at[k++ & 255], X = 0, Y = 0, Z = 0;
        for (i = 0; i < n; i++, x += 4) {
            const float *m = sk_bone(i == 4 ? five & 63 : code >> (3 + i * 6) & 63), *p = (const float *)(const void *)x, a = p[0], b = p[1], c = p[2], e = p[3];
            __builtin_prefetch(x + 24);
            X += m[0] * a + m[1] * b + m[2] * c + m[3] * e;
            Y += m[4] * a + m[5] * b + m[6] * c + m[7] * e;
            Z += m[8] * a + m[9] * b + m[10] * c + m[11] * e;
        }
        t[0] = X; t[1] = Y; t[2] = Z;
        memcpy(t + 3, &tail, 4);
    }
    for (i = 0; i < s->n; i++, o += 4) {
        const u32 *t = (const u32 *)(const void *)at[px[i]];
        const u32 a = t[0], b = t[1], c = t[2], e = t[3];
        o[0] = a; o[1] = b; o[2] = c; o[3] = e;
    }
    for (i = 0; i < k; i++) { /* (the largest, as bits: no number is larger than any) */
        const u32 *t = (const u32 *)(const void *)at[i];
        const u32 a = t[0] << 1, b = t[1] << 1, c = t[2] << 1;
        if (a > far) far = a;
        if (b > far) far = b;
        if (c > far) far = c;
    }
    return far < 0x48000000u << 1 && (w[3] >> 16 & 1); /* 131072 */
}
static void skin16(const Kf3Draw *d, const float *mats, unsigned mlo, const u32 *st, const uint16_t *idx) {
    extern u32 __ctru_linear_heap;
    static SkEnt ent[SK_ENTS];
    static struct { unsigned from, to; } seg[256];
    unsigned i = 0, k;
    bool sent = false;
    if (!by) { left_out(d, "a skin with its own colours"); return; }
    skb.mats = mats; skb.mlo = mlo; skb.nmat = d->nmat;
    skb.first = -1;
    while (i + 3 <= d->nv) { /* as many entries at a time as lie near enough each other */
        unsigned ne = 0, ns = 0, lo = ~0u, hi = 0;
        int cur = -1;
        bool open = false;
        for (; i + 3 <= d->nv; i += 3) {
            const unsigned a = idx[i];
            if (cur < 0 || a - ent[cur].lo >= ent[cur].n) {
                for (cur = (int)ne - 1; cur >= 0 && a - ent[cur].lo >= ent[cur].n; cur--) ;
                if (cur < 0) {
                    const u32 h = st[a * 4 + 3];
                    SkEnt s = { a - (h & 0xFFFF), h >> 16, NULL, false };
                    s.w = st + (s.lo + s.n) * 4;
                    if ((h & 0xFFFF) > a || !s.n || s.n > 256 || (s.w[0] & 0xFFFF0000u) != 0xB0C00000u) { left_out(d, "a skin that is none"); return; }
                    s.seen = !sk_beside(s.w, mats, mlo, d->nmat);
                    if (s.seen) {
                        const unsigned l = s.lo < lo ? s.lo : lo, m = s.lo + s.n > hi ? s.lo + s.n : hi;
                        if (ne && lo != ~0u && m - l > SK_SPAN) break;
                        if (ne == SK_ENTS) break;
                        lo = l; hi = m;
                        gpu_stats.skinned += s.w[0] & 0xFFFF;
                    } else { if (ne == SK_ENTS) break; gpu_stats.beside += s.n; }
                    ent[ne] = s;
                    cur = (int)ne++;
                }
            }
            if (!ent[cur].seen) { open = false; continue; }
            if (!open) { if (ns == 256) break; seg[ns].from = i; ns++; open = true; }
            seg[ns - 1].to = i + 3;
        }
        if (ns) {
            u32 *own = (u32 *)(void *)cut_room(((hi - lo) * 16 + 31) / 32);
            bool shorter = short_now;
            const u8 *base = (const u8 *)own - lo * 16;
            if (!own) { left_out(d, "the skins' room"); return; }
            if (base < (const u8 *)__ctru_linear_heap) { left_out(d, "the skins' place"); return; }
            for (k = 0; k < ne; k++) if (ent[k].seen) {
                const u32 *w = ent[k].w;
                if (skb.first < 0 && !sk_first((w[1] >> 16 ? w[4 + (w[1] & 0xFFFF) * 7] : w[4 + (w[1] & 0xFFFF) * 7] >> 3) & 63)) { left_out(d, "a skin's first bone"); return; }
                if (!sk_bend(&ent[k], own + (ent[k].lo - lo) * 4)) shorter = false;
            }
            matrix(0, mats + ((unsigned)skb.first - mlo) * 16);
            if (weigh && drawn) { /* how much of the screen they cover, from a few of them, as any other draw (without this no face or hair ever came into the fast memory) */
                static Vert few[30];
                Kf3Draw part_ = *d;
                const float was = drawn->now;
                unsigned all = 0, j, n = 0;
                for (k = 0; k < ns; k++) all += (seg[k].to - seg[k].from) / 3;
                for (k = 0, j = 0; k < ns && n < 30; k++) {
                    const unsigned tris = (seg[k].to - seg[k].from) / 3, step = all / 10 + 1;
                    for (; j < tris && n < 30; j += step) {
                        unsigned q;
                        for (q = 0; q < 3; q++, n++) {
                            const float *p = (const float *)(const void *)(own + (idx[seg[k].from + j * 3 + q] - lo) * 4);
                            few[n].x = p[0]; few[n].y = p[1]; few[n].z = p[2]; few[n].mi = (u8)skb.first;
                        }
                    }
                    j -= j < tris ? j : tris;
                }
                part_.nv = n;
                if (n) { warm(drawn, &part_, mats, mlo, few, NULL); drawn->now = was + (drawn->now - was) * (float)all / (float)(n / 3); if (fade_with) fade_with->now = drawn->now; }
            }
            kh1_n3ds_phase = 7;
            use(shorter && sound(mats + ((unsigned)skb.first - mlo) * 16) ? &short_prog[SHORT_S] : &prog);
            corners(base, 16, 2, 0x30, st, 16, 2, 0x21); /* the place, and the fog and matrix numbers; S, T, Q, and what lies in the colour's place counts for nothing (the draw's own) */
            for (k = 0; k < ns; k++) {
                if (!list_room()) { left_out(d, "the command list is full"); break; }
                C3D_DrawElements(GPU_TRIANGLES, (int)(seg[k].to - seg[k].from), C3D_UNSIGNED_SHORT, idx + seg[k].from);
                gpu_stats.batches++;
                gpu_stats.tris += (seg[k].to - seg[k].from) / 3;
            }
            kh1_n3ds_phase = 3;
            bound = NULL;
            sent = true;
        }
    }
    (void)sent;
}

/* The map comes as long lists that are kept (cmdbuf.c natjc), chosen a cell at a time by what lies before the eye: at Destiny Islands 36 % of its triangles
 * were beside the picture, 19 to 29 % elsewhere, at 0.36 ms of the chip a thousand.  So a list is cut in parts of 96 triangles, each with the box around its
 * corners, found once a list (its number is its own: a list made again is another), and the parts beside the picture or behind the eye are not drawn */
int gpu_parts = 1; /* KH1_N3DS_PARTS=0: whole */
#define PART 288u
#define LISTS 512u
#define PARTS 3072u
typedef struct { float c[3], e[3]; } PartBox;
typedef struct { u32 list; const uint16_t *idx; u16 first, n; u8 mi; } PartList;
static PartList part_list[LISTS];
static PartBox *part_box;
static unsigned parts_n, lists_n;
static const PartList *parts_of(const Kf3Draw *d, u32 list, const Vert *v, const uint16_t *idx) {
    unsigned k = (list * 0x9E3779B1u ^ (u32)(uintptr_t)idx >> 4) % LISTS, i, j, a;
    const unsigned n = (d->nv + PART - 1) / PART;
    PartList *l;
    for (i = 0; i < LISTS && part_list[k].list; i++, k = (k + 1) % LISTS)
        if (part_list[k].list == list && part_list[k].idx == idx) return &part_list[k];
    if (!part_box && !(part_box = malloc(PARTS * sizeof *part_box))) { gpu_parts = 0; return NULL; }
    if (n > PARTS) return NULL;
    if (lists_n >= LISTS * 3 / 4 || parts_n + n > PARTS) { /* full: all over again */
        memset(part_list, 0, sizeof part_list);
        lists_n = parts_n = 0;
        k = (list * 0x9E3779B1u ^ (u32)(uintptr_t)idx >> 4) % LISTS;
    }
    l = &part_list[k];
    lists_n++;
    l->list = list; l->idx = idx; l->first = (u16)parts_n; l->n = (u16)n; l->mi = v[idx[0]].mi & 63;
    for (i = 0; i < n; i++) {
        PartBox *b = &part_box[parts_n + i];
        const unsigned to = (i + 1) * PART < d->nv ? (i + 1) * PART : d->nv;
        float lo[3], hi[3];
        for (j = i * PART; j < to; j++) {
            const Vert *c = &v[idx[j]];
            const float p[3] = { c->x, c->y, c->z };
            if ((c->mi & 63) != l->mi) { l->n = 0; return l; } /* (more matrices than one: not the map's) */
            for (a = 0; a < 3; a++) {
                if (j == i * PART || p[a] < lo[a]) lo[a] = p[a];
                if (j == i * PART || p[a] > hi[a]) hi[a] = p[a];
            }
        }
        for (a = 0; a < 3; a++) { b->c[a] = (hi[a] + lo[a]) * 0.5f; b->e[a] = (hi[a] - lo[a]) * 0.5005f + 1e-3f; }
    }
    parts_n += n;
    return l;
}
/* the parts of a kept list that can be seen, neighbours together */
static void draw_parts(const Kf3Draw *d, const float *mats, unsigned mlo, const PartList *l, const uint16_t *idx) {
    const float *m = mats + ((int)l->mi - (int)mlo) * 16;
    float pl[5][4];
    unsigned i, p, from = 0, open = 0, sent = 0;
    for (i = 0; i < 4; i++) { pl[0][i] = m[12 + i] + m[i]; pl[1][i] = m[12 + i] - m[i]; pl[2][i] = m[12 + i] + m[4 + i]; pl[3][i] = m[12 + i] - m[4 + i]; pl[4][i] = m[12 + i]; }
    for (i = 0; i <= l->n; i++) {
        bool seen = i < l->n;
        if (seen) {
            const PartBox *b = &part_box[l->first + i];
            for (p = 0; p < 5 && seen; p++) {
                const float *q = pl[p];
                if (q[0] * b->c[0] + q[1] * b->c[1] + q[2] * b->c[2] + q[3] + __builtin_fabsf(q[0]) * b->e[0] + __builtin_fabsf(q[1]) * b->e[1] + __builtin_fabsf(q[2]) * b->e[2] < 0) seen = false;
            }
        }
        if (seen && !open) { from = i * PART; open = 1; }
        else if (!seen && open) {
            const unsigned to = i * PART < d->nv ? i * PART : d->nv;
            if (!list_room()) { left_out(d, "the command list is full"); return; }
            C3D_DrawElements(GPU_TRIANGLES, (int)(to - from), C3D_UNSIGNED_SHORT, idx + from);
            gpu_stats.batches++;
            sent += to - from;
            open = 0;
        }
    }
    gpu_stats.tris += sent / 3;
    gpu_stats.kept += sent / 3;
    gpu_stats.unseen += (d->nv - sent) / 3;
}

/* 2027-01-02: only the triangles that can show.  Destiny Islands from Riku's islet is 50,384 triangles; 9,684 lie outside the picture, 15,654 are turned
 * away, and the chip takes as long for each as for one that is seen (the owner's console: 1.88 ms for 4,096 turned away, 1.84 for as many over the picture).
 * The drawing thread has time to spare there, but not for each corner anew (that took 1.6 us a triangle, 56 ms a picture).  So what does not change is
 * worked out once for each piece of the map and of a body: parts of up to 32 triangles that hang on one matrix, with the box around them, and of each
 * triangle the way it faces and how far its plane lies from the box's middle, 8 bytes.  In a picture: a part outside goes as a whole; else the eye as
 * whole numbers from the part's middle, and two instructions say on which side of a triangle's plane it is.  The triangles that stay keep their order,
 * in a list of the picture's own.  (Since 2027-01-02 what stays the same is kept for each matrix of a piece, not for each part: a body's parts are
 * eight triangles long in the mean, and the eye was worked out for every one of them.)  A triangle between two bones has no side that is known, and one
 * smaller than a dot of the screen may lie between the middles of them all: these are looked at by their corners (trim_fine), the small ones only where
 * a piece is so far off that many are.  A picture for two eyes has one list: only what neither sees goes, and none by its corners.  A joined list of the map is new whenever the camera moves, its runs are not:
 * cmdbuf.c says behind the list which they are (JC_LEN).
 * A piece's memory may be another's the next time.  What it was made from is summed, and asked again when memory of its pages was freed (then for some
 * pictures on: who had it may be drawn a last time after that), and when it was not in the picture before */
#include <arm_acle.h>
/* (the lists lie behind the picture's own corners, where up to build 61 of 1,664 KiB at most 1,009 were used: two places of their own for them took 384 KiB from
 * the textures, and on Destiny Islands the display's were made smaller for it) */
#define TRIM_MIN 72u
#define TP_TRIS 32u
#define TP_PIECES 4096u /* (a power of two) */
#define TP_BUCKETS 2048u
#define TP_NEW 3000u    /* triangles worked out in a picture at most */
#define TP_NONE 0xFFFFu
enum { KH1_PAGES = 64 }; /* (natdraw.h KH1_NATVB_PAGES) */
typedef struct { float c[3], e[3], r, edge; } TrimBox; /* edge: a triangle's longest side, in the mean */
typedef struct { u8 n, mi, slot, two; } TrimPart; /* so many triangles; slot: the matrix's box among the piece's own; two: between bones */
typedef struct { const uint16_t *idx; const Vert *verts; u32 sum, epoch, tri; u16 part, parts, box, boxes, n, next, used, freed, vmin, vn, near_at, near_born; u8 pa, pb, live, slots, near; } TrimPiece; /* boxes: one for each matrix (slots), then, if there is only one, one for each part */
typedef struct { u32 draw; float ab[3][3], eye[3], side, dots, apart; } TrimView; /* of a matrix: its rows for x, y and w without signs, where the eye is, and how many dots one unit is at w = 1; apart: each of two eyes from there */
typedef struct { u32 go, e0, e1; s32 least; u8 how; bool fine; const TrimView *w; } TrimSlot; /* how: 0 all stay, 1 to be looked at, 2 outside */
typedef struct { u32 tag; s32 x, y; u32 out; } TrimAt; /* 1/32 of a dot from the picture's middle; the sides it is outside of; 16: behind the eye or far off; 32: of no matrix here */
int gpu_trim_fine; /* KH1_N3DS_TRIMFINE, a test: 1 those between two bones, 2 the small ones.  Off: a fifth fewer triangles on the island for 15 ms more of this thread (emulator) */
static float trim_dots = 2.0f; /* (KH1_N3DS_TRIMDOTS) as small as this in the mean, and a piece's triangles are looked at by their corners */
static TrimAt *trim_c;
static u32 trim_tag, trim_go_n;
static float trim_hx, trim_hy, trim_deep; /* trim_deep: how far two eyes' pictures are moved each (eye_row), 0 for one */
static TrimPiece *tp; /* a ring: the oldest makes way */
static u16 *tp_bucket;
static TrimPart *tp_part;
static TrimBox *tp_box;
static u32 (*tp_tri)[2];
static u32 tp_tris, tp_parts, tp_boxes, tp_head, tp_n, tp_tri_at, tp_part_at, tp_box_at;
static TrimSlot *trim_slot;
static TrimView *trim_view; /* by the matrix's number; of the draw that is in it: all of a land's runs hang on the same one */
extern u8 *kh1_natvb_mem;
extern u32 kh1_natvb_bytes;
extern volatile u32 kh1_natvb_page_epoch[];
/* ---- corners in the chip's own memory (2027-01-02).  The owner's console, 2026-12-30 (probe1.txt): 4,096 triangles that share their corners take the chip
 * 0.77 ms when those lie in main memory and 0.49 in its own; in the game, where they are read out of order, a corner costs two and a half times as much
 * as there.  All that is drawn on Destiny Islands is 1.6 MiB of corners, strewn over the 5.6 of the store.  So the pieces trim knows, whose triangles it
 * writes down anew for each picture, have their corners close together in a part of the chip's memory as well, each copied there once by the chip, and
 * the lists name them there.  A draw has one place for all its corners: it is read there when all of its pieces are, and its pieces are only asked for
 * when all of them fit.  The textures want that memory too, and which of the two is worth more there only the console knows: so where much is drawn and the
 * textures have room elsewhere, the chip is asked.  Some seconds as it was, some with the corners there and the textures that show least put out, twice
 * over; what took the chip less time stays as long as the room does.  A piece that changes is copied again (trim_piece knows), one that goes gives its place back; that is used again from the next
 * picture on, and the chip takes what it is given in turn */
#define NEAR_UNIT 16u      /* corners */
#define NEAR_MOST 4096u    /* units: 2 MiB, as far as 16 bits name corners */
int gpu_near; /* KH1_N3DS_NEAR=1, a test: on; 2, each piece compared with the store now and then as well; 3, and always found better.  Off until the owner's
               * console has said what it would bring (probe3.txt, below): the emulator does not know what the chip's memory is worth */
unsigned gpu_near_kib = 1024; /* KH1_N3DS_NEARKB, at most */
unsigned gpu_near_n[8];       /* corners named: near, by lists not all near, of other draws; pieces copied; no room; pieces compared, of them not the same */
struct { float ms, ktris; unsigned n; } gpu_near_ab[2]; /* the chip's time as it was and with them, of the last trial */
static Vert *near_mem;
static u32 near_units, near_free, near_from;
static struct { u8 *at; u32 bytes; } near_part[24]; /* what is free lies in gaps between targets and textures: all of them within 2 MiB, as far as a list's numbers reach from one place */
static unsigned near_parts;
static u32 near_map[NEAR_MOST / 32];
static struct { const Vert *from; u32 at, n; } near_job[96];
static unsigned near_jobs, near_swept;
static enum { NEAR_IDLE, NEAR_WITHOUT, NEAR_OUT, NEAR_WITH, NEAR_KEPT, NEAR_OFF } near_is;
static unsigned near_since, near_round, near_room; /* the picture its state began in; how often both were tried; the room's first picture */
static bool near_now;
static void near_mark(u32 at, u32 n, bool on) { for (; n; n--, at++) if (on) near_map[at >> 5] |= 1u << (at & 31); else near_map[at >> 5] &= ~(1u << (at & 31)); }
static u32 near_units_of(const TrimPiece *p) { return (p->vn + NEAR_UNIT - 1u) / NEAR_UNIT; }
static void near_let_go(TrimPiece *p) { if (p->near) { near_mark(p->near_at / NEAR_UNIT, near_units_of(p), false); near_free += near_units_of(p); p->near = 0; } }
static bool near_take(TrimPiece *p) {
    const u32 need = near_units_of(p);
    u32 i, run = 0, tried;
    if (p->near) return true;
    if (!need || near_jobs == 96) return false;
    if (need > near_free) return false;
    for (i = near_from, tried = 0; tried < near_units + need; tried++) {
        if (i == near_units) { i = 0; run = 0; }
        run = near_map[i >> 5] >> (i & 31) & 1 ? 0 : run + 1;
        i++;
        if (run == need) {
            near_mark(i - need, need, true);
            near_free -= need;
            near_from = i;
            p->near = 1; p->near_at = (u16)((i - need) * NEAR_UNIT); p->near_born = (u16)frame;
            near_job[near_jobs].from = p->verts + p->vmin; near_job[near_jobs].at = p->near_at; near_job[near_jobs++].n = p->vn;
            return true;
        }
    }
    return false;
}
static void near_sweep(void) { /* what was not drawn for some pictures leaves, once a picture at most */
    unsigned i;
    if (near_swept == frame || !tp) return;
    near_swept = frame;
    for (i = 0; i < tp_n; i++) { TrimPiece *p = &tp[(tp_head + i) & (TP_PIECES - 1)]; if (p->near && (u16)(frame - p->used) > 8) near_let_go(p); }
}
static void near_give(void) {
    unsigned i;
    if (!near_mem) return;
    if (tp) for (i = 0; i < tp_n; i++) tp[(tp_head + i) & (TP_PIECES - 1)].near = 0;
    for (i = 0; i < near_parts; i++) vramFree(near_part[i].at); /* (who gets the place is written there by the chip, after the pictures it has in hand) */
    near_parts = 0;
    near_mem = NULL; near_there_ = NULL; near_jobs = 0;
}
#define NEAR_SPARE (256u * 1024) /* stays free for a target to come */
static bool near_find(void) {
    const u32 reach = NEAR_MOST * NEAR_UNIT * sizeof(Vert);
    u32 size, sum, best = 0, left;
    unsigned i, k, from = 0, n = 0;
    for (size = 1024 * 1024; size >= 32 * 1024; size /= 2)
        while (n < 24 && vramSpaceFree() >= size + NEAR_SPARE && size <= gpu_near_kib * 1024 && (near_part[n].at = vramAlloc(size))) near_part[n++].bytes = size;
    for (i = 1; i < n; i++) for (k = i; k && near_part[k].at < near_part[k - 1].at; k--) { const u8 *const a = near_part[k].at; const u32 b = near_part[k].bytes; near_part[k] = near_part[k - 1]; near_part[k - 1].at = (u8 *)(uintptr_t)a; near_part[k - 1].bytes = b; }
    for (i = 0; i < n; i++) { /* from which of them on do most lie in reach */
        for (sum = 0, k = i; k < n && near_part[k].at + near_part[k].bytes <= near_part[i].at + reach; k++) sum += near_part[k].bytes;
        if (sum > best) { best = sum; from = i; }
    }
    left = best >= gpu_near_kib * 1024 * 3 / 4 ? gpu_near_kib * 1024 : 0;
    near_mem = left ? (Vert *)(((uintptr_t)near_part[from].at + 511) & ~(uintptr_t)511) : NULL; /* (the units count from here) */
    near_units = NEAR_MOST; near_free = near_from = 0; near_parts = 0;
    memset(near_map, 0xFF, sizeof near_map);
    for (i = 0; i < n; i++) {
        u8 *const at = near_part[i].at;
        const u32 b = near_part[i].bytes;
        if (i < from || !left || at + b > (u8 *)near_mem + reach) { vramFree(at); continue; }
        left = b > left ? 0 : left - b;
        { /* whole units of it */
            const u32 one = NEAR_UNIT * sizeof(Vert), a0 = at < (u8 *)near_mem ? 0 : ((u32)(at - (u8 *)near_mem) + one - 1) / one, a1 = (u32)(at + b - (u8 *)near_mem) / one;
            near_mark(a0, a1 - a0, false);
            near_free += a1 - a0;
        }
        near_part[near_parts].at = at; near_part[near_parts++].bytes = b;
    }
    if (near_mem && !near_parts) near_mem = NULL;
    return near_mem != NULL;
}
/* as a picture begins, before its first draw: what was asked for in the one before */
static void near_to(int is) { near_is = is; near_since = frame; near_makes_room = is == NEAR_OUT; }
static bool near_put_out(void) { /* some of the textures that show least leave the chip's memory; their places are free two pictures on */
    unsigned i, k;
    for (k = 0; k < 4; k++) {
        Tex *o = NULL;
        for (i = 0; i < ntex; i++) if (tex[i].bytes && tex[i].vram && (!o || worth(&tex[i]) < worth(o))) o = &tex[i];
        if (!o || linearSpaceFree() < o->bytes + 1024 * 1024 || !move(o, false)) return k != 0;
    }
    return true;
}
static void near_turn(void) {
    const unsigned at = frame - near_since, ab = near_is == NEAR_WITH;
    const bool heavy = gpu_stats.tris + trim_out >= (unsigned)gpu_trim;
    unsigned i;
    if (!gpu_near || gpu_trying) return;
    if (near_room != dark_at || (near_unwanted && near_mem)) { /* another room; or a target needs the place */
        if (near_mem) { near_give(); printf("kh1-n3ds: picture %u: corners in the chip's memory: %s\n", frame, near_room != dark_at ? "another room" : "a target needs the place"); }
        near_to(near_room != dark_at ? NEAR_IDLE : NEAR_OFF);
        near_room = dark_at;
    }
    near_unwanted = false;
    switch (near_is) {
    case NEAR_IDLE: /* the room's textures need some seconds to go in */
        if (frame % 32 || !heavy || frame - dark_at < 180 || linearSpaceFree() < gpu_near_kib * 1024 + 2048 * 1024) break;
        memset(gpu_near_ab, 0, sizeof gpu_near_ab); near_round = 0;
        near_to(NEAR_WITHOUT);
        break;
    case NEAR_WITHOUT: case NEAR_WITH:
        if (!heavy && at < 400) { near_since++; break; } /* (the clock stands while there is little to draw) */
        if (at >= 48 && at < 112 && heavy) { /* (the time is an earlier picture's; the first second is the moving's) */
            gpu_near_ab[ab].ms += C3D_GetDrawingTime(); gpu_near_ab[ab].ktris += gpu_stats.tris * 0.001f; gpu_near_ab[ab].n++;
        }
        if (at < 112) break;
        if (!ab) { near_to(NEAR_OUT); break; }
        if (++near_round < 2) { near_give(); near_to(NEAR_WITHOUT); break; }
        { /* by the triangle, and what a picture costs without any (2.3 ms): the camera does not stand still */
            const float a = gpu_near_ab[0].ms / (gpu_near_ab[0].ktris * 0.76f + gpu_near_ab[0].n * 2.3f + 0.001f), b = gpu_near_ab[1].ms / (gpu_near_ab[1].ktris * 0.76f + gpu_near_ab[1].n * 2.3f + 0.001f);
            const bool better = gpu_near == 3 || b < a * 0.97f;
            printf("kh1-n3ds: picture %u: corners in the chip's memory: as it was %.2f ms a picture of %.1f thousand triangles, with them %.2f of %.1f (%u and %u pictures): %s\n", frame,
                   gpu_near_ab[0].ms / (gpu_near_ab[0].n + 0.001f), gpu_near_ab[0].ktris / (gpu_near_ab[0].n + 0.001f), gpu_near_ab[1].ms / (gpu_near_ab[1].n + 0.001f), gpu_near_ab[1].ktris / (gpu_near_ab[1].n + 0.001f),
                   gpu_near_ab[0].n, gpu_near_ab[1].n, better ? "they stay" : "they go");
            if (!better) near_give();
            near_to(better ? NEAR_KEPT : NEAR_OFF);
        }
        break;
    case NEAR_OUT: /* until there is room for most of them */
        if (at % 4 == 0) {
            if (near_find()) {
                near_there_ = near_mem; near_jobs = 0;
                printf("kh1-n3ds: picture %u: corners in the chip's memory: room for %lu KiB in %u pieces\n", frame, near_free * NEAR_UNIT * sizeof(Vert) >> 10, near_parts);
                near_to(NEAR_WITH);
            } else if (at > 120 || !near_put_out()) { printf("kh1-n3ds: picture %u: corners in the chip's memory: no room to be had\n", frame); near_to(NEAR_OFF); }
        }
        break;
    case NEAR_KEPT: if (trim_idle > 900 || linearSpaceFree() < 768 * 1024) { near_give(); near_to(NEAR_OFF); } break;
    case NEAR_OFF: if (at > 3600) near_to(NEAR_IDLE); break; /* (two minutes on, if it is still the same room) */
    }
    near_now = near_mem != NULL;
    for (i = 0; i < near_jobs; i++) C3D_SyncTextureCopy((u32 *)(uintptr_t)near_job[i].from, 0, (u32 *)(void *)(near_mem + near_job[i].at), 0, near_job[i].n * sizeof(Vert), GX_TRANSFER_RAW_COPY(1));
    gpu_near_n[3] += near_jobs;
    near_jobs = 0;
    if (gpu_near >= 2 && frame % 32 == 20 && tp && near_mem) for (i = 0; i < tp_n; i++) { /* (the chip has done with the copy long ago) */
        const TrimPiece *p = &tp[(tp_head + i) & (TP_PIECES - 1)];
        if (!p->near || (u16)(frame - p->near_born) < 8 || (u16)(frame - p->used) > 1) continue;
        gpu_near_n[5]++;
        if (memcmp(p->verts + p->vmin, near_mem + p->near_at, p->vn * sizeof(Vert)) && gpu_near_n[6]++ < 8) printf("kh1-near: picture %u: a piece of %u corners is not what the store has\n", frame, p->vn);
    }
}
static void trim_give(void) {
    unsigned i;
    if (tp) for (i = 0; i < tp_n; i++) near_let_go(&tp[(tp_head + i) & (TP_PIECES - 1)]);
    free(tp); free(tp_bucket); free(tp_part); free(tp_box); free(tp_tri); free(trim_slot); free(trim_view); free(trim_c);
    tp = NULL; tp_bucket = NULL; tp_part = NULL; tp_box = NULL; tp_tri = NULL; trim_slot = NULL; trim_view = NULL; trim_c = NULL;
    tp_head = tp_n = tp_tri_at = tp_part_at = tp_box_at = 0;
}
void *kh1_n3ds_keep_alloc(unsigned long n); /* main.c */
static bool trim_there(void) { return tp != NULL; }
static bool trim_take(void) {
    if (tp) return true;
    gpu_trim_wrong = getenv("KH1_N3DS_TRIMWRONG") != NULL;
    trim_check = getenv("KH1_N3DS_TRIMCHECK") != NULL;
    if (getenv("KH1_N3DS_TRIMBODIES")) gpu_trim_bodies = atoi(getenv("KH1_N3DS_TRIMBODIES"));
    if (getenv("KH1_N3DS_TRIMFINE")) gpu_trim_fine = atoi(getenv("KH1_N3DS_TRIMFINE"));
    if (getenv("KH1_N3DS_TRIMDOTS")) trim_dots = (float)atof(getenv("KH1_N3DS_TRIMDOTS"));
    if ((int)(frame - trim_again) < 0) return false;
    for (tp_tris = 49152; tp_tris >= 24576; tp_tris /= 2) {
        tp_parts = tp_tris / 5; tp_boxes = tp_tris / 16;
        /* (like all that is only kept to save work: never from the block set aside for the game) */
        tp = kh1_n3ds_keep_alloc(TP_PIECES * sizeof *tp); tp_bucket = kh1_n3ds_keep_alloc(TP_BUCKETS * 2); tp_part = kh1_n3ds_keep_alloc(tp_parts * sizeof *tp_part);
        tp_box = kh1_n3ds_keep_alloc(tp_boxes * sizeof *tp_box); tp_tri = kh1_n3ds_keep_alloc(tp_tris * 8); trim_slot = kh1_n3ds_keep_alloc(64 * sizeof *trim_slot); trim_view = kh1_n3ds_keep_alloc(64 * sizeof *trim_view); trim_c = kh1_n3ds_keep_alloc(256 * sizeof *trim_c);
        if (tp) memset(tp, 0, TP_PIECES * sizeof *tp);
        if (trim_slot) memset(trim_slot, 0, 64 * sizeof *trim_slot);
        if (trim_view) memset(trim_view, 0, 64 * sizeof *trim_view);
        if (trim_c) memset(trim_c, 0, 256 * sizeof *trim_c);
        if (tp && tp_bucket && tp_part && tp_box && tp_tri && trim_slot && trim_view && trim_c) { memset(tp_bucket, 0xFF, TP_BUCKETS * 2); gpu_trim_back = 0; /* (a refusal of these is none of the game's) */ trim_since = frame; printf("kh1-n3ds: trim: room for %lu triangles\n", tp_tris); return true; }
        trim_give();
    }
    trim_again = frame + 600;
    return false;
}
static u32 trim_sum(const uint16_t *idx, const Vert *v, unsigned n) {
    u32 h = n;
    unsigned i;
    for (i = 0; i < n * 3; i += 3) {
        const u32 *w = (const u32 *)(const void *)&v[idx[i]];
        h = (h ^ (idx[i] | (u32)idx[i + 1] << 16)) * 0x01000193u + idx[i + 2];
        h = (h ^ w[0]) * 0x9E3779B1u + w[1];
        h = (h ^ h >> 15 ^ w[2]) * 0x85EBCA6Bu + v[idx[i]].mi;
    }
    return h;
}
static unsigned trim_bucket(const uint16_t *idx, unsigned n) { return ((((u32)(uintptr_t)idx >> 1) + n) * 0x9E3779B1u) >> 21; }
static void trim_drop_oldest(void) {
    TrimPiece *o = &tp[tp_head];
    u16 *at = &tp_bucket[trim_bucket(o->idx, o->n)];
    while (*at != tp_head) at = &tp[*at].next;
    *at = o->next;
    near_let_go(o);
    o->live = 0;
    tp_head = (tp_head + 1) & (TP_PIECES - 1);
    tp_n--;
}
static unsigned trim_page(const void *p) { const u32 at = (u32)((const u8 *)p - kh1_natvb_mem), size = kh1_natvb_bytes / KH1_PAGES; return at < kh1_natvb_bytes && size ? at / size : 0; }
/* room for so many in the three rings: from the place after the newest on, past the end from the start.  The oldest in the way goes if it was not drawn of
 * late; one that is still drawn stays where it is and counts as new, and the place is looked for behind it.  (Until the second test of build 61 the oldest
 * always went: the island's 48,114 triangles a picture in room for 49,152, and what went was always what came next, 3,000 worked out anew each time) */
static void trim_keep_oldest(void) {
    const unsigned from = tp_head, to = (tp_head + tp_n) & (TP_PIECES - 1);
    TrimPiece *o = &tp[from];
    u16 *at = &tp_bucket[trim_bucket(o->idx, o->n)];
    while (*at != from) at = &tp[*at].next;
    *at = (u16)to;
    tp[to] = *o;
    o->live = 0;
    tp_head = (tp_head + 1) & (TP_PIECES - 1);
    tp_tri_at = tp[to].tri + tp[to].n; tp_part_at = tp[to].part + tp[to].parts; tp_box_at = tp[to].box + tp[to].boxes;
}
/* (by where it begins, not by what it covers: one between bones all through has no boxes, and the next one's would be written over) */
#define IN_WAY(w, at, len) (o->w >= (at) && o->w < (at) + (len))
static bool trim_room(unsigned n, unsigned parts, unsigned boxes) {
    bool again = false;
    if (n > tp_tris / 4 || parts > tp_parts / 4 || boxes > tp_boxes / 4) return false;
    for (;;) {
        const TrimPiece *o = &tp[tp_head];
        const bool end = tp_tri_at + n > tp_tris || tp_part_at + parts > tp_parts || tp_box_at + boxes > tp_boxes;
        if (tp_n && (end ? o->tri >= tp_tri_at || o->part >= tp_part_at || o->box >= tp_box_at
                         : tp_n == TP_PIECES || IN_WAY(tri, tp_tri_at, n) || IN_WAY(part, tp_part_at, parts) || IN_WAY(box, tp_box_at, boxes))) {
            if ((u16)(frame - o->used) > 2) trim_drop_oldest();
            else if (tp_n == TP_PIECES || ++tp_kept_on > 256) return false; /* (all of them in use, or nearly: this one is drawn whole) */
            else trim_keep_oldest();
            continue;
        }
        if (!end) return true;
        if (again) return false;
        again = true;
        tp_tri_at = tp_part_at = tp_box_at = 0;
    }
}
/* a piece cut in parts: as far as its triangles hang on the same matrix, or on two; up to 32.  to: written there, if there is a place */
static void trim_cut(const uint16_t *idx, const Vert *v, unsigned n, TrimPart *to, unsigned *parts, unsigned *slots) {
    u8 slot[64];
    unsigned i, k = 0, np = 0, ns = 0, was = ~0u;
    memset(slot, 0xFF, sizeof slot);
    for (i = 0; i < n; i++, k++) {
        const unsigned x = v[idx[i * 3]].mi & 63, o = (v[idx[i * 3 + 1]].mi & 63) == x && (v[idx[i * 3 + 2]].mi & 63) == x ? x : 64;
        if (o != was || k == TP_TRIS) {
            if (to && np) to[np - 1].n = (u8)k;
            if (o < 64 && slot[o] == 0xFF) slot[o] = (u8)ns++;
            if (to) { to[np].mi = (u8)(o & 63); to[np].slot = o < 64 ? slot[o] : 0; to[np].two = o == 64; }
            np++; k = 0; was = o;
        }
    }
    if (to && np) to[np - 1].n = (u8)k;
    *parts = np; *slots = ns;
}
static void box_begin(TrimBox *b) { unsigned a; for (a = 0; a < 3; a++) { b->c[a] = 1e30f; b->e[a] = -1e30f; } b->r = b->edge = 0; }
static void box_take(TrimBox *b, const Vert *v, const uint16_t *t) { /* (c the least, e the most, until box_end) */
    const Vert *A = &v[t[0]], *B = &v[t[1]], *C = &v[t[2]];
    const float *q[3] = { &A->x, &B->x, &C->x };
    float d[3], most;
    unsigned k, a;
    for (k = 0; k < 3; k++) for (a = 0; a < 3; a++) { if (q[k][a] < b->c[a]) b->c[a] = q[k][a]; if (q[k][a] > b->e[a]) b->e[a] = q[k][a]; }
    for (k = 0; k < 3; k++) { const float *f = q[k], *g = q[k == 2 ? 0 : k + 1]; d[k] = (f[0] - g[0]) * (f[0] - g[0]) + (f[1] - g[1]) * (f[1] - g[1]) + (f[2] - g[2]) * (f[2] - g[2]); }
    most = d[0] > d[1] ? d[0] : d[1]; if (d[2] > most) most = d[2];
    b->edge += __builtin_sqrtf(most); b->r += 1;
}
static void box_end(TrimBox *b) {
    unsigned a;
    b->edge = b->r > 0 ? b->edge / b->r : 0;
    for (a = 0; a < 3; a++) { const float lo = b->c[a], hi = b->e[a]; b->c[a] = (hi + lo) * 0.5f; b->e[a] = (hi - lo) * 0.5005f + 1e-3f; }
    b->r = b->e[0] + b->e[1] + b->e[2]; /* (no plane through the box is farther from its middle) */
}
#define NEAR(v) ((s32)((v) + 65536.5f) - 65536) /* the nearest whole number, of what is between -32768 and 32768 */
static void trim_work_out(TrimPiece *p) {
    const Vert *v = p->verts;
    const uint16_t *idx = p->idx;
    unsigned i, j, a, n, parts, slots;
    TrimPart *const P = &tp_part[p->part];
    TrimBox *const X = &tp_box[p->box];
    u32 (*T)[2] = &tp_tri[p->tri];
    { u16 lo = 0xFFFF, hi = 0; for (i = 0; i < p->n * 3u; i++) { if (idx[i] < lo) lo = idx[i]; if (idx[i] > hi) hi = idx[i]; } near_let_go(p); p->vmin = lo; p->vn = (u16)(hi - lo + 1); }
    trim_cut(idx, v, p->n, P, &parts, &slots);
    for (i = 0; i < p->boxes; i++) box_begin(&X[i]);
    for (i = a = 0; i < parts; a += P[i].n * 3u, i++) if (!P[i].two) for (j = 0; j < P[i].n; j++) {
        box_take(&X[P[i].slot], v, &idx[a + j * 3]);
        if (p->boxes > slots) box_take(&X[slots + i], v, &idx[a + j * 3]);
    }
    for (i = 0; i < slots; i++) box_end(&X[i]);
    for (; i < p->boxes; i++) if (X[i].r > 0) box_end(&X[i]); else memset(&X[i], 0, sizeof *X);
    for (i = 0; i < parts; i++, T += n, idx += n * 3) {
        const TrimBox *const b = &X[P[i].slot];
        float k;
        n = P[i].n;
        if (P[i].two) { memset(T, 0, n * 8); continue; }
        k = 32767 / b->r;
        for (j = 0; j < n; j++) {
            const Vert *A = &v[idx[j * 3]], *B = &v[idx[j * 3 + 1]], *C = &v[idx[j * 3 + 2]];
            const float ux = B->x - A->x, uy = B->y - A->y, uz = B->z - A->z, vx = C->x - A->x, vy = C->y - A->y, vz = C->z - A->z;
            const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx, l = nx * nx + ny * ny + nz * nz;
            s32 q[4] = { 0, 0, 0, 0 };
            if (l > 0) { /* (no surface: 0, it stays) */
                const float m = 1 / __builtin_sqrtf(l), h = (nx * (A->x - b->c[0]) + ny * (A->y - b->c[1]) + nz * (A->z - b->c[2])) * m;
                q[0] = NEAR(nx * m * 32767); q[1] = NEAR(ny * m * 32767); q[2] = NEAR(nz * m * 32767); q[3] = -NEAR(h * k);
                for (a = 0; a < 4; a++) q[a] = q[a] > 32767 ? 32767 : q[a] < -32767 ? -32767 : q[a];
            }
            T[j][0] = (u32)(q[0] & 0xFFFF) | (u32)q[1] << 16;
            T[j][1] = (u32)(q[2] & 0xFFFF) | (u32)q[3] << 16;
        }
    }
}
static unsigned trim_boxes(unsigned parts, unsigned slots) { return slots == 1 && parts > 1 ? parts + 1 : slots; }
/* what is known of a piece; NULL: nothing (yet) */
static const TrimPiece *trim_piece(const uint16_t *idx, const Vert *v, unsigned n) {
    const unsigned k = trim_bucket(idx, n);
    unsigned i, parts, slots, boxes;
    u32 epoch;
    TrimPiece *p;
    for (i = tp_bucket[k]; i != TP_NONE; i = tp[i].next) if (tp[i].idx == idx && tp[i].n == n && tp[i].verts == v) break;
    if (i != TP_NONE) {
        p = &tp[i];
        epoch = kh1_natvb_page_epoch[p->pa] + kh1_natvb_page_epoch[p->pb];
        if (epoch != p->epoch) { p->epoch = epoch; p->freed = (u16)frame; }
        if ((u16)(frame - p->used) > 1 || (u16)(frame - p->freed) < 8) { /* is it still the same */
            gpu_trim_why[4][0]++; gpu_trim_why[4][1] += n;
            if (trim_sum(idx, v, n) != p->sum) {
                trim_cut(idx, v, n, NULL, &parts, &slots);
                if (parts != p->parts || slots != p->slots) { p->used = (u16)(frame - 2); return NULL; } /* (its place is too small or large: it goes with its turn) */
                p->sum = trim_sum(idx, v, n);
                trim_work_out(p);
                tp_made += n;
            }
        }
        p->used = (u16)frame;
        return p;
    }
    if (tp_made > TP_NEW) { gpu_trim_why[2][0]++; gpu_trim_why[2][1] += n; return NULL; }
    trim_cut(idx, v, n, NULL, &parts, &slots);
    boxes = trim_boxes(parts, slots);
    if (!trim_room(n, parts, boxes)) return NULL;
    i = (tp_head + tp_n) & (TP_PIECES - 1);
    p = &tp[i];
    p->idx = idx; p->verts = v; p->n = (u16)n; p->parts = (u16)parts; p->tri = tp_tri_at; p->part = (u16)tp_part_at; p->box = (u16)tp_box_at; p->boxes = (u16)boxes; p->slots = (u8)slots;
    p->pa = (u8)trim_page(idx); p->pb = (u8)trim_page(v);
    p->epoch = kh1_natvb_page_epoch[p->pa] + kh1_natvb_page_epoch[p->pb];
    p->used = p->freed = (u16)frame; p->live = 1; p->near = 0;
    p->sum = trim_sum(idx, v, n);
    p->next = tp_bucket[k]; tp_bucket[k] = (u16)i;
    tp_n++; tp_tri_at += n; tp_part_at += parts; tp_box_at += boxes;
    trim_work_out(p);
    tp_made += n;
    return p;
}
static void trim_see(TrimView *w, const float *m, unsigned cull) {
    const float *x = m, *y = m + 4, *z = m + 12;
    unsigned i;
    for (i = 0; i < 3; i++) { w->ab[0][i] = __builtin_fabsf(x[i]); w->ab[1][i] = __builtin_fabsf(y[i]); w->ab[2][i] = __builtin_fabsf(z[i]); }
    { /* (the longer of the two ways, 1/32 of a dot: near enough) */
        const float a = (x[0] * x[0] + x[1] * x[1] + x[2] * x[2]) * trim_hx * trim_hx, b = (y[0] * y[0] + y[1] * y[1] + y[2] * y[2]) * trim_hy * trim_hy;
        w->dots = __builtin_sqrtf(a > b ? a : b) * (1 / 32.0f);
    }
    w->side = w->apart = 0;
    if (cull) { /* where the eye is among the part's own corners: the point where the picture's x, y and w are all 0 */
        const float yw[3] = { y[1] * z[2] - y[2] * z[1], y[2] * z[0] - y[0] * z[2], y[0] * z[1] - y[1] * z[0] };
        const float wx[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
        const float xy[3] = { x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0] };
        const float det = x[0] * yw[0] + x[1] * yw[1] + x[2] * yw[2];
        if (__builtin_fabsf(det) > 1e-12f) {
            const float k_ = -1 / det;
            for (i = 0; i < 3; i++) w->eye[i] = (x[3] * yw[i] + y[3] * wx[i] + z[3] * xy[i]) * k_;
            w->side = (det > 0) == (cull == 1) ? 1 : -1; /* (1: what has the eye before its plane is turned away) */
            if (gpu_trim_wrong) w->side = -w->side;
            /* (x is moved by E (w - C): where that, y and w are 0 is E C along the way that changes x alone) */
            if (trim_deep > 0) w->apart = trim_deep * eye_at * __builtin_sqrtf(yw[0] * yw[0] + yw[1] * yw[1] + yw[2] * yw[2]) / __builtin_fabsf(det) * 1.01f;
        }
    }
}
/* a box: outside the picture (2), or not (1); fine: its triangles are small there */
static unsigned trim_box(const TrimBox *b, const TrimView *w, const float *m, bool *fine) {
    const float cx = m[0] * b->c[0] + m[1] * b->c[1] + m[2] * b->c[2] + m[3], cy = m[4] * b->c[0] + m[5] * b->c[1] + m[6] * b->c[2] + m[7], cw = m[12] * b->c[0] + m[13] * b->c[1] + m[14] * b->c[2] + m[15];
    const float ew = cw + w->ab[2][0] * b->e[0] + w->ab[2][1] * b->e[1] + w->ab[2][2] * b->e[2];
    *fine = b->edge * w->dots < cw * trim_dots;
    if (ew < 0 || __builtin_fabsf(cx) - trim_deep * (ew + eye_at) - (w->ab[0][0] * b->e[0] + w->ab[0][1] * b->e[1] + w->ab[0][2] * b->e[2]) > ew
               || __builtin_fabsf(cy) - (w->ab[1][0] * b->e[0] + w->ab[1][1] * b->e[1] + w->ab[1][2] * b->e[2]) > ew) return 2;
    return 1;
}
static void trim_corner(TrimAt *c, u32 tag, const Vert *p, const float *mats, unsigned mlo, unsigned nmat) {
    const unsigned mi = p->mi & 63;
    const float *m = mats + ((int)mi - (int)mlo) * 16;
    float x, y, w;
    c->tag = tag;
    if (mi < mlo || mi >= nmat) { c->x = c->y = 0; c->out = 32; return; }
    x = m[0] * p->x + m[1] * p->y + m[2] * p->z + m[3]; y = m[4] * p->x + m[5] * p->y + m[6] * p->z + m[7]; w = m[12] * p->x + m[13] * p->y + m[14] * p->z + m[15];
    if (w > 0.01f && __builtin_fabsf(x) < w * 2.5f && __builtin_fabsf(y) < w * 4) {
        const float k = 1 / w;
        const s32 X = (s32)(x * k * trim_hx), Y = (s32)(y * k * trim_hy), ex = (s32)trim_hx + 4, ey = (s32)trim_hy + 4;
        c->x = X; c->y = Y;
        c->out = (X > ex) | (X < -ex) << 1 | (Y > ey) << 2 | (Y < -ey) << 3;
    } else {
        c->x = c->y = 0;
        c->out = 16 | (x > w) | (x < -w) << 1 | (y > w) << 2 | (y < -w) << 3;
    }
}
/* n triangles by their corners; only what is certain goes: all three outside the same side, turned away by more than the rounding of the corners, or with
 * an eighth of a dot to spare beside the middle of every dot.  (to may be from) */
static u16 *trim_fine(const uint16_t *from, unsigned n, const Vert *v, const float *mats, unsigned mlo, unsigned nmat, unsigned cull, u16 *o) {
    for (; n; n--, from += 3) {
        const u32 j0 = from[0], j1 = from[1], j2 = from[2];
        TrimAt *const a = &trim_c[j0 & 255], *b, *c;
        s32 ax, ay, bx, by, x0, y0;
        u32 all, any, ao;
        /* (two corners may share a place: what is needed of one is taken before the next is looked up) */
        if (a->tag != (trim_tag | j0)) trim_corner(a, trim_tag | j0, &v[j0], mats, mlo, nmat);
        x0 = a->x; y0 = a->y; ao = a->out;
        b = &trim_c[j1 & 255];
        if (b->tag != (trim_tag | j1)) trim_corner(b, trim_tag | j1, &v[j1], mats, mlo, nmat);
        ax = b->x - x0; ay = b->y - y0; all = ao & b->out; any = ao | b->out;
        c = &trim_c[j2 & 255];
        if (c->tag != (trim_tag | j2)) trim_corner(c, trim_tag | j2, &v[j2], mats, mlo, nmat);
        bx = c->x - x0; by = c->y - y0; all &= c->out; any |= c->out;
        if ((all & 15) && !(any & 32)) { gpu_trim_n[3]++; continue; }
        if (!(any & 48)) {
            if (cull) {
                const s32 ar = ax * by - bx * ay, e = ((ax < 0 ? -ax : ax) + (ay < 0 ? -ay : ay) + (bx < 0 ? -bx : bx) + (by < 0 ? -by : by)) * 2 + 8; /* (each way is off by two at most) */
                if (cull == 1 ? ar < -e : ar > e) { gpu_trim_n[4]++; continue; }
            }
            {
                const s32 xl = (ax < 0 ? (ax < bx ? ax : bx) : bx < 0 ? bx : 0) + x0, xh = (ax > 0 ? (ax > bx ? ax : bx) : bx > 0 ? bx : 0) + x0;
                const s32 yl = (ay < 0 ? (ay < by ? ay : by) : by < 0 ? by : 0) + y0, yh = (ay > 0 ? (ay > by ? ay : by) : by > 0 ? by : 0) + y0;
                if ((xl + 11) >> 5 > (xh - 12) >> 5 || (yl + 11) >> 5 > (yh - 12) >> 5) { gpu_trim_n[5]++; continue; }
            }
        }
        o[0] = (u16)j0; o[1] = (u16)j1; o[2] = (u16)j2; o += 3;
    }
    return o;
}
/* a piece's triangles as they stand in a list (from), those that can show on to o */
static u16 *put_moved(u16 *o, const uint16_t *from, unsigned n, u32 add) { /* n triangles */
    if (!add) { memcpy(o, from, n * 6); return o + n * 3; }
    for (; n; n--, from += 3, o += 3) { u32 two; memcpy(&two, from, 4); two = __uadd16(two, add); memcpy(o, &two, 4); o[2] = (u16)(from[2] + add); }
    return o;
}
static u16 *trim_go(const TrimPiece *p, const uint16_t *from, const Vert *v, const float *mats, unsigned mlo, unsigned nmat, unsigned cull, u32 add, u16 *o) {
    const TrimPart *b = &tp_part[p->part], *const first = b, *const end = b + p->parts;
    const TrimBox *const X = &tp_box[p->box];
    const u32 *T = tp_tri[p->tri];
    const u32 go = ++trim_go_n;
    for (; b < end; from += b->n * 3u, T += b->n * 2u, b++) {
        const unsigned n = b->n;
        TrimSlot *s;
        bool fine;
        gpu_trim_why[5][0]++;
        if (b->two) {
            if ((gpu_trim_fine & 1) && trim_deep == 0 && !add) o = trim_fine(from, n, v, mats, mlo, nmat, cull, o);
            else o = put_moved(o, from, n, add);
            gpu_trim_why[3][0] += n;
            continue;
        }
        if (b->mi < mlo || b->mi >= nmat) { o = put_moved(o, from, n, add); gpu_trim_why[3][1] += n; continue; }
        s = &trim_slot[b->slot];
        if (s->go != go) {
            const float *m = mats + ((int)b->mi - (int)mlo) * 16;
            const TrimBox *x = &X[b->slot];
            s->go = go;
            TrimView *const w = &trim_view[b->mi];
            if (w->draw != trim_tag) { w->draw = trim_tag; trim_see(w, m, cull); }
            s->w = w;
            s->how = (u8)trim_box(x, w, m, &s->fine);
            if (s->how == 1 && w->side == 0) s->how = 0;
            if (s->how == 1) {
                const float ex = w->eye[0] - x->c[0], ey = w->eye[1] - x->c[1], ez = w->eye[2] - x->c[2], ax = __builtin_fabsf(ex), ay = __builtin_fabsf(ey), az = __builtin_fabsf(ez);
                float far_ = ax > ay ? ax : ay, sc;
                if (az > far_) far_ = az;
                if (x->r > far_) far_ = x->r;
                sc = 16383 / far_ * w->side;
                s->least = 131072 + (s32)(w->apart < far_ ? w->apart / far_ * (16383.0f * 32767) : 0);
                if (w->apart >= far_) s->how = 0;
                s->e0 = (u32)((s32)(ex * sc) & 0xFFFF) | (u32)(s32)(ey * sc) << 16;
                s->e1 = (u32)((s32)(ez * sc) & 0xFFFF) | (u32)(s32)(x->r * sc) << 16;
            }
        }
        if (s->how == 2) { gpu_trim_n[3] += n; continue; }
        fine = s->fine;
        if (p->boxes > p->slots && n > 5 && trim_box(&X[p->slots + (unsigned)(b - first)], s->w, mats + ((int)b->mi - (int)mlo) * 16, &fine) == 2) { gpu_trim_n[3] += n; continue; }
        {
            u16 *const was = o;
            if (!s->how) o = put_moved(o, from, n, add);
            else { /* how far before its plane the eye is, x 32767 x sc: each sum is below 2^31; what rounding can make of it is below 2^17 */
                const u32 e0 = s->e0, e1 = s->e1;
                const s32 least = s->least;
                const u32 *x = T, *const xe = T + n * 2;
                const uint16_t *f = from;
                while (x != xe) {
                    const u32 t0 = x[0], t1 = x[1];
                    u32 two;
                    const u16 one = (u16)(f[2] + add);
                    const s32 d = __smlad((int32_t)t1, (int32_t)e1, __smuad((int32_t)t0, (int32_t)e0));
                    memcpy(&two, f, 4);
                    two = __uadd16(two, add);
                    x += 2; f += 3;
                    memcpy(o, &two, 4); o[2] = one;
                    if (d <= least) o += 3;
                }
                gpu_trim_n[4] += n - (unsigned)(o - was) / 3;
            }
            if (fine && o != was && (gpu_trim_fine & 2) && trim_deep == 0 && !add) o = trim_fine(was, (unsigned)(o - was) / 3, v, mats, mlo, nmat, cull, was);
        }
    }
    return o;
}
/* (a test: each one left out once more, by its three corners: outside by the same side, or turned away as the chip culls) */
static void trim_prove(const Kf3Draw *d, const float *mats, unsigned mlo, const Vert *v, const uint16_t *idx, const u16 *w, const u16 *o, unsigned list) {
    unsigned i, k, row;
    for (i = 0; i + 2 < d->nv; i += 3) {
        const uint16_t *t = idx + i;
        double c[3][3], a;
        unsigned all, thin;
        int e;
        if (w < o && w[0] == t[0] && w[1] == t[1] && w[2] == t[2]) { w += 3; continue; }
        for (e = trim_deep > 0 ? -1 : 0; e <= (trim_deep > 0); e += 2) {
        all = 15; thin = 0;
        for (k = 0; k < 3; k++) {
            const Vert *q = &v[t[k]];
            const float *m = mats + ((int)(q->mi & 63) - (int)mlo) * 16;
            for (row = 0; row < 3; row++) { const float *g = m + (row == 2 ? 12 : row * 4); c[k][row] = (double)g[0] * q->x + (double)g[1] * q->y + (double)g[2] * q->z + g[3]; }
            c[k][0] += e * (double)trim_deep * (c[k][2] - eye_at);
            all &= (c[k][0] > c[k][2]) | (c[k][0] < -c[k][2]) << 1 | (c[k][1] > c[k][2]) << 2 | (c[k][1] < -c[k][2]) << 3;
        }
        if (c[0][2] < 0 && c[1][2] < 0 && c[2][2] < 0) all = 15;
        a = c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) - c[0][1] * (c[1][0] * c[2][2] - c[1][2] * c[2][0]) + c[0][2] * (c[1][0] * c[2][1] - c[1][1] * c[2][0]);
        if (c[0][2] > 0 && c[1][2] > 0 && c[2][2] > 0) for (row = 0; row < 2; row++) { /* beside the middle of every dot, with a sixteenth (the chip's own steps) to spare */
            const double h = (row ? trim_hy : trim_hx) / 32.0, e = 1 / 16.0;
            double lo = 1e30, hi = -1e30;
            for (k = 0; k < 3; k++) { const double q = c[k][row] / c[k][2] * h + h; if (q < lo) lo = q; if (q > hi) hi = q; }
            thin |= __builtin_ceil(lo - e - 0.5) > __builtin_floor(hi + e - 0.5);
        }
        gpu_trim_why[6][0]++;
        if (!all && !thin && !(d->cull == 1 ? a <= 0 : d->cull == 2 ? a >= 0 : 0) && gpu_trim_why[7][0]++ < 12)
            printf("kh1-trim: picture %u: dropped wrongly: cull %u, area %g, w %g %g %g, x %g %g %g, piece of %u, list %u, form %u\n", frame, d->cull, a, c[0][2], c[1][2], c[2][2], c[0][0], c[1][0], c[2][0], d->nv / 3, list, d->vert);
        }
    }
    if (w != o) printf("kh1-trim: picture %u: the list is not in its order\n", frame);
}
/* the list without them, its length; ~0 if it is to be drawn as before */
static bool near_drawn; /* the last list names corners in the chip's memory */
static struct { const uint16_t *idx; const Vert *v; u32 n; } near_ask[256];
static unsigned near_asked;
static TrimPiece *near_known(const uint16_t *idx, const Vert *v, unsigned n) {
    unsigned i;
    for (i = tp_bucket[trim_bucket(idx, n)]; i != TP_NONE; i = tp[i].next) if (tp[i].idx == idx && tp[i].n == n && tp[i].verts == v) return &tp[i];
    return NULL;
}
static bool near_there(const TrimPiece *p) { return p->near && p->near_born != (u16)frame; } /* (copied as the next picture begins) */
static u32 near_add(const TrimPiece *p, unsigned first) { return (u32)(u16)(p->near_at - p->vmin - first) * 0x10001u; } /* first: what the list adds to the piece's own numbers */
static unsigned trim(const Kf3Draw *d, const float *mats, unsigned mlo, const Vert *v, const uint16_t *idx, u32 list, u16 **to) {
    const u64 t0 = svcGetSystemTick();
    u16 *o, *o0;
    unsigned at = 0, body = 0;
    bool near = false;
    near_drawn = false;
    if (!trim_take()) return ~0u;
    if (spare_at + (d->nv * 2 + 6 + 31) / 32 > spare_end) { gpu_trim_n[6]++; return ~0u; } /* (each triangle is written down before it is known to stay: room for one more) */
    if (!(trim_tag += 0x10000)) { memset(trim_c, 0, 256 * sizeof *trim_c); memset(trim_view, 0, 64 * sizeof *trim_view); trim_tag = 0x10000; }
    trim_hx = off[cur_tgt].pw * 16.0f; trim_hy = off[cur_tgt].ph * 16.0f;
    trim_deep = eyes ? eye_far : 0;
    if (zoomed || trim_hx * trim_hy > 26e6f) return ~0u; /* (no larger target has so many triangles; the surfaces below stay under 2^31) */
    o = o0 = (u16 *)(void *)spare_at;
    if (list) { /* run for run */
        const u32 *const t0_ = (const u32 *)(const void *)(idx + ((d->nv + 1u) & ~1u)), *t = t0_;
        static struct { u16 *o; u32 add; } was[256]; /* what was written as near, in case a later piece is not */
        unsigned k, runs = 0, units = 0;
        near_asked = 0;
        near = near_now && near_mem;
        for (; at < d->nv; t += 2) {
            const uint16_t *own = (const uint16_t *)t[0];
            const unsigned n = t[1];
            const TrimPiece *p = NULL;
            if (!n || n % 3 || at + n > d->nv) { gpu_trim_why[1][0]++; gpu_trim_why[1][1] += d->nv / 3; return ~0u; } /* (never seen: not a table) */
            if (n >= (near_mem ? 3u : 9u)) p = trim_piece(own, v + ((int)idx[at] - (int)own[0]), n / 3);
            if (near_now && near_mem && near_asked < 256) {
                if (!p) near_asked = 256; /* (one that is not known: never all of them) */
                else if (!p->near) { near_ask[near_asked].idx = own; near_ask[near_asked].v = p->verts; near_ask[near_asked++].n = n / 3; units += near_units_of(p); }
            }
            if (near && (!p || !near_there(p) || runs == 256)) { /* not all of them are: those written so far as the store has them */
                near = false;
                for (k = 0; k < runs; k++) { u16 *q = was[k].o, *const e = k + 1 < runs ? was[k + 1].o : o; for (; q < e; q++) *q = (u16)(*q - was[k].add); }
            }
            {
                const u32 add = near ? near_add(p, (unsigned)(idx[at] - own[0])) : 0;
                if (near) { was[runs].o = o; was[runs++].add = add; }
                if (p) o = trim_go(p, idx + at, v, mats, mlo, d->nmat, d->cull, add, o);
                else { memcpy(o, idx + at, n * 2); o += n; }
            }
            at += n;
        }
        if (near_asked && near_asked < 256) {
            if (units > near_free) near_sweep();
            if (units <= near_free && near_jobs + near_asked <= 96) for (k = 0; k < near_asked; k++) { TrimPiece *p = near_known(near_ask[k].idx, near_ask[k].v, near_ask[k].n); if (p && !near_take(p)) { gpu_near_n[4]++; break; } }
            else gpu_near_n[4]++;
        }
    } else {
        const TrimPiece *p;
        if (d->nmat - mlo > 1) { body = 1; if (!gpu_trim_bodies) return ~0u; }
        p = d->nv / 3 <= 0xFFFF ? trim_piece(idx, v, d->nv / 3) : NULL;
        if (!p) return ~0u;
        near = near_now && near_mem && near_there(p);
        if (near_now && near_mem && !p->near) { if (near_units_of(p) > near_free) near_sweep(); if (!near_take((TrimPiece *)(uintptr_t)p)) gpu_near_n[4]++; }
        o = trim_go(p, idx, v, mats, mlo, d->nmat, d->cull, near ? near_add(p, 0) : 0, o);
    }
    near_drawn = near;
    gpu_near_n[near ? 0 : 1] += (unsigned)(o - o0);
    if (trim_check && !near) trim_prove(d, mats, mlo, v, idx, o0, o, list);
    if (near || (unsigned)(o - o0) != d->nv) spare_at += ((unsigned)(o - o0) * 2 + 31) / 32; /* (all of them stay: its own list is drawn, and this place is the next one's) */
    trim_out += (d->nv - (unsigned)(o - o0)) / 3;
    gpu_trim_n[1]++; gpu_trim_n[2] += d->nv / 3;
    { const unsigned us = (unsigned)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000)); gpu_trim_n[7] += us; gpu_trim_kind[body][0]++; gpu_trim_kind[body][1] += d->nv / 3; gpu_trim_kind[body][2] += (d->nv - (unsigned)(o - o0)) / 3; gpu_trim_kind[body][3] += us; }
    *to = near || (unsigned)(o - o0) != d->nv ? o0 : (u16 *)(uintptr_t)idx;
    return (unsigned)(o - o0);
}

static u32 kept_list; /* the draw's list's number, 0 none */

/* 2026-12-31: a character's kept shapes, of several matrices, had no such test: every body in the room went to the chip whichever way the camera looked (the
 * Queen's court: 21,564 of 32,000 triangles, the same all round; the owner's log says 0 unseen of 41,000).  A box for each matrix around the corners that
 * name it, found once a list; the draw is left out when all its boxes are past one same side of the picture, or behind the eye.  A list has its number;
 * a shape alone is known by three of its corners as well, since another may come to lie where it was */
#define BODIES 512u
#define BODY_BOXES 2560u
typedef struct { const void *verts; const uint16_t *idx; u32 key, born, used; u16 nv, first; u8 n; bool boxed; } Body;
static Body body[BODIES];
static BoneBox *body_box;
static unsigned bodies_n, body_boxes_n;
unsigned gpu_body_n[5]; /* asked, left out, boxes worked out, all over again; (KH1_N3DS_BODIES=2, a check) kept boxes that no longer hold */
int gpu_bodies = 1; /* KH1_N3DS_BODIES=0: all drawn, as before */
int gpu_body_new, gpu_body_old; /* tests: KH1_N3DS_BODYNEW=1, no shape is ever the same as in the picture before; KH1_N3DS_BODYOLD=1, boxes at first sight, as in builds 46 to 48 */
/* 2026-12-31, the owner's log of build 47: a fight in the Queen's Castle, 17,760 boxes worked out in 121 pictures, 47 % of the drawing thread's time and one picture
 * in four on the beat.  Shapes that are new every picture (joined again each time) had a box each, for one look, and pushed out those of the shapes that stay.
 * So a box is worked out for one that comes back in a later picture, so many a picture at most, and when the list is full those in use stay */
#define BODY_A_PICTURE 16u
static void body_full(void) { /* what was looked at in this picture or the one before stays, with its boxes moved up */
    static u16 keep[BODIES];
    static Body was[BODIES];
    unsigned i, j, n = 0, at = 0;
    for (i = 0; i < BODIES; i++) if (body[i].idx && body[i].boxed && frame - body[i].used < 2 && !gpu_body_old) {
        for (j = n++; j && was[keep[j - 1]].first > body[i].first; j--) keep[j] = keep[j - 1];
        keep[j] = (u16)i;
        was[i] = body[i];
    }
    memset(body, 0, sizeof body);
    if (n >= BODIES / 2) n = 0;
    for (i = 0; i < n; i++) {
        Body *w = &was[keep[i]];
        if (w->first != at) memmove(&body_box[at], &body_box[w->first], w->n * sizeof *body_box);
        w->first = (u16)at;
        at += w->n;
        for (j = (w->key * 0x9E3779B1u ^ (u32)(uintptr_t)w->idx >> 2) % BODIES; body[j].idx; j = (j + 1) % BODIES) ;
        body[j] = *w;
    }
    bodies_n = n;
    body_boxes_n = at;
    gpu_body_n[3]++;
}
static bool body_beside(const Kf3Draw *d, const float *mats, unsigned mlo, const Vert *v, const uint16_t *idx) {
    unsigned k, i, j, p, all = 31;
    u32 key = kept_list;
    Body *b;
    if (!gpu_bodies || d->nmat < mlo + 2 || d->nv < 3 || d->nv > 0xFFFF || (d->vert >= KF3_VERT_MAP && d->vert < KF3_VERT_MAP + 7)) return false; /* (one matrix: draw_parts') */
    if (!key) {
        const unsigned at[3] = { idx[0], idx[d->nv / 2], idx[d->nv - 1] };
        for (i = 0; i < 3; i++) { u32 w[3]; memcpy(w, &v[at[i]], 12); key = ((key ^ w[0]) * 0x01000193u ^ w[1]) * 0x9E3779B1u ^ w[2] ^ v[at[i]].mi; }
        key |= 0x80000000u;
    }
    if (gpu_body_new) key ^= frame * 0x01000193u;
    k = (key * 0x9E3779B1u ^ (u32)(uintptr_t)idx >> 2) % BODIES;
    for (i = 0; i < BODIES && body[k].idx; i++, k = (k + 1) % BODIES)
        if (body[k].idx == idx && body[k].verts == (const void *)v && body[k].key == key && body[k].nv == d->nv) break;
    b = &body[k];
    gpu_body_n[0]++;
    if (gpu_bodies == 2 && i < BODIES && b->idx && b->boxed) { /* every corner within its box still? */
        for (i = 0; i < d->nv; i++) {
            const Vert *c = &v[idx[i]];
            for (j = 0; j < b->n && body_box[b->first + j].bone != (c->mi & 63u); j++) ;
            if (j == b->n || !(__builtin_fabsf(c->x - body_box[b->first + j].c[0]) <= body_box[b->first + j].e[0]) || !(__builtin_fabsf(c->y - body_box[b->first + j].c[1]) <= body_box[b->first + j].e[1]) ||
                !(__builtin_fabsf(c->z - body_box[b->first + j].c[2]) <= body_box[b->first + j].e[2])) { if (gpu_body_n[4]++ < 20) printf("kh1-body: a kept box no longer holds: list %08lx, %u corners\n", kept_list, (unsigned)d->nv); break; }
        }
        i = 0;
    }
    if (i == BODIES || !b->idx) {
        if (bodies_n >= BODIES * 3 / 4) {
            body_full();
            for (k = (key * 0x9E3779B1u ^ (u32)(uintptr_t)idx >> 2) % BODIES; body[k].idx; k = (k + 1) % BODIES) ;
            b = &body[k];
        }
        b->verts = v; b->idx = idx; b->key = key; b->nv = (u16)d->nv; b->n = 0; b->boxed = false; b->born = frame;
        bodies_n++;
    }
    b->used = frame;
    if (!b->boxed) {
        static unsigned in, done; /* so many in this picture */
        float lo[64][3], hi[64][3];
        unsigned long long has = 0;
        unsigned n = 0;
        if (in != frame) { in = frame; done = 0; }
        if (!gpu_body_old && (b->born == frame || done >= BODY_A_PICTURE)) return false;
        if (!body_box && !(body_box = malloc(BODY_BOXES * sizeof *body_box))) { gpu_bodies = 0; return false; }
        for (i = 0; i < d->nv; i++) {
            const Vert *c = &v[idx[i]];
            const float q[3] = { c->x, c->y, c->z };
            const unsigned m = c->mi & 63;
            if (!(has >> m & 1)) { has |= 1ull << m; n++; for (j = 0; j < 3; j++) lo[m][j] = hi[m][j] = q[j]; }
            else for (j = 0; j < 3; j++) { if (q[j] < lo[m][j]) lo[m][j] = q[j]; if (q[j] > hi[m][j]) hi[m][j] = q[j]; }
        }
        done++;
        gpu_body_n[2]++;
        if (body_boxes_n + n > BODY_BOXES) {
            const Body me = *b;
            body_full(); /* (without this one: it has no boxes yet) */
            if (body_boxes_n + n > BODY_BOXES) { memset(body, 0, sizeof body); bodies_n = body_boxes_n = 0; }
            for (k = (key * 0x9E3779B1u ^ (u32)(uintptr_t)idx >> 2) % BODIES; body[k].idx; k = (k + 1) % BODIES) ;
            b = &body[k];
            *b = me;
            bodies_n++;
        }
        b->first = (u16)body_boxes_n; b->n = (u8)n; b->boxed = true;
        for (i = 0; i < 64; i++) if (has >> i & 1) {
            BoneBox *x = &body_box[body_boxes_n++];
            for (j = 0; j < 3; j++) { x->c[j] = (hi[i][j] + lo[i][j]) * 0.5f; x->e[j] = (hi[i][j] - lo[i][j]) * 0.5005f + 1e-3f; }
            x->bone = i;
        }
    }
    for (i = 0; i < b->n && all; i++) {
        const BoneBox *x = &body_box[b->first + i];
        const float *m;
        if (x->bone < mlo || x->bone >= d->nmat) return false;
        m = mats + (x->bone - mlo) * 16;
        for (p = 0; p < 5; p++) if (all >> p & 1) { /* x < -w, x > w, y < -w, y > w, w < 0 */
            const float *q = m + (p >> 1 & 1) * 4, *w = m + 12;
            const float g = p == 4 ? 0.0f : p & 1 ? -1.0f : 1.0f, a0 = w[0] + g * q[0], a1 = w[1] + g * q[1], a2 = w[2] + g * q[2], a3 = w[3] + g * q[3];
            const float most = a0 * x->c[0] + a1 * x->c[1] + a2 * x->c[2] + a3 + __builtin_fabsf(a0) * x->e[0] + __builtin_fabsf(a1) * x->e[1] + __builtin_fabsf(a2) * x->e[2];
            if (!(most < 0)) all &= ~(1u << p);
        }
    }
    gpu_body_n[1] += all != 0;
    return all != 0;
}

/* ---- which kept shapes the short programs may draw.  Each is looked through once, corner by corner, and known again by where it lies and its list's number,
 * or (no list) three of its corners.  What was recorded in eleven rooms passed whole; whatever does not is the long programs', as before */
int gpu_short = 1;       /* KH1_N3DS_SHORT=0: the long ones for all */
static bool short_now;   /* this picture's (every 512th picture 32 are drawn by the long ones, to compare: gpu_ab) */
#define FAR 131072.0f
enum { K_OK = 1, K_LEFT = 2, K_HELD = 4, K_ONE = 8, K_ROW = 16 }; /* sound; z left for the clipper, or held, by all; one matrix; one scroll row */
typedef struct { const void *verts; const uint16_t *idx; u32 key; u16 nv; u8 flags, mi, row; } Known;
static Known known[1024];
static bool within(float x, float most) { return x < most && x > -most; } /* (no number is not) */
static const Known *known_of(const Kf3Draw *d, u32 list, const Vert *v, const uint16_t *idx) {
    const unsigned n = d->nv, at = ((u32)(uintptr_t)idx >> 1) * 0x9E3779B1u >> 22;
    static unsigned turn;
    unsigned i, k;
    u32 key = list;
    Known *o;
    if (n < 3 || n > 0xFFFF) return NULL;
    if (!list) {
        const unsigned at3[3] = { idx[0], idx[n / 2], idx[n - 1] };
        key = n;
        for (k = 0; k < 3; k++) {
            const u32 *w = (const u32 *)(const void *)&v[at3[k]];
            key = (key ^ at3[k]) * 0x01000193u;
            for (i = 0; i < 8; i++) key = (key ^ w[i]) * 0x01000193u ^ key >> 15;
        }
    }
    for (k = 0; k < 4; k++) {
        const Known *e = &known[(at + k) & 1023];
        if (e->idx == idx && e->verts == v && e->nv == n && e->key == key) return e;
    }
    for (k = 0; k < 4 && known[(at + k) & 1023].idx; k++) ;
    o = &known[(at + (k < 4 ? k : turn++ & 3)) & 1023];
    o->verts = v; o->idx = idx; o->key = key; o->nv = (u16)n;
    o->mi = v[idx[0]].mi & 63; o->row = v[idx[0]].pad[0];
    {
        u8 f = K_OK | K_LEFT | K_HELD | K_ONE | K_ROW;
        for (i = 0; i < n; i++) {
            const Vert *c = &v[idx[i]];
            if (c->q != 1.0f || (c->mi & 0x40) || !within(c->x, FAR) || !within(c->y, FAR) || !within(c->z, FAR) || !within(c->s, 1024) || !within(c->t, 1024)) { f = 0; break; }
            f &= (u8)~(c->mi & 0x80 ? K_HELD : K_LEFT);
            if ((c->mi & 63) != o->mi) f &= (u8)~K_ONE;
            if (c->pad[0] != o->row) f &= (u8)~K_ROW;
        }
        o->flags = f;
    }
    return o;
}
/* a matrix that takes every such place well within the chip's numbers */
static bool sound(const float *m) {
    unsigned r;
    for (r = 0; r < 16; r += 4)
        if (!((__builtin_fabsf(m[r]) + __builtin_fabsf(m[r + 1]) + __builtin_fabsf(m[r + 2])) * FAR + __builtin_fabsf(m[r + 3]) < 1e9f)) return false;
    return true;
}
static float uvm_now[4]; /* what the shader holds as uvm */
static int short_for(const Kf3Draw *d, const Known *k, const float *mats, unsigned mlo) {
    const bool map = d->vert >= KF3_VERT_MAP && d->vert < KF3_VERT_MAP + 7;
    const float *m;
    unsigned i;
    if (!k || !(k->flags & K_OK) || !d->nmat) return SHORT_NONE;
    if (k->flags & K_ONE) {
        if (k->mi < mlo || k->mi >= d->nmat) return SHORT_NONE;
        m = mats + (k->mi - mlo) * 16;
        if (map) {
            const float *w = m + 16, *s = m + (5 + k->row) * 4;
            if (!(k->flags & K_LEFT) || !(k->flags & K_ROW) || k->mi + 6u > d->nmat || k->row > 16 || !sound(m) || !within(w[0], 1e9f) || !within(w[1], 1e9f)) return SHORT_NONE;
            if (!within(s[0], 1024) || !within(s[1], 1024)) return SHORT_NONE;
            if (m[23 * 4] == 0) return SHORT_M;
            for (i = 0; i < 4; i++) if (!within(m[22 * 4 + i], 1024)) return SHORT_NONE;
            return m[23 * 4] == 1 ? SHORT_T : SHORT_NONE;
        }
        if (k->flags & K_LEFT) return sound(m) ? by ? SHORT_S : SHORT_V : SHORT_NONE;
    }
    if (map || !by || !(k->flags & (K_HELD | K_LEFT))) return SHORT_NONE;
    for (i = mlo; i < d->nmat; i++) if (!sound(mats + (i - mlo) * 16)) return SHORT_NONE; /* (any its corners name is among these) */
    return k->flags & K_LEFT ? SHORT_L : SHORT_C;
}
/* the short programs against the long ones, on the chip that matters: its time and the triangles of pictures next to each other */
static struct { float ms[2]; unsigned tris[2], n[2]; } ab;
void gpu_ab(char *out, size_t n) {
    out[0] = 0;
    if (ab.n[0] && ab.n[1]) snprintf(out, n, "the chip with the short programs %.2f ms a picture of %u triangles, with the long ones %.2f of %u (%u pictures each)",
        ab.ms[1] / (float)ab.n[1], ab.tris[1] / ab.n[1], ab.ms[0] / (float)ab.n[0], ab.tris[0] / ab.n[0], ab.n[0]);
}
static void ab_turn(void) { /* as a picture begins: the time is an earlier one's, so only well into a turn */
    const unsigned at = frame & 511;
    short_now = gpu_short && at >= 32;
    if (gpu_short && ((at >= 6 && at < 32) || (at >= 38 && at < 64)) && gpu_stats.tris > 1000) {
        const int k = at >= 32;
        ab.ms[k] += C3D_GetDrawingTime(); ab.tris[k] += gpu_stats.tris; ab.n[k]++;
    }
}

/* KH1_N3DS_CORNERS=1, a test: how many corners the chip works out for a triangle (it remembers the last 16 or so of a draw: github.com/MiniBandit/MKW-3DS
 * measured it on the console), and how many it would if each were kept: the map's, the bodies', the rest */
int gpu_corners;
static void corners_count(const Kf3Draw *d, const uint16_t *idx) {
    static struct { unsigned draws, tris, made, own; } c[3];
    static unsigned said;
    static uint8_t have[65536 / 8];
    const int k = d->vert >= KF3_VERT_MAP && d->vert < KF3_VERT_MAP + 7 ? 0 : d->nmat > 1 ? 1 : 2;
    uint16_t last[16];
    unsigned i, j, n = 0;
    memset(have, 0, sizeof have);
    for (i = 0; i < d->nv; i++) {
        for (j = 0; j < 16 && j < n; j++) if (last[j] == idx[i]) break;
        if (j == 16 || j == n) { last[n++ % 16] = idx[i]; c[k].made++; if (n > 1u << 30) n = 16; if (n > 16 && n % 16 == 0) n = 16; }
        if (!(have[idx[i] >> 3] >> (idx[i] & 7) & 1)) { have[idx[i] >> 3] |= (uint8_t)(1 << (idx[i] & 7)); c[k].own++; }
    }
    c[k].draws++; c[k].tris += d->nv / 3;
    if (frame - said >= 100) {
        static const char *const what[3] = { "the map's", "the bodies'", "others" };
        said = frame;
        for (i = 0; i < 3; i++) if (c[i].tris) printf("kh1-corners: picture %u: %s: %u draws, %u triangles a picture; corners made a triangle %.2f, were none made twice %.2f\n", frame, what[i], c[i].draws / 100, c[i].tris / 100, (double)c[i].made / c[i].tris, (double)c[i].own / c[i].tris);
        memset(c, 0, sizeof c);
    }
}
static void kept(const Kf3Draw *d, int pal, const float *mats, unsigned mlo, const void *verts, const uint16_t *idx) {
    const PartList *parts;
    const Known *kn;
    unsigned i, few_n = ~0u;
    u16 *few = NULL;
    int sp;
    if (d->stride == KH1_VTX_SKP) {
        if (!ready(d, pal, NULL)) return;
        gpu_stats.draws++;
        skin16(d, mats, mlo, verts, idx);
        return;
    }
    if (d->stride == 52 || d->stride == 88 || d->stride == 104) {
        if (!ready(d, pal, NULL)) return;
        gpu_stats.draws++;
        skinned(d, mats, mlo, verts, idx);
        return;
    }
    if (d->stride == 64) { draw_mesh(d, pal, mats, verts, idx); return; }
    if (d->stride == 44) { if (mlo) left_out(d, "a lit shape's place"); else draw_lit(d, pal, mats, verts, idx); return; }
    if (d->stride != sizeof(Vert)) { left_out(d, "a vertex form"); return; }
    ready_idx = idx;
    ready_mats = mats; ready_mlo = mlo;
    i = ready(d, pal, verts);
    ready_idx = NULL;
    if (!i) return;
    if (!gpu_trying && body_beside(d, mats, mlo, verts, idx)) { gpu_stats.draws++; gpu_stats.unseen += d->nv / 3; return; } /* (its texture was asked for all the same: it stays) */
    if (gpu_corners) corners_count(d, idx);
    if (weigh && drawn) warm(drawn, d, mats, mlo, verts, idx);
    if (d->nmat > MATS) { gpu_stats.draws++; cut(d, mats, mlo, verts, idx); return; }
    kn = short_now && !gpu_trying ? known_of(d, kept_list, verts, idx) : NULL;
    sp = short_for(d, kn, mats, mlo);
    kh1_n3ds_phase = 6;
    if (sp == SHORT_NONE || sp == SHORT_C || sp == SHORT_L) for (i = mlo; i < d->nmat; i++) matrix(i, mats + (i - mlo) * 16);
    else {
        const float *m = mats + (kn->mi - mlo) * 16;
        matrix(0, m);
        if (sp == SHORT_T) matrix(5, m + 80); /* (the scale its third row) */
        if (sp == SHORT_M || sp == SHORT_T) {
            matrix(1, m + 16); /* (A, B its first row) */
            const float *s = m + (5 + kn->row) * 4;
            if (s[0] != 0 || s[1] != 0) C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, uvm_now[0], uvm_now[1], uvm_now[2] + uvm_now[0] * s[0], uvm_now[3] + uvm_now[1] * s[1]);
        }
    }
    if (sp) gpu_stats.shorts += d->nv / 3;
    kh1_n3ds_phase = 7;
    near_drawn = false;
    if (trim_now && d->nv >= TRIM_MIN && !gpu_trying && !gpu_trial) few_n = trim(d, mats, mlo, verts, idx, kept_list, &few);
    else gpu_near_n[2] += d->nv;
    feed(near_drawn && few_n != ~0u ? near_mem : verts);
    if (sp) use(&short_prog[sp]);
    else use(d->vert >= KF3_VERT_MAP && d->vert < KF3_VERT_MAP + 7 ? &map_prog : &prog); /* (a map piece's fog and scroll are the chip's) */
    parts = kept_list && gpu_parts && !gpu_trying && d->nv >= PART ? parts_of(d, kept_list, verts, idx) : NULL;
    if (parts && !(parts->n && parts->mi >= mlo && parts->mi < d->nmat)) parts = NULL;
    if (trim_now && d->nv < TRIM_MIN) { gpu_trim_why[0][0]++; gpu_trim_why[0][1] += d->nv / 3; }
    {
        const unsigned n = few_n;
        if (n != ~0u) {
            if (n && !list_room()) { left_out(d, "the command list is full"); return; }
            if (n) { C3D_DrawElements(GPU_TRIANGLES, (int)n, C3D_UNSIGNED_SHORT, few); gpu_stats.batches++; }
            gpu_stats.tris += n / 3; gpu_stats.kept += n / 3; gpu_stats.unseen += d->nv / 3 - n / 3;
            kh1_n3ds_phase = 3;
            gpu_stats.draws++;
            return;
        }
    }
    if (parts) {
        draw_parts(d, mats, mlo, parts, idx);
        kh1_n3ds_phase = 3;
        gpu_stats.draws++;
        return;
    }
    C3D_DrawElements(GPU_TRIANGLES, gpu_trial == TRIAL_ONE_TRIANGLE ? 3 : (int)d->nv, C3D_UNSIGNED_SHORT, idx);
    kh1_n3ds_phase = 3;
    gpu_stats.draws++;
    gpu_stats.batches++;
    gpu_stats.tris += d->nv / 3;
    gpu_stats.kept += d->nv / 3;
}

static uint32_t byc, own_byc;
void gpu_draw_kept(const Kf3Draw *d, int pal, const float *mats, unsigned mlo, const void *verts, const uint16_t *idx, unsigned b, uint32_t c, uint32_t list) {
    kept_list = list;
    by = b;
    byc = b ? c : 0;
    kept(d, pal, mats, mlo, verts, idx);
    by = 0;
    byc = 0;
}

/* nothing is left out silently: the first of each kind in the log */
static bool left_out(const Kf3Draw *d, const char *why) {
    static struct { const char *why; unsigned n; } seen[12];
    unsigned i;
    gpu_stats.skipped++;
    for (i = 0; i < 12 && seen[i].why && seen[i].why != why; i++) ;
    if (i < 12) { seen[i].why = why; if (++seen[i].n <= 6 || seen[i].n % 4096 == 0)
        printf("kh1-n3ds: picture %u: left out: %s: %u corners, %u matrices, class %u, setup %u, texture %d of target %d on %d, blend %u test %u (%u so far)\n",
               frame, why, (unsigned)d->nv, (unsigned)d->nmat, d->cls, d->pipe.sh.setup, (int)d->tex, d->src, cur_tgt, d->pipe.blend, d->pipe.ztest, seen[i].n); }
    return false;
}

static C3D_Tex again_tex;
/* 2026-12-31: the game's letters (src/text: cells 24 dots high, a pair of triangles each).  This screen gives them 7 to 13 rows: of the full-size picture two rows
 * in three were left out, and a stroke between two rows or columns came out half in each (the owner: "never 100 % readable").  Each is put on whole rows and
 * columns; 12 rows high it is just half the font's, each dot of the screen the mean of four; any other size comes from the smaller copies */
static bool letter_of(const Kf3Draw *d, const Vert *c, float *b) { /* its box on the target's dots and in the font's: x0 y0 x1 y1, s0 t0 s1 t1 */
    unsigned j;
    b[0] = b[2] = c->x; b[1] = b[3] = c->y; b[4] = b[6] = c->s; b[5] = b[7] = c->t;
    if (c->q != 1.0f) return false;
    for (j = 1; j < 6; j++) {
        if (c[j].x < b[0]) b[0] = c[j].x;
        if (c[j].x > b[2]) b[2] = c[j].x;
        if (c[j].y < b[1]) b[1] = c[j].y;
        if (c[j].y > b[3]) b[3] = c[j].y;
        if (c[j].s < b[4]) b[4] = c[j].s;
        if (c[j].s > b[6]) b[6] = c[j].s;
        if (c[j].t < b[5]) b[5] = c[j].t;
        if (c[j].t > b[7]) b[7] = c[j].t;
        if (c[j].q != 1.0f) return false;
    }
    for (j = 0; j < 6; j++) if ((c[j].x != b[0] && c[j].x != b[2]) || (c[j].y != b[1] && c[j].y != b[3])) return false;
    { const float dots = (b[7] - b[5]) * (float)(1 << d->th), across = (b[6] - b[4]) * (float)(1 << d->tw); return dots > 23.4f && dots < 24.6f && across > 1.0f && across < 24.6f; }
}
static bool letter_small(const Kf3Draw *d, const Vert *in) {
    float b[8], rows;
    if (d->nmat || !in || d->nv < 6 || ready_idx || d->src || !letter_of(d, in, b)) return false;
    rows = (b[3] - b[1]) * (float)off[cur_tgt].ph / (float)off[cur_tgt].h;
    return rows > 4.0f && rows < 19.0f && !(rows > 11.9f && rows < 12.1f);
}
static bool letters(const Kf3Draw *d, Vert *v) { /* true: small ones, to be drawn twice (a thin stroke is part of a dot here: half of it becomes three quarters, a whole one stays) */
    bool small = true;
    const float kx = (float)off[cur_tgt].pw / (float)off[cur_tgt].w, ky = (float)off[cur_tgt].ph / (float)off[cur_tgt].h;
    float b[8];
    unsigned i, j;
    int pass;
    if (d->nmat || !d->pipe.sh.tex || d->src || d->nv % 6 || d->nv > 6 * 400) return false;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < d->nv; i += 6) {
            Vert *c = v + i;
            float high, wide, l, t, w, s1;
            if (!letter_of(d, c, b)) { if (!pass) return false; continue; } /* (every pair a letter's, or the draw is left as it is) */
            high = (b[3] - b[1]) * ky;
            wide = (b[2] - b[0]) * kx;
            if (high < 5.0f || high > 19.0f) { if (!pass) return false; continue; }
            if (high > 13.0f) small = false;
            if (!pass) continue;
            s1 = b[6];
            high = floorf(high + 0.5f);
            if (high == 12.0f) { /* half the font's, across as well */
                const float across = (b[6] - b[4]) * (float)(1 << d->tw);
                w = ceilf(across * 0.5f - 0.01f);
                s1 = b[4] + 2.0f * w / (float)(1 << d->tw);
                l = floorf(b[0] * kx + (wide - w) * 0.5f + 0.5f);
            } else { w = wide; l = b[0] * kx; } /* (across as the game has it: put on whole columns too, the gaps of a word came out uneven) */
            t = floorf((b[1] + b[3]) * 0.5f * ky - high * 0.5f + 0.5f);
            for (j = 0; j < 6; j++) {
                const bool right = c[j].x != b[0], under = c[j].y != b[1];
                if (c[j].s == b[6]) c[j].s = s1;
                c[j].x = (l + (right ? w : 0)) / kx;
                c[j].y = (t + (under ? high : 0)) / ky;
            }
        }
    return small && d->pipe.blend && !d->pipe.eq;
}
static bool bound2; /* the third unit has a texture (fade_with) */
static C3D_Tex *bound2_as;
/* and none again.  C3D_TexBind(2, NULL) reads the texture it is given, and there is none: an access to address 12, which stops a console (the emulator only tells
 * of it).  So the library's own note of it is emptied, where it is where this version keeps it; if not, the fog's small one is left there */
#define LIB_TEX2 __C3D_Context[72]
static void unit2_off(void) {
    if (LIB_TEX2 == (u32)(uintptr_t)bound2_as) { LIB_TEX2 = 0; LIB_FLAGS |= 1u << 25; }
    else C3D_TexBind(2, &ramp);
    bound2 = false;
}
static bool ready(const Kf3Draw *d, int pal, const Vert *in) {
    bool textured = d->pipe.sh.tex != 0 && gpu_trial != TRIAL_NO_TEXTURES;
    static unsigned last_fade;
    unsigned fade;
    drawn = NULL;
    fade_with = NULL;
    if (d->cls == 1 || d->cls == 2) return left_out(d, "lines or points");
    if (d->pipe.sh.setup) return left_out(d, "a setup program");
    if (!list_room()) return left_out(d, "the command list is full");
    if (textured && d->src) {
        unsigned s = d->src - 1u, gw = s < TARGETS ? off[s].w : 1, gh = s < TARGETS ? off[s].h : 1;
        C3D_Tex *from = NULL;
        if (s < TARGETS && off[s].screen && main_tgt >= 0) { /* (the display: the 3D target's picture, over its height) */
            s = (unsigned)main_tgt;
            if (last_on < 0) last_on = getenv("KH1_N3DS_LAST") ? atoi(getenv("KH1_N3DS_LAST")) : 1;
            /* Onto that very target: the picture shown last.  Only the game's own screen-wide rectangle (func_00102da8: two triangles, no matrices, 512 wide).  A hit's
             * glass shapes (Clayton, Hook: 96 triangles with the display on them, 1024 wide) read it too, and there its place on the wide screen is not worked out:
             * the command menu stood beside itself.  Those stay left out, as they always were */
            if (s == cur_tgt && last_on && !d->nmat && d->nv == 6 && d->tw == 9) {
                last_want = frame;
                if (!last_there || frame - last_made > 1) return left_out(d, "the picture shown last, not kept yet");
                from = &shown_tex;
                gpu_lasts[1]++;
                if (getenv("KH1_N3DS_LASTLOG") && (gpu_lasts[1] < 16 || gpu_lasts[1] % 64 == 0)) { /* (a test's: where it lies and what it reads) */
                    unsigned i;
                    printf("kh1-last: picture %u: program %d, class %d, %u corners, tw %d th %d wtex %d, target %u x %u drawn %u x %u:", frame, (int)d->vert, (int)d->cls, (unsigned)d->nv, (int)d->tw, (int)d->th, (int)d->wtex,
                           off[s].w, off[s].h, off[s].pw, off[s].ph);
                    for (i = 0; in && ready_idx && i < d->nv && i < 6; i++) { const Vert *c = &in[ready_idx[i]]; printf(" (%.4g %.4g %.4g; %.5g %.5g)", (double)c->x, (double)c->y, (double)c->z, (double)c->s, (double)c->t); }
                    printf("\n");
                }
            }
        }
        if (s >= TARGETS || !off[s].rt) return left_out(d, "a target never drawn");
        if (s == cur_tgt && !from) return left_out(d, "its own target"); /* (its own target: as host/vita/gxm.c) */
        if (!from) from = &off[s].t;
        off[s].used = frame;
        C3D_TexBind(0, from); /* drawn by this chip: row 0 first */
        /* the coordinates are over 2^TW x 2^TH of the game's pixels, or (wtex) the target's whole width, or all of it (2) */
        uvm_now[0] = (d->wtex ? 1.0f : (float)(1 << d->tw) / (float)gw) * (float)off[s].pw / off[s].t.width;
        uvm_now[1] = (d->wtex == 2 ? 1.0f : (float)(1 << d->th) / (float)gh) * (float)off[s].ph / off[s].t.height;
        uvm_now[2] = uvm_now[3] = 0;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, uvm_now[0], uvm_now[1], 0, 0);
    } else if (textured) {
        Tex *t;
        kh1_n3ds_phase = 4;
        t = texture(d, pal, in);
        kh1_n3ds_phase = 3;
        if (gpu_report) {
            if (t) t->named = 1;
            fprintf(gpu_report, "  texture entry %d\n", t ? (int)(t - tex) : -1);
        }
        if (!t) return left_out(d, "no texture");
        if (gpu_trying) { /* (the last trial draws as always, and leaves them so) */
            GPU_TEXTURE_FILTER_PARAM f = gpu_trial == TRIAL_NEAREST ? GPU_NEAREST : GPU_LINEAR;
            C3D_TexSetFilter(&t->t, f, f);
            C3D_TexSetFilterMipmap(&t->t, gpu_trial == TRIAL_BILINEAR || !gpu_smooth ? GPU_NEAREST : f);
        }
        /* An effect's own (a sword's trail, sparks, light, smoke: see-through and placed by the game, or anything that adds or takes light) is drawn from
         * its full-size picture, as the PS2 did: the smaller copies average a thin bright line away (the orange edge of Sora's trail) */
        if (t->t.maxLevel && gpu_sharp && d->pipe.blend && (d->pipe.eq || d->pipe.fd == 1 || !d->nmat) && !(gpu_text && letter_small(d, in))) {
            static C3D_Tex full[2]; /* (read at the draw; two, so that a change of picture is seen) */
            static unsigned turn;
            C3D_Tex *f = &full[turn ^= 1];
            *f = t->t;
            f->maxLevel = 0;
            C3D_TexBind(0, f);
        } else if (t->t.maxLevel && gpu_text && again != A_TINY && letter_small(d, in)) { /* (a face keeps its eyes with the size above, a letter its rows with its own) */
            static C3D_Tex own[2];
            static unsigned turn;
            C3D_Tex *f = &own[turn ^= 1];
            *f = t->t;
            C3D_TexSetLodBias(f, -0.5f);
            C3D_TexBind(0, f);
        } else C3D_TexBind(0, again == A_TINY ? &again_tex : &t->t);
        if (fade_with) { /* (read as the first is: its full size alone, where that is) */
            if (t->t.maxLevel && gpu_sharp && d->pipe.blend && (d->pipe.eq || d->pipe.fd == 1 || !d->nmat)) {
                static C3D_Tex full2[2];
                static unsigned turn2;
                C3D_Tex *f = &full2[turn2 ^= 1];
                *f = fade_with->t;
                f->maxLevel = 0;
                C3D_TexBind(2, bound2_as = f);
            } else C3D_TexBind(2, bound2_as = again == A_TINY ? &again_tex : &fade_with->t);
            bound2 = true;
        }
        drawn = t;
        uvm_now[0] = t->su; uvm_now[1] = t->sv; uvm_now[2] = t->ou; uvm_now[3] = t->ov;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, t->su, t->sv, t->ou, t->ov);
    }
    if (eyes && (int)cur_tgt == main_tgt) eye_row(d->nmat || d->pipe.ztest >= 2); /* (the display's own asks for no depth, 1) */
    if (!last_ok || last_tex != textured || own_by != by) C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_quse, textured, !textured, !by, (float)(by & 0xFF));
    if (!last_ok || own_byc != byc) C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_dcol, (float)(byc & 0xFF), (float)(byc >> 8 & 0xFF), (float)(byc >> 16 & 0xFF), (float)(byc >> 24));
    if (by && (!last_ok || own_by != by || own_byc != byc || !now_ok)) { /* (the same, as the short programs hand it on) */
        const float u = 0.003921568627f, b = 0.000980392f;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_now0, (float)(byc & 0xFF) * u + b, (float)(byc >> 8 & 0xFF) * u + b, (float)(byc >> 16 & 0xFF) * u + b, (float)(byc >> 24) * u + b);
        C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_now1, (float)(by & 0xFF) * 0.00390625f + 0.001953125f, 0.5f, 0.5f, 0.5f);
        now_ok = true;
    }
    if (!by) now_ok = false;
    own_by = by;
    own_byc = byc;
    glow = 0;
    if (lights(d) && !((d->pipe.sh.tfx & 3) == 1 && !(drawn && drawn->full))) {
        if (drawn && drawn->full) glow = 2;
        else if (d->stride == 64) glow = 1; /* (an effect's mesh: its colours are the chip's to work out) */
        else if (d->stride == 44) glow = lit_over;
        else if (by) glow = byc >> 24 > 128;
        else if (in) { unsigned i, k = d->nv < 12 ? d->nv : 12; for (i = 0; i < k && !glow; i++) { const unsigned at = d->nv * i / k; glow = in[ready_idx ? ready_idx[at] : at].rgba[3] > 128; } }
    }
    if (glow != last_glow) last_ok = false;
    last_glow = glow;
    fade = fade_with ? 0x100 | fade_by : 0;
    if (fade != last_fade) last_ok = false;
    last_fade = fade;
    if (!fade && bound2) unit2_off();
    if (!last_ok || last_tex != textured || last.cull != d->cull || !last.nmat != !d->nmat || memcmp(&last.sx0, &d->sx0, 8) ||
        memcmp(&last.pipe, &d->pipe, sizeof d->pipe) || memcmp(&last.u, &d->u, sizeof d->u)) {
        kh1_n3ds_phase = 5;
        state(d, textured);
        kh1_n3ds_phase = 3;
        last = *d;
        last_tex = textured;
        last_ok = true;
    }
    return true;
}

void gpu_draw(const Kf3Draw *d, int pal, const float *mats, const void *verts) {
    const Vert *in = verts;
    bool there = ring && in >= ring && (const u8 *)in < (const u8 *)ring + ring_n; /* drawn where it lies */
    unsigned i;
    Vert *own;
    if (d->stride != sizeof(Vert)) { left_out(d, "a vertex form"); return; }
    if (there && (const u8 *)(in + d->nv) > (const u8 *)ring + ring_n) { left_out(d, "past the picture's vertices"); return; }
    const bool twice = gpu_text && there && !d->nmat && letters(d, (Vert *)(uintptr_t)in);
    if (!ready(d, pal, in)) return;
    if (weigh && drawn) warm(drawn, d, mats, 0, in, NULL);
    gpu_stats.draws++;
    if (d->nmat <= MATS) {
        if (d->nmat) for (i = 0; i < d->nmat; i++) matrix(i, mats + i * 16);
        else { /* target pixels: one matrix takes them to the clip space (their matrix index is 0) */
            const float m[16] = { 2.0f / off[cur_tgt].w, 0, 0, -1, 0, 2.0f / off[cur_tgt].h, 0, -1, 0, 0, 1, 0, 0, 0, 0, 1 };
            matrix(0, m);
        }
        if (there) { run(ring, (unsigned)(in - ring), d->nv); if (twice) run(ring, (unsigned)(in - ring), d->nv); return; }
        if (!(own = cut_room(d->nv))) { left_out(d, "the cut shapes' room"); return; }
        memcpy(own, in, d->nv * sizeof(Vert));
        gpu_stats.copied += d->nv;
        run_own(own, d->nv);
        return;
    }
    if (there) cut_there(d, mats, (Vert *)(uintptr_t)in);
    else cut(d, mats, 0, in, NULL);
}

/* a texture as it is, over what is there */
static void plain_state(void) {
    int i;
    if (bound2) unit2_off();
    for (i = 0; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnvSrc(C3D_GetTexEnv(0), C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
}

/* the 3D target to the top screen, a pixel a pixel (the screen lies on its side) */
static void show_main(u32 shade) {
    const float s = (float)SW / off[main_tgt].t.width, t = (float)SH / off[main_tgt].t.height;
    const float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    static const signed char q[6][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { -1, 1 }, { 1, -1 }, { 1, 1 } };
    unsigned i;
    if (vn + 6 > VERT_MAX) return;
    C3D_FrameDrawOn(screen);
    eye_deep = -1;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_sx, 0, -1, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_sy, -1, 0, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, s, t, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_quse, 1, 0, 1, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_dcol, 0, 0, 0, 0);
    matrix(0, m);
    for (i = 0; i < 6; i++)
        vb[vn + i] = (Vert){ q[i][0], q[i][1], 0.5f, (float)(q[i][0] + 1) / 2, (float)(q[i][1] + 1) / 2, 1, { 255, 255, 255, 255 }, 0, 0, { 0, 0 } };
    C3D_TexBind(0, &off[main_tgt].t);
    plain_state();
    if (shade != 0x808080) { /* (0x80 a channel is 1 on the PS2: half of the chip's 1, doubled) */
        C3D_TexEnv *e = C3D_GetTexEnv(0);
        C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0, GPU_CONSTANT, 0);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvColor(e, shade | 0xFF000000);
        C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_2);
    }
    run(vb, vn, 6);
    vn += 6;
}

void gpu_overlay(int tgt) { over_tgt = tgt; }
static C3D_Tex *film;
static unsigned film_w, film_h;
void gpu_film(void *t, unsigned w, unsigned h) { film = t; film_w = w; film_h = h; }
bool gpu_make_texture(void *t, unsigned w, unsigned h, unsigned rows, bool hard) { /* (as C3D_TexInit, but with memory for its first rows only) */
    C3D_Tex *x = t;
    void *p;
    while (!(p = linearAlloc(w * rows * 3))) if (!hard || !evict(false)) return false;
    memset(x, 0, sizeof *x);
    x->data = p;
    x->fmt = GPU_RGB8;
    x->size = w * rows * 3;
    x->width = (u16)w;
    x->height = (u16)h;
    x->param = GPU_TEXTURE_MODE(GPU_TEX_2D);
    C3D_TexSetFilter((C3D_Tex *)t, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap((C3D_Tex *)t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    return true;
}
static void show_film(void) {
    /* as large as the screen allows in its own shape: the PS2 display's pixels are 448 / 480 as wide as tall (640 x 448 for 4:3).  Half a
     * texel inside the picture's edges */
    const float shape = (float)film_w * 448 / 480 / (float)film_h * SH / SW, x1 = shape < 1 ? shape : 1, y1 = shape > 1 ? 1 / shape : 1, u0 = 0.5f / film->width, u1 = ((float)film_w - 0.5f) / film->width, v0 = 1.0f - 0.5f / film->height, v1 = 1.0f - ((float)film_h - 0.5f) / film->height;
    const float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    static const unsigned char q[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 0, 1 }, { 1, 0 }, { 1, 1 } };
    unsigned i;
    if (vn + 6 > VERT_MAX) return;
    C3D_RenderTargetClear(screen, C3D_CLEAR_COLOR, 0, 0);
    C3D_FrameDrawOn(screen);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_sx, 0, -1, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_sy, -1, 0, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, 1, 1, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_quse, 1, 0, 1, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_dcol, 0, 0, 0, 0);
    matrix(0, m);
    for (i = 0; i < 6; i++)
        vb[vn + i] = (Vert){ q[i][0] ? x1 : -x1, q[i][1] ? y1 : -y1, 0.5f, q[i][0] ? u1 : u0, q[i][1] ? v1 : v0, 1, { 255, 255, 255, 255 }, 0, 0, { 0, 0 } };
    C3D_TexBind(0, film);
    plain_state();
    run(vb, vn, 6);
    vn += 6;
}
static void show_overlay(void) {
    /* the screen lies on its side: x of the game's 512 (over the middle of the wide view's 640) and its line give the clip space */
    const float x0 = 64.0f / 320.0f - 1.0f, x1 = 576.0f / 320.0f - 1.0f, y0 = 1.0f - 160.0f / 224.0f, y1 = 1.0f - 288.0f / 224.0f;
    const float s = 512.0f / off[over_tgt].w * off[over_tgt].pw / off[over_tgt].t.width, t = 128.0f / off[over_tgt].h * off[over_tgt].ph / off[over_tgt].t.height;
    const float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    static const unsigned char q[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 0, 1 }, { 1, 0 }, { 1, 1 } };
    unsigned i;
    if (vn + 6 > VERT_MAX) return;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, s, t, 0, 0);
    matrix(0, m);
    for (i = 0; i < 6; i++)
        vb[vn + i] = (Vert){ q[i][0] ? x1 : x0, -(q[i][1] ? y1 : y0), 0.5f, q[i][0], q[i][1], 1, { 255, 255, 255, 255 }, 0, 0, { 0, 0 } };
    C3D_TexBind(0, &off[over_tgt].t);
    plain_state();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    run(vb, vn, 6);
    vn += 6;
}

#include "scenemenu.h"
static void chip_done(void);
/* What a corner costs this chip, asked of the chip itself, once, on the title screen.  2026-12-30 (probe1.txt, the owner's console, 8,192 triangles): none
 * sharing a corner 2.22 ms, shared 0.77, strips the same, shared and in the chip's memory 0.49; over the picture 1.84, turned away 1.88.  So it is corners, and
 * 0.09 us each; in the game one costs about 0.49 (2,598 reports: 0.76 ms for 1,000 triangles, 1.56 corners each).  Why?  2027-01-02 (probe3.txt): the same
 * grid with its corners strewn over 1 MiB, as the game's store has them, there and in the chip's memory; the long program; both ways of turning away.
 * 4,096 triangles twice over in a picture, against pictures without.  Only where probe3.txt says "ask" (the owner's card), and the answer replaces that */
#define PROBE_FILE "sdmc:/3ds/kh1/probe3.txt"
enum { P_NONE, P_GRID, P_FAR, P_FARNEAR, P_LONG, P_LONGFAR, P_LONGNEAR, P_WIDE, P_CCW, P_CW, P_WAYS };
#define P_ROOM 32768u /* places for the strewn ones */
static const char *const probe_name[P_WAYS] = { "nothing", "tidy", "strewn", "strewn, the chip's memory", "tidy, long program", "strewn, long", "strewn, long, the chip's memory", "over the picture", "turned away one way", "the other" };
static struct {
    int state; /* 0 not asked yet, 1 at it, 2 over, 3 its places still read */
    unsigned shown, at, was;
    float ms[P_WAYS]; unsigned n[P_WAYS];
    Vert *grid, *wide, *far_, *near_; u16 *list, *lost;
} probe_;
static void probe_free(void) {
    linearFree(probe_.grid); linearFree(probe_.wide); linearFree(probe_.far_); linearFree(probe_.list); linearFree(probe_.lost);
    if (probe_.near_) vramFree(probe_.near_);
    probe_.grid = probe_.wide = probe_.far_ = probe_.near_ = NULL; probe_.list = probe_.lost = NULL;
}
static Vert *probe_grid(float x0, float y0, float w, float h) {
    Vert *v = linearAlloc(65 * 33 * sizeof *v);
    unsigned x, y;
    if (v) for (y = 0; y < 33; y++) for (x = 0; x < 65; x++) v[y * 65 + x] = (Vert){ x0 + w * (float)x / 64, y0 + h * (float)y / 32, 0.5f, 0, 0, 1, { 255, 255, 255, 255 }, 0, 0, { 0, 0 } };
    return v;
}
static bool probe_ask(void) { /* does the card say so */
    char s[700];
    size_t k;
    FILE *f;
    kh1_n3ds_card(CARD_LOG); /* (one at a time at the card, disc.c) */
    f = fopen(PROBE_FILE, "r");
    k = f ? fread(s, 1, sizeof s - 1, f) : 0;
    if (f) fclose(f);
    kh1_n3ds_card(0);
    if (!k) return false;
    s[k] = 0;
    if (!memcmp(s, "ask", 3)) return true;
    printf("kh1-n3ds: the chip was asked before: %s\n", s);
    return false;
}
static void probe_say(const char *s) { FILE *f; kh1_n3ds_card(CARD_LOG); if ((f = fopen(PROBE_FILE, "w"))) { fputs(s, f); fclose(f); } kh1_n3ds_card(0); }
static bool probe_make(void) {
    static u16 to[65 * 33];
    unsigned x, y, i;
    u32 r = 12345;
    u8 *used;
    probe_say("begun, and never ended"); /* (whatever becomes of it, it is not asked again) */
    probe_.grid = probe_grid(1.5f, -0.5f, 1, 1); probe_.wide = probe_grid(-1, -1, 2, 2);
    probe_.far_ = linearAlloc(P_ROOM * sizeof(Vert)); probe_.near_ = vramAlloc(P_ROOM * sizeof(Vert));
    probe_.list = linearAlloc(4096 * 3 * 2); probe_.lost = linearAlloc(4096 * 3 * 2);
    used = calloc(P_ROOM, 1);
    if (!probe_.grid || !probe_.wide || !probe_.far_ || !probe_.near_ || !probe_.list || !probe_.lost || !used) { free(used); probe_free(); probe_say("ask"); return false; }
    for (i = 0; i < 65 * 33; i++) { do { r = r * 1103515245u + 12345u; x = r >> 16 & (P_ROOM - 1); } while (used[x]); used[x] = 1; to[i] = (u16)x; }
    free(used);
    memset(probe_.far_, 0, P_ROOM * sizeof(Vert));
    for (i = 0; i < 65 * 33; i++) probe_.far_[to[i]] = probe_.grid[i];
    for (y = 0; y < 32; y++) for (x = 0; x < 64; x++) {
        u16 *l = probe_.list + (y * 64 + x) * 6, a = (u16)(y * 65 + x);
        l[0] = a; l[1] = (u16)(a + 1); l[2] = (u16)(a + 65); l[3] = (u16)(a + 65); l[4] = (u16)(a + 1); l[5] = (u16)(a + 66);
    }
    for (i = 0; i < 4096 * 3; i++) probe_.lost[i] = to[probe_.list[i]];
    GSPGPU_FlushDataCache(probe_.grid, 65 * 33 * sizeof(Vert)); GSPGPU_FlushDataCache(probe_.wide, 65 * 33 * sizeof(Vert)); GSPGPU_FlushDataCache(probe_.far_, P_ROOM * sizeof(Vert));
    GSPGPU_FlushDataCache(probe_.list, 4096 * 6); GSPGPU_FlushDataCache(probe_.lost, 4096 * 6);
    return true;
}
/* as a picture ends, its own drawing done */
static void probe_draw(void) {
    static const float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    const Vert *v;
    bool lost_;
    unsigned k, w;
    if (probe_.state != 1 || !list_room()) return;
    w = probe_.at = probe_.shown++ % P_WAYS;
    if (w == P_NONE) return;
    if (probe_.shown <= P_WAYS) C3D_SyncTextureCopy((u32 *)probe_.far_, 0, (u32 *)probe_.near_, 0, P_ROOM * sizeof(Vert), GX_TRANSFER_RAW_COPY(1));
    lost_ = w == P_FAR || w == P_FARNEAR || w == P_LONGFAR || w == P_LONGNEAR;
    v = w == P_FARNEAR || w == P_LONGNEAR ? probe_.near_ : lost_ ? probe_.far_ : w >= P_WIDE ? probe_.wide : probe_.grid;
    plain_state();
    C3D_DepthTest(false, GPU_NEVER, 0);
    if (w == P_CCW) C3D_CullFace(GPU_CULL_BACK_CCW);
    if (w == P_CW) C3D_CullFace(GPU_CULL_FRONT_CCW);
    matrix(0, m);
    use(w == P_LONG || w == P_LONGFAR || w == P_LONGNEAR ? &prog : &short_prog[SHORT_V]);
    corners(v, 32, 4, 0x3210, NULL, 0, 0, 0);
    for (k = 0; k < 2; k++) C3D_DrawElements(GPU_TRIANGLES, 4096 * 3, C3D_UNSIGNED_SHORT, lost_ ? probe_.lost : probe_.list);
    C3D_CullFace(GPU_CULL_NONE);
    last_ok = false;
    bound = NULL;
}
/* once the chip is done with the picture before */
static void probe_step(void) {
    extern bool kh1_title_now(void);
    static unsigned quiet;
    static int asked = -1;
    const bool title = kh1_title_now();
    if (asked < 0) asked = probe_ask();
    if (!asked) return;
    if (probe_.state == 0) { if (!title) { if (quiet) probe_.state = 2; } else if (++quiet > 240 && list_room()) { probe_.state = probe_make() ? 1 : 2; probe_.was = P_WAYS; } return; }
    if (probe_.state != 1) return;
    if (probe_.was < P_WAYS && probe_.shown > P_WAYS + 1) { probe_.ms[probe_.was] += C3D_GetDrawingTime(); probe_.n[probe_.was]++; }
    probe_.was = probe_.at;
    if (title && probe_.shown < P_WAYS * 13) return;
    probe_.state = 3; /* (its places are read by two pictures yet) */
    probe_.was = 0;
    if (probe_.n[P_CW] < 6) probe_say("ask"); /* (the title was left: another time) */
    else {
        char s[700];
        unsigned i, n = 0;
        const float none = probe_.ms[0] / (float)probe_.n[0];
        for (i = 0; i < P_WAYS && n < sizeof s; i++) n += (unsigned)snprintf(s + n, sizeof s - n, i ? "; %s %.2f" : "%s %.2f ms", probe_name[i], i ? probe_.ms[i] / (float)probe_.n[i] - none : none);
        printf("kh1-n3ds: the chip asked, 8192 triangles, ms more than the picture alone: %s (%u pictures each)\n", s, probe_.n[1]);
        probe_say(s);
    }
}

/* What a heavy picture costs the chip, asked of the player's own console in the scene itself (2026-12-30).  The title's test says that 40,000 triangles are
 * 4 ms of it, and the beach's take 28: the corners' places, the texture, the pixels?  So here and there a picture's draws on the 3D target are given
 * once more after the picture is whole, nothing of them written (no pixel passes): all of it; in a window of 8 pixels (corners and orders alone);
 * with one small texture; a triangle a draw (orders alone).  A picture's time less the mean of its neighbours' is what that took.  One picture in 16
 * of those with 20,000 triangles, six times each way, then never again (probe2.txt) */
#define AGAIN_FILE "sdmc:/3ds/kh1/probe2.txt"
static struct { int state; unsigned turn, since, n[A_WAYS], tris, draws; float ms[A_WAYS], t[4]; signed char way[4]; bool begun; } ag = { .way = { -1, -1, -1, -1 } };
static unsigned again_least = 20000;
static void again_said(bool over) {
    static const char *const name[A_WAYS] = { "all, nothing written", "corners and orders", "one small texture", "orders" };
    char s[400];
    unsigned i, n = 0;
    FILE *f;
    for (i = 0; i < A_WAYS && n < sizeof s; i++) n += (unsigned)snprintf(s + n, sizeof s - n, "%s%s %.2f", i ? "; " : "", name[i], ag.n[i] ? ag.ms[i] / (float)ag.n[i] : 0.0f);
    printf("kh1-n3ds: the chip asked again, ms for a heavy picture's draws once more: %s (%u times each, %u triangles, %u draws)\n", s, ag.n[0], ag.tris, ag.draws);
    if ((f = fopen(AGAIN_FILE, "w"))) { fprintf(f, "%s: %s\n", over ? "done" : "so far", s); fclose(f); }
}
/* a picture is whole (its draws, not yet the way to the screen): how to draw it again, -1 not */
int gpu_again_due(void) {
    static int asked = -1; /* KH1_N3DS_AGAIN=triangles: not on every player's console */
    if (asked < 0) asked = getenv("KH1_N3DS_AGAIN") != NULL;
    if (!asked) return -1;
    if (ag.state == 2 || film || main_tgt < 0 || !off[main_tgt].rt || (gpu_smooth && !getenv("KH1_N3DS_AGAIN"))) return -1;
    if (!ag.state) {
        char s[16] = "";
        FILE *f = fopen(AGAIN_FILE, "r");
        const char *e = getenv("KH1_N3DS_AGAIN"); /* a test: from so many triangles on */
        if (f) { size_t k = fread(s, 1, sizeof s - 1, f); fclose(f); s[k] = 0; }
        if (e) again_least = (unsigned)atoi(e);
        if (!e && (!memcmp(s, "done", 4) || !memcmp(s, "begun", 5))) { ag.state = 2; return -1; }
        if (!C3D_TexInit(&again_tex, 8, 8, GPU_RGBA8)) { ag.state = 2; return -1; }
        memset(again_tex.data, 0xFF, again_tex.size);
        C3D_TexFlush(&again_tex);
        ag.state = 1;
    }
    if (++ag.since < 16 || gpu_stats.tris < again_least || gpuCmdBufOffset > gpuCmdBufSize * 9 / 20) return -1;
    if (!ag.begun) { FILE *f = fopen(AGAIN_FILE, "w"); ag.begun = true; if (f) { fputs("begun, and never ended", f); fclose(f); } }
    ag.since = 0;
    return (int)(ag.turn % A_WAYS);
}
static GpuStats again_stats;
static bool again_weigh;
bool gpu_again_begin(int way, unsigned tgt) {
    if (!off[tgt].rt || (int)tgt != main_tgt) return false;
    if (again < 0) { again_stats = gpu_stats; again_weigh = weigh; }
    weigh = false;
    again = way;
    bound = NULL;
    aim(tgt);
    return true;
}
void gpu_again_end(void) {
    if (again < 0) return;
    ag.tris = gpu_stats.tris - again_stats.tris;
    ag.draws = gpu_stats.draws - again_stats.draws;
    gpu_stats = again_stats;
    weigh = again_weigh;
    ag.way[frame & 3] = (signed char)again;
    again = -1;
    last_ok = false;
    bound = NULL;
}
/* the chip is done with the picture before: its time, and so what the one before that took more than its neighbours */
static void again_time(void) {
    const unsigned k = frame & 3, b = (frame - 1) & 3, o = (frame - 2) & 3;
    ag.t[b] = C3D_GetDrawingTime();
    if (ag.way[o] >= 0) {
        const int w = ag.way[o];
        const float more = ag.t[o] - (ag.t[(frame - 3) & 3] + ag.t[b]) * 0.5f;
        ag.way[o] = -1;
        if (more > -20 && more < 100) { ag.ms[w] += more; ag.n[w]++; }
        ag.turn++;
        if (ag.turn % (A_WAYS * 2) == 0) { const bool over = ag.turn >= A_WAYS * 6; again_said(over); if (over) ag.state = 2; }
    }
    (void)k;
}

void gpu_frame_end(bool show, u32 shade) {
    probe_.at = P_WAYS; /* (none of its pictures, until it has drawn) */
    bool over = over_tgt >= 0 && over_tgt < (int)TARGETS && off[over_tgt].rt, alone_ = film != NULL;
    if (film) show_film();
    else if ((show || over) && main_tgt >= 0) {
        if (eyes) queue_eyes_to();
        show_main(shade);
        if (over && !sm_hides()) show_overlay();
        if (eyes) {
            if (sm_up()) sm_draw();
            if (queue_eyes_turn(screen, eye_word, eye_n)) {
                last_ok = aimed = false;
                bound = NULL;
                memset(sent_ok, 0, sizeof sent_ok);
                show_main(shade);
                if (over && !sm_hides()) show_overlay();
            } else if (gpu_eyes[1]++ < 20) printf("kh1-n3ds: picture %u: no room for the right eye's list\n", frame);
        }
        probe_draw();
    }
    if (sm_up() && (film || ((show || over) && main_tgt >= 0))) sm_draw();
    over_tgt = -1;
    film = NULL;
    GSPGPU_FlushDataCache(vb, vn * sizeof(Vert));
    if (ring) GSPGPU_FlushDataCache(ring, (u32)((u8 *)(spare_at > spare ? spare_at : spare) - (u8 *)ring)); /* the vertices, the joined draws' indices, the cut runs: one call */
    ring = NULL;
    spare = spare_at = spare_end = NULL;
    gpu_stats.textures = ntex;
    gpu_stats.tex_kib = tex_bytes >> 10;
    gpu_stats.vram_kib = vram_bytes >> 10;
    if (!chip_free()) return;
    if (ag.state == 1) again_time();
    if (probe_.state == 3 && ++probe_.was > 40) { probe_free(); probe_.state = 2; }
    else if (probe_.state < 2) probe_step();
    C3D_FrameEnd(0);
    gpu_stats.cmdbuf = queue_usage();
    if (alone_) chip_done(); /* (a film's few buffers: movie.c takes the last one back at the next picture) */
}

float gpu_ms(void) { return C3D_GetDrawingTime(); }

/* until the chip has carried out all it was given.  Not by its events: C3D_SyncDisplayTransfer and C3D_SyncTextureCopy, called with no frame
 * open, wait for "a transfer has ended", which the last picture's own way to the screen has left standing.  They come back at once, and
 * the processor read the copy while it was being made: the picture's top, the end of the copy, was read first and was not there yet
 * (the title's fade on the console; the emulator copies in no time) */
static void chip_done(void) {
    if (!queue_drain(3ll * SYSCLOCK_ARM11)) gpu_stopped = true;
}

void gpu_wait_done(void) { chip_done(); }
void gpu_wait(void) {
    chip_done();
}

/* a target's texture as rows in memory (row 0 last, as the chip keeps it), RGBA8 words, there until the next picture is begun; the chip idle, no
 * frame open.  Into the next picture's empty command list: half a megabyte in one piece asked of the heap was often not to be had on the console,
 * and what the game reads back, the still picture behind its pause menu, was then the noise of the textures lying at that place of the PS2's
 * own memory (2026-12-30, the beach) */
static u32 *rows_of(C3D_Tex *t) {
    u32 *buf;
    if (t->width * t->height > 512 * 256) return NULL;
    gpu_wait();
    if (gpu_stopped || !(buf = queue_scratch(512 * 256 * 4))) return NULL;
    GSPGPU_FlushDataCache(buf, 512 * 256 * 4);
    C3D_SyncDisplayTransfer(t->data, GX_BUFFER_DIM(t->width, t->height), buf, GX_BUFFER_DIM(t->width, t->height),
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                            GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    chip_done();
    GSPGPU_InvalidateDataCache(buf, 512 * 256 * 4);
    return buf;
}

bool gpu_read(int tgt, unsigned bytes, unsigned x, unsigned y, unsigned w, unsigned h, float kx, float ox, unsigned h0, uint8_t *dst) {
    static u16 col[1024];
    unsigned i, j;
    u32 *px;
    C3D_Tex *t;
    if (tgt < 0) tgt = main_tgt;
    if (tgt < 0 || tgt >= (int)TARGETS || !off[tgt].rt || w > 1024) return false;
    t = &off[tgt].t;
    if (!(px = rows_of(t))) return false;
    for (i = 0; i < w; i++) {
        float c = ((float)(x + i) + 0.5f) * (kx > 0 ? kx : 1.0f) + (kx > 0 ? 0 : ox);
        int p = (int)(c * (float)off[tgt].pw / (float)off[tgt].w);
        col[i] = (u16)(p < 0 ? 0 : p >= (int)off[tgt].pw ? off[tgt].pw - 1 : (unsigned)p);
    }
    for (j = 0; j < h; j++) {
        unsigned p = (2 * (y + j) + 1) * off[tgt].ph / (2 * (h0 ? h0 : off[tgt].h));
        const u32 *row = px + (t->height - 1u - (p < off[tgt].ph ? p : off[tgt].ph - 1)) * t->width;
        for (i = 0; i < w; i++) {
            u32 c = row[col[i]]; /* A B G R from the lowest byte */
            *dst++ = (u8)(c >> 24);
            *dst++ = (u8)(c >> 16);
            *dst++ = (u8)(c >> 8);
            if (bytes == 4) *dst++ = (u8)(((c & 255) * 128 + 127) / 255);
        }
    }
    return true;
}

/* a quad with a texture as it is over a part of a target (the game's pixels), then the target the frame was drawing on */
static bool quad(int tgt, float x, float y, float w, float h, unsigned h0, C3D_Tex *tx, float u0, float v0, float u1, float v1) {
    static const u8 q[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 0, 1 }, { 1, 0 }, { 1, 1 } };
    unsigned i, tw, th, was = cur_tgt;
    if (tgt < 0) tgt = main_tgt;
    if (tgt < 0 || tgt >= (int)TARGETS || !off[tgt].rt || vn + 6 > VERT_MAX) return false;
    tw = off[tgt].w;
    th = h0 ? h0 : off[tgt].h;
    aim((unsigned)tgt);
    {
        const float m[16] = { 2.0f / tw, 0, 0, -1, 0, 2.0f / th, 0, -1, 0, 0, 1, 0, 0, 0, 0, 1 };
        matrix(0, m);
    }
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_uvm, 1, 1, 0, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_quse, 1, 0, 1, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, VSH_FVEC_dcol, 0, 0, 0, 0);
    for (i = 0; i < 6; i++)
        vb[vn + i] = (Vert){ x + q[i][0] * w, y + q[i][1] * h, 0.5f, q[i][0] ? u1 : u0, q[i][1] ? v1 : v0, 1, { 255, 255, 255, 255 }, 0, 0, { 0, 0 } };
    C3D_TexBind(0, tx);
    plain_state();
    run(vb, vn, 6);
    vn += 6;
    last_ok = false;
    if (aimed) aim(was);
    return true;
}

bool gpu_put(int tgt, float x, float y, float w, float h, unsigned h0, const uint32_t *px, unsigned pw, unsigned ph) {
    unsigned W = pow2(pw), H = pow2(ph), i, j;
    Tex *t = NULL;
    u32 size;
    if (!pw || !ph || W > 1024 || H > 1024 || W * H > 512 * 512 || !workspace()) return false;
    for (i = 0; i < ntex && !t; i++)
        if (!tex[i].bytes) t = &tex[i];
    if (!t) {
        if (ntex == TEX_MAX) return false;
        t = &tex[ntex++];
        t->bytes = 0;
    }
    for (j = 0; j < H; j++)
        for (i = 0; i < W; i++) work[j * W + i] = scale_alpha(px[(j < ph ? j : ph - 1) * pw + (i < pw ? i : pw - 1)], 0);
    while (!C3D_TexInit(&t->t, (u16)W, (u16)H, GPU_RGBA8))
        if (!evict(false)) return false;
    encode(work, W, H, GPU_RGBA8, C3D_Tex2DGetImagePtr(&t->t, 0, &size));
    C3D_TexFlush(&t->t);
    C3D_TexSetFilter(&t->t, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&t->t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    t->src = 0;
    t->gen = ~0u; /* nobody's: gone when the chip is done with this frame (tidy) */
    t->used = t->made = frame;
    drawn_n++;
    t->moved = 0;
    t->vram = 0;
    t->heat = -1; t->now = 0;
    t->judged = t->t.fmt != GPU_RGBA8 || !t->t.maxLevel || !gpu_pack || t->t.width * t->t.height < 64 * 64;
    t->bytes = (u32)t->t.size;
    tex_bytes += t->bytes;
    return quad(tgt, x, y, w, h, h0, &t->t, 0, 1, (float)pw / W, 1 - (float)ph / H);
}

bool gpu_blit(int tgt, float x, float y, float w, float h, int src, float sx, float sy) {
    float ku, kv;
    if (src < 0 || src >= (int)TARGETS || !off[src].rt || src == tgt) return false;
    off[src].used = off[tgt].used = frame;
    ku = (float)off[src].pw / off[src].w / off[src].t.width;
    kv = (float)off[src].ph / off[src].h / off[src].t.height;
    return quad(tgt, x, y, w, h, 0, &off[src].t, sx * ku, sy * kv, (sx + w) * ku, (sy + h) * kv);
}

FILE *gpu_report;
unsigned gpu_textures(const char *path) {
    FILE *f;
    u32 *buf = NULL;
    unsigned i, j, n = 0;
    gpu_wait();
    if (gpu_stopped || !(f = fopen(path, "wb"))) return 0;
    for (i = 0; i < ntex; i++) {
        Tex *t = &tex[i];
        const Src *s = &src[t->src];
        u32 head[16], bytes = 0;
        if (!t->named) continue;
        t->named = 0;
        if (!t->bytes) continue;
        while (!(buf = linearAlloc(t->bytes)) && evict(false)) ;
        if (!t->bytes || !buf) { linearFree(buf); continue; }
        memset(buf, 0xAA, t->bytes);
        GSPGPU_FlushDataCache(buf, t->bytes);
        C3D_SyncTextureCopy(t->t.data, 0, buf, 0, t->bytes, GX_TRANSFER_RAW_COPY(1)); /* what the chip sees, not our cache */
        chip_done();
        GSPGPU_InvalidateDataCache(buf, t->bytes);
        if (s->px && s->gen == t->gen)
            bytes = s->fmt == GPU_SRC_P4 ? (s->w + 7u) / 8 * 4 * s->h : ((s->w + 7u) & ~7u) * s->h * (s->fmt == GPU_SRC_P8 ? 1 : s->fmt == GPU_SRC_RGBA8 ? 4 : 2);
        for (j = 0; j < GPU_PALETTES && pal_hash[j] != t->pal; j++) ;
        head[0] = 0x31584554; /* "TEX1" */
        head[1] = i; head[2] = t->t.width; head[3] = t->t.height; head[4] = t->t.fmt; head[5] = t->t.maxLevel; head[6] = t->bytes; head[7] = t->vram;
        head[8] = t->t.param; head[9] = t->t.lodParam; head[10] = (u32)t->t.data; head[11] = t->src; head[12] = (u32)s->w | (u32)s->h << 16;
        head[13] = s->fmt; head[14] = bytes; head[15] = j < GPU_PALETTES ? j : 0xFFFFFFFFu;
        fwrite(head, 1, sizeof head, f);
        fwrite(buf, 1, t->bytes, f);
        if (bytes) fwrite(s->px, 1, bytes, f);
        if (j < GPU_PALETTES) fwrite(pals[j], 4, 256, f);
        linearFree(buf);
        n++;
    }
    fclose(f);
    return n;
}

static char late_path[96];
static void late_keep(void) { bool l = queue_late; queue_late = false; gpu_keep(late_path); queue_late = l; }
bool gpu_keep(const char *path) {
    u8 row[SW * 3];
    u32 *px;
    FILE *f;
    unsigned x, y;
    if (queue_late && strstr(path, "shot_")) { /* (the test: the picture as it is drawn at the latest it may be) */
        snprintf(late_path, sizeof late_path, "%s", path);
        queue_between = late_keep;
        return true;
    }
    if (main_tgt < 0 || !(px = rows_of(&off[main_tgt].t))) return false;
    if (!(f = fopen(path, "wb"))) return false;
    fprintf(f, "P6\n%u %u\n255\n", SW, SH);
    for (y = 0; y < SH; y++) {
        for (x = 0; x < SW; x++) {
            u32 c = px[(off[main_tgt].t.height - 1u - y) * off[main_tgt].t.width + x]; /* the chip stores the last row first */
            row[x * 3] = (u8)(c >> 24); row[x * 3 + 1] = (u8)(c >> 16); row[x * 3 + 2] = (u8)(c >> 8);
        }
        fwrite(row, 1, sizeof row, f);
    }
    fclose(f);
    return true;
}
