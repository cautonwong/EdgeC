# DCU 发布检查单

> 首个产品线 DCU（只推 EdgeC，modular-001 冻结）。每项发布时逐项勾选并附
> 证据链接；未验项如实标注，不得以"应该没问题"代替证据。

## 代码与构建

- [ ] 发布 commit 钉死（完整 40 位 hash）；外部 module-registry 的
      `cbb-edge-dcu` 条目同步更新该 commit（外部账本：本仓没有 module-registry
      账本/联合 BOM 文件，CI 没有 `hx cbb resolve` 步骤，本仓无法核验该条目；
      发布前需在外部 registry 更新并提供证据）
- [ ] Clean Release build 零新增告警（`check_build_warnings.py`）
- [ ] 全量 CTest 绿（排除项注明原因）；DCU focused 测试全绿
- [ ] 守卫绿：`check_dcu_698_registry.py`、`check_dcu_698_catalog.py`、
      `check_dcu_product_line.py --selftest`、`run_guard_selftest.py`
- [ ] 点表只改 `dcu_698_registry.yaml` 并经 hx/eureka 重新生成，无手改生成物

## 协议与覆盖

- [ ] 514/150 覆盖账与 `DCU_698_COVERAGE_AUDIT.md` 一致（守卫自动校验）
- [ ] 验收向量集 `acceptance/dcu/vectors/dcu_acceptance_vectors.yaml`
      全部符号存在且对应测试通过
- [ ] HW_GATED 7 项（控制/保电/ESAM）边界声明随发布说明发出，
      不宣称未接线能力
- [ ] 真机主站互操作 / 送检：☐ 已验（附报告） ☐ 未验（如实声明）

## 装配与交付

- [ ] `products/dcu/profile.yaml` 装配清单一键校验绿
- [ ] 预算：RSS/二进制体积在 `product.yaml` budgets 内
- [ ] SBOM 生成（SPDX + CycloneDX），license Apache-2.0，NOTICE 同步
- [ ] 升级/回滚路径演练记录（☐ 已演练 ☐ 未演练，如实声明）

## 发布后

- [ ] module-registry BOM 更新（外部账本；本仓 CI 未验证 `hx cbb resolve`；candidate → released 仅在发布级验证后）
- [ ] 已知问题清单随发布说明发出
