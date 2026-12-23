/* Ray/triangle queries (Moller-Trumbore) over a bounding box tree; rays.py builds and calls it. */
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

#ifdef _WIN32
#define API __declspec(dllexport)
#else
#define API __attribute__((visibility("default")))
#endif

enum { LEAF = 4, STACK = 64 };

/* Triangles are 9 doubles (a, b, c). A leaf owns order[first .. first + count); an inner node has
 * count 0, its left child next to it and its right child at `first`. */
typedef struct { double lo[3], hi[3]; int first, count; } Node;
typedef struct { const double *tris; double *centre; int *order; Node *nodes; int used; double pad; } Tree;

static void split_at(const Tree *tree, int lo, int hi, int middle, int axis) {
    int *order = tree->order;
    while (lo < hi) {
        const double pivot = tree->centre[order[lo + (hi - lo) / 2] * 3 + axis];
        int i = lo, j = hi;
        while (i <= j) {
            while (tree->centre[order[i] * 3 + axis] < pivot) { ++i; }
            while (tree->centre[order[j] * 3 + axis] > pivot) { --j; }
            if (i <= j) { const int swap = order[i]; order[i++] = order[j]; order[j--] = swap; }
        }
        if (middle <= j) { hi = j; } else if (middle >= i) { lo = i; } else { return; }
    }
}

static void build(Tree *tree, int first, int count) {
    Node *node = &tree->nodes[tree->used++];
    double low[3], high[3];
    for (int k = 0; k < 3; ++k) { node->lo[k] = low[k] = INFINITY; node->hi[k] = high[k] = -INFINITY; }
    for (int i = first; i < first + count; ++i) {
        const double *tri = tree->tris + (size_t)tree->order[i] * 9, *centre = tree->centre + (size_t)tree->order[i] * 3;
        for (int k = 0; k < 9; ++k) {
            node->lo[k % 3] = fmin(node->lo[k % 3], tri[k]);
            node->hi[k % 3] = fmax(node->hi[k % 3], tri[k]);
        }
        for (int k = 0; k < 3; ++k) { low[k] = fmin(low[k], centre[k]); high[k] = fmax(high[k], centre[k]); }
    }
    for (int k = 0; k < 3; ++k) { node->lo[k] -= tree->pad; node->hi[k] += tree->pad; }
    node->first = first;
    node->count = count;
    if (count <= LEAF) { return; }
    int axis = high[1] - low[1] > high[0] - low[0] ? 1 : 0;
    if (high[2] - low[2] > high[axis] - low[axis]) { axis = 2; }
    split_at(tree, first, first + count - 1, first + count / 2, axis);
    node->count = 0;
    build(tree, first, count / 2);
    node->first = tree->used;
    build(tree, first + count / 2, count - count / 2);
}

static void release(Tree *tree) { free(tree->centre); free(tree->order); free(tree->nodes); }

static bool create(Tree *tree, const double *tris, int count) {
    *tree = (Tree){.tris = tris, .centre = malloc(sizeof(double) * 3 * (size_t)count),
                   .order = malloc(sizeof(int) * (size_t)count), .nodes = malloc(sizeof(Node) * 2 * (size_t)count)};
    if (!tree->centre || !tree->order || !tree->nodes) { release(tree); return false; }
    double reach = 0.0;
    for (int i = 0; i < count; ++i) {
        const double *t = tris + (size_t)i * 9;
        tree->order[i] = i;
        for (int k = 0; k < 9; ++k) { reach = fmax(reach, fabs(t[k])); }
        for (int k = 0; k < 3; ++k) { tree->centre[i * 3 + k] = t[k] + t[k + 3] + t[k + 6]; }
    }
    /* The triangle test accepts hits a hair outside the edges, so the boxes must too. */
    tree->pad = 1e-7 * reach;
    build(tree, 0, count);
    return true;
}

static double enter(const Node *node, const double *o, const double *inverse, double t_min, double t_max) {
    for (int k = 0; k < 3; ++k) {
        const double a = (node->lo[k] - o[k]) * inverse[k], b = (node->hi[k] - o[k]) * inverse[k];
        t_min = fmax(t_min, fmin(a, b));
        t_max = fmin(t_max, fmax(a, b));
    }
    return t_min <= t_max ? t_min : INFINITY;
}

static void cross(const double *a, const double *b, double *out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static double dot(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* Hit distance, NaN where the ray's line misses. */
static double hit(const double *tri, const double *o, const double *d) {
    double e1[3], e2[3], s[3], p[3], q[3];
    for (int k = 0; k < 3; ++k) { e1[k] = tri[k + 3] - tri[k]; e2[k] = tri[k + 6] - tri[k]; s[k] = o[k] - tri[k]; }
    cross(d, e2, p);
    const double det = dot(p, e1);
    if (!(fabs(det) > 1e-12)) { return NAN; }
    const double inverse = 1.0 / det, u = dot(s, p) * inverse;
    cross(s, e1, q);
    const double v = dot(q, d) * inverse;
    return u >= -1e-9 && v >= -1e-9 && u + v <= 1 + 1e-9 ? dot(q, e2) * inverse : NAN;
}

/* Every hit in [t_min, t_max] goes to `all` when given; otherwise only the nearest is kept in *nearest. */
static int walk(const Tree *tree, const double *o, const double *d, double t_min, double t_max, double *nearest, double *all) {
    double inverse[3];
    for (int k = 0; k < 3; ++k) { inverse[k] = 1.0 / (fabs(d[k]) < 1e-300 ? 1e-300 : d[k]); }
    int stack[STACK], top = 0, found = 0;
    stack[top++] = 0;
    while (top > 0) {
        const int index = stack[--top];
        const Node *node = &tree->nodes[index];
        if (enter(node, o, inverse, t_min, t_max) == INFINITY) { continue; }
        if (node->count == 0) {
            const int left = index + 1, right = node->first;
            const bool left_first = enter(&tree->nodes[left], o, inverse, t_min, t_max) <= enter(&tree->nodes[right], o, inverse, t_min, t_max);
            stack[top++] = left_first ? right : left;
            stack[top++] = left_first ? left : right;
            continue;
        }
        for (int i = node->first; i < node->first + node->count; ++i) {
            const double t = hit(tree->tris + (size_t)tree->order[i] * 9, o, d);
            if (!(t >= t_min && t <= t_max)) { continue; }
            if (all) { all[found] = t; } else { *nearest = t_max = t; }
            ++found;
        }
    }
    return found;
}

/* `step` is 3 for one direction per ray, 0 for one shared direction. False when memory runs out. */
API bool rays_first_hit(const double *origins, int n_rays, const double *directions, int step, const double *tris,
                        int n_tris, double t_min, double t_max, double *out) {
    Tree tree;
    if (!create(&tree, tris, n_tris)) { return false; }
    for (int i = 0; i < n_rays; ++i) {
        out[i] = INFINITY;
        (void)walk(&tree, origins + (size_t)i * 3, directions + (size_t)i * (size_t)step, t_min, t_max, &out[i], NULL);
    }
    release(&tree);
    return true;
}

static int ascending(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

API bool rays_crossings(const double *origins, int n_rays, const double *directions, int step, const double *tris,
                        int n_tris, double t_min, double tolerance, long long *out) {
    Tree tree;
    double *hits = malloc(sizeof(double) * (size_t)n_tris);
    if (!hits || !create(&tree, tris, n_tris)) { free(hits); return false; }
    for (int i = 0; i < n_rays; ++i) {
        const int found = walk(&tree, origins + (size_t)i * 3, directions + (size_t)i * (size_t)step, t_min, INFINITY, NULL, hits);
        qsort(hits, (size_t)found, sizeof *hits, ascending);
        double last = -INFINITY;
        out[i] = 0;
        for (int k = 0; k < found; ++k) {
            if (hits[k] <= t_min || hits[k] == INFINITY) { continue; }
            out[i] += hits[k] - last > tolerance * fmax(1.0, fabs(hits[k]));
            last = hits[k];
        }
    }
    free(hits);
    release(&tree);
    return true;
}
