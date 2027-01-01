/* 2027-01-01 (KH1 3DS): palettes that are two others mixed.  The game fades a room's walls from one palette to another (src/gfx/texanim.c,
 * func_00102118: Monstro's insides): it draws the first into the CLUT's place, 16 x 16, and the second over it by an alpha, another one every picture.
 * This chip has no palettes: each wall was made again every picture (20 ms of them).  But its combiner mixes two textures by a constant, which
 * is the same sum: so the GS side (gsmem.c, spr_runs) tells here which two a palette was mixed of, and by how much, and the chip's side
 * (host/n3ds/gpu.c, texture) draws such a wall with the two textures of it, which stay.
 * Written by the graphics side alone, read by the drawing thread: an entry is good while its hash is the one looked for. */
#ifndef KH1_FADE_H
#define KH1_FADE_H
#define KH1_FADES 256u     /* by the mixed palette's hash */
#define KH1_FADE_PALS 64u  /* the palettes mixed */
typedef struct { volatile unsigned hash; unsigned short a, b; unsigned by; } KH1Fade; /* a x (128 - by) + b x by, over 128; by 0 to 128 */
typedef struct { volatile unsigned hash; unsigned seen; unsigned col[256]; } KH1FadePal; /* in the entries' order; seen: how often it was named */
extern KH1Fade kh1_fades[KH1_FADES];
extern KH1FadePal kh1_fade_pals[KH1_FADE_PALS];
extern volatile unsigned kh1_fade_n; /* palettes mixed so far; 0: nothing to look for */
/* a palette's hash, the same on both sides */
static __inline__ unsigned kh1_pal_hash(const unsigned *c) {
    unsigned h = 2166136261u, i;
    for (i = 0; i < 256; i++) { /* the shift: a product alone never brings the top bits (the alphas) down, so pairs of them cancel */
        h = (h ^ c[i]) * 16777619u;
        h ^= h >> 15;
    }
    return h ? h : 1;
}
#endif
