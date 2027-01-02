#ifndef KH1_N3DS_GPU_H
#define KH1_N3DS_GPU_H
/* The 3DS's graphics chip drawing the port's draw list (gpu.c).  Plain C types: the game's headers and libctru's name
 * the same types differently, so neither is included here. */
#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "kf3.h"

typedef struct {
    unsigned draws, batches, tris, skipped, copied;   /* the frame's; copied: vertices that could not be read in place */
    unsigned skinned, beside; /* corners bent this picture; not bent, their shape beside it */
    unsigned shorts; /* triangles drawn by the short programs */
    unsigned unseen; /* triangles of kept lists left out, their part of the list beside the picture */
    unsigned fast, moves; /* of the textured screen, how much is read from the chip's own memory, %; textures moved so far */
    unsigned pack_us, pack_calls;
    unsigned packed, poor; /* since the start: textures made in the compressed form, palettes that would have shown it */
    unsigned textures, tex_kib, vram_kib, built, built_kib; /* textures held, in main memory and the chip's own; built this frame */
    unsigned kept;                                    /* triangles from vertices that stay (gpu_draw_kept), this frame */
    unsigned shrunk;                                  /* textures kept smaller for want of room, since the start */
    unsigned build_us;                                /* making textures, since the start */
    unsigned was_tris, was_draws;                     /* the last whole picture's */
    float cmdbuf;                                     /* the command buffer's use, 0 .. 1 */
} GpuStats;
void gpu_source_spent(unsigned id);
extern int gpu_sums; /* KH1_N3DS_SUMS=1, a test: what a texture is made of, and the texture, still what they were? (gpu.c) */
uint32_t gpu_sum(const void *px, unsigned w, unsigned h, unsigned fmt);
void gpu_source_sum(unsigned id, uint32_t sum); bool gpu_lost(unsigned id); /* its picture is gone, what was made of it stays; a texture was asked for that would have needed it */
extern int gpu_beside, gpu_parts, gpu_direct, gpu_short; void gpu_ab(char *out, size_t n); extern int gpu_pack; extern int gpu_sharp, gpu_glow; /* soft-alpha textures compressed where it does not show (KH1_N3DS_PACK=0: never) */
bool gpu_pack_some(unsigned us, bool open); /* the drawing thread with nothing to do: some of that; false: nothing left.  open: a picture is being listed */
extern bool gpu_smooth; /* the two nearest sizes of a texture blended (KH1_N3DS_SMOOTH=1) */
extern GpuStats gpu_stats;
extern volatile uint32_t kh1_n3ds_phase; /* what is being done, for main.c's sampler: 4 a texture's lookup, 5 the state, 6 matrices, 7 the draw itself, 8 a flush */
extern unsigned gpu_list_kib; /* the command lists' memory, before gpu_init */
extern int gpu_slow;       /* 1: every texture made the long way, for a compare */
extern int gpu_tex_drop;   /* 1: textures larger than 128 x 128 are kept at half size */
extern float gpu_lod;      /* the smaller copies' bias: below 0, sharper */
extern int gpu_mips;       /* 1 (the default): smaller copies of each texture for far surfaces */
extern unsigned gpu_tex_budget; /* bytes of textures kept when some are not in use */

/* a source picture's texels: texfmt.h's upload forms */
enum { GPU_SRC_RGBA8 = 1, GPU_SRC_A1B5G5R5, GPU_SRC_P8, GPU_SRC_P4 };
#define GPU_SOURCES 1024u
#define GPU_PALETTES 512u
extern unsigned gpu_fades[3]; /* draws of a palette mixed of two (platform/fade.h): by the combiner, not, textures made for them */

bool gpu_init(void);
void gpu_exit(void);
extern uint32_t *(*gpu_work)(void); /* 512 x 512 words to make a texture in, lent for the moment (none set: gpu.c's own) */
void *gpu_alloc(size_t bytes);  /* memory the chip reads: vertices there are drawn where they lie */
/* a source picture, the GS's alpha (0x80 is 1.0).  px must stay as it is until the id is given again: regions of it
 * become textures when a draw first needs them */
void gpu_source(unsigned id, unsigned w, unsigned h, unsigned fmt, bool texa, const void *px);
/* px NULL: gpu_fetch is asked for the texels when a texture is made, valid until it is asked again */
extern const void *(*gpu_fetch)(unsigned id);
void gpu_palette(unsigned id, const uint32_t *col); /* 256 colours, copied */
void gpu_sources_clear(void);
const void *gpu_source_of(unsigned id, uint32_t s[5], uint32_t *bytes); /* a source as it was given (id, w, h, fmt, texa), its texels; NULL: none */
const uint32_t *gpu_palette_of(unsigned id);
extern float gpu_eye_look[3];   /* for two eyes: how far off this picture's camera looks, its nearest character (0 nobody), whether it is another camera */
bool gpu_eyes_on(void);
bool gpu_frame_begin(bool vsync);
/* the frame's vertices when they are in gpu_alloc's memory (n bytes of its room, whose rest the renderer may use until
 * the chip is done with the frame) */
void gpu_vertices(const void *base, size_t n, size_t room);
/* a render target begins (rt as KF3_RT_*).  false: not drawn on this console (the PS2's own copy to its display) */
bool gpu_target(unsigned tgt, unsigned rt, unsigned w, unsigned h, bool clear);
/* pal: the palette's id for an indexed source, else -1 */
void gpu_draw(const Kf3Draw *d, int pal, const float *mats, const void *verts);
extern const char *gpu_log; /* "1": each texture made in two pictures of 64 is a line in the log */
extern unsigned gpu_fake_stop; /* a test: the chip counts as stopped from this picture on (0: never) */
extern unsigned gpu_waited; /* us the listing of pictures waited for the chip */
extern bool gpu_stopped;   /* the chip did not finish a picture within 3 seconds: it never will */
/* the same from vertices that stay in gpu_alloc's memory, through 16-bit indices there (both flushed by their writer);
 * mats: matrices mlo .. nmat - 1 */
void gpu_draw_kept(const Kf3Draw *d, int pal, const float *mats, unsigned mlo, const void *verts, const uint16_t *idx, unsigned by, uint32_t byc, uint32_t list); /* by: 0x100 | the fog of all its vertices, whose colour is byc then; 0: their own */
void gpu_flush(const void *p, size_t n); /* what the processor wrote in gpu_alloc's memory, for the chip */
/* the picture the PS2's video output lays over the finished one (pause: src/screen/fade.c, PMODE 0xFF03): target tgt's 512 x 128
 * pixels at lines 160 to 287 of 448, by their own alpha.  With the 3D target's last picture under it, in a frame of its own */
void gpu_overlay(int tgt); /* -1: none */
/* a film's picture (movie.c) on the screen instead of the 3D target's, this frame: w x h of the texture t (a C3D_Tex), its first row the
 * top one, 4:3 */
void gpu_film(void *t, unsigned w, unsigned h);
bool gpu_make_texture(void *t, unsigned w, unsigned h, unsigned rows, bool hard); /* RGB8 of w x h, whose rows from this one on are never read */ /* between frames.  hard: old textures make way for it */
int gpu_again_due(void); bool gpu_again_begin(int way, unsigned tgt); void gpu_again_end(void); /* the picture's draws once more, for the chip's time alone (gpu.c) */
void gpu_frame_end(bool show, uint32_t shade);  /* show: the 3D target goes to the top screen; shade: times this colour, 0x80 a channel leaving it as it is */
float gpu_ms(void);        /* the chip's time for the last picture */
void gpu_wait(void);       /* until the chip is done with what it was given */
void gpu_wait_done(void);  /* the same just after gpu_frame_end, and gpu_ms is then that picture's */
/* a target's pixels to memory, between frames: w x h from (x, y) of the game's pixels, bytes a pixel 3 or 4 (RGB, RGBA with
 * the GS's alpha).  kx: the target's pixels a column when the whole view is squeezed into w columns, else 0 and ox the
 * margin on its left.  h0: the height the rows are over (0: the target's own).  tgt -1: the 3D target */
bool gpu_read(int tgt, unsigned bytes, unsigned x, unsigned y, unsigned w, unsigned h, float kx, float ox, unsigned h0, uint8_t *dst);
/* within a frame: a picture (RGBA8, the GS's alpha) or a part of another target over a part of a target.  h0 as above */
bool gpu_put(int tgt, float x, float y, float w, float h, unsigned h0, const uint32_t *px, unsigned pw, unsigned ph);
bool gpu_blit(int tgt, float x, float y, float w, float h, int src, float sx, float sy);
/* a report of one picture: while gpu_report is set each textured draw adds a line naming its texture, and gpu_textures writes
 * those textures afterwards (between frames): as the chip's own copy engine reads them, with the picture and palette each
 * was made from.  tools/n3ds/report.py shows them */
extern FILE *gpu_report;
/* one picture drawn over and over, each time without one of the chip's jobs (chiptest/main.c): what its time goes to */
enum { TRIAL_NONE, TRIAL_NO_TEXTURES, TRIAL_NEAREST, TRIAL_NO_BLENDING, TRIAL_NO_TESTS, TRIAL_NO_FOG, TRIAL_ONE_PIXEL, TRIAL_ONE_TRIANGLE, TRIAL_FLAT, TRIAL_BILINEAR, TRIALS };
extern int gpu_trial;
extern bool gpu_trying;
unsigned gpu_textures(const char *path);
bool gpu_keep(const char *path); /* the 3D target as a PPM (between frames) */
#endif
