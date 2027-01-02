/**
 * @file edge_linalg.h
 * @brief 归一化线性代数接口 (支持 GSL/CMSIS-DSP 后端可插拔)
 */

#ifndef EDGE_LINALG_H
#define EDGE_LINALG_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 矩阵对象 (不透明句柄)
 */
typedef struct edge_matrix_s edge_matrix_t;

#define EDGE_MATRIX_STATIC_CAPACITY 64

/**
 * @brief [Issue #412] 紧凑矩阵 placement 存储字节数
 *
 * 64 字节留给后端矩阵头 (builtin 与 GSL 后端都保证
 * offsetof(struct edge_matrix_s, inline_data) <= 64)，其余存放行主序数据。
 * 调用方 storage 必须按 max_align_t 对齐。
 */
#define EDGE_MATRIX_STORAGE_BYTES(capacity_doubles) (64 + (capacity_doubles) * sizeof(double))

/**
 * @brief [Issue #412] 在调用方提供的紧凑存储中就地初始化矩阵 (从不堆分配)
 *
 * NULL storage、rows/cols 为 0、rows*cols > EDGE_MATRIX_STATIC_CAPACITY、
 * storage_size < EDGE_MATRIX_STORAGE_BYTES(rows*cols) 或 storage 未按
 * max_align_t 对齐时返回 NULL，且不写入 storage。
 * 返回的矩阵由 edge_matrix_free 释放必须是无操作。
 */
edge_matrix_t *edge_matrix_init_in(void *storage, size_t storage_size, uint32_t rows,
                                   uint32_t cols);

/**
 * @brief [Issue #364] 矩阵预分配内存结构 (调用方预分配，零堆分配)
 */
typedef struct {
    uint64_t _align;
    uint8_t opaque[sizeof(uint32_t) * 2 + sizeof(double *) + sizeof(uint64_t) + sizeof(double) * EDGE_MATRIX_STATIC_CAPACITY + 64];
} edge_matrix_storage_t;

/**
 * @brief 在调用方预分配内存中就地初始化矩阵 (Zero-Alloc)
 */
edge_matrix_t *edge_matrix_init(edge_matrix_storage_t *storage, uint32_t rows, uint32_t cols);

/**
 * @brief 分配矩阵内存
 */
edge_matrix_t* edge_matrix_alloc(uint32_t rows, uint32_t cols);

/**
 * @brief 释放矩阵
 */
void edge_matrix_free(edge_matrix_t *m);

/**
 * @brief [Issue #364] Caller-Allocated 矩阵求逆: res = inv(m)
 */
int edge_matrix_inv_in(const edge_matrix_t *m, edge_matrix_t *res);

/**
 * @brief [Issue #364] Caller-Allocated 最小二乘求解: Ax = b
 */
int edge_matrix_solve_ls_in(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *x);

/**
 * @brief 设置矩阵元素值
 */
int edge_matrix_set(edge_matrix_t *m, uint32_t r, uint32_t c, double val);

/**
 * @brief 获取矩阵元素值
 */
double edge_matrix_get(const edge_matrix_t *m, uint32_t r, uint32_t c);

/**
 * @brief 获取矩阵行数
 */
uint32_t edge_matrix_rows(const edge_matrix_t *m);

/**
 * @brief 获取矩阵列数
 */
uint32_t edge_matrix_cols(const edge_matrix_t *m);

/**
 * @brief 矩阵加法: res = a + b
 */
int edge_matrix_add(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *res);

/**
 * @brief 矩阵减法: res = a - b
 */
int edge_matrix_sub(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *res);

/**
 * @brief 矩阵乘法: res = a * b
 */
int edge_matrix_mul(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *res);

/**
 * @brief 矩阵与向量乘法 (res 必须是列向量)
 */
int edge_matrix_mul_vec(const edge_matrix_t *a, const edge_matrix_t *v, edge_matrix_t *res);

/**
 * @brief 设为单位阵
 */
int edge_matrix_identity(edge_matrix_t *m);

/**
 * @brief 矩阵复制
 */
int edge_matrix_copy(edge_matrix_t *dst, const edge_matrix_t *src);

/**
 * @brief 矩阵求逆: res = inv(m)
 */
int edge_matrix_inv(const edge_matrix_t *m, edge_matrix_t *res);

/**
 * @brief Cholesky 分解: A = L * L^T (A 必须是正定矩阵)
 */
int edge_matrix_cholesky(const edge_matrix_t *a, edge_matrix_t *l);

/**
 * @brief QR 分解: A = Q * R
 */
int edge_matrix_qr(const edge_matrix_t *a, edge_matrix_t *q, edge_matrix_t *r);

/**
 * @brief 奇异值分解 (SVD): A = U * S * V^T
 */
int edge_matrix_svd(const edge_matrix_t *a, edge_matrix_t *u, edge_matrix_t *s, edge_matrix_t *v);

/**
 * @brief 最小二乘法求解: Ax = b
 */
int edge_matrix_solve_ls(const edge_matrix_t *a, const edge_matrix_t *b, edge_matrix_t *x);

/**
 * @brief 矩阵转置: res = m^T
 */
int edge_matrix_transpose(const edge_matrix_t *m, edge_matrix_t *res);

/**
 * @brief 计算矩阵行列式
 */
double edge_matrix_det(const edge_matrix_t *m);

/**
 * @brief 计算向量/矩阵范数 (kind: 1:L1, 2:L2, 0:Frobenius)
 */
double edge_matrix_norm(const edge_matrix_t *m, int kind);

/**
 * @brief 向量点积 (a, b 必须是长度相同的向量)
 */
double edge_matrix_dot(const edge_matrix_t *a, const edge_matrix_t *b);

/**
 * @brief 计算特征值 (res_re, res_im 必须有 rows 个空间)
 */
int edge_matrix_eigenvalues(const edge_matrix_t *m, double *res_re, double *res_im);

/**
 * @brief 向量缩放: m = m * scale
 */
int edge_matrix_scale(edge_matrix_t *m, double scale);

/* --- 6. 四元数与姿态 (Quaternion Math) --- */

/**
 * @brief 四元数乘法: res = q1 * q2 (q1, q2 必须是 4x1 矩阵，格式 [w, x, y, z])
 */
int edge_matrix_quat_mul(const edge_matrix_t *q1, const edge_matrix_t *q2, edge_matrix_t *res);

/**
 * @brief 四元数归一化: 确保 q 的模长为 1
 */
int edge_matrix_quat_normalize(edge_matrix_t *q);

/**
 * @brief 四元数转旋转矩阵: q (4x1) -> rot (3x3)
 */
int edge_matrix_quat_to_rot(const edge_matrix_t *q, edge_matrix_t *rot);

#ifdef __cplusplus
}
#endif

#endif // EDGE_LINALG_H
