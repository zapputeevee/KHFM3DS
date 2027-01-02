/* roommap_test IN OUT: a room drawn by host/n3ds/roommap.h on a computer.  IN (text, make.py's room taken apart): "f n x y z .." a piece of floor, "e act n x y z .." a
 * piece with a door's event.  OUT: 320 x 147 RGB565, then the near view 640 x 294 (RGB565 too), then ox oy f */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../../../host/n3ds/roommap.h"
static RmWork w; static RmPiece p[9000]; static RmEvent e[RM_EVENTS]; static uint16_t out[RM_W * RM_H], pal[256]; static uint8_t near_[RM_FW * RM_FH];
int main(int c, char **v) {
    static char l[4096]; FILE *f = c > 2 ? fopen(v[1], "r") : NULL; int np = 0, ne = 0, n, o, a = 0; double mx = 0, mz = 0; long k = 0;
    if (!f) return 1;
    w.k = 1;
    while (fgets(l, sizeof l, f)) { char *q = l + 1; float x, most = 0; int o_; if (l[0] == 'e') { sscanf(q, "%*d%n", &o_); q += o_; } sscanf(q, "%*d%n", &o_); q += o_; while (sscanf(q, "%f%n", &x, &o_) == 1) { q += o_; if (fabsf(x) > most) most = fabsf(x); } w.k = fmaxf(w.k, roommap_unit(most)); }
    rewind(f);
    while (fgets(l, sizeof l, f)) {
        char *q = l + 1; int16_t t[4][3];
        if (l[0] == 'e') { if (sscanf(q, "%d%n", &a, &o) != 1) continue; q += o; }
        if (sscanf(q, "%d%n", &n, &o) != 1 || n < 3 || n > 4) continue;
        q += o;
        for (int i = 0; i < n * 3; i++) { float x; if (sscanf(q, "%f%n", &x, &o) != 1) return 2; q += o; t[i / 3][i % 3] = (int16_t)lrintf(x / w.k); }
        if (l[0] == 'f' && np < 9000) { memcpy(p[np].p, t, sizeof t); p[np++].n = (uint8_t)n; for (int i = 0; i < n; i++) { mx += t[i][0]; mz += t[i][2]; k++; } }
        if (l[0] == 'e' && ne < RM_EVENTS) { memcpy(e[ne].p, t, sizeof t); e[ne].n = (uint8_t)n; e[ne++].act = (uint8_t)a; }
    }
    fclose(f);
    if (!k) return 3;
    clock_t t0 = clock();
    static RmRun r[2 * RM_RUNS]; w.run = r; w.run2 = r + RM_RUNS;
    roommap_doors(&w, e, ne, (float)(mx / k), (float)(mz / k));
    n = w.ndoor;
    bool ok = roommap_draw(&w, p, np, out, near_, pal);
    printf("%d pieces, %d events, %d doors, %d bars, %s, %.1f ms, memory %zu + %zu\n", np, ne, n, w.ndoor, ok ? "drawn" : "NOTHING", (clock() - t0) * 1e3 / CLOCKS_PER_SEC, sizeof w, np * sizeof *p);
    if (!(f = fopen(v[2], "wb"))) return 1;
    fwrite(out, 2, RM_W * RM_H, f); for (int i = 0; i < RM_FW * RM_FH; i++) fwrite(&pal[near_[i]], 2, 1, f); { const float t[3] = { w.ox, w.oy, w.f / w.k }; fwrite(t, 4, 3, f); } fclose(f);
    return ok ? 0 : 4;
}
