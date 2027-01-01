/* The 3DS platform's own interface (host/n3ds/). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#define KH1_DIR "sdmc:/3ds/kh1"
#define KH1_ISO KH1_DIR "/kh1.iso"
#define KH1_LOG KH1_DIR "/log.txt"
void kh1_n3ds_where_me(int k); /* this thread is the profile's 0 (the game), 1 (the graphics side) or 2 (the drawing): main.c */
#define KH1_PAD KH1_DIR "/pad.txt" /* a button script (host/null/pad.c), for unattended runs; absent: the console's buttons */
#define KH1_SHOTS KH1_DIR "/shots.txt" /* picture numbers to keep as shot_N.ppm, to compare with a reference; absent: none */
void kh1_n3ds_audio_init(void), kh1_n3ds_audio_stop(void), kh1_n3ds_audio_prof(unsigned ticks); /* audio.c */
extern unsigned kh1_n3ds_snd_us[2], kh1_n3ds_snd_late, kh1_n3ds_snd_ticks, kh1_n3ds_snd_by[4];
int kh1_n3ds_idle(int core);
void kh1_perf_tick(int who), kh1_perf_said(void), kh1_perf_memory(void); /* perf.c: the processor's own counters, for a card with a file /3ds/kh1/perf */
/* threads.c: the app's threads, ended before it is */
extern volatile bool kh1_n3ds_closing;
Thread kh1_n3ds_thread(ThreadFunc fn, void *arg, size_t stack, int prio, int core);
u32 kh1_n3ds_core1(void);
void kh1_n3ds_ends(void);
int kh1_n3ds_threads_end(void);
/* disc.c: the card, one at a time, and who has it (0: done with it) */
enum { CARD_GAME = 1, CARD_LOG, CARD_MAP, CARD_PAUSE, CARD_SAVE, CARD_FILM };
void kh1_n3ds_card(int who), kh1_n3ds_card_hang(const char *name, unsigned long frame);
int kh1_n3ds_card_watch(char *q, size_t n);
void kh1_n3ds_movie_stop(void);
unsigned kh1_n3ds_snd_ahead(void); /* frames mixed and not heard yet */
void kh1_n3ds_movie_init(void), kh1_n3ds_movie_mix(short *out, unsigned n); /* movie.c */
bool kh1_n3ds_movie_on(void);
void kh1_n3ds_quiet(void); /* render.c: every picture given so far is on the screen, the chip idle (the game's thread) */
void kh1_n3ds_quit(int code) __attribute__((noreturn));
