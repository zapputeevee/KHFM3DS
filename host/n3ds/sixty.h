/* sixty.h (main.c): up to 60 pictures a second in the field.  A test's only (KH1_N3DS_SIXTY=1), until it holds 60 everywhere.
 *
 * The game waits for one vblank more than a step needs in the field (D_002BBE0C, 1: 30 pictures a second) and none in its menus, and scales each step by
 * the vblanks that went by (display.c func_001104e0).  With 60 allowed it does not wait for that one.  A picture that takes longer than a vblank is not made
 * up for afterwards: the step after it stands for the vblanks that are over (kh1_step_due), so the game keeps its speed at 60, at 45 and at 30.
 * Events keep the beat they were written for (scenetime.c counts their vblanks), and so do films, the Gummi Ship and whatever has no player. */
int kh1_sixty;               /* KH1_N3DS_SIXTY=1 */
volatile int kh1_step_free;  /* the step that ends now does not wait for its second vblank */
volatile int kh1_free_now;   /* the field runs so (render.c, the beat: a picture of one vblank after one of two is seen for one) */
unsigned kh1_sixty_steps[5]; /* (the log's) steps of 1, 2, 3, 4 vblanks; of those asked for, how many kept the game's beat */
extern s32 D_0037A378;       /* the script's event bits: 1 an event runs, 0 its skip run */
s32 kh1_step_waits(s32 waits) {
    extern u8 *D_002E26A0[];
    kh1_step_free = kh1_free_now = 0;
    if (!kh1_sixty || waits != 1) return waits;
    if ((D_0037A378 & 3) || !D_002E26A0[0] || kh1_n3ds_movie_on()) { kh1_sixty_steps[4]++; return waits; }
    kh1_step_free = kh1_free_now = 1;
    return 0;
}
void kh1_step_ends(void) { kh1_step_free = 0; }
/* how many vblanks the step that ends now stands for: this one, and those the clock is behind by */
int kh1_step_due(void) {
    int n = 1;
    if (!unpaced) {
        const s64 late = behind();
        if (late >= v_ticks) n += (int)(late / v_ticks);
        if (n > 4) n = 4;
    }
    kh1_sixty_steps[n - 1]++;
    return n;
}
static void sixty_start(void) {
    if (!getenv("KH1_N3DS_SIXTY")) return;
    kh1_sixty = atoi(getenv("KH1_N3DS_SIXTY"));
    printf("kh1-n3ds: up to %d pictures a second\n", kh1_sixty ? 60 : 30);
}
