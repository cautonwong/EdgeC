# EdgeC Domain Glossary

本文是领域词汇表，不是现状清单；架构实现以 [ENDSTATE.md](ENDSTATE.md) 与
[docs/architecture/](docs/architecture/README.md) 为准。旧版中已废除的全局契约编译器、
数字 TagID、跨进程影子表与多后端路由器均以“旧稿”标注或已删除（ADR-0010 / ADR-0019）。

## Core Concepts

### EdgeC Runtime
The C11-based edge computing runtime that ingests, processes, and forwards industrial
data. Each product process is assembled from `products/<p>/product.yaml` and
`targets/<p>/`. The repository declares four products (DCU, IEMS, FTU, DTU); DCU and
IEMS are full product runtimes, while FTU/DTU are thin profiles sharing
`domain/dist_terminal`. EdgeC is no longer described as one generic binary loaded by a
Semantic Contract.

### Semantic Contract (historical, 旧稿)
An old configuration concept: a YAML document compiled by a Go-based Contract
Compiler into C mapping tables and Go bindings. `docs/adr/0010-eliminate-global-contracts-and-tagid.md`
superseded the global contract compiler and numeric TagID. Current configuration is:
`products/<p>/product.yaml` (declarative product closure), product mapping/profile YAML
under `targets/<p>/mappings/` (for example `targets/dcu/mappings/dcu_698_registry.yaml`,
`targets/iems/mappings/iems_modbus_mapping.yaml`), and the semantic dictionary under
`catalog/semantic-dict/`. `go/cmd/` contains only `edge-webd`; there is no contract
compiler command in the tree.

### Profile
The current secondary-development term for declarative point/vendor configuration
(product mapping YAML and vendor profiles under `targets/<p>/mappings/`). "Profile" is
not deprecated; "Semantic Contract" is the historical term.

### DataHub
The process-private event bus owned by `components/edge_core` (`components/edge_core/include/datahub.h`).
It owns a sealed memfd ring of POD-only `stream_event_t` slots plus the in-process
subscription engine. Latest values are **not** stored in DataHub: products instantiate
the caller-allocated `point_store` (`components/data_plane/point_store/include/point_store.h`)
and inject its port. DataHub is not a cross-process shared-memory shadow table; Go and
Web access product data through the product's local UDS RPC (`infra/uds_rpc/`), and Go
code must not reference `/dev/shm` (`ci/scripts/check_management_plane.py`).

Ownership: DataHub is a general technical component. Business components reach it
through consumer-defined ports, not by linking implementation internals directly.

### Composite Backend (historical, 旧稿)
The former `datahub_router_t` multi-backend router (已不存在，实现曾为 `datahub_ops_t` behind
`DATAHUB_BACKEND_HYBRID` and fanning out to SHM/DDS/MQTT) has been deleted and no longer
exists. What remains in `components/edge_core/include/datahub_ops.h` is the backend
vtable and enum values (including `DATAHUB_BACKEND_HYBRID` / `DATAHUB_BACKEND_MQTT` for
compatibility). The composition root
(`targets/common/assembly/src/edge_composition_root.c`) injects the compiled DDS
backend when available; a non-SHM backend that is not compiled or unavailable logs a
warning and falls back to SHM. MQTT belongs to northbound transport, not DataHub.

### StreamEngine Pipeline
A directed acyclic graph of processing *Stages* in
`components/data_plane/stream_ring`. Each Stage reads, transforms, and writes data
through the process-internal pipeline; in-process zero-copy batches use `local_batch_t`,
while the cross-process ring carries only POD `stream_event_t`. Pipelines are loaded by
the product's stream pipeline loader, not by a global Semantic Contract.

Not: "Stage chain" (too linear — pipelines are graphs, not chains).

### Stage
A single processing unit in the StreamEngine Pipeline. Categories:
- **DSP Stage**: frequency-domain transforms (FFT, DWT, IIR/FIR filters)
- **Control Stage**: closed-loop controllers (PID, MPC, EKF, LQR)
- **ML Stage**: WASM-based model inference (TinyML)
- **Sink Stage**: persistence (SQLite) or forwarding (MQTT, Sparkplug B)
- **Custom Stage**: user-defined via WASM or QuickJS

### Edge App
A signed package (manifest plus application logic) installed after market on an EdgeC node. Its logic runs outside the product process: WASM apps run in the *app-host*, native/sidecar apps run in processes launched by `edgeos-launcher`. An Edge App is isolated according to its *Execution Profile*, can be installed/uninstalled at runtime, and is distributed through the *Algorithm Marketplace*. It contributes typed *Contributions* (points, settings, pages); it does not run in the product process and does not address points by global numeric TagID.

Not: "WASM App" (not all Edge Apps are WASM; native/sidecar apps are not). Not: "插件" (ambiguous).

---

## Application Platform

### Product Point
A data point defined statically by a product build, identified by the product's native scheme (DL/T 698 OAD, register offset, BMS cell). Product points are listed in a versioned *Product Profile* and are read-only at runtime. They are not the same namespace as App Points.

### App Point
A data point published by an Edge App under the name `app.<app-id>.<point-name>`. The name is the public identity and is owned by the app registry; the registry assigns an internal slot, and the product writes the value into `point_store`. Apps, UI and northbound address it by name, never by the internal slot.

### Product Profile
A versioned, static list of a product's points (name, type, unit, native identifier), published with the product build (for example `targets/dcu/mappings/dcu_product_profile.c`). Apps reference product points through the profile; the profile is read-only at runtime and is not parsed from YAML/JSON on the device.

### Contribution
A typed declaration an Edge App makes to the platform: a set of points, a settings schema, a page layout, or another registered type. Contributions are data, not executable hooks. The platform consumes them by type and does not know application names.

### Execution Profile
The isolation tier an app runs in: `wasm` (shared app-host, instance-level isolation), `sidecar` (one process per app), `native` (ABI 2 sanctioned executable), or `shared` (same process, no fault isolation; documented as not implemented in the product runtime). Declared in the manifest and admitted by host policy; the language name is not the profile.

### Grant
An administrator's approval of a capability request, bound to `app_id`, `app_version`, package digest, capability and scope. A declaration in the manifest is only a request; a Grant is what authorizes a call, and the host re-checks it on every call.

---

## Data Flow Direction

### Southbound
Data flowing **into** EdgeC from field devices: meter readings, sensor ADC values, motor encoder positions. Uses Master-mode protocol drivers to poll or Slave-mode to receive.

### Northbound
Data flowing **out** of EdgeC to upstream systems: MQTT/Sparkplug B, IEC 104 to SCADA, DL/T 698.45 and DL/T 645 slave links, Modbus slave links. Uses Northbound protocol drivers. HL7 FHIR and other medical outputs are non-goals.

### Passthrough
An out-of-band data path that temporarily bypasses the DataHub and StreamEngine, providing raw byte-level access from a remote TCP client to a Southbound serial/RTU device. Intended for field diagnostics via manufacturer proprietary software. The current `components/edge_io/src/passthrough_mgr.c` entry is not wired into product composition roots; see the re-audit finding for its exposed listener.

---

## Device Roles

### Master
The active party in a Southbound protocol session — initiates requests, manages polling schedules, processes responses. Example: a DCU acting as DLT698 Master polling 1000 meters.

### Slave
The passive party in a Southbound protocol session — waits for requests, sends responses on demand. Also the active role in Northbound protocol sessions (the edge node acts as IEC 104 Slave to the SCADA Master).

### Bus
A logical communication channel representing one physical interface (UART, TCP socket, CAN bus). Each Bus may carry one or more protocol sessions and is managed by the *Bus Orchestrator*.

---

## Architecture Vocabulary

### Caller-Allocated Storage (调用方分配)
The caller owns and provides the buffer; the callee only writes into it and never retains ownership or allocates. Used on hot paths and in components where dynamic memory is forbidden.

### Aggregate (聚合)
A cluster of domain objects that must change together to stay consistent. External code never mutates its members directly.

### Aggregate Root (聚合根)
The single entry point and identity of an Aggregate. All state changes go through it, so invariants (online state, interlocks, whitelists) cannot be bypassed. Example: `dcu_node_t` is the DCU aggregate root (`targets/dcu/app/dcu_node.h`).

### Bounded Context (有界上下文)
A boundary inside which one domain model and its terminology stay consistent. The same word may mean different things across contexts; translation happens at the boundary.

### Composition Root (组合根)
The one place where concrete implementations are assembled and injected. Product entry points and assembly (`targets/<product>/app/main.c`, `targets/iems/app/iems_app.c`, `targets/common/assembly/`) are composition roots; domain modules never construct their own dependencies.

### Opaque Pointer (不透明指针)
A public header exposes only `struct X;` and `X *`; the layout lives in the `.c` (or a private header). Callers cannot depend on fields, so the implementation can change without breaking them.

### Consumer-Defined Interface (消费者定接口)
A port declared by the code that consumes it, not by the code that implements it. Implementations adapt to the port; the consumer does not import the implementation. Example: `components/edge_core/include/edge_latest_value_port.h` and `components/edge_io/include/edge_port.h` are port headers owned by their consumer component; `foundation/include/` keeps only system primitives (`edge_allocator_port.h`, `edge_clock_port.h`, `edge_log.h`, `hal_crypto.h`, `edge_thread_port.h`).

---

## Product Lines

Current `products/` declares four products:

- **DCU** — 配网智能融合终端 / 低压能源控制器 (TTU): DL/T 698.45 对象模型与 Class 20 ACL、645/698 采集、四遥、停电与 SOE；详见 [targets/dcu/CONTEXT.md](targets/dcu/CONTEXT.md)。
- **IEMS** — 工商业光储充综合微电网 / 储能能量管理系统 (BESS EMS): PCS/BMS/消防/策略控制与多协议北向；详见 [targets/iems/CONTEXT.md](targets/iems/CONTEXT.md)。
- **FTU** — 馈线终端（共享 `domain/dist_terminal` 的薄剖面；当前非 selftest 路径打印后退出）。
- **DTU** — 站所终端（与 FTU 同二进制，共享 `domain/dist_terminal`）。

Non-goals (see `ENDSTATE.md` §6): SmartBox, medical/rehab (`edge_health`/`rehab_companion`), aerospace/medical test drivers (CCSDS / HL7 FHIR), demo target `nexus_lab`, standalone `edge_mcp_server`. The robotics runtime (Profile B, `domain/robotics_wbc`) is a separate planned track, not a current product line. The former Grid-Core / Aero-Edge / Robot-Ctrl / Med-Ctrl / Vibra-Sense / Radar-Edge / IoT-Hub / Process-Ctrl / VPP-Agent / Edge-Guard / Edge-Sim / Nova HMI / Edge-Ops product-line inventory is retired (旧稿).

---

## Licensing & Tiers

Tier/license support is currently **not implemented as a product capability**:

- `infra/crypto/include/edge_license.h` defines compile-time tier enums (`TIER_BASIC`,
  `TIER_PROFESSIONAL`, `TIER_ENTERPRISE`) selected by `CONFIG_EDGEC_TIER`. There are no
  production callers of `license_engine_check_feature_in`, `license_supports_wasm`, or
  `license_supports_dsp`; only tests call them.
- `infra/crypto/src/license_engine.c` treats an absent/empty `EDGEC_LICENSE_KEY` as the
  explicit unlicensed BASIC tier and returns success. Any non-empty key is rejected with
  `LICENSE_INVALID_SIGNATURE` because signature verification is not wired to `infra/crypto`
  yet.
- `targets/iems/app/assembly.c` prints `FATAL: License verification failed. Boot aborted.`
  and aborts when license initialization fails. Therefore setting any non-empty
  `EDGEC_LICENSE_KEY` currently prevents IEMS from booting; do not treat tiers as
  purchasable/enterprise features until verification and production call sites land.

The Tier names are compile-time scaffolding only; they are not a commitment that Basic /
Professional / Enterprise features are available.

---

## Ecosystem Roles

### Algorithm Marketplace
Planned online store where third-party developers publish WASM-compiled Edge Apps. Not implemented in this repository.

### Edge App Developer
Third-party developer who writes signal-processing or analytics logic in C/Rust, compiles to WASM (or packages a native sidecar), and distributes via the Algorithm Marketplace. Distinction: NOT the same as a "core platform developer" (who works on the C engine itself).

### Profile Author
A system integrator or field engineer who writes YAML point/vendor Profiles and product mappings (`targets/<p>/mappings/`) to configure EdgeC devices for specific sites. They do not write C code. The historical name "Contract Author" referred to the retired Semantic Contract mechanism.

### Fleet Operator
The entity managing a large number of EdgeC nodes, using the product management plane (`edge-webd` / `edge-webd@<product>`) for monitoring and updates. The retired "Edge-Ops cloud console" is not in this repository.
