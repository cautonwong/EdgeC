# TAIQU-001 验证记录

规格：`docs/evidence/TAIQU-001/spec.md`。基线 `origin/main` 2969c0d7，
分支 `stage9/taiqu-algo`。

## 独立预期推导（不从实现反推）

- 不平衡手算：120/100/80 A，avg=100，max dev=20，ε=200‰；
  中性线 sqrt(120²+100²+80²−120·100−100·80−80·120)=sqrt(1200) A≈34641 mA。
- unbalanced 场景相缩放 1.45/1.00/0.70：avg=1.05，max dev=0.40，
  ε=0.40/1.05=381‰；建议转移 (145−70)/2=37.5 A。
- loss_theft 注入：供电=分户和/0.89，线损率=110‰，技术线损 30‰，
  残差=80‰。clean/unbalanced 供电=分户和/0.97，线损率=30‰，残差≈0。

## 实测（本地，2026-12-30）

合成回归 `tools/regression.py`（672 点 × 60 户，种子 20261230）：

```text
clean:       overall=ok    unbalance=4permille   loss_rate=30permille  residual=0permille  flagged=0
unbalanced:  overall=alarm unbalance=381permille loss_rate=30permille  residual=0permille  flagged=0
loss_theft:  overall=alarm unbalance=61permille  loss_rate=110permille residual=80permille flagged=6
6/6 injected anomaly meters flagged with expected bits
(1007 DROP, 1012 ZERO, 1020 STUCK, 1033 SPIKE, 1041 NIGHT, 1048 REVERSE)
```

- C 单测 `tests/test_taiqu_algo.c` 6/6 通过（手算向量、clean 窗、
  不平衡+低负荷屏蔽+配置改阈值翻转判定、线损残差+覆盖率不足、
  六类异常标志+Top-K 截断、非法输入拒绝）；ASAN/UBSAN 构建下单测与
  合成回归均绿。
- CMake 全量配置后构建 `taiqu-algo`/`test_taiqu_algo` 成功，
  `ctest -R '^test_taiqu_algo$'` 通过；`targets/`、`components/`
  构建文件中无 `taiqu_algo`/`libtaiqu` 链接引用
  （不进 iems/DCU 主二进制）。
- `gcc -fanalyzer` 对包内两个 C 文件无报告。
- 守卫：check_test_registration、check_ci_gate_parity（39 arch gates，
  本包只改 check_eapp_ci.py 内部，CI 与 run_arch_gates.sh 调用行不变）、
  check_doc_references、check_single_responsibility、check_stack_usage、
  check_no_dynamic_memory、check_component_boundary、
  check_plane_isolation、check_public_structs、
  check_caller_allocated_storage、check_alloc_null、
  check_strncpy_bounds 均绿；`check_eapp_ci.py --selftest` 含篡改
  taiqu 基线必须变红的负例，已绿。

## 未验证 / 边界

- 未跑全量 ctest 与 ci:full 矩阵（本地只跑 focused + 守卫子集），
  以 PR 的 ci:full 为准。
- 合成数据只证明已知注入检出与定点口径；真实台区精度、阈值与
  技术线损参数校准未做（部署期工作，见 spec 非目标）。
- 宿主 ABI 集成（point 订阅/publish）未做，manifest 仅声明点位。
