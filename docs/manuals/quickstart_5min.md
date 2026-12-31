# EdgeOS 5分钟极简上手指南（5-Minute Quickstart）

> 目标：5 分钟内用 `tools/scaffold.py` 创建一个可构建的产品骨架（`microgrid_box`），并跑通校验与单测。
> 设计依据：ADR-0010（产品自治、无全局契约编译器）；标识分层见 [IDENTIFIER_LAYERS.md](../design/IDENTIFIER_LAYERS.md)。

---

## 第 1 分钟：生成产品骨架

```bash
python3 tools/scaffold.py target microgrid_box --out .
```

生成：

- `products/microgrid_box/product.yaml`（产品聚合根清单）
- `targets/microgrid_box/CMakeLists.txt`、`prj.conf`
- `targets/microgrid_box/app/{main.c,config_load.c,config_load.h}`
- `targets/microgrid_box/mappings/microgrid_box_point_mapping.yaml`
- `targets/microgrid_box/systemd/edge-microgrid_box.service`

---

## 第 2 分钟：配置本产品点表

编辑 `targets/microgrid_box/mappings/microgrid_box_point_mapping.yaml`，声明寄存器/量纲与点位名（协议原生标识只在这里出现）：

```yaml
kind: edge_point_mapping
name: microgrid_box_point_mapping
prefix: microgrid_box
protocol: modbus
schema_version: 1
points:
  - handle: 1001
    name: grid_voltage_a
    value_type: F64
    access: RO
    scale: 0.1
    unit: V
    address: { unit_id: 1, fc: 3, addr: 0, reg_type: U16, count: 1 }
```

---

## 第 3 分钟：校验点表

```bash
.local/linux-x86_64/bin/hx schema validate \
  targets/microgrid_box/mappings/microgrid_box_point_mapping.yaml
```

输出通过即表示点表符合 schema（地址冲突、非法量纲、未知点位名会直接报错）。

---

## 第 4 分钟：编译产品

```bash
cmake -S . -B build-microgrid_box -DEDGEC_PRODUCT=microgrid_box
cmake --build build-microgrid_box --target edge-microgrid_box -j"$(nproc)"
```

---

## 第 5 分钟：运行自检与守卫

```bash
./build-microgrid_box/products/microgrid_box/bin/edge-microgrid_box --help || true
python3 ci/scripts/check_protocol_id_isolation.py --root .
python3 ci/scripts/run_guard_selftest.py
```

更多进阶开发（自定义驱动、边缘算法、App 打包、实时遥测），请参阅 [《EdgeOS 嵌入式二次开发工程师手册》](secondary_developer_guide.md) 与 [标识分层短文档](../design/IDENTIFIER_LAYERS.md)。
