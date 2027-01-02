# Edge Gateway（通用薄组合根）

`edge-gateway` 是 EdgeC 的通用薄网关产品壳：只装配共享平台组件与通用
infra，不包含行业协议 codec、行业 domain 或硬编码点位表。它提供一个可构建、
可自检、预算受控的组合根骨架，供二次开发按项目接入协议、Device Profile 与
Domain Pack。

## 定位与边界

- 产品登记：`products/edge-gateway/product.yaml`（`runtime_profile: industrial`，
  domains 固定为 `common`、`app_governance`，`web_ui: false`）。
- 装配清单：`products/edge-gateway/profile.yaml`，components/domains/infra 与
  `product.yaml` 一致，`entry_points`/`configs` 指向真实文件。
- 组件闭包只含通用件：`edge_io`、`edge_north`、`calibration`、`point_store`、
  `stream_ring`、`edge_core`、`edge_session`、`edge_app_host`、`edge_bootstrap`。
- 不自带电力/行业协议实现，也不声明任何行业协议符号；网关只做装配骨架。
- 当前仅提供 `--selftest` 自检与无参 idle 状态行，不打开设备、不监听网络。
  无外部配置时 fail-closed（非法环境变量以非零码退出）。

## 与 `targets/edge-gateway` 的关系

- `products/edge-gateway/product.yaml` 是产品登记与构建闭包的唯一事实源；
  根 `CMakeLists.txt` 通过 glob `products/*/product.yaml` 识别合法
  `EDGEC_PRODUCT`，并用 `tools/gen_product_cmake.py` 生成闭包。
- `targets/edge-gateway/` 是该产品的真实组合根：`CMakeLists.txt` 产出
  `build/products/edge-gateway/bin/edge-gateway`，`app/main.c` 只负责
  `setvbuf(stdout, NULL, _IOLBF, 0)`、读取配置并调用
  `gateway_assembly_run()`；`app/config_load.c` 是唯一 `getenv()` 位置；
  `app/assembly.c` 使用 caller-allocated 静态存储初始化 `calibration`，并校验
  `edge_io`（`multibus_bridge_*`）与 `edge_north`（`edge_uns_engine_init`）的
  真实入口符号。
- `prj.conf` 与 `targets/dcu/prj.conf` 保持一致的通用配置。
- 单产品构建还会加入 `targets/edgeos-launcher` 与 `targets/app-host`，用于
  后续 `.eapp` 的 launcher / app-host 契约验证；本骨架本身不启动它们。

## 二次开发方式

1. **Domain Pack `.eapp`**：将打包后的 `.eapp` 加入 `catalog/seeds` 对应的
   应用目录/种子清单，由 `edgeos-launcher` 启动、`app-host` 执行；产品侧
   `edge_app_host` 通过既有 Host ABI 端口接入。
2. **Device Profile 点位映射**：在二次开发 profile 中提供设备点位映射 YAML
   （点表工具沿用 `hx/eureka`，不新增生成器），再按需在
   `targets/edge-gateway/app/assembly.c` 中把点位映射注入通用装配。
3. **协议 codec 组件**：在 `products/edge-gateway/product.yaml` 的
   `components` 闭包中加入目标协议的 codec 组件目录名，在
   `profile.yaml` 中同步同一项，并在组合根里装配；守卫
   `ci/scripts/check_product_symbol_isolation.py` 只允许 `edge-gateway`
   出现自身与通用组件符号，不得拉入 `dcu_698_`、`dcu_node_`、`iems_node_`、
   `iems_app_` 前缀。
4. **Launcher / app-host 契约**：`.eapp` 的 manifest、能力声明与 sandbox 约束
   沿用现有 `edgeos-launcher` / `targets/app-host` 契约；产品是否启用
   `app_platform` 已在 `product.yaml` 中登记为 `true`。

## 构建与自检

```sh
cmake -S . -B /tmp/edgec-build/gateway \
  -DEDGEC_PRODUCT=edge-gateway -DENABLE_WEB_BUILD=OFF
cmake --build /tmp/edgec-build/gateway --target edge-gateway
/tmp/edgec-build/gateway/products/edge-gateway/bin/edge-gateway --selftest
/tmp/edgec-build/gateway/products/edge-gateway/bin/edge-gateway
```

- `--selftest`（或 `EDGEC_GATEWAY_SELFTEST=1`）：校验 `calibration`
  多项式 `y = 2x + 1`（输入 3 得 7）、迟滞告警触发与清除各一次，校验
  `edge_io` 规则路由与 `edge_north` UNS 引擎初始化，成功打印
  `[EDGE-GATEWAY-READY] mode=selftest selftest=1` 与
  `[EDGE-GATEWAY-SELFTEST] ...`，失败返回非零。
- 无参（或 `EDGEC_GATEWAY_SELFTEST=0/false`）：不打开任何设备或监听，仅打印
  `[EDGE-GATEWAY-READY] mode=idle selftest=0`。
- `EDGEC_GATEWAY_SELFTEST` 只接受空/`0`/`false`、`1`/`true` 及 `--selftest`；
  其他值由 `gateway_config_load()` 返回错误，进程以非零码退出（fail-closed）。

## 预算与守卫登记

- `products/edge-gateway/product.yaml`：`main_c_max_lines: 100`、
  `rss_max_mib: 64`、`binary_max_kib: 4096`。
- `ci/scripts/check_composition_root_budget.py`：校验 `main.c` 行数上限，并
  限定 `getenv()` 只存在于 `targets/edge-gateway/app/config_load.c` 的
  `gateway_config_load()` 内。
- `ci/scripts/check_product_budgets.py`：按 `product.yaml` 校验剥离后的
  `edge-gateway` 二进制大小（产物位于 `products/edge-gateway/bin/`）。
- `ci/scripts/check_product_symbol_isolation.py`：已登记 `edge-gateway` 及其
  跨产品禁前缀。
- `ci/scripts/check_binary_hardening.py`：已登记 `edge-gateway` 产物，校验
  PIE / Full RELRO / NX stack / canary。
- `ci/scripts/check_product_build_graph.py`：`targets/edge-gateway/CMakeLists.txt`
  不得引用测试替身或 fake_ports 等禁用目标。
- `ci/scripts/run_guard_selftest.py`：包含针对 `edge-gateway` 跨产品符号隔离的
  正反夹具。
- `tools/gen_product_cmake.py`：产品名正则放宽为 `[a-z][a-z0-9_-]*`，以登记
  `products/edge-gateway/product.yaml` 本身及连字符产品名形态。

## 诚实边界

- 本产品当前只有自检/装配骨架，`edge-gateway` 的不开设备、不开网络监听行为
  是有意设计；自检通过只证明主机构建、状态行、组合根装配与 calibration 样本
  对账成立，**不是真机、现场总线或生产就绪证据**。
- `calibration` 自检使用合成样本；`edge_io`/`edge_north` 仅验证静态入口与
  无 I/O 初始化，未启动真实总线、传输或北向连接。
- `.eapp` 运行与真实设备点位映射需要二次开发补齐 Domain Pack、Device Profile
  与协议 codec，并另行取得协议/硬件级验证证据。
