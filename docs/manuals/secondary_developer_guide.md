# EdgeOS 嵌入式二次开发工程师手册

> 版本：v3.0（ADR-0010 产品自治 / 标识分层版）
> 适用对象：基于 EdgeOS / EdgeC 做工业产品定制、协议驱动与边缘应用接入的工程师。
> 分层速查：[标识分层短文档](../design/IDENTIFIER_LAYERS.md) · 现有扩展规范：[SECONDARY-DEV.md](../architecture/SECONDARY-DEV.md)

---

## 1. 架构与不可变边界

EdgeOS 采用分层与依赖倒置：**外层依赖内层**，产品在本产品目录内组合所需能力，公共层不反向认识产品。

- `foundation/`：零 OS 依赖的纯 C 库（编解码、CRC、环形缓冲基础类型、时钟/线程端口）。
- `domain/`：纯业务不变量与状态机，不依赖框架、数据库、UI。
- `components/`：可复用运行时组件，只通过消费者定义的端口交互。
- `infra/`：外部系统适配器（SQLite、libuv、DDS、MQTT 等）与总线/存储实现。
- `targets/<product>/`：产品聚合根与组合根（装配、映射、策略）；**产品自治**。
- `sdk/`：二次开发公共头文件与 App Host 契约。

必须遵守（ADR-0010 / AGENTS.md）：

1. **禁止全局契约体系**：不再有中心化点表编译器、全局 `contracts.h` 或跨产品连续数字标签池。点位映射、量纲与协议地址归各产品聚合根与防腐适配层（ACL）。
2. **标识分层**：协议原生标识（OAD/DI/寄存器/IOA）只在产品映射目录；产品点位标识是产品本地枚举；`point_store` / DataHub 只使用进程内稠密句柄；北向只输出名称/JSON。详见 [IDENTIFIER_LAYERS.md](../design/IDENTIFIER_LAYERS.md)。
3. **依赖倒置与端口**：跨层通过调用方定义的端口（函数指针表或 `*_port_t`）交互；驱动只认协议原生标识，不认识产品点名。
4. **DataHub 是出站通道**：DataHub / `point_store` 负责进程内事件环与最新值，不再充当全局测点字典（ADR-0019）。
5. **受保护文件**：`components/edge_core/` 与受保护 `foundation/include/` 头只读；需要改动时按流程登记 `contracts/schema/core_readonly_whitelist.txt`。

---

## 2. 工具链与常用命令

- 构建：CMake（推荐 Ninja） + GCC/Clang；依赖版本与安装由仓库脚本提供。
- 脚手架：`python3 tools/scaffold.py`（或 `python3 tools/nd.py`）。
- 点表校验/生成：`.local/linux-x86_64/bin/hx schema validate <yaml>`、`hx schema gen <yaml> -o <dir>`、`hx schema verify --strict-stale`。
- 测试：`ctest --output-on-failure -R '<pattern>'`；守卫：`python3 ci/scripts/run_guard_selftest.py`。

`edge-cli` 仅保留历史脚手架/诊断辅助；新工程请用 `tools/scaffold.py` 与 `hx` 流程，不要生成全局契约文件或全局契约编译器产物。

---

## 3. 新建产品（target）

1. 生成骨架：
   ```bash
   python3 tools/scaffold.py target my_gateway --out .
   ```
   生成 `products/my_gateway/product.yaml`、`targets/my_gateway/{CMakeLists.txt,prj.conf,app/,mappings/,systemd/}`；`main.c` 保持行缓冲 stdout，环境读取只放在 `config_load.c`。
2. 在 `products/my_gateway/product.yaml` 声明本产品需要的 domains/components/infra/features 与预算。
3. 在 `targets/my_gateway/mappings/` 维护本产品的协议点表（`edge_point_mapping` YAML）与 `hx` 生成头；协议 ID 只允许出现在产品目录。
4. 在 `targets/my_gateway/app/` 写薄装配代码：创建 `point_store`、驱动管理器、总线/仲裁器、REST/UDS 端口，注入各端口实现。
5. 单产品配置与编译：
   ```bash
   cmake -S . -B build-my_gateway -DEDGEC_PRODUCT=my_gateway
   cmake --build build-my_gateway --target edge-my_gateway
   ```
6. 新增验收任务到 `acceptance/my_gateway/`，并在 `tests/` 增加产品单元测试。

---

## 4. 产品点位与映射

每个产品自己维护点位模型和映射，不在中心 YAML 里声明：

- **产品点位枚举/元数据**：放在产品适配层（参考 `targets/iems/app/iems_point_model.c`、`targets/dcu/mappings/dcu_698_registry.yaml`），只在本产品内使用。
- **协议映射**：声明式 YAML（`kind: edge_point_mapping`）放 `targets/<product>/mappings/`，由 `hx` 校验并生成只读表；生成物不得手改。
- **量纲/缩放**：随映射表或产品适配层一处定义；读路径与写路径互逆；不要在驱动与产品两处重复标定。
- **产品 ACL**：`targets/<product>/app/<product>_driver_adapter.c` 负责 层 1 ↔ 层 2 的翻译；驱动只收协议原生标识。
- **北向名称**：从产品点位/对象表派生，保持与主站协议（698/645/IEC104/MQTT）的字段语义一致。

自检：
```bash
.local/linux-x86_64/bin/hx schema validate targets/my_gateway/mappings/my_gateway_point_mapping.yaml
python3 ci/scripts/check_protocol_id_isolation.py --root .
python3 ci/scripts/check_iems_point_mapping.py --root .   # IEMS 示例守卫
```

---

## 5. 自定义南向驱动 / 设备接入

1. **新增协议**：先写纯编解码器（零 OS、零堆分配、零产品点位 ID），再实现 `edge_driver_t` 驱动虚表并注册到产品组合根。
   ```bash
   python3 tools/scaffold.py protocol my_proto --out .
   ```
   编解码器配套模糊/边界测试；协议原生 ID 由调用方传入，驱动不查表。
2. **已有协议 + 新设备点表**：只新增 `targets/<product>/mappings/` 下的一份 YAML，经 `hx` 校验/生成；不写新的 C 调度器。
   ```bash
   python3 tools/scaffold.py device-map acme_inverter --out .
   .local/linux-x86_64/bin/hx schema validate targets/acme_inverter/mappings/acme_inverter_point_mapping.yaml
   ```
3. **驱动接入**：产品组合根通过 `edge_driver_registry_port_t` / `driver_manager_register_table` 注入静态注册表；不要在核心层写产品分支。
4. **列表与协议族**：Modbus RTU/TCP 等同一协议族共用一份点表和量纲口径，不按传输介质复制映射；帧层差异由传输适配器处理。

---

## 6. 边缘算法与策略接入

- 高频/可热更新算法优先走 `.eapp`（WASM/原生）App Host，不重编固件：
  ```bash
  python3 tools/scaffold.py eapp my_algo --out .
  tools/edgeos-pack ...
  ```
  应用清单声明所需点位（`product.<p>.<name>` 或 `app.<owner>.<name>`）与最小权限；Host 通过 `point_store` / ACL 提供读写。
- 微秒级硬实时或安全联锁算法放 `domain/<d>/`（纯 C11、零 OS/IO、零可写全局状态），由产品组合根以强类型回调接入。
- 策略参数与限值走产品配置/参数端口，不在算法内部硬编码客户差异。

---

## 7. 验证与门禁

提交前至少运行：

```bash
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure -R '<affected>'
python3 ci/scripts/run_guard_selftest.py
python3 ci/scripts/check_protocol_id_isolation.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

完成定义：静态分析、测试与运行时验证证据三者齐全；守卫不得弱化。文档与代码不一致按 finding 处理。

---

## 8. 相关文档

- [标识分层](IDENTIFIER_LAYERS.md)（本手册配套短文档）
- [去全局契约与数字标签架构](../design/no-tagid-no-contract-architecture.md)
- [ADR-0010 废除全局契约编译器与数字标签](../adr/0010-eliminate-global-contracts-and-tagid.md)
- [ADR-0019 DataHub 归 infra](../adr/0019-datahub-ownership.md)
- [单根二次开发规范](../architecture/SECONDARY-DEV.md)
- [实时运行动态方案](../plans/2026-11-21-webui-live-dynamics-plan.md)
