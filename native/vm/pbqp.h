#ifndef COSMIC_PBQP_H
#define COSMIC_PBQP_H

/* v20: Partitioned Boolean Quadratic Programming solver.
 *
 * Used by the loop register allocator: every virtual value is a node whose
 * colours are the physical registers of its class plus one "spill" colour;
 * interference pairs are edges whose matrix forbids identical registers.  The
 * objective is
 *
 *     sum_u  c(u, colour(u))  +  sum_{uv in E} M_uv[colour(u)][colour(v)]
 *
 * The solver applies R0/R1/R2 reductions (exact) and falls back to an RN
 * heuristic when no exact reduction is available; back-substitution rebuilds
 * the colouring in linear time.  All arithmetic is double precision with a
 * large sentinel (PBQP_INF) for forbidden combinations. */

#include <stddef.h>

#define PBQP_INF 1e18

typedef struct PbqpGraph PbqpGraph;

/* Create a graph with `nodes` nodes; dims[u] is the number of colours of u. */
PbqpGraph *pbqp_new(int nodes, const int *dims);
void pbqp_free(PbqpGraph *g);

/* Copy `cost` (dims[u] doubles) into the node's cost vector. */
void pbqp_set_node_cost(PbqpGraph *g, int node, const double *cost);
/* Add an edge u-v with a dims[u] x dims[v] matrix (row-major, copied).
 * Adding a second edge between the same pair accumulates into the first. */
void pbqp_add_edge(PbqpGraph *g, int u, int v, const double *mat);

/* Solve.  `solution` must hold `nodes` ints; returns 0 on success. */
int pbqp_solve(const PbqpGraph *g, int *solution);
/* Evaluate the objective for a colouring. */
double pbqp_cost(const PbqpGraph *g, const int *solution);

#endif
