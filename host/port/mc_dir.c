/* platform/mc.h on the port: a memory card is a directory (docs/vita-port-plan.md "Memory card").
 * kh1_mc_root[port] names it (the host's KH1_HOST_MC, the Vita's ux0:data/kh1/mc0); a port without
 * one, or whose directory does not exist, has no card, as the null platform answered before (every
 * request done at the next PlatMcSync with libmc's "no card detected", -10).  In the directory a save
 * is what the PS2 card holds: BISLPS-25198-NN/ with BISLPS-25198-NN (the 0x16c00-byte image),
 * system.bin, icon.sys and the icons, the bytes the PS2 game wrote (tools/host/ps2mc.py copies them
 * out of an emulator's card image).  The game reads and writes them through src/memcard/'s steps
 * unchanged.
 *
 * Every call does its work at once and keeps the libmc result PlatMcSync then answers (src/memcard
 * polls it with mode 1, mcqueue.c's start with mode 0).  The results are libmc's: >= 0 done (an fd,
 * a count, the entries read), -1 a new formatted card (the first GetInfo of a port), -4 no such
 * entry, -5 denied, -6 not empty, -7 no fd free.  GetDir's table is sceMcTblGetDir's 64 bytes:
 * created and modified times (resv, sec, min, hour, day, month, u16 year, JST as the card keeps
 * them), the size, the attributes and the name at 0x20; the load screen picks the newest save by
 * the modified time.  Names are the game's: absolute ("/BISLPS-25198-01/system.bin") or relative to
 * the directory the last Chdir set; "?" and "*" in the last part of a GetDir pattern.  One pattern,
 * the save folders', lists numbered folders only (MC_SAVES below).  Not part of the PS2 build. */
/* 64-bit file offsets before any include: a 32-bit Linux build (gcc -m32, the host game) otherwise
 * gets EOVERFLOW from its first readdir() on ext4/overlayfs, whose directory offsets are 64-bit,
 * and GetDir lists no saves.  64-bit hosts and the Vita's newlib already use 64-bit offsets. */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "platform/mc.h"
#ifdef KH1_N3DS /* (the calls as they are, at once; the game's own are at the end of the file) */
#define PlatMcGetInfo mc_now_GetInfo
#define PlatMcOpen mc_now_Open
#define PlatMcClose mc_now_Close
#define PlatMcRead mc_now_Read
#define PlatMcWrite mc_now_Write
#define PlatMcMkdir mc_now_Mkdir
#define PlatMcChdir mc_now_Chdir
#define PlatMcGetDir mc_now_GetDir
#define PlatMcDelete mc_now_Delete
#define PlatMcFormat mc_now_Format
#define PlatMcUnformat mc_now_Unformat
#define PlatMcRename mc_now_Rename
#define PlatMcSync mc_now_Sync
#endif

const char *kh1_mc_root[2];

#define MC_NO_CARD (-10)
#define MC_FREE_CLUSTERS 7000 /* of 8,000 on an 8 MB card: room for a save (132) and more */
#define MC_FDS 8

static int mc_result = MC_NO_CARD;
static int mc_seen[2];
static char mc_cwd[2][256] = {"/", "/"};
static struct {
    FILE *f;
#ifdef KH1_N3DS
    char to[256]; /* the save this one takes the place of when it is whole (below), "" none */
    int port, bad;
#endif
} mc_fd[MC_FDS];

static int mc_card(int port) {
    struct stat st;
    return port >= 0 && port < 2 && kh1_mc_root[port] && stat(kh1_mc_root[port], &st) == 0 && S_ISDIR(st.st_mode);
}

static int done(int r) {
    mc_result = r;
    return 0;
}

/* the card path NAME means (absolute, or under the port's current directory), "." and ".." folded */
static void mc_norm(int port, const char *name, char *out, int n) {
    char tmp[512], *parts[32], *s, *save;
    int np = 0, i, len;
    if (name[0] == '/') snprintf(tmp, sizeof tmp, "%s", name);
    else snprintf(tmp, sizeof tmp, "%s/%s", mc_cwd[port], name);
    for (s = strtok_r(tmp, "/", &save); s; s = strtok_r(0, "/", &save)) {
        if (strcmp(s, ".") == 0) continue;
        if (strcmp(s, "..") == 0) {
            if (np) np--;
            continue;
        }
        if (np < 32) parts[np++] = s;
    }
    len = snprintf(out, n, "/");
    for (i = 0; i < np && len < n; i++) len += snprintf(out + len, n - len, i ? "/%s" : "%s", parts[i]);
}

static void mc_host(int port, const char *card, char *out, int n) {
    snprintf(out, n, "%s%s", kh1_mc_root[port], strcmp(card, "/") == 0 ? "" : card);
}

static void mc_path(int port, const char *name, char *out, int n) {
    char card[512];
    mc_norm(port, name, card, sizeof card);
    mc_host(port, card, out, n);
}

/* 0.4: a first launch's card.  DIR (the Vita's ux0:data/kh1/mc0 or config.txt's mc=) that does not
 * exist is made, its parents first: an empty directory is a formatted card with room (PlatMcGetInfo
 * above: type 2, format 1, -1 "new formatted card" once), as a real PS2 card fresh from sceMcFormat
 * holds no files, so the game saves to slot 1 with no "no card" / "not formatted" prompt.  A DIR that
 * exists is not touched (nothing written, its saves byte for byte as they were).  Returns 1 found,
 * 2 made, 0 not made (no card, as before; the caller logs it).  "ux0:" style device prefixes are
 * kept whole: the walk makes each part after the first '/'. */
int kh1_mc_prepare(const char *dir) {
    char p[256];
    struct stat st;
    size_t i, n;
    if (!dir || !*dir || strlen(dir) >= sizeof p) return 0;
    if (stat(dir, &st) == 0) return S_ISDIR(st.st_mode) ? 1 : 0;
    snprintf(p, sizeof p, "%s", dir);
    n = strlen(p);
    while (n > 1 && p[n - 1] == '/') p[--n] = 0;
    for (i = 1; i < n; i++) {
        if (p[i] != '/' || p[i - 1] == ':' || p[i - 1] == '/') continue;
        p[i] = 0;
        if (stat(p, &st) != 0) mkdir(p, 0777); /* a parent that fails shows as the last stat below */
        p[i] = '/';
    }
    mkdir(p, 0777);
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode) ? 2 : 0;
}

#ifdef KH1_N3DS
/* 2026-12-31: a save written over an old one goes into a file of its own beside it ("new~folder~file" in the card's directory: the old bytes, then what the
 * game writes), and takes the old one's name only when it is closed and whole: the old one aside ("old~.."), the new one in its place, the old one gone.  A
 * console switched off or a game that ends in the middle costs nothing: at the next start (mc_mend) an unfinished new~ is thrown away, and where the old one
 * was aside already the new one, whole by then, gets the name.  (In place, as before, half a save was all there was) */
static void mc_side(int port, const char *p, const char *what, char *out, int n) {
    const int k = (int)strlen(kh1_mc_root[port]) + 1;
    char *c;
    snprintf(out, n, "%s/%s~%s", kh1_mc_root[port], what, p + k);
    for (c = out + k; *c; c++) if (*c == '/') *c = '~';
}
static char mc_buf[16 * 1024];
static int mc_copy(const char *a, const char *b) {
    char *const buf = mc_buf;
    FILE *f = fopen(a, "rb"), *g = f ? fopen(b, "wb") : 0;
    struct stat st;
    int n, ok = g != 0;
    /* its whole size at once: whenever a file needs room the console reads the card's whole table of free places, 2.3 s, so once and not for each piece */
    if (ok && !stat(a, &st) && st.st_size) ftruncate(fileno(g), st.st_size);
    while (ok && (n = (int)fread(buf, 1, sizeof mc_buf, f)) > 0) ok = (int)fwrite(buf, 1, n, g) == n;
    if (f) { ok = ok && !ferror(f); fclose(f); }
    if (g && fclose(g)) ok = 0;
    if (g && !ok) remove(b);
    return ok;
}
/* The game writes over a save by deleting its system.bin first, the file that says there is a save, and making it anew last of all: a console switched off
 * in between had no save there any more, however whole the rest.  So the file stays until its new one is whole: the delete is only noted (kept), and done
 * when the next file of the same folder is deleted too, which is what the game does when the save itself is to go (src/menu/savemenu.nostrict.c, steps
 * 55 to 67 and 71 to 87) */
static char mc_kept[600];
static int mc_is(const char *p, const char *last) { const char *s = strrchr(p, '/'); return s && !strcmp(s + 1, last); }
static int mc_with(const char *p) { /* P is in the folder of the one kept, or that folder */
    const char *s = strrchr(mc_kept, '/');
    const size_t k = s ? (size_t)(s - mc_kept) : 0;
    return k && !strncmp(p, mc_kept, k) && (!p[k] || p[k] == '/');
}
static int mc_failed; /* a save that could not be kept: the game's next write hears of it (it does not look at what closing a file answers) */
static int mc_over(const char *q, const char *p) { /* Q's bytes over P, in place */
    FILE *f = fopen(q, "rb"), *g = f ? fopen(p, "r+b") : 0;
    long size = 0;
    int n, ok;
    if (f && !g) g = fopen(p, "w+b");
    ok = g != 0;
    while (ok && (n = (int)fread(mc_buf, 1, sizeof mc_buf, f)) > 0) { ok = (int)fwrite(mc_buf, 1, n, g) == n; size += n; }
    if (f) { ok = ok && !ferror(f); fclose(f); }
    if (g) { if (ok && (fflush(g) || ftruncate(fileno(g), size))) ok = 0; if (fclose(g)) ok = 0; }
    return ok;
}
static FILE *mc_beside(int fd, int port, const char *p) { /* 0: no room for it */
    char q[600];
    FILE *f;
    if (strlen(p) >= sizeof mc_fd[fd].to) return 0;
    mc_side(port, p, "new", q, sizeof q);
    if (!mc_copy(p, q)) return 0;
    if (!(f = fopen(q, "r+b"))) { remove(q); return 0; }
    snprintf(mc_fd[fd].to, sizeof mc_fd[fd].to, "%s", p);
    mc_fd[fd].port = port;
    mc_fd[fd].bad = 0;
    return f;
}
static int mc_swap(int fd, int whole) {
    char q[600], o[600];
    struct stat st;
    const char *p = mc_fd[fd].to;
    const int told = mc_fd[fd].bad; /* (the game heard of it from its write) */
    int ok = 0;
    mc_side(mc_fd[fd].port, p, "new", q, sizeof q);
    mc_side(mc_fd[fd].port, p, "old", o, sizeof o);
    if (!whole || mc_fd[fd].bad) {
        remove(q);
        printf("kh1-mc: %s: the new save was not written whole, the old one stays\n", p);
    } else {
        remove(o);
        if (!rename(p, o)) {
            if ((ok = !rename(q, p))) { remove(o); mc_side(mc_fd[fd].port, p, "now", o, sizeof o); remove(o); } /* (a now~ left by an earlier trouble is older than this save) */
            else rename(o, p);
        }
        if (!ok) { /* the names cannot be changed: its bytes over the old one's, the whole new one kept under a name that says so until that is done (mc_mend) */
            char w[600];
            mc_side(mc_fd[fd].port, p, "now", w, sizeof w);
            remove(w);
            if (rename(q, w)) { /* (not even that: the old one stays whole, and the game says that it could not save) */
                printf("kh1-mc: %s: no name on this card can be changed, the old save stays\n", p);
                if (!stat(p, &st)) remove(q);
            } else {
                ok = mc_over(w, p);
                printf("kh1-mc: %s: the new save could not take its place, so it was written over the old one: %s\n", p, ok ? "whole" : "NOT WHOLE");
                if (ok) { remove(w); remove(o); }
            }
        }
    }
    if (!ok && !told) mc_failed = 1;
    if (!ok) mc_kept[0] = 0; /* the old save is whole: its header is there for the game again */
    mc_fd[fd].to[0] = 0;
    return ok;
}
static void mc_mend(int port) {
    char name[16][160], d[600], q[600];
    struct dirent *e;
    struct stat st;
    int n = 0, i, pass;
    char *c;
    DIR *dir = opendir(kh1_mc_root[port]);
    if (!dir) return;
    while (n < 16 && (e = readdir(dir)))
        if ((!strncmp(e->d_name, "old~", 4) || !strncmp(e->d_name, "new~", 4) || !strncmp(e->d_name, "now~", 4)) && strlen(e->d_name) < sizeof name[0]) strcpy(name[n++], e->d_name);
    closedir(dir);
    for (pass = 0; pass < 2; pass++) /* the ones aside first: they say that their new one is whole */
        for (i = 0; i < n; i++) {
            if ((name[i][0] == 'o') != !pass) continue;
            snprintf(d, sizeof d, "%s/%s", kh1_mc_root[port], name[i] + 4);
            for (c = d + strlen(kh1_mc_root[port]) + 1; *c; c++) if (*c == '~') *c = '/';
            snprintf(q, sizeof q, "%s/%s", kh1_mc_root[port], name[i]);
            if (!strncmp(name[i], "now~", 4)) { /* a whole new save on its way over the old one */
                const int ok = mc_over(q, d);
                printf("kh1-mc: %s: a save was being written over: %s\n", d, ok ? "mended" : "NOT mended");
                if (ok) remove(q);
                continue;
            }
            if (!pass && stat(d, &st)) {
                char w[600];
                snprintf(w, sizeof w, "%s/new~%s", kh1_mc_root[port], name[i] + 4);
                if (rename(w, d)) rename(q, d);
                printf("kh1-mc: %s: a save's change of place was cut short: %s\n", d, stat(d, &st) ? "NOT mended" : "mended");
            }
            if (!stat(d, &st)) remove(q);
        }
}
#endif
int PlatMcInit(void) { return 0; }
int PlatMcGetSlotMax(int port) { return 1; }

int PlatMcGetInfo(int port, int slot, int *type, int *free, int *format) {
    if (!mc_card(port)) {
        if (type) *type = 0;
        if (free) *free = 0;
        if (format) *format = 0;
        return done(MC_NO_CARD);
    }
    if (type) *type = 2; /* a PS2 card */
    if (free) *free = MC_FREE_CLUSTERS;
    if (format) *format = 1;
    if (!mc_seen[port]) {
        mc_seen[port] = 1;
        strcpy(mc_cwd[port], "/");
#ifdef KH1_N3DS
        mc_mend(port);
#endif
        return done(-1);
    }
    return done(0);
}

int PlatMcOpen(int port, int slot, const char *name, int mode) {
    char p[600];
    struct stat st;
    FILE *f;
    int fd;
    if (!mc_card(port)) return done(MC_NO_CARD);
    if (mode & 0x40) return PlatMcMkdir(port, slot, name);
    for (fd = 0; fd < MC_FDS && mc_fd[fd].f; fd++);
    if (fd == MC_FDS) return done(-7);
    mc_path(port, name, p, sizeof p);
#ifdef KH1_N3DS
    if (mc_kept[0] && !strcmp(p, mc_kept)) { /* deleted, for the game: made anew, or not there */
        if (!(mode & 0x200)) return done(-4);
        mc_kept[0] = 0;
    }
#endif
    if (stat(p, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return done(-5);
#ifdef KH1_N3DS
        f = (mode & 3) == 1 ? 0 : mc_beside(fd, port, p);
        if (!f && (mode & 3) != 1) { /* no room for the new one beside the old: the game says that it could not save, and the old one stays (in place, a cut in the middle left a
                                      * save half new and half old that loads as a good one) */
            printf("kh1-mc: %s: no room on the SD card for a new save beside the old one: not saved\n", p);
            mc_kept[0] = 0;
            return done(-3);
        }
        if (!f)
#endif
        f = fopen(p, (mode & 3) == 1 ? "rb" : "r+b");
    } else if (mode & 0x200) {
#ifdef KH1_N3DS
        { char w[600]; mc_side(port, p, "now", w, sizeof w); remove(w); }
#endif
        f = fopen(p, "w+b");
    } else {
        return done(-4);
    }
    if (!f) return done(-4);
    mc_fd[fd].f = f;
    return done(fd);
}

int PlatMcClose(int fd) {
    if (fd < 0 || fd >= MC_FDS || !mc_fd[fd].f) return done(-4);
#ifdef KH1_N3DS
    if (mc_fd[fd].to[0]) {
        const int whole = !ferror(mc_fd[fd].f), shut = !fclose(mc_fd[fd].f);
        mc_fd[fd].f = 0;
        return done(mc_swap(fd, whole && shut) ? 0 : -3);
    }
#endif
    {
        const int shut = !fclose(mc_fd[fd].f);
        mc_fd[fd].f = 0;
#ifdef KH1_N3DS
        if (!shut) { mc_failed = 1; return done(-3); }
#endif
        (void)shut;
    }
    return done(0);
}

int PlatMcRead(int fd, void *buf, int size) {
    if (fd < 0 || fd >= MC_FDS || !mc_fd[fd].f) return done(-4);
    return done((int)fread(buf, 1, size, mc_fd[fd].f));
}

int PlatMcWrite(int fd, const void *buf, int size) {
    int n;
    if (fd < 0 || fd >= MC_FDS || !mc_fd[fd].f) return done(-4);
#ifdef KH1_N3DS
    if (mc_failed) { mc_failed = 0; mc_kept[0] = 0; mc_fd[fd].bad = 1; return done(-3); }
#endif
    n = (int)fwrite(buf, 1, size, mc_fd[fd].f);
    if (fflush(mc_fd[fd].f)) n = -1;
#ifdef KH1_N3DS
    if (n != size) { mc_fd[fd].bad = 1; mc_kept[0] = 0; }
#endif
    return done(n == size ? n : -3);
}

int PlatMcMkdir(int port, int slot, const char *name) {
    char p[600];
    struct stat st;
    if (!mc_card(port)) return done(MC_NO_CARD);
    mc_path(port, name, p, sizeof p);
#ifdef KH1_N3DS
    mc_failed = 0;
#endif
    if (stat(p, &st) == 0) return done(-4); /* sceMcResNoEntry: it exists */
    return done(mkdir(p, 0777) == 0 ? 0 : -4);
}

int PlatMcChdir(int port, int slot, const char *name, char *cur) {
    char card[512], p[600];
    struct stat st;
    if (!mc_card(port)) return done(MC_NO_CARD);
    if (cur) strcpy(cur, mc_cwd[port]);
    mc_norm(port, name, card, sizeof card);
    mc_host(port, card, p, sizeof p);
    if (stat(p, &st) != 0 || !S_ISDIR(st.st_mode)) return done(-4);
    snprintf(mc_cwd[port], sizeof mc_cwd[port], "%s", card);
    return done(0);
}

static int mc_match(const char *pat, const char *s) {
    for (; *pat; pat++, s++) {
        if (*pat == '*') {
            for (;; s++) {
                if (mc_match(pat + 1, s)) return 1;
                if (!*s) return 0;
            }
        }
        if (!*s || (*pat != '?' && *pat != *s)) return 0;
    }
    return !*s;
}

/* sceMcStDateTime from a host time: the card keeps JST */
static void mc_time(unsigned char *t, time_t when) {
    time_t j = when + 9 * 3600;
    struct tm *tm = gmtime(&j);
    memset(t, 0, 8);
    if (!tm) return;
    t[1] = tm->tm_sec;
    t[2] = tm->tm_min;
    t[3] = tm->tm_hour;
    t[4] = tm->tm_mday;
    t[5] = tm->tm_mon + 1;
    t[6] = (tm->tm_year + 1900) & 0xFF;
    t[7] = (tm->tm_year + 1900) >> 8;
}

static void mc_entry(unsigned char *e, const char *name, const struct stat *st) {
    unsigned int size = S_ISDIR(st->st_mode) ? 0 : (unsigned int)st->st_size;
    unsigned short attr = S_ISDIR(st->st_mode) ? 0x8427 : 0x8497;
    memset(e, 0, 64);
    mc_time(e, st->st_mtime);
    mc_time(e + 8, st->st_mtime);
    memcpy(e + 0x10, &size, 4);
    memcpy(e + 0x14, &attr, 2);
    strncpy((char *)e + 0x20, name, 31);
}

/* #531: the load menu, the save menu and the save check list the save folders with this pattern and store each
 * entry by the number its name ends in, unchecked, in tables of 99 places (docs/decomp-overreads.md, "D_006450C0").
 * The game's own names end in 01 to 99.  "?" matches any character, so a folder a person made or renamed ("00",
 * "AA") was stored outside the table: it is left out of this one answer.  Nothing on the card is changed, and every
 * other search ("*", a full name) still finds it. */
#define MC_SAVES "BISLPS-25198-??"

static int mc_numbered(const char *s) {
    s += strlen(s) - 2;
    return s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' && (s[0] != '0' || s[1] != '0');
}

#define MC_NAME(t, i) ((char *)(t) + 64 * (i) + 0x20) /* the name in a table's entry I */

int PlatMcGetDir(int port, int slot, const char *name, unsigned int mode, int maxent, void *table) {
    char card[512], dirp[600], fp[700], *pat;
    unsigned char *out = table, *t;
    char nm[32];
    struct dirent *de;
    struct stat st;
    DIR *d;
    int n = 0, nde, i, saves, room, left = 0;
    static int said;
    if (!mc_card(port)) return done(MC_NO_CARD);
    if (mode) return done(0); /* the game asks once (mode 0) for up to maxent */
    mc_norm(port, name, card, sizeof card);
    pat = strrchr(card, '/');
    *pat++ = 0;
    mc_host(port, card[0] ? card : "/", dirp, sizeof dirp);
    d = opendir(dirp);
    if (!d) return done(-4);
    /* a directory lists "." and ".." first, as the card's own entries */
    if (card[0] && stat(dirp, &st) == 0) {
        if (n < maxent && mc_match(pat, ".")) mc_entry(out + 64 * n++, ".", &st);
        if (n < maxent && mc_match(pat, "..")) mc_entry(out + 64 * n++, "..", &st);
    }
    /* in name order (session 142): readdir's order depends on how the host made the folder, and the
     * load menu lists the saves in the order it gets them, so a copied card moved a pad script's slot.
     * #535: the names wait in the caller's table, in that order, so every name of the folder is looked at and the
     * answer is the first MAXENT of them all.  Before, the first 64 readdir gave were kept and then sorted: with more
     * saves than that some were missing from the menus, any of them, and the save menu showed their rows as empty. */
    t = out + 64 * n;
    room = maxent - n;
    nde = 0;
    saves = strcmp(pat, MC_SAVES) == 0;
    while ((de = readdir(d)) != 0) {
        if (de->d_name[0] == '.' || strlen(de->d_name) > 31 || !mc_match(pat, de->d_name)) continue;
        if (saves && !mc_numbered(de->d_name)) {
            left++;
            continue;
        }
        for (i = nde; i > 0 && strcmp(MC_NAME(t, i - 1), de->d_name) > 0; i--);
        if (i >= room) continue; /* behind the last one there is room for */
        if (nde < room) nde++;
        memmove(t + 64 * (i + 1), t + 64 * i, 64 * (nde - 1 - i));
        strcpy(MC_NAME(t, i), de->d_name);
    }
    closedir(d);
    if (left && !said) {
        said = 1;
        printf("kh1-host: memory card %d: %d folder%s named " MC_SAVES " without a number from 01 to 99 at the end: left out "
               "of the list of saves (not changed)\n", port + 1, left, left == 1 ? "" : "s");
    }
    for (i = 0; i < nde; i++) {
        strcpy(nm, MC_NAME(t, i)); /* mc_entry clears the entry first */
        snprintf(fp, sizeof fp, "%s/%s", dirp, nm);
        if (stat(fp, &st) == 0) {
#ifdef KH1_N3DS
            /* (the load menu opens on the save with the latest date, src/menu/loadmenu.c step 18; stat() tells none here, and a folder's would stay that of its first save) */
            if (saves) {
                extern long long kh1_n3ds_mtime(const char *path); /* host/n3ds/disc.c */
                const size_t k = strlen(fp);
                snprintf(fp + k, sizeof fp - k, "/system.bin");
                st.st_mtime = (time_t)kh1_n3ds_mtime(fp);
            }
#endif
            mc_entry(out + 64 * n++, nm, &st);
        }
    }
    return done(n);
}

int PlatMcDelete(int port, int slot, const char *name) {
    char p[600];
    struct stat st;
    if (!mc_card(port)) return done(MC_NO_CARD);
    mc_path(port, name, p, sizeof p);
    if (stat(p, &st) != 0) return done(-4);
#ifdef KH1_N3DS
    if (mc_kept[0]) {
        if (!strcmp(p, mc_kept)) return done(-4); /* (deleted already) */
        if (mc_with(p)) remove(mc_kept); /* the save itself is to go */
        mc_kept[0] = 0;
    }
    if (!S_ISDIR(st.st_mode)) { char w[600]; mc_side(port, p, "now", w, sizeof w); remove(w); }
    if (!S_ISDIR(st.st_mode) && mc_is(p, "system.bin")) { snprintf(mc_kept, sizeof mc_kept, "%s", p); mc_failed = 0; return done(0); } /* (a save begins) */
#endif
    if (S_ISDIR(st.st_mode)) return done(rmdir(p) == 0 ? 0 : -6);
    return done(remove(p) == 0 ? 0 : -5);
}

/* a host directory is never formatted or unformatted from the game */
int PlatMcFormat(int port, int slot) { return done(mc_card(port) ? 0 : MC_NO_CARD); }
int PlatMcUnformat(int port, int slot) { return done(mc_card(port) ? -5 : MC_NO_CARD); }

/* sceMcSetFileInfo with only the name valid: NEWNAME is a name in NAME's directory */
int PlatMcRename(int port, int slot, const char *name, const char *newname) {
    char p[600], q[700], *slash;
    if (!mc_card(port)) return done(MC_NO_CARD);
    mc_path(port, name, p, sizeof p);
    snprintf(q, sizeof q, "%s", p);
    slash = strrchr(q, '/');
    snprintf(slash + 1, sizeof q - (slash + 1 - q), "%s", newname);
    return done(rename(p, q) == 0 ? 0 : -4);
}

int PlatMcSync(int mode, int *cmd, int *result) {
    if (cmd) *cmd = 0;
    if (result) *result = mc_result;
    return 1;
}

#ifdef KH1_N3DS
/* 2026-12-30: the card beside the game.  The PS2's calls only ask, and the game goes on and looks with PlatMcSync once a frame whether it is done (its save
 * screen moves meanwhile); done at once here they stopped it: whenever a file or a folder needs new room the console reads the SD card's whole table of
 * free places, 2.29 s on the player's, at every save.  So each is done on a thread of its own (host/n3ds/disc.c), one at a time: the next call waits for
 * the one before, as libmc's would refuse it.  What it answers, and when it may be read, is as there */
#undef PlatMcGetInfo
#undef PlatMcOpen
#undef PlatMcClose
#undef PlatMcRead
#undef PlatMcWrite
#undef PlatMcMkdir
#undef PlatMcChdir
#undef PlatMcGetDir
#undef PlatMcDelete
#undef PlatMcFormat
#undef PlatMcUnformat
#undef PlatMcRename
#undef PlatMcSync

int kh1_n3ds_mc_go(void (*f)(void));
void kh1_n3ds_cd_rest(void);
static struct { int op, port, slot, mode, max; char name[256], to[64]; const void *from; void *at; unsigned int m; int *a, *b, *c; } mj;
static volatile int mj_on;
void kh1_n3ds_card(int who); /* host/n3ds/disc.c: one at a time at the card (5: a save) */
static void mj_do(void) {
    kh1_n3ds_card(5);
    switch (mj.op) {
    case 0: mc_now_GetInfo(mj.port, mj.slot, mj.a, mj.b, mj.c); break;
    case 1: mc_now_Open(mj.port, mj.slot, mj.name, mj.mode); break;
    case 2: mc_now_Close(mj.mode); break;
    case 3: mc_now_Read(mj.mode, mj.at, mj.max); break;
    case 4: mc_now_Write(mj.mode, mj.from, mj.max); break;
    case 5: mc_now_Mkdir(mj.port, mj.slot, mj.name); break;
    case 6: mc_now_Chdir(mj.port, mj.slot, mj.name, (char *)mj.at); break;
    case 7: mc_now_GetDir(mj.port, mj.slot, mj.name, mj.m, mj.max, mj.at); break;
    case 8: mc_now_Delete(mj.port, mj.slot, mj.name); break;
    case 9: mc_now_Rename(mj.port, mj.slot, mj.name, mj.to); break;
    }
    kh1_n3ds_card(0);
    __sync_synchronize();
    mj_on = 0;
}
void kh1_mc_rest(void) { while (mj_on) kh1_n3ds_cd_rest(); }
static void mj_new(int op, int port, int slot, const char *name) {
    kh1_mc_rest();
    __sync_synchronize();
    mj.op = op; mj.port = port; mj.slot = slot;
    snprintf(mj.name, sizeof mj.name, "%s", name ? name : "");
}
static int mj_go(void) {
    mj_on = 1;
    __sync_synchronize();
    if (!kh1_n3ds_mc_go(mj_do)) mj_do();
    return 0;
}
int PlatMcGetInfo(int port, int slot, int *type, int *free, int *format) { mj_new(0, port, slot, 0); mj.a = type; mj.b = free; mj.c = format; return mj_go(); }
int PlatMcOpen(int port, int slot, const char *name, int mode) { mj_new(1, port, slot, name); mj.mode = mode; return mj_go(); }
int PlatMcClose(int fd) { mj_new(2, 0, 0, 0); mj.mode = fd; return mj_go(); }
int PlatMcRead(int fd, void *buf, int size) { mj_new(3, 0, 0, 0); mj.mode = fd; mj.at = buf; mj.max = size; return mj_go(); }
int PlatMcWrite(int fd, const void *buf, int size) { mj_new(4, 0, 0, 0); mj.mode = fd; mj.from = buf; mj.max = size; return mj_go(); }
int PlatMcMkdir(int port, int slot, const char *name) { mj_new(5, port, slot, name); return mj_go(); }
int PlatMcChdir(int port, int slot, const char *name, char *cur) { mj_new(6, port, slot, name); mj.at = cur; return mj_go(); }
int PlatMcGetDir(int port, int slot, const char *name, unsigned int mode, int maxent, void *table) { mj_new(7, port, slot, name); mj.m = mode; mj.max = maxent; mj.at = table; return mj_go(); }
int PlatMcDelete(int port, int slot, const char *name) { mj_new(8, port, slot, name); return mj_go(); }
int PlatMcRename(int port, int slot, const char *name, const char *newname) { mj_new(9, port, slot, name); snprintf(mj.to, sizeof mj.to, "%s", newname); return mj_go(); }
int PlatMcFormat(int port, int slot) { kh1_mc_rest(); return mc_now_Format(port, slot); }
int PlatMcUnformat(int port, int slot) { kh1_mc_rest(); return mc_now_Unformat(port, slot); }
int PlatMcSync(int mode, int *cmd, int *result) {
    if (!mode) kh1_mc_rest();
    else if (mj_on) return 0; /* (still at it) */
    __sync_synchronize();
    return mc_now_Sync(mode, cmd, result);
}
#endif
