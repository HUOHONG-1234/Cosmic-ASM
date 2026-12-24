/* v20: PBQP solver tests.
 * - R0/R1/R2 exact reductions must find the true optimum (checked against
 *   brute force on small random graphs whose reduction never needs RN).
 * - interference graphs (forbidden = same colour) must yield a conflict-free
 *   colouring.
 * - RN path: a star (degree 5 centre) must still solve and respect edges.
 */
#include "pbqp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static void check(int cond, const char *what) {
    if (cond) printf("  ok   %s\n", what);
    else { printf("  FAIL %s\n", what); failures++; }
}

static unsigned rng_state = 12345u;
static double frand(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return (double)((rng_state >> 8) & 0xFFFF) / 65535.0;
}

/* Mirror of a small graph for brute-force evaluation. */
typedef struct {
    int n;
    int dim[6];
    double cost[6][3];
    int ne;
    int eu[8], ev[8];
    double m[8][3][3];
} Small;

static double small_cost(const Small *s, const int *sol) {
    double t = 0;
    for (int i = 0; i < s->n; i++) t += s->cost[i][sol[i]];
    for (int e = 0; e < s->ne; e++) t += s->m[e][sol[s->eu[e]]][sol[s->ev[e]]];
    return t;
}

static PbqpGraph *small_to_pbqp(const Small *s) {
    PbqpGraph *g = pbqp_new(s->n, s->dim);
    for (int i = 0; i < s->n; i++) pbqp_set_node_cost(g, i, s->cost[i]);
    for (int e = 0; e < s->ne; e++) {
        double m[9];
        int du = s->dim[s->eu[e]], dv = s->dim[s->ev[e]];
        for (int a = 0; a < du; a++)
            for (int b = 0; b < dv; b++) m[a * dv + b] = s->m[e][a][b];
        pbqp_add_edge(g, s->eu[e], s->ev[e], m);
    }
    return g;
}

int main(void) {
    /* --- deterministic R1 chain: 0-1 forbidden same, 1-2 forbidden same --- */
    {
        int dims[3] = { 2, 2, 2 };
        PbqpGraph *g = pbqp_new(3, dims);
        double c0[2] = { 1, 5 }, c1[2] = { 0, 0 }, c2[2] = { 3, 1 };
        pbqp_set_node_cost(g, 0, c0);
        pbqp_set_node_cost(g, 1, c1);
        pbqp_set_node_cost(g, 2, c2);
        double inf = PBQP_INF;
        double m01[4] = { inf, 0, 0, inf };
        double m12[4] = { inf, 0, 0, inf };
        pbqp_add_edge(g, 0, 1, m01);
        pbqp_add_edge(g, 1, 2, m12);
        int sol[3];
        check(pbqp_solve(g, sol) == 0, "chain solves");
        double got = pbqp_cost(g, sol);
        double best = 1e30;
        for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int d = 0; d < 2; d++) {
            int s2[3] = { a, b, d };
            double v = pbqp_cost(g, s2);
            if (v < best) best = v;
        }
        check(fabs(got - best) < 1e-9, "R1 chain finds the optimum");
        check(sol[0] != sol[1] && sol[1] != sol[2], "interference respected");
        pbqp_free(g);
    }

    /* --- random small graphs with degree <= 2 (fully covered by R0/R1/R2) --- */
    {
        int all_ok = 1, all_solved = 1;
        for (int trial = 0; trial < 200; trial++) {
            Small s;
            memset(&s, 0, sizeof(s));
            s.n = 3 + (int)(frand() * 4.0);
            if (s.n > 6) s.n = 6;
            for (int i = 0; i < s.n; i++) {
                s.dim[i] = 2 + (int)(frand() * 2.0);
                if (s.dim[i] > 3) s.dim[i] = 3;
                for (int c = 0; c < 3; c++) s.cost[i][c] = frand() * 10.0;
            }
            int deg[6] = { 0, 0, 0, 0, 0, 0 };
            s.ne = 0;
            for (int a = 0; a < s.n && s.ne < 8; a++) {
                for (int b = a + 1; b < s.n && s.ne < 8; b++) {
                    if (deg[a] >= 2 || deg[b] >= 2) continue;
                    if (frand() > 0.45) continue;
                    s.eu[s.ne] = a; s.ev[s.ne] = b;
                    for (int i = 0; i < 3; i++)
                        for (int j = 0; j < 3; j++) s.m[s.ne][i][j] = frand() * 10.0;
                    deg[a]++; deg[b]++; s.ne++;
                }
            }
            PbqpGraph *g = small_to_pbqp(&s);
            int sol[6];
            if (pbqp_solve(g, sol) != 0) { all_solved = 0; pbqp_free(g); continue; }
            double got = pbqp_cost(g, sol);
            double best = 1e30;
            int total = 1;
            for (int i = 0; i < s.n; i++) total *= s.dim[i];
            for (int idx = 0; idx < total; idx++) {
                int x = idx, tmp[6];
                for (int i = 0; i < s.n; i++) { tmp[i] = x % s.dim[i]; x /= s.dim[i]; }
                double v = small_cost(&s, tmp);
                if (v < best) best = v;
            }
            if (fabs(got - best) > 1e-6 * (1.0 + fabs(best))) all_ok = 0;
            pbqp_free(g);
        }
        check(all_solved, "random graphs all solve");
        check(all_ok, "R0/R1/R2 colourings are optimal (200 random graphs)");
    }

    /* --- interference graph: 4-clique with 4 registers + 1 spill --- */
    {
        int dims[4] = { 5, 5, 5, 5 };
        PbqpGraph *g = pbqp_new(4, dims);
        for (int i = 0; i < 4; i++) {
            double c[5] = { 0, 0, 0, 0, 100.0 };
            pbqp_set_node_cost(g, i, c);
        }
        for (int a = 0; a < 4; a++)
            for (int b = a + 1; b < 4; b++) {
                double m[25];
                for (int i = 0; i < 5; i++)
                    for (int j = 0; j < 5; j++)
                        m[i * 5 + j] = (i == j && i < 4) ? PBQP_INF : 0.0;
                pbqp_add_edge(g, a, b, m);
            }
        int sol[4];
        check(pbqp_solve(g, sol) == 0, "4-clique solves");
        int ok = 1;
        for (int a = 0; a < 4; a++)
            for (int b = a + 1; b < 4; b++)
                if (sol[a] == sol[b] && sol[a] < 4) ok = 0;
        check(ok, "4-clique gets 4 distinct registers");
        check(pbqp_cost(g, sol) < 1e9, "no forbidden edge chosen");
        pbqp_free(g);
    }

    /* --- RN path: star with a degree-5 centre and leaves --- */
    {
        int dims[6] = { 3, 2, 2, 2, 2, 2 };
        PbqpGraph *g = pbqp_new(6, dims);
        for (int i = 0; i < 6; i++) {
            double c[3] = { 1, 2, 3 };
            pbqp_set_node_cost(g, i, c);
        }
        double inf = PBQP_INF;
        for (int v = 1; v < 6; v++) {
            /* forbid the centre taking colour 0 together with the leaf colour 0 */
            double m[6] = { inf, 0, 0, 0, 0, 0 };
            pbqp_add_edge(g, 0, v, m);
        }
        int sol[6];
        check(pbqp_solve(g, sol) == 0, "star (RN path) solves");
        int fired = 0;
        for (int v = 1; v < 6; v++) if (sol[0] == 0 && sol[v] == 0) fired++;
        check(fired == 0, "RN colouring respects the star's forbidden pairs");
        pbqp_free(g);
    }

    if (failures == 0) printf("PBQP tests passed\n");
    else printf("PBQP tests FAILED: %d\n", failures);
    return failures ? 1 : 0;
}
