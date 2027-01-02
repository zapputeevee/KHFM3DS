/* The way to the graphics chip: two pictures at once, one the chip draws and one being listed (queue.c). */
#pragma once
#include <3ds.h>
#include <citro3d.h>
#include <stdbool.h>
extern unsigned queue_list_bytes; /* one picture's command list, before C3D_Init */
extern bool queue_late;           /* a test (KH1_N3DS_LATE=1): each picture kept from the chip until the next one is ready to go, the latest it may
                                   * be: what is taken back too early then shows in the emulator too, whose chip needs no time */
extern void (*queue_between)(void); /* (called once: the picture before is drawn, this one is not begun) */
bool queue_free(void);            /* the picture before is drawn: the one listed may go (C3D_FrameEnd would wait for it) */
void queue_state(char *out, size_t n);
bool queue_rests(void);           /* the chip has nothing left to do */
bool queue_drain(s64 ticks);      /* until all that was given is drawn; false after so long (negative: for ever) */
void *queue_scratch(size_t n);    /* memory of the chip's for a moment, up to a list's bytes: the next picture's list, which is empty while no picture is
                                   * open and the chip rests (after queue_drain); NULL else.  Nobody else's from then to the next picture's begin */
float queue_usage(void);          /* the last list's share of its room */
/* the beat (queue.c): how many of the game's vblanks the next picture comes after the one before, set before C3D_FrameEnd; 0: seen as soon as it is drawn;
 * 3: that too, but counted as if it came after two */
extern unsigned queue_beat;
/* a picture for each eye (the 3D slider; 2027-01-01): what was listed from _from to _to is listed again for the right one, without the copies of textures; flip: where
 * a shift by depth was sent, its w and, two words on, its z: their signs are turned.  _turn: the left one goes to the screen's memory; false: no room, one for both */
bool queue_eyes_room(bool want);  /* the right eye's three buffers, 844 KiB, made or given back; false: there are none */
void queue_eyes_from(void), queue_eyes_to(void);
void queue_eyes_proof(void);
unsigned queue_shown(void); /* the number of the picture on the screen: its buffer stays as it is until the next one's is shown */
bool queue_eyes_turn(C3D_RenderTarget *screen, u32 *const *flip, unsigned n);
#include "seen.h"
extern volatile unsigned queue_spare, queue_spares; /* the least a picture was done before it was seen, us, of the last 48; how many such */
