# catalog

Stage 3 产物：中文协议语义字典、工业网关装配层与种子目录。
纯数据 + 校验/生成脚本，不改 CMake、不进固件构建。
全部校验已接入 CI（run_guard_selftest live 段 + ci.yml 架构门禁步）。

- semantic-dict/ — 中文协议语义字典 v1（698.45 / 645 已核条目；
  DLMS 未核矩阵按需生成，不入库）
- assembly/ — 工业网关装配清单、许可证台账、一键装配校验
- seeds/ — 15 项种子目录（.eapp/Profile/驱动种子），状态分级由
  check_catalog.py 硬规则强制（runnable 须 manifest + 真构建/运行）
- check_catalog.py — 种子目录校验器（--selftest 为负例自检）
- soc/ — SoC 预认证清单（参考设计/tier 分级/认证检查项/证据模板，
  check_soc.py 硬校验「无证据不标 supported/community」；当前全 wip）

免费工具在 tools/free/（字典检索 CLI + Profile 结构校验），
自检同接入 CI。
