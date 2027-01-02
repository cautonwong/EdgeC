/**
 * @file linalg_builtin.c
 * @brief 内置纯 C 实现的线性代数引擎 (无外部依赖，数值稳定)
 */

#include "edge_linalg.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <stdbool.h>

struct edge_matrix_s {
    uint32_t rows;
    uint32_t cols;
    double *data;
    bool is_allocated;
    double inline_data[EDGE_MATRIX_STATIC_CAPACITY];
};

_Static_assert(offsetof(struct edge_matrix_s, inline_data) <= 64,
               "edge_matrix_s header exceeds 64-byte compact placement prefix");
_Static_assert(sizeof(struct edge_matrix_s) <=
                   EDGE_MATRIX_STORAGE_BYTES(EDGE_MATRIX_STATIC_CAPACITY),
               "edge_matrix_s exceeds compact placement storage");

static bool _matrix_ok(const edge_matrix_t *m) {
    return m && m->data;
}

edge_matrix_t *edge_matrix_init_in(void *storage, size_t storage_size, uint32_t rows,
                                   uint32_t cols) {
    if (!storage || rows == 0 || cols == 0) return NULL;
    uint64_t cells = (uint64_t)rows * (uint64_t)cols;
    if (cells > EDGE_MATRIX_STATIC_CAPACITY) return NULL;
    if (storage_size < EDGE_MATRIX_STORAGE_BYTES(cells)) return NULL;
    if (((uintptr_t)storage % _Alignof(max_align_t)) != 0) return NULL;

    edge_matrix_t *m = (edge_matrix_t *)storage;
    m->rows = rows;
    m->cols = cols;
    m->data = m->inline_data;
    m->is_allocated = false;
    memset(m->inline_data, 0, (size_t)cells * sizeof(double));
    return m;
}

edge_matrix_t *edge_matrix_init(edge_matrix_storage_t *storage, uint32_t rows, uint32_t cols) {
    if (!storage) return NULL;
    _Static_assert(sizeof(edge_matrix_t) <= sizeof(edge_matrix_storage_t), "edge_matrix_t exceeds storage");
    edge_matrix_t *m = (edge_matrix_t *)storage;
    m->rows = rows;
    m->cols = cols;
    m->is_allocated = false;
    if ((size_t)rows * cols <= EDGE_MATRIX_STATIC_CAPACITY) {
        m->data = m->inline_data;
        memset(m->data, 0, (size_t)rows * cols * sizeof(double));
    } else {
        m->data = calloc((size_t)rows * cols, sizeof(double));
        if (!m->data) return NULL;
    }
    return m;
}

edge_matrix_t* edge_matrix_alloc(uint32_t rows, uint32_t cols) {
    edge_matrix_t *m = malloc(sizeof(edge_matrix_t));
    if (!m) return NULL;
    m->rows = rows;
    m->cols = cols;
    m->is_allocated = true;
    if ((size_t)rows * cols <= EDGE_MATRIX_STATIC_CAPACITY) {
        m->data = m->inline_data;
        memset(m->data, 0, (size_t)rows * cols * sizeof(double));
    } else {
        m->data = calloc((size_t)rows * cols, sizeof(double));
        if (!m->data) {
            free(m);
            return NULL;
        }
    }
    return m;
}

void edge_matrix_free(edge_matrix_t *m) {
    if (m) {
        if (m->data && m->data != m->inline_data) {
            free(m->data);
        }
        if (m->is_allocated) {
            free(m);
        }
    }
}

int edge_matrix_set(edge_matrix_t *m, uint32_t r, uint32_t c, double val) {
    if (!m || !m->data || r >= m->rows || c >= m->cols) return -1;
    m->data[r * m->cols + c] = val;
    return 0;
}

double edge_matrix_get(const edge_matrix_t *m, uint32_t r, uint32_t c) {
    if (!m || !m->data || r >= m->rows || c >= m->cols) return NAN;
    return m->data[r * m->cols + c];
}

uint32_t edge_matrix_rows(const edge_matrix_t *m) {
    return m ? m->rows : 0;
}

uint32_t edge_matrix_cols(const edge_matrix_t *m) {
    return m ? m->cols : 0;
}

int edge_matrix_add(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *res) {
    if (!_matrix_ok(a) || !_matrix_ok(b) || !_matrix_ok(res)) return -1;
    if (a->rows != b->rows || a->cols != b->cols || a->rows != res->rows || a->cols != res->cols)
        return -1;
    for (uint32_t i = 0; i < a->rows * a->cols; i++) {
        res->data[i] = a->data[i] + b->data[i];
    }
    return 0;
}

int edge_matrix_sub(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *res) {
    if (!_matrix_ok(a) || !_matrix_ok(b) || !_matrix_ok(res)) return -1;
    if (a->rows != b->rows || a->cols != b->cols || a->rows != res->rows || a->cols != res->cols)
        return -1;
    for (uint32_t i = 0; i < a->rows * a->cols; i++) {
        res->data[i] = a->data[i] - b->data[i];
    }
    return 0;
}

int edge_matrix_mul(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *res) {
    if (!_matrix_ok(a) || !_matrix_ok(b) || !_matrix_ok(res)) return -1;
    if (a->cols != b->rows || a->rows != res->rows || b->cols != res->cols)
        return -1;
    for (uint32_t i = 0; i < a->rows; i++) {
        for (uint32_t j = 0; j < b->cols; j++) {
            double sum = 0;
            for (uint32_t k = 0; k < a->cols; k++) {
                sum += a->data[i * a->cols + k] * b->data[k * b->cols + j];
            }
            res->data[i * res->cols + j] = sum;
        }
    }
    return 0;
}

int edge_matrix_mul_vec(const edge_matrix_t *a, const edge_matrix_t *v, edge_matrix_t *res) {
    return edge_matrix_mul(a, v, res);
}

int edge_matrix_identity(edge_matrix_t *m) {
    if (!_matrix_ok(m) || m->rows != m->cols) return -1;
    memset(m->data, 0, (size_t)m->rows * m->cols * sizeof(double));
    for (uint32_t i = 0; i < m->rows; i++) {
        m->data[i * m->cols + i] = 1.0;
    }
    return 0;
}

int edge_matrix_copy(edge_matrix_t *dst, const edge_matrix_t *src) {
    if (!_matrix_ok(dst) || !_matrix_ok(src) || dst->rows != src->rows || dst->cols != src->cols)
        return -1;
    memcpy(dst->data, src->data, (size_t)src->rows * src->cols * sizeof(double));
    return 0;
}

int edge_matrix_transpose(const edge_matrix_t *m, edge_matrix_t *res) {
    if (!_matrix_ok(m) || !_matrix_ok(res)) return -1;
    if (m->rows != res->cols || m->cols != res->rows) return -1;
    for (uint32_t i = 0; i < m->rows; i++) {
        for (uint32_t j = 0; j < m->cols; j++) {
            res->data[j * res->cols + i] = m->data[i * m->cols + j];
        }
    }
    return 0;
}

int edge_matrix_inv(const edge_matrix_t *m, edge_matrix_t *res) {
    if (!_matrix_ok(m) || !_matrix_ok(res)) return -1;
    if (m->rows != m->cols || m->rows != res->rows || m->cols != res->cols) return -1;
    uint32_t n = m->rows;
    double stack_a[64]; /* 8x8 doubles = 512 B; larger systems use the malloc fallback */
    double *a = (n <= 8) ? stack_a : malloc((size_t)n * n * sizeof(double));
    if (!a) return -1;
    memcpy(a, m->data, (size_t)n * n * sizeof(double));
    edge_matrix_identity(res);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t pivot = i;
        for (uint32_t j = i + 1; j < n; j++) {
            if (fabs(a[j * n + i]) > fabs(a[pivot * n + i])) pivot = j;
        }
        if (pivot != i) {
            for (uint32_t j = 0; j < n; j++) {
                double tmp = a[i * n + j]; a[i * n + j] = a[pivot * n + j]; a[pivot * n + j] = tmp;
                tmp = res->data[i * n + j]; res->data[i * n + j] = res->data[pivot * n + j]; res->data[pivot * n + j] = tmp;
            }
        }
        double div = a[i * n + i];
        if (fabs(div) < 1e-12) {
            if (a != stack_a) free(a);
            return -2;
        }
        for (uint32_t j = 0; j < n; j++) {
            a[i * n + j] /= div; res->data[i * n + j] /= div;
        }
        for (uint32_t k = 0; k < n; k++) {
            if (k != i) {
                double factor = a[k * n + i];
                for (uint32_t j = 0; j < n; j++) {
                    a[k * n + j] -= factor * a[i * n + j];
                    res->data[k * n + j] -= factor * res->data[i * n + j];
                }
            }
        }
    }
    if (a != stack_a) free(a);
    return 0;
}

int edge_matrix_inv_in(const edge_matrix_t *m, edge_matrix_t *res) {
    return edge_matrix_inv(m, res);
}

/**
 * @brief QR 分解 (使用 Gram-Schmidt 过程，工业界通常首选 Householder，此处 GS 较简洁)
 */
int edge_matrix_qr(const edge_matrix_t *a, edge_matrix_t *q, edge_matrix_t *r) {
    if (!_matrix_ok(a) || !_matrix_ok(q) || !_matrix_ok(r)) return -1;
    uint32_t m = a->rows;
    uint32_t n = a->cols;
    if (q->rows != m || q->cols != n || r->rows != n || r->cols != n) return -1;

    edge_matrix_identity(q); // Q starts as zero or identity
    memset(r->data, 0, (size_t)n * n * sizeof(double));

    for (uint32_t j = 0; j < n; j++) {
        // v_j = a_j
        for (uint32_t i = 0; i < m; i++) edge_matrix_set(q, i, j, edge_matrix_get(a, i, j));

        for (uint32_t i = 0; i < j; i++) {
            // r_ij = q_i^T * a_j
            double dot = 0;
            for (uint32_t k = 0; k < m; k++) dot += edge_matrix_get(q, k, i) * edge_matrix_get(a, k, j);
            edge_matrix_set(r, i, j, dot);
            // v_j = v_j - r_ij * q_i
            for (uint32_t k = 0; k < m; k++) {
                double val = edge_matrix_get(q, k, j) - dot * edge_matrix_get(q, k, i);
                edge_matrix_set(q, k, j, val);
            }
        }
        // r_jj = ||v_j||
        double norm = 0;
        for (uint32_t k = 0; k < m; k++) norm += pow(edge_matrix_get(q, k, j), 2);
        norm = sqrt(norm);
        edge_matrix_set(r, j, j, norm);
        // q_j = v_j / r_jj
        if (norm > 1e-12) {
            for (uint32_t k = 0; k < m; k++) edge_matrix_set(q, k, j, edge_matrix_get(q, k, j) / norm);
        }
    }
    return 0;
}

int edge_matrix_solve_ls(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *x) {
    if (!_matrix_ok(a) || !_matrix_ok(b) || !_matrix_ok(x)) return -1;
    // Ax = b -> QRx = b -> Rx = Q^T b
    uint32_t m = a->rows;
    uint32_t n = a->cols;
    edge_matrix_storage_t sq, sr, sqt, sqtb;
    edge_matrix_t *q = edge_matrix_init(&sq, m, n);
    edge_matrix_t *r = edge_matrix_init(&sr, n, n);
    edge_matrix_t *qt = edge_matrix_init(&sqt, n, m);
    edge_matrix_t *qtb = edge_matrix_init(&sqtb, n, 1);
    if (!q || !r || !qt || !qtb) {
        edge_matrix_free(q); edge_matrix_free(r); edge_matrix_free(qt); edge_matrix_free(qtb);
        return -1;
    }
    edge_matrix_qr(a, q, r);

    edge_matrix_transpose(q, qt);
    edge_matrix_mul(qt, b, qtb);

    // 回代法解 Rx = qtb (R 是上三角矩阵)
    for (int i = (int)n - 1; i >= 0; i--) {
        double sum = 0;
        for (uint32_t j = (uint32_t)i + 1; j < n; j++) {
            sum += edge_matrix_get(r, (uint32_t)i, j) * edge_matrix_get(x, j, 0);
        }
        double val = (edge_matrix_get(qtb, (uint32_t)i, 0) - sum) / edge_matrix_get(r, (uint32_t)i, (uint32_t)i);
        edge_matrix_set(x, (uint32_t)i, 0, val);
    }

    edge_matrix_free(q); edge_matrix_free(r); edge_matrix_free(qt); edge_matrix_free(qtb);
    return 0;
}

int edge_matrix_solve_ls_in(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *x) {
    return edge_matrix_solve_ls(a, b, x);
}

int edge_matrix_svd(const edge_matrix_t *a, edge_matrix_t *u, edge_matrix_t *s, edge_matrix_t *v) {
    if (!_matrix_ok(a) || !_matrix_ok(u) || !_matrix_ok(s) || !_matrix_ok(v)) return -1;
    // 简易 Jacobi SVD 实现 (针对小型矩阵)
    uint32_t m = a->rows;
    uint32_t n = a->cols;
    edge_matrix_copy(u, a);
    edge_matrix_identity(v);
    
    for (int iter = 0; iter < 30; iter++) {
        for (uint32_t i = 0; i < n; i++) {
            for (uint32_t j = i + 1; j < n; j++) {
                double aii = 0, ajj = 0, aij = 0;
                for (uint32_t k = 0; k < m; k++) {
                    aii += pow(edge_matrix_get(u, k, i), 2);
                    ajj += pow(edge_matrix_get(u, k, j), 2);
                    aij += edge_matrix_get(u, k, i) * edge_matrix_get(u, k, j);
                }
                
                if (fabs(aij) < 1e-15) continue;

                double tau = (ajj - aii) / (2.0 * aij);
                double t = 1.0 / (fabs(tau) + sqrt(1.0 + tau * tau));
                if (tau < 0) t = -t;
                double c = 1.0 / sqrt(1.0 + t * t);
                double s_rot = c * t;

                for (uint32_t k = 0; k < m; k++) {
                    double uki = edge_matrix_get(u, k, i);
                    double ukj = edge_matrix_get(u, k, j);
                    edge_matrix_set(u, k, i, c * uki - s_rot * ukj);
                    edge_matrix_set(u, k, j, s_rot * uki + c * ukj);
                }
                for (uint32_t k = 0; k < n; k++) {
                    double vki = edge_matrix_get(v, k, i);
                    double vkj = edge_matrix_get(v, k, j);
                    edge_matrix_set(v, k, i, c * vki - s_rot * vkj);
                    edge_matrix_set(v, k, j, s_rot * vki + c * vkj);
                }
            }
        }
    }

    edge_matrix_identity(s);
    for (uint32_t i = 0; i < n; i++) {
        double norm = 0;
        for (uint32_t k = 0; k < m; k++) norm += pow(edge_matrix_get(u, k, i), 2);
        norm = sqrt(norm);
        edge_matrix_set(s, i, i, norm);
        if (norm > 1e-12) {
            for (uint32_t k = 0; k < m; k++) edge_matrix_set(u, k, i, edge_matrix_get(u, k, i) / norm);
        }
    }
    return 0;
}

int edge_matrix_scale(edge_matrix_t *m, double scale) {
    if (!_matrix_ok(m)) return -1;
    for (uint32_t i = 0; i < (size_t)m->rows * m->cols; i++) {
        m->data[i] *= scale;
    }
    return 0;
}

int edge_matrix_cholesky(const edge_matrix_t *a, edge_matrix_t *l) {
    if (!_matrix_ok(a) || !_matrix_ok(l) || a->rows != a->cols || l->rows != a->rows ||
        l->cols != a->cols)
        return -1;
    uint32_t n = a->rows;
    memset(l->data, 0, (size_t)l->rows * l->cols * sizeof(double));
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t j = 0; j <= i; j++) {
            double sum = 0.0;
            if (j == i) {
                for (uint32_t k = 0; k < j; k++) {
                    double val = edge_matrix_get(l, j, k);
                    sum += val * val;
                }
                double diff = edge_matrix_get(a, j, j) - sum;
                if (diff <= 0.0) return -1;
                edge_matrix_set(l, j, j, sqrt(diff));
            } else {
                for (uint32_t k = 0; k < j; k++) {
                    sum += edge_matrix_get(l, i, k) * edge_matrix_get(l, j, k);
                }
                double l_jj = edge_matrix_get(l, j, j);
                if (fabs(l_jj) < 1e-15) return -1;
                edge_matrix_set(l, i, j, (edge_matrix_get(a, i, j) - sum) / l_jj);
            }
        }
    }
    return 0;
}

