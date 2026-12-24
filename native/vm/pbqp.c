/* v20 PBQP solver (see pbqp.h).
 *
 * Reductions (exact):
 *   R0: isolated node            -> cheapest colour
 *   R1: node with one neighbour  -> fold min over its colour into the neighbour
 *   R2: node with two neighbours -> fold min into a v-w edge matrix
 * Remaining graphs (all nodes degree >= 3) are eliminated with the RN
 * heuristic: each eliminated node pushes its local penalty into every
 * neighbour's cost vector.
 *
 * Back-substitution replays the reduction steps in reverse.  Each step
 * snapshots the cost vector of the eliminated node and the edge matrices
 * towards its surviving neighbours, so the colour is exactly
 *   argmin_c (cost_u[c] + sum_v M_uv[c][colour(v)]).
 *
 * All arithmetic is double with PBQP_INF as the forbidden sentinel. */
#include "pbqp.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    int a, b;
    int da, db;
    double *m; /* da x db row-major, m[i*db + j] */
    int alive;
} PbqpEdge;

struct PbqpGraph {
    int nnodes;
    int *dim;
    double **cost;
    PbqpEdge *edges;
    int nedges, edges_cap;
};

PbqpGraph *pbqp_new(int nodes, const int *dims) {
    if (nodes <= 0 || !dims) return NULL;
    PbqpGraph *g = (PbqpGraph *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    g->nnodes = nodes;
    g->dim = (int *)calloc((size_t)nodes, sizeof(int));
    g->cost = (double **)calloc((size_t)nodes, sizeof(double *));
    if (!g->dim || !g->cost) { free(g->dim); free(g->cost); free(g); return NULL; }
    for (int i = 0; i < nodes; i++) {
        if (dims[i] <= 0) { pbqp_free(g); return NULL; }
        g->dim[i] = dims[i];
        g->cost[i] = (double *)calloc((size_t)dims[i], sizeof(double));
        if (!g->cost[i]) { pbqp_free(g); return NULL; }
    }
    return g;
}

void pbqp_free(PbqpGraph *g) {
    if (!g) return;
    if (g->cost) {
        for (int i = 0; i < g->nnodes; i++) free(g->cost[i]);
        free(g->cost);
    }
    for (int e = 0; e < g->nedges; e++) free(g->edges[e].m);
    free(g->edges);
    free(g->dim);
    free(g);
}

void pbqp_set_node_cost(PbqpGraph *g, int node, const double *cost) {
    if (!g || node < 0 || node >= g->nnodes || !cost) return;
    memcpy(g->cost[node], cost, (size_t)g->dim[node] * sizeof(double));
}

static int find_edge(const PbqpGraph *g, int u, int v) {
    for (int e = 0; e < g->nedges; e++) {
        if (!g->edges[e].alive) continue;
        if (g->edges[e].a == u && g->edges[e].b == v) return e;
        if (g->edges[e].a == v && g->edges[e].b == u) return e;
    }
    return -1;
}

static double edge_at(const PbqpEdge *ed, int ca, int cb) {
    return ed->m[(size_t)ca * ed->db + cb];
}

static double edge_for(const PbqpEdge *ed, int u, int cu, int co) {
    if (ed->a == u) return edge_at(ed, cu, co);
    return edge_at(ed, co, cu);
}

void pbqp_add_edge(PbqpGraph *g, int u, int v, const double *mat) {
    if (!g || u < 0 || v < 0 || u >= g->nnodes || v >= g->nnodes || u == v || !mat) return;
    int du = g->dim[u], dv = g->dim[v];
    int e = find_edge(g, u, v);
    if (e >= 0) {
        PbqpEdge *ed = &g->edges[e];
        for (int i = 0; i < du; i++)
            for (int j = 0; j < dv; j++) {
                if (ed->a == u) ed->m[(size_t)i * ed->db + j] += mat[(size_t)i * dv + j];
                else ed->m[(size_t)j * ed->db + i] += mat[(size_t)i * dv + j];
            }
        return;
    }
    if (g->nedges == g->edges_cap) {
        int ncap = g->edges_cap ? g->edges_cap * 2 : 16;
        PbqpEdge *ne = (PbqpEdge *)realloc(g->edges, (size_t)ncap * sizeof(PbqpEdge));
        if (!ne) return;
        g->edges = ne;
        g->edges_cap = ncap;
    }
    PbqpEdge *ed = &g->edges[g->nedges];
    ed->a = u; ed->b = v; ed->da = du; ed->db = dv; ed->alive = 1;
    ed->m = (double *)malloc((size_t)du * dv * sizeof(double));
    if (!ed->m) return;
    memcpy(ed->m, mat, (size_t)du * dv * sizeof(double));
    g->nedges++;
}

static void kill_node(PbqpGraph *g, int u) {
    for (int e = 0; e < g->nedges; e++) {
        if (!g->edges[e].alive) continue;
        if (g->edges[e].a == u || g->edges[e].b == u) g->edges[e].alive = 0;
    }
    g->dim[u] = 0;
}

/* Alive neighbours of u, capped at 3; unique endpoints (multi-edges collapse). */
static int neighbours3(const PbqpGraph *g, int u, int *nb, int *be) {
    int n = 0;
    for (int e = 0; e < g->nedges; e++) {
        if (!g->edges[e].alive) continue;
        int v = -1;
        if (g->edges[e].a == u) v = g->edges[e].b;
        else if (g->edges[e].b == u) v = g->edges[e].a;
        else continue;
        int seen = -1;
        for (int k = 0; k < n; k++) if (nb[k] == v) { seen = k; break; }
        if (seen >= 0) continue;
        if (n < 3) { nb[n] = v; be[n] = e; n++; }
        else return 4;
    }
    return n;
}

typedef struct {
    int u;
    int kind;      /* 0 = R0, 1 = R1, 2 = R2, 3 = RN */
    int nb[2];
    int du, dn[2];
    double *cu;    /* cost vector at elimination time (du) */
    double *m[2];  /* snapshot matrix du x dn[k], indexed [c_u][c_nb] */
} RedStep;

static void step_free(RedStep *s) {
    free(s->cu); free(s->m[0]); free(s->m[1]);
    s->cu = s->m[0] = s->m[1] = NULL;
}

static int argmin(const double *c, int n) {
    int best = 0;
    for (int i = 1; i < n; i++) if (c[i] < c[best]) best = i;
    return best;
}

/* Snapshot u's cost vector and the edge matrices to its first `nbn` neighbours. */
static int snapshot(const PbqpGraph *g, int u, const int *nb, const int *be, int nbn, RedStep *s) {
    memset(s, 0, sizeof(*s));
    s->u = u;
    s->du = g->dim[u];
    s->cu = (double *)malloc((size_t)s->du * sizeof(double));
    if (!s->cu) return -1;
    memcpy(s->cu, g->cost[u], (size_t)s->du * sizeof(double));
    for (int k = 0; k < nbn; k++) {
        s->nb[k] = nb[k];
        s->dn[k] = g->dim[nb[k]];
        s->m[k] = (double *)malloc((size_t)s->du * s->dn[k] * sizeof(double));
        if (!s->m[k]) return -1;
        const PbqpEdge *ed = &g->edges[be[k]];
        for (int c = 0; c < s->du; c++)
            for (int d = 0; d < s->dn[k]; d++)
                s->m[k][(size_t)c * s->dn[k] + d] = edge_for(ed, u, c, d);
    }
    return 0;
}

/* R1: fold min over u's colour into the survivor's cost vector. */
static void fold_r1(PbqpGraph *g, int u, int v, int e) {
    PbqpEdge *ed = &g->edges[e];
    int du = g->dim[u], dv = g->dim[v];
    for (int cv = 0; cv < dv; cv++) {
        double best = PBQP_INF;
        for (int cu = 0; cu < du; cu++) {
            double val = g->cost[u][cu] + edge_for(ed, u, cu, cv);
            if (val < best) best = val;
        }
        g->cost[v][cv] += best;
    }
}

/* R2: fold min over u's colour into the v-w edge matrix. */
static void fold_r2(PbqpGraph *g, int u, int v, int w, int e_uv, int e_uw, int dv, int dw) {
    PbqpEdge *uv = &g->edges[e_uv];
    PbqpEdge *uw = &g->edges[e_uw];
    int du = g->dim[u];
    double *t = (double *)malloc((size_t)dv * dw * sizeof(double));
    if (!t) return;
    for (int cv = 0; cv < dv; cv++) {
        for (int cw = 0; cw < dw; cw++) {
            double best = PBQP_INF;
            for (int cu = 0; cu < du; cu++) {
                double val = g->cost[u][cu] + edge_for(uv, u, cu, cv) + edge_for(uw, u, cu, cw);
                if (val < best) best = val;
            }
            t[(size_t)cv * dw + cw] = best;
        }
    }
    int e = find_edge(g, v, w);
    if (e >= 0) {
        PbqpEdge *ed = &g->edges[e];
        for (int cv = 0; cv < dv; cv++)
            for (int cw = 0; cw < dw; cw++) {
                if (ed->a == v) ed->m[(size_t)cv * ed->db + cw] += t[(size_t)cv * dw + cw];
                else ed->m[(size_t)cw * ed->db + cv] += t[(size_t)cv * dw + cw];
            }
    } else {
        pbqp_add_edge(g, v, w, t);
    }
    free(t);
}

/* RN heuristic: commit u to the colour minimising
 *     cost[u][c] + sum_v min_{cv} M_uv[c][cv]
 * (a "does this colour leave any room for my neighbours" estimate), then push
 * the resulting edge costs at that colour into every neighbour's cost vector
 * and remove u.  Committing the colour here is what keeps the resulting
 * colouring consistent; folding min over u's colour instead would silently
 * drop the interference constraint. */
static int fold_rn(PbqpGraph *g, int u) {
    int du = g->dim[u];
    double best = PBQP_INF;
    int bc = 0;
    for (int c = 0; c < du; c++) {
        double val = g->cost[u][c];
        for (int e = 0; e < g->nedges; e++) {
            if (!g->edges[e].alive) continue;
            PbqpEdge *ed = &g->edges[e];
            int v = -1;
            if (ed->a == u) v = ed->b;
            else if (ed->b == u) v = ed->a;
            else continue;
            int dv = g->dim[v];
            double mn = PBQP_INF;
            for (int cv = 0; cv < dv; cv++) {
                double m = edge_for(ed, u, c, cv);
                if (m < mn) mn = m;
            }
            if (mn < PBQP_INF / 2) val += mn;
        }
        if (val < best) { best = val; bc = c; }
    }
    for (int e = 0; e < g->nedges; e++) {
        if (!g->edges[e].alive) continue;
        PbqpEdge *ed = &g->edges[e];
        int v = -1;
        if (ed->a == u) v = ed->b;
        else if (ed->b == u) v = ed->a;
        else continue;
        int dv = g->dim[v];
        for (int cv = 0; cv < dv; cv++) g->cost[v][cv] += edge_for(ed, u, bc, cv);
    }
    return bc;
}

int pbqp_solve(const PbqpGraph *g_in, int *solution) {
    if (!g_in || !solution || g_in->nnodes <= 0) return -1;
    PbqpGraph *g = pbqp_new(g_in->nnodes, g_in->dim);
    if (!g) return -1;
    for (int i = 0; i < g_in->nnodes; i++) pbqp_set_node_cost(g, i, g_in->cost[i]);
    for (int e = 0; e < g_in->nedges; e++) {
        if (!g_in->edges[e].alive) continue;
        pbqp_add_edge(g, g_in->edges[e].a, g_in->edges[e].b, g_in->edges[e].m);
    }

    RedStep *steps = NULL;
    int nsteps = 0, cap = 0;
    int fail = 0;
    for (int u = 0; u < g->nnodes; u++) solution[u] = -1;

    /* --- Phase 1: exact reductions (R0/R1/R2) --- */
    int changed = 1;
    while (changed && !fail) {
        changed = 0;
        for (int u = 0; u < g->nnodes && !fail; u++) {
            if (g->dim[u] == 0) continue;
            int nb[3], be[3];
            int deg = neighbours3(g, u, nb, be);
            if (deg >= 3) continue;
            if (deg == 2 && nb[0] == nb[1]) return -1; /* unreachable: deduped */
            if (nsteps == cap) {
                int nc = cap ? cap * 2 : 32;
                RedStep *ns = (RedStep *)realloc(steps, (size_t)nc * sizeof(RedStep));
                if (!ns) { fail = 1; break; }
                steps = ns; cap = nc;
            }
            RedStep *s = &steps[nsteps];
            if (snapshot(g, u, nb, be, deg, s) != 0) { fail = 1; break; }
            s->kind = deg;
            nsteps++;
            if (deg == 0) {
                kill_node(g, u);
            } else if (deg == 1) {
                fold_r1(g, u, nb[0], be[0]);
                kill_node(g, u);
            } else {
                int dv = g->dim[nb[0]], dw = g->dim[nb[1]];
                fold_r2(g, u, nb[0], nb[1], be[0], be[1], dv, dw);
                kill_node(g, u);
            }
            changed = 1;
        }
    }

    /* --- Phase 2: RN heuristic on the leftover graph --- */
    if (!fail) {
        for (int u = 0; u < g->nnodes && !fail; u++) {
            if (g->dim[u] == 0) continue;
            if (nsteps == cap) {
                int nc = cap ? cap * 2 : 32;
                RedStep *ns = (RedStep *)realloc(steps, (size_t)nc * sizeof(RedStep));
                if (!ns) { fail = 1; break; }
                steps = ns; cap = nc;
            }
            RedStep *s = &steps[nsteps];
            if (snapshot(g, u, NULL, NULL, 0, s) != 0) { fail = 1; break; }
            s->kind = 3;
            nsteps++;
            solution[u] = fold_rn(g, u);
            kill_node(g, u);
        }
    }

    /* --- Phase 3: back-substitution in reverse --- */
    if (!fail) {
        for (int i = nsteps - 1; i >= 0; i--) {
            RedStep *s = &steps[i];
            int u = s->u;
            if (s->kind == 3) continue; /* RN colours are picked from the final cost */
            double best = PBQP_INF;
            int bc = 0;
            for (int c = 0; c < s->du; c++) {
                double val = s->cu[c];
                for (int k = 0; k < s->kind && k < 2; k++) {
                    int v = s->nb[k];
                    int cv = solution[v];
                    if (cv >= s->dn[k]) cv = s->dn[k] - 1;
                    if (s->m[k]) val += s->m[k][(size_t)c * s->dn[k] + cv];
                }
                if (val < best) { best = val; bc = c; }
            }
            solution[u] = bc;
        }
        /* RN nodes were coloured when they were eliminated (phase 2). */
    }

    for (int i = 0; i < nsteps; i++) step_free(&steps[i]);
    free(steps);
    pbqp_free(g);
    if (fail) return -1;
    return 0;
}

double pbqp_cost(const PbqpGraph *g, const int *solution) {
    if (!g || !solution) return PBQP_INF;
    double total = 0;
    for (int u = 0; u < g->nnodes; u++) {
        int c = solution[u];
        if (c < 0 || c >= g->dim[u]) return PBQP_INF;
        total += g->cost[u][c];
    }
    for (int e = 0; e < g->nedges; e++) {
        const PbqpEdge *ed = &g->edges[e];
        if (!ed->alive) continue;
        int cu = solution[ed->a], cv = solution[ed->b];
        if (cu < 0 || cu >= ed->da || cv < 0 || cv >= ed->db) return PBQP_INF;
        total += edge_at(ed, cu, cv);
    }
    return total;
}
