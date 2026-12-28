# catalog

Stage 3 产物：中文协议语义字典、工业网关装配层与种子目录。
纯数据 + 校验/生成脚本，不改 CMake、不进固件构建。
全部校验已接入 CI（run_guard_selftest live 段 + ci.yml 架构门禁步）。

- semantic-dict/ — 中文协议语义字典 v1（698.45 / 645 / DLMS 首批
  仓内交叉核验已核条目共 548；DLMS 未核矩阵 8621 按需生成，不入库）
- importers/ — 存量目录导入适配器（OpenWrt 设备表 / HA 集成 /
  Zigbee2MQTT converter / evcc 模板 -> 统一条目 JSON，带
  source/license/来源 URL 标注；样本为手工构造真实结构样本）
- assembly/ — 工业网关装配清单、许可证台账、一键装配校验
- seeds/ — 15 项种子目录（.eapp/Profile/驱动种子），状态分级由
  check_catalog.py 硬规则强制（runnable 须 manifest + 真构建/运行）
- GOVERNANCE.md — Catalog 准入与认证流程（双轨/佣金草案，未对外发布）
- check_catalog.py — 种子目录校验器（--selftest 为负例自检）
- soc/ — SoC 预认证清单（参考设计/tier 分级/认证检查项/证据模板，
  check_soc.py 硬校验「无证据不标 supported/community」；当前全 wip）

免费工具在 tools/free/（字典检索 CLI + Profile 结构校验），
自检同接入 CI。
