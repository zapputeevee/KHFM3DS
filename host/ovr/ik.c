/* #217 (docs/di-room3-cutscene.md): the override of func_001636d0 (host/ovr/overrides.tsv, bit 10, "ik"), the skeleton's
 * pass that turns each bone's local pose into its matrices (the two-bone IK, the aim and the plain bones).  It is the
 * draft nonmatchings/session23-match/s23m3__001636d0_394w_b2.c (shift/drafts.tsv) with one change: a plain bone (the
 * outer switch's default, the inner switch's case 0, no parent pose, no aim, no ground hit, flags 0x01800003 and the
 * bone-number fields clear: most of a character's bones) is done here in one piece instead of eight calls:
 *
 *   s = a * parent's s (func_001627d0), pos = the parent's matrix applied to t (func_00162848), the bone's local matrix
 *   from its angles (func_00162cd0, unless flag 0x02000000 keeps it), the matrix by its parent's (func_00162c5c), its
 *   rows 0-2 scaled by s (sceVu0ScaleVectorXYZ) into the world matrix, whose row 3 is pos (sceVu0CopyVector).
 *
 * Each step is the form the call reaches today (forms.h's ovr_apply1 / ovr_p21 / ovr_mtxmul when their neon= bits are
 * set, the matching C when not), so the results are the same bits; the scaling's multiplies are NEON's (a denormal is a
 * zero of its sign, forms.h's tolerance).  Every other bone runs the draft's code as it is.  neon= without bit 10
 * (0x3ff) calls the game's code (kh1c_func_001636d0) instead.
 *
 * Check mode (host KH1_HOST_IKCHECK=1): each call runs the game's code first, keeps what it wrote (the model's s, world
 * and local matrices, D_00351E10's rows, D_00573F10's joint rows, D_00574F10 / F20, the flags and xC), puts the inputs
 * back, runs this form and compares; the counts of calls compared, that differ (must be 0) and too large to keep (#236:
 * must be 0 too; up to 1,024 bones and 256 joints are kept) are printed at the end. */
#include "platform/lazy.h"
#include "common.h"
#include "ovr.h"
#include "forms.h"

typedef f32 IkMtx[4][4];
typedef struct {
    f32 a[4];
    f32 b[4];
    union {
        f32 t[4];
        struct { f32 x, y, z; u32 par; } p;
    } u;
} IkBone;
typedef struct {
    f32 len[4];   /* +0x00 */
    s32 x10;      /* +0x10 */
    u8 pad14[0xC];
    s32 x20;      /* +0x20 */
    u8 pad24[0x90 - 0x24];
    s32 bone[4];  /* +0x90 */
} IkHdr;
typedef struct {
    s16 n;
    IkBone *bones;
    IkHdr *h;
} IkMdl;
typedef struct { f32 a[4]; f32 s[4]; f32 r[4]; f32 t[4]; } IkXf;
typedef struct {
    IkMdl **mdl;
    u8 pad4[8];
    s32 xC;
    u8 pad10[0x150 - 0x10];
    IkXf *x150;
    IkMtx *x154;
    IkMtx *x158;
} IkObj;
typedef struct {
    u8 pad[0x14];
    u32 *fl;      /* +0x14: the bones' flags */
    u8 pad18[0x2C - 0x18];
    s32 nj;       /* +0x2C: the joints (host/ovr/motion.c's MoBits n2C; read by the check mode only) */
} IkAnim;
typedef struct {
    f32 p0[4];
    f32 p1[4];
    f32 hit[4];
    s16 id;
    u8 pad[14];
} IkRay;

extern IkMtx D_00351E10[];
extern IkMtx D_00573F10[];
extern f32 D_00574F10[];
extern f32 D_00574F20[];

void func_00118590(IkRay *, s32);
void func_001625c8(IkMtx, IkMtx);
void func_001627d0(f32 *, f32 *, f32 *);
void func_00162848(f32 *, IkMtx, f32 *);
void func_001628a0(IkMtx, IkMtx, f32 *);
void func_00162c5c(IkMtx, IkMtx, IkMtx);
void func_00162cd0(f32 *, f32 *, IkMtx);
void func_00162d00(f32 *, s32, IkMtx, IkMtx, f32 *, f32, f32, f32, f32);
void func_00163150(IkObj *, s32);
void func_00267370(f32 *, f32 *, f32 *);
void func_002673b8(f32 *, f32 *);
void func_00267530(f32 *, f32 *, f32 *);
void func_002675a8(f32 *, f32 *);
void func_00267768(IkMtx, IkMtx, f32);
void func_00267e90(f32 *, f32 *, f32);
void sceVu0UnitMatrix(IkMtx);

void kh1c_func_001636d0(IkObj *o, IkAnim *an);
void kh1c_func_00162848(f32 *d, f32 (*m)[4], const f32 *v);
void kh1c_func_00162cd0(const f32 *rot, const f32 *t, f32 (*m)[4]);
void kh1c_func_00162c5c(f32 (*d)[4], f32 (*a)[4], f32 (*b)[4]);

/* bones done here (plain) and all bones, over the run (the coverage: neonprof=1's "ik" calls are the passes) */
u32 kh1_ovr_ik_plain, kh1_ovr_ik_bones;
/* natrb-4 (docs/native-rb.md step 5): the pass's make-up, counted always: [0] plain bones, [1] case 1 (one bone to a
 * target), [2] case 2 / 3 (the two-bone IK), [3] their ground rays (func_00118590), [4] the default's other bones,
 * [5] func_00163150's calls; in the calls neonprof times (1 in OVR_SAMPLE): [6] us in runs of plain bones, [7] us in
 * the other bones, [8] us in func_00163150, [9] the calls so timed */
u32 kh1_ovr_ik_n[16];
/* natrb-8 (docs/native-rb.md step 5, config ikpf=, host KH1_HOST_IKPF): the next bones' rows asked for ahead (PLD), as
 * the Vita's plain bone (~2.6 us, ~1,150 cycles for ~150 of NEON) waits on its rows coming from memory.  Only loads
 * hinted: no value read or written changes.  1 the default, 0 off, 2 the A/B: neonprof's timed passes (and every pass
 * by the same parity) alternate it, and kh1_ovr_ik_n[10..15] keep the timed passes' plain bones apart: [10] / [11] us
 * with / without, [12] / [13] their plain bones, [14] / [15] the passes */
int kh1_ovr_ikpf = 1;
#define IK_PF 3 /* bones ahead */
static __inline__ __attribute__((always_inline)) void ik_pf(const IkObj *o, const IkBone *bn, s32 i, s32 n) {
    if (i + IK_PF < n) {
        const char *b = (const char *)(bn + IK_PF), *x = (const char *)&o->x150[i + IK_PF],
                   *l = (const char *)&o->x158[i + IK_PF], *w = (const char *)&o->x154[i + IK_PF],
                   *t = (const char *)&D_00351E10[i + IK_PF];
        __builtin_prefetch(b);
        __builtin_prefetch(b + 32);
        __builtin_prefetch(x);
        __builtin_prefetch(x + 32);
        __builtin_prefetch(l);
        __builtin_prefetch(l + 32);
        __builtin_prefetch(w, 1);
        __builtin_prefetch(w + 32, 1);
        __builtin_prefetch(t, 1);
        __builtin_prefetch(t + 32, 1);
    }
}
static u32 ik_tt;
static int ik_tk;
#define IK_SECT(k)                                                                                                     \
    do {                                                                                                               \
        if (tim && ik_tk != (k)) {                                                                                     \
            u32 ik_now = kh1_ovr_now_us();                                                                             \
            kh1_ovr_ik_n[6 + ik_tk] += ik_now - ik_tt;                                                                 \
            ik_tt = ik_now;                                                                                            \
            ik_tk = (k);                                                                                               \
        }                                                                                                              \
    } while (0)
#define IK_163150(o, i)                                                                                                \
    do {                                                                                                               \
        kh1_ovr_ik_n[5]++;                                                                                             \
        if (tim) {                                                                                                     \
            int ik_k0 = ik_tk;                                                                                         \
            IK_SECT(2);                                                                                                \
            func_00163150(o, i);                                                                                       \
            IK_SECT(ik_k0);                                                                                            \
        } else                                                                                                         \
            func_00163150(o, i);                                                                                       \
    } while (0)

#if !defined(OVR_NEON) && defined(KH1_N3DS)
/* 2026-12-30: a plain bone for a processor without NEON.  The forms above were loops there, multiplying by the zeros and ones of three turns and copying
 * every matrix twice, 530 instructions a bone and 1,200 bones a picture at Destiny Islands: a tenth of the game's core.  These are the same products
 * and sums in the same order with the terms left out that are a finite number times 0 (they add nothing: a sum begun from +0 stays what it is), so the
 * same bits (KH1_HOST_IKCHECK=1 compares).  0: the row before, or the turn's own last column, is not 0, 0, 0 (the general way then) */
#define IK_Z(v) (*(const u32 *)(const void *)&(v) << 1) /* 0 for either zero */
static __attribute__((noinline)) int ik_plain_v(f32 (*__restrict__ tm)[4], f32 (*__restrict__ wm)[4], f32 (*__restrict__ lm)[4], f32 (*__restrict__ par)[4], f32 (*__restrict__ pm)[4], const IkXf *__restrict__ x, int turn) {
    const f32 z = 0.0f;
    f32 l00, l01, l02, l10, l11, l12, l20, l21, l22;
    f32 p0, p1, p2, s, a, b, c;
    if (IK_Z(par[0][3]) | IK_Z(par[1][3]) | IK_Z(par[2][3])) return 0;
    if (turn) {
        f32 cx, sx, cy, sy, cz, sz, t0, t2;
        ovr_cossin(x->r[0], &cx, &sx);
        ovr_cossin(x->r[1], &cy, &sy);
        ovr_cossin(x->r[2], &cz, &sz);
        l00 = z + cy * cz; l01 = z + cy * sz; l02 = z - sy;
        t0 = z + sx * sy; t2 = z + sx * cy;
        l10 = z + t0 * cz - cx * sz; l11 = z + t0 * sz + cx * cz; l12 = t2;
        t0 = z + cx * sy; t2 = z + cx * cy;
        l20 = z + t0 * cz + sx * sz; l21 = z + t0 * sz - sx * cz; l22 = t2;
        lm[0][0] = l00; lm[0][1] = l01; lm[0][2] = l02; lm[0][3] = z;
        lm[1][0] = l10; lm[1][1] = l11; lm[1][2] = l12; lm[1][3] = z;
        lm[2][0] = l20; lm[2][1] = l21; lm[2][2] = l22; lm[2][3] = z;
        lm[3][0] = x->t[0]; lm[3][1] = x->t[1]; lm[3][2] = x->t[2]; lm[3][3] = 1.0f;
    } else {
        if (IK_Z(lm[0][3]) | IK_Z(lm[1][3]) | IK_Z(lm[2][3])) return 0;
        l00 = lm[0][0]; l01 = lm[0][1]; l02 = lm[0][2];
        l10 = lm[1][0]; l11 = lm[1][1]; l12 = lm[1][2];
        l20 = lm[2][0]; l21 = lm[2][1]; l22 = lm[2][2];
    }
    /* the product with the parent, a column of it at a time, and that column of the world matrix (each row by its own size) */
#define IK_COL(j) \
    p0 = par[0][j]; p1 = par[1][j]; p2 = par[2][j]; \
    a = z + p0 * l00 + p1 * l01 + p2 * l02; b = z + p0 * l10 + p1 * l11 + p2 * l12; c = z + p0 * l20 + p1 * l21 + p2 * l22; \
    tm[0][j] = a; tm[1][j] = b; tm[2][j] = c; \
    s = x->s[0]; wm[0][j] = a * s; s = x->s[1]; wm[1][j] = b * s; s = x->s[2]; wm[2][j] = c * s
    {
        const f32 tx = x->t[0], ty = x->t[1], tz = x->t[2], q0 = pm[0][0] * tx + pm[1][0] * ty + pm[2][0] * tz + pm[3][0], q1 = pm[0][1] * tx + pm[1][1] * ty + pm[2][1] * tz + pm[3][1],
                  q2 = pm[0][2] * tx + pm[1][2] * ty + pm[2][2] * tz + pm[3][2];
        IK_COL(0);
        IK_COL(1);
        IK_COL(2);
        tm[0][3] = tm[1][3] = tm[2][3] = z;
        wm[0][3] = wm[1][3] = wm[2][3] = z;
        tm[3][0] = tm[3][1] = tm[3][2] = z; tm[3][3] = 1.0f;
        wm[3][0] = q0; wm[3][1] = q1; wm[3][2] = q2; wm[3][3] = 1.0f;
    }
#undef IK_COL
    return 1;
}
#endif

/* a plain bone: the steps the draft takes for it, in its order (see the header) */
static __inline__ __attribute__((always_inline)) void ik_plain(IkObj *o, IkBone *bn, s32 i, u32 f) {
    s32 k = bn->u.p.par & 0x3FF;
    IkMtx *par, *tm = &D_00351E10[i], *lm = &o->x158[i], *wm = &o->x154[i];
    IkXf *x = &o->x150[i];
    f32 pos[4] __attribute__((aligned(16)));
    f32 *pm;
    if (k == 0x3FF) {
        par = D_00573F10;
        x->s[0] = x->a[0];
        x->s[1] = x->a[1];
        x->s[2] = x->a[2];
        pm = D_00573F10[0][0];
    } else {
        par = &D_00351E10[k];
        x->s[0] = o->x150[k].s[0] * x->a[0]; /* func_001627d0: xyz, w kept */
        x->s[1] = o->x150[k].s[1] * x->a[1];
        x->s[2] = o->x150[k].s[2] * x->a[2];
        pm = o->x154[k][0];
    }
#if !defined(OVR_NEON) && defined(KH1_N3DS)
    if (OVR_ON(OVR_APPLY1) && OVR_ON(OVR_P21) && OVR_ON(OVR_MTXMUL) && ik_plain_v(*tm, *wm, *lm, *par, (f32 (*)[4])pm, x, !((f >> 25) & 1))) return;
#endif
    if (OVR_ON(OVR_APPLY1)) ovr_apply1(pos, (f32 (*)[4])pm, x->t);
    else kh1c_func_00162848(pos, (f32 (*)[4])pm, x->t);
    pos[3] = 1.0f;
    if (!((f >> 25) & 1)) {
        if (OVR_ON(OVR_P21)) ovr_p21(x->r, x->t, *lm);
        else kh1c_func_00162cd0(x->r, x->t, *lm);
    }
#ifdef OVR_NEON
    if (OVR_ON(OVR_MTXMUL)) {
        f32 (*a)[4] = *par, (*b)[4] = *lm;
        float32x4_t a0 = vld1q_f32(a[0]), a1 = vld1q_f32(a[1]), a2 = vld1q_f32(a[2]), a3 = vld1q_f32(a[3]);
        float32x4_t b0 = vld1q_f32(b[0]), b1 = vld1q_f32(b[1]), b2 = vld1q_f32(b[2]);
#define IK_ROW(bi)                                                                                     \
    vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(a0, vget_low_f32(bi), 0), a1,          \
                                                 vget_low_f32(bi), 1), a2, vget_high_f32(bi), 0), a3, \
                   vget_high_f32(bi), 1)
        float32x4_t r0 = IK_ROW(b0), r1 = IK_ROW(b1), r2 = IK_ROW(b2);
#undef IK_ROW
        const float32x4_t e3 = { 0.0f, 0.0f, 0.0f, 1.0f };
        /* the product's row 3 is written over by vf0 below (the draft's sqc2 after the switch), and the world
         * matrix's row 3 by pos: neither is read in between */
        vst1q_f32((*tm)[0], r0);
        vst1q_f32((*tm)[1], r1);
        vst1q_f32((*tm)[2], r2);
        vst1q_f32((*tm)[3], e3);
        /* sceVu0ScaleVectorXYZ: xyz by s, w the product's */
        vst1q_f32((*wm)[0], vsetq_lane_f32(vgetq_lane_f32(r0, 3), vmulq_n_f32(r0, x->s[0]), 3));
        vst1q_f32((*wm)[1], vsetq_lane_f32(vgetq_lane_f32(r1, 3), vmulq_n_f32(r1, x->s[1]), 3));
        vst1q_f32((*wm)[2], vsetq_lane_f32(vgetq_lane_f32(r2, 3), vmulq_n_f32(r2, x->s[2]), 3));
        vst1q_f32((*wm)[3], vld1q_f32(pos));
        return;
    }
#endif
    if (OVR_ON(OVR_MTXMUL)) ovr_mtxmul(*tm, *par, *lm);
    else kh1c_func_00162c5c(*tm, *par, *lm);
    {
        s32 r;
        for (r = 0; r < 3; r++) {
            (*wm)[r][0] = (*tm)[r][0] * x->s[r];
            (*wm)[r][1] = (*tm)[r][1] * x->s[r];
            (*wm)[r][2] = (*tm)[r][2] * x->s[r];
            (*wm)[r][3] = (*tm)[r][3];
        }
        __builtin_memcpy((*wm)[3], pos, 16);
        (*tm)[3][0] = 0.0f, (*tm)[3][1] = 0.0f, (*tm)[3][2] = 0.0f, (*tm)[3][3] = 1.0f;
    }
}

#if !defined(OVR_NEON) && defined(KH1_N3DS)
/* 2026-12-31: the plain bones one after another without leaving for each: 70 of 100 bones are, and each was a call with seven arguments, its places worked
 * out anew, ten lines of memory asked for ahead of which one was never read, and its matrices written column by column.  ik_plain_v's products and sums in
 * its order, so the same bits.  From bone i on; the first one that is not plain (or whose parent's matrix is not a turn, a size and a place) is returned */
#define IK_NOTPLAIN 0x11EFF803u /* the numbers and kinds of ik_form's test, in one */
static __attribute__((noinline)) s32 ik_run(IkObj *__restrict__ o, const IkBone *__restrict__ bn, const u32 *__restrict__ fl, s32 i, s32 n) {
    IkXf *const xs = o->x150;
    IkMtx *const ws = o->x154, *const ls = o->x158;
    const f32 z = 0.0f;
    u32 done = 0;
    for (; i < n; i++, bn++) {
        const u32 f = fl[i];
        const f32 (*par)[4], (*pm)[4];
        f32 (*tm)[4], (*wm)[4], (*lm)[4];
        IkXf *x;
        f32 l00, l01, l02, l10, l11, l12, l20, l21, l22, p0, p1, p2, s0, s1, s2;
        s32 k;
        if (i + IK_PF < n) {
            __builtin_prefetch(&bn[IK_PF].u.p.par);
            __builtin_prefetch(&xs[i + IK_PF]);
            __builtin_prefetch((const char *)&xs[i + IK_PF] + 32);
            __builtin_prefetch(ls[i + IK_PF]);
            __builtin_prefetch((const char *)ls[i + IK_PF] + 32);
            __builtin_prefetch(ws[i + IK_PF], 1);
            __builtin_prefetch((const char *)ws[i + IK_PF] + 32, 1);
        }
        if (f >> 26 & 1) continue;
        if (f & IK_NOTPLAIN) break;
        x = &xs[i]; tm = D_00351E10[i]; wm = ws[i]; lm = ls[i];
        k = bn->u.p.par & 0x3FF;
        s0 = x->a[0]; s1 = x->a[1]; s2 = x->a[2];
        if (k == 0x3FF) { par = (const f32 (*)[4])D_00573F10[0]; pm = par; }
        else {
            const f32 *q = xs[k].s;
            par = (const f32 (*)[4])D_00351E10[k]; pm = (const f32 (*)[4])ws[k];
            s0 = q[0] * s0; s1 = q[1] * s1; s2 = q[2] * s2;
        }
        if (IK_Z(par[0][3]) | IK_Z(par[1][3]) | IK_Z(par[2][3])) break;
        if (!(f >> 25 & 1)) {
            f32 cx, sx, cy, sy, cz, sz, t0, t2;
            ovr_cossin(x->r[0], &cx, &sx);
            ovr_cossin(x->r[1], &cy, &sy);
            ovr_cossin(x->r[2], &cz, &sz);
            l00 = z + cy * cz; l01 = z + cy * sz; l02 = z - sy;
            t0 = z + sx * sy; t2 = z + sx * cy;
            l10 = z + t0 * cz - cx * sz; l11 = z + t0 * sz + cx * cz; l12 = t2;
            t0 = z + cx * sy; t2 = z + cx * cy;
            l20 = z + t0 * cz + sx * sz; l21 = z + t0 * sz - sx * cz; l22 = t2;
            lm[0][0] = l00; lm[0][1] = l01; lm[0][2] = l02; lm[0][3] = z;
            lm[1][0] = l10; lm[1][1] = l11; lm[1][2] = l12; lm[1][3] = z;
            lm[2][0] = l20; lm[2][1] = l21; lm[2][2] = l22; lm[2][3] = z;
            lm[3][0] = x->t[0]; lm[3][1] = x->t[1]; lm[3][2] = x->t[2]; lm[3][3] = 1.0f;
        } else {
            if (IK_Z(lm[0][3]) | IK_Z(lm[1][3]) | IK_Z(lm[2][3])) break;
            l00 = lm[0][0]; l01 = lm[0][1]; l02 = lm[0][2];
            l10 = lm[1][0]; l11 = lm[1][1]; l12 = lm[1][2];
            l20 = lm[2][0]; l21 = lm[2][1]; l22 = lm[2][2];
        }
        x->s[0] = s0; x->s[1] = s1; x->s[2] = s2;
        {
            const f32 tx = x->t[0], ty = x->t[1], tz = x->t[2];
            const f32 q0 = pm[0][0] * tx + pm[1][0] * ty + pm[2][0] * tz + pm[3][0], q1 = pm[0][1] * tx + pm[1][1] * ty + pm[2][1] * tz + pm[3][1],
                      q2 = pm[0][2] * tx + pm[1][2] * ty + pm[2][2] * tz + pm[3][2];
#define IK_COL(j) \
            p0 = par[0][j]; p1 = par[1][j]; p2 = par[2][j]; \
            { const f32 a = z + p0 * l00 + p1 * l01 + p2 * l02, b = z + p0 * l10 + p1 * l11 + p2 * l12, c = z + p0 * l20 + p1 * l21 + p2 * l22; \
              tm[0][j] = a; tm[1][j] = b; tm[2][j] = c; wm[0][j] = a * s0; wm[1][j] = b * s1; wm[2][j] = c * s2; }
            IK_COL(0)
            IK_COL(1)
            IK_COL(2)
#undef IK_COL
            tm[0][3] = tm[1][3] = tm[2][3] = z;
            tm[3][0] = tm[3][1] = tm[3][2] = z; tm[3][3] = 1.0f;
            wm[0][3] = wm[1][3] = wm[2][3] = z;
            wm[3][0] = q0; wm[3][1] = q1; wm[3][2] = q2; wm[3][3] = 1.0f;
        }
        done++;
    }
    kh1_ovr_ik_plain += done;
    kh1_ovr_ik_n[0] += done;
    return i;
}
#endif

static void ik_form(IkObj *o, IkAnim *an)
{
    f32 v0[4] __attribute__((aligned(16)));
    f32 pos[4] __attribute__((aligned(16)));
    f32 d[4] __attribute__((aligned(16)));
    f32 up[4] __attribute__((aligned(16)));
    f32 tgt[4] __attribute__((aligned(16)));
    IkMtx pm __attribute__((aligned(16)));
    IkMtx rm __attribute__((aligned(16)));
    IkMtx sm __attribute__((aligned(16)));
    IkRay ray __attribute__((aligned(16)));
    f32 cr[4] __attribute__((aligned(16)));
    s32 i;
    s32 flg;
    s32 j;
    f32 *trow;
    f32 *pp;
    IkBone *bn;
    IkHdr *h;
    IkMtx *par, *tm, *lm, *lm1;
    u32 f;
    s32 s2;
    s32 k, s0, s1, hit;
    f32 hl;
    f32 *xs;
    IkMtx *wm;
    s32 n;
    IkMtx *src;
    int tim, pf;
    s32 nb;
    u32 ik_p0 = 0, ik_u0 = 0;

    h = (*o->mdl)->h;
    flg = (o->xC >> 4) & 1;
    if (h->x20 != -1) {
        an->fl[h->x20 - 1] &= ~0x02000000;
    } else if (h->x10 != 1) {
        an->fl[h->x10 - 1] &= ~0x02000000;
    }
    bn = (*o->mdl)->bones;
    kh1_ovr_ik_bones += (*o->mdl)->n;
    tim = kh1_ovr_prof && ((kh1_ovr_calls[OVR_IK] - 1) & (OVR_SAMPLE - 1)) == 0; /* (natrb-4: OVR_DISPATCH's timed call) */
    /* (natrb-8: ikpf=2 by the timed passes' parity, every pass between them as the last timed one) */
    pf = kh1_ovr_ikpf == 1 || (kh1_ovr_ikpf == 2 && !(kh1_ovr_ik_n[9] & 1));
    if (tim) {
        kh1_ovr_ik_n[9]++;
        ik_tt = kh1_ovr_now_us();
        ik_tk = 0;
        ik_p0 = kh1_ovr_ik_n[0];
        ik_u0 = kh1_ovr_ik_n[6];
    }
    nb = (*o->mdl)->n;
    if (pf) /* (the first bones' rows too) */
        for (i = 0; i < IK_PF && i < nb; i++) ik_pf(o, bn + i - IK_PF, i - IK_PF, nb);
    for (i = 0; i < (*o->mdl)->n; i++, bn++) {
#if !defined(OVR_NEON) && defined(KH1_N3DS)
        if (kh1_bone_fast && !tim && !(o->xC & 0xC) && !(an->fl[i] & IK_NOTPLAIN) && OVR_ON(OVR_APPLY1) && OVR_ON(OVR_P21) && OVR_ON(OVR_MTXMUL)) {
            const s32 to = ik_run(o, bn, an->fl, i, nb);
            bn += to - i;
            i = to;
            if (i >= nb) break;
        }
#endif
        if (pf) ik_pf(o, bn, i, nb);
        f = an->fl[i];
        if ((f >> 26) & 1) continue;
        /* #217: a plain bone (the default case with f & 3 == 0, no bit 23 / 24, no bone number in s0) */
        if (!(f & 0x01E00003u) && !(((f >> 19) & 0x200) | ((f >> 11) & 0x1FF))) {
            IK_SECT(0);
            ik_plain(o, bn, i, f);
            kh1_ovr_ik_plain++;
            kh1_ovr_ik_n[0]++;
            if (o->xC & 0xC) IK_163150(o, i);
            continue;
        }
        IK_SECT(1);
        kh1_ovr_ik_n[(f >> 21 & 3) == 1 ? 1 : (f >> 21 & 2) ? 2 : 4]++;
        j = i;
        k = bn->u.p.par & 0x3FF;
        if (k == 0x3FF) {
            par = D_00573F10;
            o->x150[i].s[0] = o->x150[i].a[0];
            o->x150[i].s[1] = o->x150[i].a[1];
            o->x150[i].s[2] = o->x150[i].a[2];
        } else {
            par = &D_00351E10[k];
            func_001627d0(o->x150[i].s, o->x150[k].s, o->x150[i].a);
        }
        s2 = f >> 21;
        hit = 0;
        tm = &D_00351E10[i];
        hl = 0.0f;
        lm = &o->x158[i];
        switch (s2 & 3) {
        case 1:
            (*lm)[3][0] = o->x150[j].t[0];
            (*lm)[3][1] = o->x150[j].t[1];
            (*lm)[3][2] = o->x150[j].t[2];
            func_001625c8(o->x154[bn->u.p.par & 0x3FF], pm);
            s0 = ((an->fl[i + 1] >> 19) & 0x200) | ((an->fl[i + 1] >> 11) & 0x1FF);
            pos[3] = 1.0f;
            n = s0 - 1;
            pos[0] = D_00573F10[n][3][0];
            pos[1] = D_00573F10[n][3][1];
            pos[2] = D_00573F10[n][3][2];
            func_00162848(v0, pm, pos);
            if ((f & 3) == 3) {
                s1 = ((f >> 18) & 0x200) | ((f >> 2) & 0x1FF);
                func_00162848(tgt, pm, D_00573F10[s1 - 1][3]);
                func_00162d00(v0, 0, *lm, 0, tgt, o->x150[j].a[0] * bn[1].u.t[0], hl, o->x150[j].r[0], hl);
            } else {
                func_00162d00(v0, 0, *lm, 0, 0, o->x150[j].a[0] * bn[1].u.t[0], hl, o->x150[j].r[0], hl);
            }
            trow = (*tm)[3];
            xs = o->x150[i].a;
            func_00267e90(sm[0], (*lm)[0], xs[0]);
            func_00267e90(sm[1], (*lm)[1], xs[1]);
            func_00267e90(sm[2], (*lm)[2], xs[2]);
            func_002675a8(sm[3], (*lm)[3]);
            func_00162c5c(o->x154[i], o->x154[bn->u.p.par & 0x3FF], sm);
            func_00162848(o->x154[i][3], o->x154[bn->u.p.par & 0x3FF], o->x150[i].t);
            o->x154[i][3][3] = 1.0f;
            func_001628a0(*tm, o->x154[i], o->x150[i].s);
            func_00162848(o->x154[i + 1][3], o->x154[i], bn[1].u.t);
            o->x154[i + 1][3][3] = 1.0f;
            break;
        case 2:
        case 3:
            if (o->xC & 3) {
                for (k = 0; k < 4; k++) {
                    if (i == (*o->mdl)->h->bone[k] - 1) {
                        hit = 1;
                        hl = (*o->mdl)->h->len[k];
                        break;
                    }
                }
            }
            (*lm)[3][0] = o->x150[i].t[0];
            (*lm)[3][1] = o->x150[i].t[1];
            (*lm)[3][2] = o->x150[i].t[2];
            func_001625c8(o->x154[bn->u.p.par & 0x3FF], pm);
            lm1 = &o->x158[i + 1];
            func_001627d0(o->x150[i + 1].s, o->x150[i].s, o->x150[i + 1].a);
            s0 = ((an->fl[i + 2] >> 19) & 0x200) | ((an->fl[i + 2] >> 11) & 0x1FF);
            pos[3] = 1.0f;
            n = s0 - 1;
            pos[0] = D_00573F10[n][3][0];
            pos[1] = D_00573F10[n][3][1];
            pos[2] = D_00573F10[n][3][2];
            if (hit) {
                IkBone *b2 = &bn[2];
                ray.p0[0] = pos[0] * D_00574F20[0] + D_00574F10[0];
                ray.p0[2] = pos[2] * D_00574F20[2] + D_00574F10[2];
                ray.p0[3] = 1.0f;
                ray.p1[0] = 0.0f;
                ray.p0[1] = (pos[1] - b2->u.t[0]) * D_00574F20[1] + D_00574F10[1];
                ray.p1[3] = 1.0f;
                ray.p1[2] = 0.0f;
                ray.p1[1] = (b2->u.t[0] + b2->u.t[0] + hl) * D_00574F20[1];
                kh1_ovr_ik_n[3]++;
                func_00118590(&ray, flg);
                if (ray.id != -1 && ((o->xC & 2) || ray.hit[1] < (pos[1] + hl) * D_00574F20[1] + D_00574F10[1])) {
                    ray.hit[1] = (ray.hit[1] - D_00574F10[1]) / D_00574F20[1] - hl;
                    ray.hit[0] = (ray.hit[0] - D_00574F10[0]) / D_00574F20[0];
                    ray.hit[2] = (ray.hit[2] - D_00574F10[2]) / D_00574F20[2];
                    func_00162848(v0, pm, ray.hit);
                    o->xC |= 0x200000;
                } else {
                    func_00162848(v0, pm, pos);
                }
            } else {
                func_00162848(v0, pm, pos);
            }
            if ((f & 3) == 3) {
                s1 = ((f >> 18) & 0x200) | ((f >> 2) & 0x1FF);
                func_00162848(tgt, pm, D_00573F10[s1 - 1][3]);
                func_00162d00(v0, (s2 & 3) - 2, *lm, *lm1, tgt, o->x150[i].a[0] * bn[1].u.t[0], o->x150[i].a[0] * o->x150[i + 1].a[0] * bn[2].u.t[0], o->x150[i].r[0], o->x150[i + 1].r[0]);
            } else {
                func_00162d00(v0, (s2 & 3) - 2, *lm, *lm1, 0, o->x150[i].a[0] * bn[1].u.t[0], o->x150[i].a[0] * o->x150[i + 1].a[0] * bn[2].u.t[0], o->x150[i].r[0], o->x150[i + 1].r[0]);
            }
            trow = (*tm)[3];
            xs = o->x150[i].a;
            func_00267e90(sm[0], (*lm)[0], xs[0]);
            func_00267e90(sm[1], (*lm)[1], xs[1]);
            func_00267e90(sm[2], (*lm)[2], xs[2]);
            func_002675a8(sm[3], (*lm)[3]);
            func_00162c5c(o->x154[i], o->x154[bn->u.p.par & 0x3FF], sm);
            func_00162848(o->x154[i][3], o->x154[bn->u.p.par & 0x3FF], o->x150[i].t);
            o->x154[i][3][3] = 1.0f;
            func_001628a0(*tm, o->x154[i], o->x150[i].s);
            sceVu0UnitMatrix(sm);
            sm[0][0] = 1.0f / o->x150[i].a[0];
            sm[1][1] = 1.0f / o->x150[i].a[1];
            sm[2][2] = 1.0f / o->x150[i].a[2];
            func_00162c5c(sm, sm, *lm1);
            func_001627d0(o->x150[i + 1].s, o->x150[i].a, o->x150[i + 1].a);
            xs = o->x150[i + 1].s;
            func_00267e90(sm[0], sm[0], xs[0]);
            func_00267e90(sm[1], sm[1], xs[1]);
            func_00267e90(sm[2], sm[2], xs[2]);
            func_002675a8(sm[3], sm[3]);
            func_00162c5c(o->x154[i + 1], o->x154[i], sm);
            func_00162848(o->x154[i + 1][3], o->x154[i], bn[1].u.t);
            o->x154[i + 1][3][3] = 1.0f;
            func_001628a0(D_00351E10[i + 1], o->x154[i + 1], o->x150[i + 1].s);
            func_00162848(o->x154[i + 2][3], o->x154[i + 1], bn[2].u.t);
            o->x154[i + 2][3][3] = 1.0f;
            func_001625c8(o->x154[i], pm);
            func_00162c5c(*lm1, pm, o->x154[i + 1]);
            o->x150[i + 1].a[3] = o->x150[i + 1].r[0];
            i++;
            bn++;
            break;
        default:
            s1 = ((f >> 18) & 0x200) | ((f >> 2) & 0x1FF);
            s0 = ((f >> 19) & 0x200) | ((f >> 11) & 0x1FF);
            s2 = f >> 23;
            if ((s2 & 1) || s0 || (f & 0x01000003)) {
                k = bn->u.p.par & 0x3FF;
                if (k == 0x3FF) func_001625c8(D_00573F10[0], pm);
                else func_001625c8(o->x154[k], pm);
            }
            if (s2 & 1) {
                pp = pos;
                pos[0] = o->x154[i][3][0];
                pos[1] = o->x154[i][3][1];
                pos[3] = 1.0f;
                pos[2] = o->x154[i][3][2];
                func_00162848((*lm)[3], pm, pos);
            } else if (s0) {
                pp = pos;
                n = s0 - 1;
                pos[0] = D_00573F10[n][3][0];
                pos[1] = D_00573F10[n][3][1];
                pos[2] = D_00573F10[n][3][2];
                pos[3] = 1.0f;
                func_00162848((*lm)[3], pm, pp);
            } else {
                k = bn->u.p.par & 0x3FF;
                if (k == 0x3FF) {
                    pp = pos;
                    func_00162848(pos, D_00573F10[0], o->x150[i].t);
                } else {
                    pp = pos;
                    func_00162848(pos, o->x154[k], o->x150[i].t);
                }
                pos[3] = 1.0f;
            }
            switch ((s32)f & 3) {
            case 2:
                src = &D_00573F10[s1 - 1];
                { s32 r;
                for (r = 0; r < 3; r++) {
                    for (s0 = 0; s0 < 3; s0++) {
                        (*tm)[r][s0] = (*src)[r][s0];
                    }
                } }
                func_002673b8((*tm)[0], (*tm)[0]);
                trow = (*tm)[3];
                func_002673b8((*tm)[1], (*tm)[1]);
                func_002673b8((*tm)[2], (*tm)[2]);
                wm = &o->x154[i];
                xs = o->x150[i].s;
                func_00267e90((*wm)[0], (*tm)[0], xs[0]);
                func_00267e90((*wm)[1], (*tm)[1], xs[1]);
                func_00267e90((*wm)[2], (*tm)[2], xs[2]);
                func_002675a8((*wm)[3], trow);
                break;
            case 1:
                func_00162848(v0, pm, D_00573F10[s1 - 1][3]);
                if ((s2 & 1) || s0) {
                    func_00267530(d, v0, (*lm)[3]);
                } else {
                    func_00267530(d, v0, o->x150[i].t);
                    func_002675a8((*lm)[3], o->x150[i].t);
#ifdef KH1_N3DS
                    (*lm)[3][3] = 1.0f; /* (that fourth number again: times 0 in the product below, which is not 0 for one that is none) */
#endif
                }
#ifdef KH1_N3DS
                d[3] = 0.0f; /* (it came from the fourth number of the bone's place, which nobody sets: src/util/heap.c) */
#endif
                up[0] = 0.0f;
                up[1] = 1.0f;
                up[2] = 0.0f;
                (*lm)[2][3] = 0.0f;
                (*lm)[1][3] = 0.0f;
                trow = (*tm)[3];
                (*lm)[0][3] = 0.0f;
                func_002673b8((*lm)[0], d);
                func_00267370(cr, d, up);
                func_00267370((*lm)[1], cr, d);
                func_002673b8((*lm)[1], (*lm)[1]);
                func_00267370((*lm)[2], d, (*lm)[1]);
                func_002673b8((*lm)[2], (*lm)[2]);
                sceVu0UnitMatrix(rm);
                func_00267768(rm, rm, o->x150[i].r[0]);
                func_00162c5c(*lm, *lm, rm);
                func_00162c5c(*tm, *par, *lm);
                wm = &o->x154[i];
                xs = o->x150[i].s;
                func_00267e90((*wm)[0], (*tm)[0], xs[0]);
                func_00267e90((*wm)[1], (*tm)[1], xs[1]);
                func_00267e90((*wm)[2], (*tm)[2], xs[2]);
                func_002675a8((*wm)[3], trow);
                break;
            case 0:
                if ((f >> 24) & 1) {
                    func_00162cd0(o->x150[i].r, o->x150[i].t, *lm);
                    func_00162c5c(*tm, D_00573F10[0], *lm);
                } else {
                    if (!((f >> 25) & 1)) func_00162cd0(o->x150[i].r, o->x150[i].t, *lm);
                    func_00162c5c(*tm, *par, *lm);
                }
                xs = o->x150[i].s;
                trow = (*tm)[3];
                wm = &o->x154[i];
                func_00267e90((*wm)[0], (*tm)[0], xs[0]);
                func_00267e90((*wm)[1], (*tm)[1], xs[1]);
                func_00267e90((*wm)[2], (*tm)[2], xs[2]);
                func_002675a8((*wm)[3], trow);
                break;
            default:
                trow = (*tm)[3];
                break;
            }
            func_002675a8(o->x154[i][3], pp);
            if (f & 0x01000003) {
                func_00162c5c(*lm, pm, o->x154[j]);
                func_001628a0(*lm, *lm, d);
            }
            break;
        }
        trow[0] = 0.0f, trow[1] = 0.0f, trow[2] = 0.0f, trow[3] = 1.0f; /* vf0 */
        if (o->xC & 0xC) IK_163150(o, i);
    }
    if (tim) {
        kh1_ovr_ik_n[6 + ik_tk] += kh1_ovr_now_us() - ik_tt;
        if (kh1_ovr_ikpf == 2) { /* (the pass's plain bones' us and count, by its side of the A/B) */
            kh1_ovr_ik_n[pf ? 10 : 11] += kh1_ovr_ik_n[6] - ik_u0;
            kh1_ovr_ik_n[pf ? 12 : 13] += kh1_ovr_ik_n[0] - ik_p0;
            kh1_ovr_ik_n[pf ? 14 : 15]++;
        }
    }
}
#undef IK_SECT
#undef IK_163150

#ifndef KH1_VITA
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int ik_check = -1;
static u32 ik_checked, ik_differ, ik_skipped;
static void ik_report(void) {
    if (ik_check)
        printf("kh1-host: ikcheck: %u passes compared, %u differ, %u skipped (too large to keep)\n", ik_checked, ik_differ,
               ik_skipped);
    printf("kh1-host: ik (neon bit 10%s): %u of %u bones done as plain bones\n", OVR_ON(OVR_IK) ? "" : ", off",
           kh1_ovr_ik_plain, kh1_ovr_ik_bones);
}
/* what a pass writes: the model's bones' s, world and local matrices, D_00351E10's rows, the flags and xC (two more
 * rows than bones: the two-bone case writes i + 2); and, as host/ovr/motion.c's check (#225), the joints' matrices it
 * reads (D_00573F10: 64 rows before D_00574F10, as many as the joints when there are more, which then run on over
 * D_00574F10 / F20) and D_00574F10 / F20, so a write to them would show.  #236: 1,024 bones and 256 joints (it was 256
 * bones, and larger models were passed over without a word). */
#define IK_ROWS 1026
#define IK_JOINTS 256
typedef struct {
    u32 n, jr;
    IkXf x150[IK_ROWS];
    IkMtx x154[IK_ROWS], x158[IK_ROWS], t[IK_ROWS];
    IkMtx jm[IK_JOINTS];
    f32 f10[4], f20[4];
    u32 fl[IK_ROWS];
    s32 xC;
} IkSnap;
#ifdef KH1_N3DS /* (lazy.h) */
static void *ik_in_lz;
#define ik_in (*(IkSnap *)kh1_lazy(&ik_in_lz, sizeof(IkSnap)))
static void *ik_c_lz;
#define ik_c (*(IkSnap *)kh1_lazy(&ik_c_lz, sizeof(IkSnap)))
#else
static IkSnap ik_in, ik_c;
#endif
static int ik_take(IkSnap *s, IkObj *o, IkAnim *an) {
    u32 n = (u32)(*o->mdl)->n + 2, nj = an->nj > 0 ? (u32)an->nj : 0;
    if (n > IK_ROWS || nj > IK_JOINTS) return 0;
    s->n = n;
    s->jr = nj > 64 ? nj : 64;
    memcpy(s->x150, o->x150, n * sizeof(IkXf));
    memcpy(s->x154, o->x154, n * 64);
    memcpy(s->x158, o->x158, n * 64);
    memcpy(s->t, D_00351E10, n * 64);
    memcpy(s->jm, D_00573F10, s->jr * 64);
    memcpy(s->f10, D_00574F10, 16);
    memcpy(s->f20, D_00574F20, 16);
    memcpy(s->fl, an->fl, n * 4);
    s->xC = o->xC;
    return 1;
}
/* 2026-12-31: words that differ, a zero of either sign being the same zero; the first and the largest difference are kept to be told */
static struct { u32 at, n, zeros; f32 a, b, most; } ik_dw;
static int ik_words(const void *pa, const void *pb, u32 bytes) {
    const u32 *a = pa, *b = pb;
    u32 i, bad = 0;
    for (i = 0; i < bytes / 4; i++) {
        f32 x, y, d;
        if (a[i] == b[i]) continue;
        if (!(a[i] << 1) && !(b[i] << 1)) { ik_dw.zeros++; continue; }
        memcpy(&x, &a[i], 4); memcpy(&y, &b[i], 4);
        d = x > y ? x - y : y - x;
        if (!bad++) { ik_dw.at = i; ik_dw.a = x; ik_dw.b = y; ik_dw.most = d; }
        else if (d > ik_dw.most) ik_dw.most = d;
    }
    ik_dw.n = bad;
    return bad != 0;
}
/* the first part that differs, by name, or 0 */
static const char *ik_diff(const IkSnap *a, const IkSnap *b) {
    u32 n = a->n;
    if (n != b->n || a->jr != b->jr) return "count";
    if (a->xC != b->xC) return "xC";
    if (ik_words(a->x150, b->x150, n * sizeof(IkXf))) return "x150";
    if (ik_words(a->x154, b->x154, n * 64)) return "x154";
    if (ik_words(a->x158, b->x158, n * 64)) return "x158";
    if (ik_words(a->t, b->t, n * 64)) return "D_00351E10";
    if (ik_words(a->jm, b->jm, a->jr * 64)) return "D_00573F10";
    if (ik_words(a->f10, b->f10, 16)) return "D_00574F10";
    if (ik_words(a->f20, b->f20, 16)) return "D_00574F20";
    if (ik_words(a->fl, b->fl, n * 4)) return "flags";
    return 0;
}
static void ik_put(const IkSnap *s, IkObj *o, IkAnim *an) {
    memcpy(o->x150, s->x150, s->n * sizeof(IkXf));
    memcpy(o->x154, s->x154, s->n * 64);
    memcpy(o->x158, s->x158, s->n * 64);
    memcpy(D_00351E10, s->t, s->n * 64);
    memcpy(D_00573F10, s->jm, s->jr * 64);
    memcpy(D_00574F10, s->f10, 16);
    memcpy(D_00574F20, s->f20, 16);
    memcpy(an->fl, s->fl, s->n * 4);
    o->xC = s->xC;
}
#endif

#ifdef KH1_N3DS
/* 2026-12-30: Sora without his left leg for minutes at Traverse Town (the console's report 15, build 35; back when enemies came).  Every piece of him was
 * drawn, corner for corner as it should be: what looks like that is a leg whose bones hold no number (KH1_HOST_NANBONE shows the same picture).  Where it
 * came from is not known yet.  So after each pass every bone is asked; one that has none is told of in the log with what it was made from, takes the
 * last good turn it had (its own angles without one), and is made again as a plain bone, those that hang from it after it */
#define IK_NONE(v) ((*(const u32 *)(const void *)&(v) & 0x7FFFFFFFu) > 0x4E800000u) /* none, or beyond 10^9 */
#define IK_KEPT 64u
static struct { const IkObj *o; s32 i; IkMtx lm; } ik_kept[IK_KEPT]; /* the two-bone legs' last good turns */
u32 kh1_ovr_ik_healed;
static __inline__ int ik_none(const f32 (*w)[4]) {
    f32 s = w[0][0] + w[1][1] + w[2][2] + w[3][0] + w[3][1] + w[3][2] + w[0][1] + w[1][2] + w[2][0];
    return IK_NONE(s);
}
static __attribute__((noinline, cold)) void ik_tell(const char *what, const IkObj *o, const IkAnim *an, s32 i) {
    extern unsigned long kh1_host_frame(void);
    const IkXf *x = &o->x150[i]; const f32 (*w)[4] = (const f32 (*)[4])o->x154[i], (*l)[4] = (const f32 (*)[4])o->x158[i];
    const u32 f = an->fl[i], n = (*o->mdl)->n, s0 = i + 2 < (s32)n ? ((an->fl[i + 2] >> 19) & 0x200) | ((an->fl[i + 2] >> 11) & 0x1FF) : 0;
    printf("kh1-bone: %s, picture %lu: bone %d of %u, flags %08x, xC %x, parent %d; a %g %g %g r %g %g %g t %g %g %g s %g %g %g; turn %g %g %g / %g %g %g / %g %g %g; world %g %g %g / %g %g %g / %g %g %g at %g %g %g; size %g %g %g\n",
           what, kh1_host_frame(), i, n, f, o->xC, (s32)((*o->mdl)->bones[i].u.p.par & 0x3FF), x->a[0], x->a[1], x->a[2], x->r[0], x->r[1], x->r[2], x->t[0], x->t[1], x->t[2], x->s[0], x->s[1], x->s[2],
           l[0][0], l[0][1], l[0][2], l[1][0], l[1][1], l[1][2], l[2][0], l[2][1], l[2][2], w[0][0], w[0][1], w[0][2], w[1][0], w[1][1], w[1][2], w[2][0], w[2][1], w[2][2], w[3][0], w[3][1], w[3][2],
           D_00574F20[0], D_00574F20[1], D_00574F20[2]);
    if (s0) printf("kh1-bone:   its joint %u at %g %g %g, x %g %g %g\n", s0 - 1, D_00573F10[s0 - 1][3][0], D_00573F10[s0 - 1][3][1], D_00573F10[s0 - 1][3][2], D_00573F10[s0 - 1][0][0], D_00573F10[s0 - 1][0][1], D_00573F10[s0 - 1][0][2]);
}
static __attribute__((noinline, cold)) void ik_heal(IkObj *o, IkAnim *an, s32 first) {
    static u32 told;
    const s32 n = (*o->mdl)->n;
    s32 i, j;
    kh1_ovr_ik_healed++;
    for (i = first; i < n; i++) {
        IkBone *bn = &(*o->mdl)->bones[i];
        IkXf *x = &o->x150[i];
        u32 f = an->fl[i];
        if ((f >> 26 & 1) || !ik_none((const f32 (*)[4])o->x154[i])) continue;
        { /* each model's bone told of once */
            static u32 seen[64]; const u32 key = (u32)n << 16 | (u32)i | 0x80000000u;
            for (j = 0; j < (s32)told; j++) if (seen[j] == key) break;
            if (j == (s32)told && told < 64) { seen[told++] = key; ik_tell("no number", o, an, i); }
        }
        for (j = 0; j < 3; j++) {
            if (IK_NONE(x->a[j])) x->a[j] = bn->a[j];
            if (IK_NONE(x->r[j])) x->r[j] = bn->b[j];
            if (IK_NONE(x->t[j])) x->t[j] = bn->u.t[j];
        }
        for (j = 0; j < (s32)IK_KEPT; j++)
            if (ik_kept[j].o == o && ik_kept[j].i == i) { memcpy(o->x158[i], ik_kept[j].lm, 64); break; }
        if (j < (s32)IK_KEPT) f |= 1u << 25;
        else if ((f >> 21 & 3) || ik_none((const f32 (*)[4])o->x158[i])) f &= ~(1u << 25);
        ik_plain(o, bn, i, f);
    }
}
/* a test, KH1_HOST_RAYGRID=picture: the ground asked for as a foot does (the two-bone case above) on a grid over the whole room, a foot's heights about
 * the floor there: is every answer a number? */
static void ik_raygrid(const IkObj *o) {
    static long at = -1; extern unsigned long kh1_host_frame(void);
    IkRay ray __attribute__((aligned(16)));
    u32 asked = 0, floor_ = 0, bad = 0, far_ = 0, q; s32 x, z;
    if (at < 0) at = getenv("KH1_HOST_RAYGRID") ? atol(getenv("KH1_HOST_RAYGRID")) : 0;
    if (!at || (long)kh1_host_frame() < at) return;
    at = 0;
    for (x = -6500; x <= 6500; x += 37) for (z = -6500; z <= 6500; z += 37) {
        const f32 fx = x + 0.37f, fz = z + 0.61f; f32 h;
        memset(&ray, 0, sizeof ray);
        ray.p0[0] = fx; ray.p0[1] = -2500.0f; ray.p0[2] = fz; ray.p0[3] = 1.0f; ray.p1[1] = 5000.0f; ray.p1[3] = 1.0f;
        func_00118590(&ray, 0);
        if (ray.id == -1) continue;
        floor_++;
        h = ray.hit[1];
        if (IK_NONE(ray.hit[0]) || IK_NONE(ray.hit[1]) || IK_NONE(ray.hit[2])) { if (bad++ < 20) printf("kh1-ray: at %g %g: piece %d, hit %g %g %g (a long look)\n", fx, fz, ray.id, ray.hit[0], ray.hit[1], ray.hit[2]); continue; }
        for (q = 0; q < 10; q++) {
            static const f32 off[5] = { -9.0f, -4.0f, -1.0f, 0.0f, 3.0f };
            const f32 y = h + off[q % 5];
            memset(&ray, 0, sizeof ray);
            ray.p0[0] = fx; ray.p0[1] = y - 32.0138f; ray.p0[2] = fz; ray.p0[3] = 1.0f; ray.p1[1] = 32.0138f * 2.0f + 5.0f; ray.p1[3] = 1.0f;
            func_00118590(&ray, q / 5);
            asked++;
            if (ray.id == -1) continue;
            if (IK_NONE(ray.hit[0]) || IK_NONE(ray.hit[1]) || IK_NONE(ray.hit[2])) { if (bad++ < 20) printf("kh1-ray: at %g %g %g: piece %d, hit %g %g %g (way %u)\n", fx, y, fz, ray.id, ray.hit[0], ray.hit[1], ray.hit[2], q / 5); }
            else if (ray.hit[1] < y - 90.0f || ray.hit[1] > y + 90.0f || ray.hit[0] < fx - 1.0f || ray.hit[0] > fx + 1.0f) { if (far_++ < 10) printf("kh1-ray: at %g %g %g: piece %d, FAR hit %g %g %g (way %u)\n", fx, y, fz, ray.id, ray.hit[0], ray.hit[1], ray.hit[2], q / 5); }
        }
    }
    printf("kh1-ray: %u places with a floor, %u looks: %u answers that are no number, %u far off\n", floor_, asked, bad, far_);
}
static void ik_look(IkObj *o, IkAnim *an) {
    extern volatile unsigned kh1_n3ds_report __attribute__((weak));
    static unsigned shown;
    static u32 next;
    const s32 n = (*o->mdl)->n;
    s32 i, first = -1;
#ifdef KH1_N3DS
    { /* KH1_HOST_NANBONE=first,last: a test, those of a 293-bone model (Sora's) with none in every picture; KH1_HOST_NANFROM: from that picture on */
        static int ask, lo, hi, from; extern unsigned long kh1_host_frame(void);
        if (!ask) { const char *e = getenv("KH1_HOST_NANBONE"); ask = 1; if (!e || sscanf(e, "%d,%d", &lo, &hi) != 2) lo = 1, hi = 0; from = getenv("KH1_HOST_NANFROM") ? atoi(getenv("KH1_HOST_NANFROM")) : 0; }
        if (lo <= hi && n == 293 && (int)kh1_host_frame() >= from) {
            static int how = -1; const u32 none = 0x7FC00000u;
            if (how < 0) how = getenv("KH1_HOST_NANHOW") ? atoi(getenv("KH1_HOST_NANHOW")) : 0; /* 0 none in the world's, healed; 1 the same, left so; 2 its turn all 0; 3 the turn none, left so */
            for (i = lo; i <= hi; i++)
                if (how < 2) for (first = 0; first < 16; first++) memcpy(&o->x154[i][first >> 2][first & 3], &none, 4);
                else for (first = 0; first < 12; first++) if (how == 2) o->x158[i][first >> 2][first & 3] = 0.0f; else memcpy(&o->x158[i][first >> 2][first & 3], &none, 4);
            if (how) return;
        }
        first = -1;
    }
#endif
    if (n == 293) ik_raygrid(o);
    i = 0;
    if (kh1_bone_fast) { /* 2026-12-31: all of them in three sums; only when one of those is none, or beyond 10^9, is each bone asked */
        f32 a = 0.0f, b = 0.0f, c = 0.0f;
        for (; i < n; i++) {
            const f32 (*w)[4] = (const f32 (*)[4])o->x154[i];
            if (an->fl[i] >> 26 & 1) continue;
            a += w[0][0]; b += w[1][1]; c += w[2][2];
            a += w[0][1]; b += w[1][2]; c += w[2][0];
            a += w[3][0]; b += w[3][1]; c += w[3][2];
        }
        if (IK_NONE(a) || IK_NONE(b) || IK_NONE(c)) i = 0;
    }
    for (; i < n; i++) {
        if (an->fl[i] >> 26 & 1) continue;
        if (ik_none((const f32 (*)[4])o->x154[i])) { first = i; break; }
    }
    if (first >= 0) ik_heal(o, an, first);
    else
        for (i = 0; i + 1 < n; i++) /* a leg's two bones, kept while they are good */
            if ((an->fl[i] >> 21 & 2) && !(an->fl[i] >> 26 & 1)) {
                s32 k, q;
                for (q = i; q < i + 2; q++) {
                    for (k = 0; k < (s32)IK_KEPT; k++) if (ik_kept[k].o == o && ik_kept[k].i == q) break;
                    if (k == (s32)IK_KEPT) { k = next++ % IK_KEPT; ik_kept[k].o = o; ik_kept[k].i = q; }
                    memcpy(ik_kept[k].lm, o->x158[q], 64);
                }
                i++;
            }
    if (&kh1_n3ds_report && kh1_n3ds_report && kh1_n3ds_report != shown && n == 293) { /* a screenshot asked for: Sora's legs beside it */
        shown = kh1_n3ds_report;
        for (i = 0; i < n; i++) if ((an->fl[i] >> 21 & 2) && !(an->fl[i] >> 26 & 1)) { ik_tell("a report's", o, an, i); if (i + 1 < n) ik_tell("a report's", o, an, i + 1); if (i + 2 < n) ik_tell("a report's", o, an, i + 2); i++; }
    }
}
/* after two motions' mixture (func_00166570): the bones with none, told of with the two poses it was mixed from */
void kh1_blend_look(void *p, f32 f) {
    IkObj *o = p;
    extern unsigned long kh1_host_frame(void);
    static u32 told;
    const s32 n = (*o->mdl)->n; s32 i; u32 bad = 0;
    IkMtx *a = *(IkMtx **)((u8 *)p + 0x15C), *b = *(IkMtx **)((u8 *)p + 0x160);
    f32 (*sa)[4] = *(f32 (**)[4])((u8 *)p + 0x164), (*sb)[4] = *(f32 (**)[4])((u8 *)p + 0x168);
    for (i = 0; i < n; i++) {
        if (!((*o->mdl)->bones[i].u.p.par >> 30 & 1) || !ik_none((const f32 (*)[4])o->x154[i])) continue;
        if (!bad++ && told < 40) {
            told++;
            printf("kh1-bone: a mixture, picture %lu, %g: bone %d of %d, parent %x; first pose %g %g %g at %g %g %g size %g %g %g, second %g %g %g at %g %g %g size %g %g %g; x150 %g %g %g\n", kh1_host_frame(), f, i, n, (*o->mdl)->bones[i].u.p.par,
                   a[i][0][0], a[i][1][1], a[i][2][2], a[i][3][0], a[i][3][1], a[i][3][2], sa[i][0], sa[i][1], sa[i][2], b[i][0][0], b[i][1][1], b[i][2][2], b[i][3][0], b[i][3][1], b[i][3][2], sb[i][0], sb[i][1], sb[i][2], o->x150[i].t[0], o->x150[i].t[1], o->x150[i].t[2]);
        }
    }
    if (bad && told < 40) printf("kh1-bone:   %u bones of that mixture\n", bad);
}
#endif

#ifdef KH1_N3DS
struct { unsigned long long t; u32 n; } kh1_bone_ab[4]; /* skeletons by the old way, the new; characters' bones for the picture by the old, the new (mdl.c) */
/* KH1_HOST_IKSTAT=1, a test: how often a skeleton is worked out in a picture, and how often from the very same poses as the time before */
static int ik_stat = -1;
static __attribute__((noinline, cold)) void ik_count(const IkObj *o, const IkAnim *an) {
    extern unsigned long kh1_host_frame(void);
    static struct { const IkObj *o; u32 pic, h, n; } seen[128];
    static u32 pic0, passes, bones, again, again_b, same, same_b, same2_b, off, objs;
    const u32 pic = (u32)kh1_host_frame(), n = (u32)(*o->mdl)->n;
    u32 i, j, h = 2166136261u, v;
    for (i = 0; i < n; i++) {
        const u32 *w = (const u32 *)(const void *)&o->x150[i];
        off += an->fl[i] >> 26 & 1;
        h = (h ^ an->fl[i]) * 0x01000193u;
        for (j = 0; j < 16; j++) if (j < 4 || j > 7) h = (h ^ w[j]) * 0x01000193u ^ h >> 15;
    }
    h ^= (u32)o->xC;
    for (i = 0; i < (u32)(an->nj > 0 && an->nj <= 256 ? an->nj : 1); i++) { const u32 *w = (const u32 *)(const void *)D_00573F10[i]; for (j = 0; j < 16; j++) h = (h ^ w[j]) * 0x01000193u ^ h >> 15; }
    for (i = 0; i < 128 && seen[i].o && seen[i].o != o; i++) ;
    if (i == 128) { memset(seen, 0, sizeof seen); i = 0; }
    passes++; bones += n;
    if (seen[i].o == o) {
        if (seen[i].pic == pic) { again++; again_b += n; }
        if (seen[i].h == h && seen[i].n == n) { same++; same_b += n; if (seen[i].pic == pic) same2_b += n; }
    } else objs++;
    seen[i].o = o; seen[i].pic = pic; seen[i].h = h; seen[i].n = n;
    v = pic - pic0;
    if (v >= 60) {
        printf("kh1-ikstat: picture %u: a picture %.1f skeletons, %.0f bones (%.0f switched off); worked out again in the same picture %.1f (%.0f bones); from the same poses as the time before %.1f (%.0f bones, %.0f in the same picture)\n",
               pic, (double)passes / v, (double)bones / v, (double)off / v, (double)again / v, (double)again_b / v, (double)same / v, (double)same_b / v, (double)same2_b / v);
        pic0 = pic; passes = bones = again = again_b = same = same_b = same2_b = off = objs = 0;
    }
}
#endif
void func_001636d0(IkObj *o, IkAnim *an) {
#ifdef KH1_N3DS
    { extern int kh1_cd_pose(const void *bones, unsigned bytes, const void *who); /* host/null/plat_null.c: its file is being read over: the pose it has stays */
      if (!kh1_cd_pose((*o->mdl)->bones, sizeof(IkBone) * (u32)(*o->mdl)->n, o)) return; }
    if (ik_stat < 0) ik_stat = getenv("KH1_HOST_IKSTAT") ? atoi(getenv("KH1_HOST_IKSTAT")) : 0;
    if (ik_stat) ik_count(o, an);
#endif
#ifndef KH1_VITA
    if (ik_check < 0) {
        const char *e = getenv("KH1_HOST_IKCHECK");
        ik_check = e && atoi(e);
        atexit(ik_report);
    }
    if (OVR_ON(OVR_IK)) kh1_ovr_cs_thread(); /* (#235: its P21 reaches forms.h's memo) */
    if (ik_check && OVR_ON(OVR_IK)) {
        IkSnap *got = &ik_c;
        const char *d;
        if (!ik_take(&ik_in, o, an)) {
            if (!ik_skipped++)
                printf("kh1-host: ikcheck: a pass too large to keep (model of %d bones, %d joints)\n", (*o->mdl)->n, an->nj);
            ik_form(o, an);
            return;
        }
#ifdef KH1_N3DS
        kh1_bone_fast = 0; /* (the game's own steps by the forms of before) */
#endif
        kh1c_func_001636d0(o, an);
#ifdef KH1_N3DS
        kh1_bone_fast = !getenv("KH1_HOST_BONEFAST") || atoi(getenv("KH1_HOST_BONEFAST"));
#endif
        ik_take(got, o, an);
        ik_put(&ik_in, o, an);
        ik_form(o, an);
        ik_take(&ik_in, o, an); /* (ik_in now holds this form's results) */
        ik_checked++;
        d = ik_diff(&ik_in, got);
        if (d && ik_differ++ < 4)
            printf("kh1-host: ikcheck: a pass differs (model of %d bones, %d joints): %s, %u words, the first at %u (bone %u): %.9g here, %.9g the game's; the most by %g\n", (*o->mdl)->n, an->nj, d, ik_dw.n, ik_dw.at, ik_dw.at / 16, ik_dw.a, ik_dw.b, ik_dw.most);
        if (ik_checked % 2000 == 0) printf("kh1-host: ikcheck: %u passes compared, %u differ, %u words a zero of the other sign\n", ik_checked, ik_differ, ik_dw.zeros);
        return;
    }
#endif
#ifdef KH1_N3DS
    { /* KH1_HOST_BONEFAST=compare: the old way and the new one, the first 32 pictures of every 512 by the old, and what a bone takes by each (the log); else the new one, always */
        extern unsigned long long svcGetSystemTick(void); extern unsigned long kh1_host_frame(void);
        static int asked;
        unsigned long long t0;
        int way;
        if (!asked) { const char *e = getenv("KH1_HOST_BONEFAST"); asked = e ? *e == 'c' ? 1 : atoi(e) ? 2 : 3 : 2; }
        kh1_bone_fast = asked == 1 ? (kh1_host_frame() & 1023) >= 64 : asked == 2;
        way = kh1_bone_fast;
        t0 = svcGetSystemTick();
        OVR_DISPATCH(OVR_IK, ik_form(o, an), kh1c_func_001636d0(o, an));
        ik_look(o, an);
        kh1_bone_ab[way].t += svcGetSystemTick() - t0;
        kh1_bone_ab[way].n += (u32)(*o->mdl)->n;
        return;
    }
#endif
    OVR_DISPATCH(OVR_IK, ik_form(o, an), kh1c_func_001636d0(o, an));
}
