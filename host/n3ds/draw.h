#ifndef KH1_N3DS_DRAW_H
#define KH1_N3DS_DRAW_H
/* gpu.h's calls as orders to a thread of their own (draw.c), on the core the system shares with an application: the recorder goes on
 * with the next picture while the last one is handed to the chip.  The orders are carried out one after another as they were given,
 * so each call means what it means in gpu.h.  What an order points at must stay as it is until dq_free, given after it, or a wait:
 *   dq_begun   the frames before this one are off the chip (their vertices' memory may be written again)
 *   dq_sync    everything given is done, and the caller may use gpu.h itself */
#include "gpu.h"
bool dq_start(void);
void dq_spent(unsigned id);
void dq_source(unsigned id, unsigned w, unsigned h, unsigned fmt, bool texa, const void *px);
void dq_palette(unsigned id, const uint32_t *col);
void dq_free(void *p);       /* free(p) when everything before is done */
/* the pictures' own memory: blocks of 2^n KiB halved and joined again (a buddy system), so pictures that come and go never leave it
 * in pieces, as they did the heap; past it, the heap.  px_free from either thread; dq_free takes such a block too */
bool px_start(size_t bytes);
void *px_alloc(size_t n);
void px_free(void *p);
extern size_t px_used;
void dq_begin(float near_);  /* a frame (near_: its nearest character, for two eyes, 0 nobody), and its vertices */
void dq_vertices(const void *base, size_t n, size_t room);
bool dq_target(unsigned tgt, unsigned rt, unsigned w, unsigned h, bool clear); /* false: nothing is drawn there */
void dq_draw(const Kf3Draw *d, int pal, const float *mats, const void *verts);
/* narrow: idx is nv 32-bit indices, each under 65,536, made 16-bit where they lie first */
/* by: 0x100 | the fog of all its vertices, whose colour is byc then (RGBA8); 0: the vertices' own */
void dq_draw_kept(const Kf3Draw *d, int pal, const float *mats, unsigned mlo, const void *verts, const void *idx, bool narrow, unsigned by, uint32_t byc, uint32_t list); /* list: a kept list's own number, 0 none */
void dq_put(int tgt, float x, float y, float w, float h, unsigned h0, uint32_t *px, unsigned pw, unsigned ph); /* px is freed */
void dq_blit(int tgt, float x, float y, float w, float h, int src, float sx, float sy);
void dq_overlay(int tgt);
void dq_film(void *t, unsigned w, unsigned h);
bool dq_resting(void); /* HOME or the lid */
void dq_end(bool show, uint32_t shade, uint32_t beat); /* beat: queue.c's */
void dq_begun(void);
void dq_sync(void);
void dq_direct(bool yes);    /* after dq_sync: the caller carries its orders out itself, until told otherwise */
extern volatile bool dq_boxed;  /* the stopped picture is on the card (or there is nothing to keep) */
extern unsigned dq_us_busy, dq_us_chip, dq_us_wait; /* the thread's own time, of it waiting for the chip; the recorder's waits for the thread */
#endif
