# Stage 0 / #652: launcher 降权 —— 非 root launcher + 极小 root helper

状态：**已实施**。`edgeos-launcher.service` 以 `User=edge-launcher` 运行，
唯一持权二进制是 `edgeos-launcher-helper`（`User=root`）。本文记录终态架构、
helper 边界、逐项验收状态与证据，以及残留风险（grant 设备审计）。

## 现状（实施后）

- `deploy/systemd/edgeos-launcher.service`：`User=edge-launcher`、
  `Group=edge-launcher`、`SupplementaryGroups=edgec`、`CapabilityBoundingSet=`
  （空）、`NoNewPrivileges=yes`、`ProtectSystem=strict`、`ProtectHome=yes`、
  `PrivateTmp=yes`、`Delegate=yes`、`ReadOnlyPaths=/var/edgeos/apps`。
  启动参数带 `--helper-socket /run/edgeos-helper/helper.sock`、
  `--data-root /var/edgeos/data/apps`、`--forbid-root`，`After=`/
  `Wants=edgeos-launcher-helper.service`。
- `deploy/systemd/edgeos-launcher-helper.service`：`User=root`、
  `Group=edge-launcher`、`RuntimeDirectory=edgeos-helper`（0750）、
  `CapabilityBoundingSet=CAP_SETUID CAP_SETGID CAP_SYS_ADMIN CAP_CHOWN
  CAP_DAC_OVERRIDE CAP_KILL`、`ReadWritePaths=/var/edgeos/apps
  /var/edgeos/data/apps`，固定 `--socket/--apps-root/--data-root/--cgroup-root
  /--require-root`，不带 loopback 或 sidecar-experimental。
- `edgeos-launcher`（`targets/edgeos-launcher/main.c`）只链接
  `config_load.c`、`wire.c`、`eapp_verify.c`、`cgroup_delegate.c`、
  `helper_client.c`、`helper_request.c`：UDS 管理面、SO_PEERCRED 白名单、
  Ed25519 验签与清单解析、策略与配额记账、监督状态机。`sandbox.c` 与
  `egress_broker.c` 已从 launcher 目标移除，launcher 不含
  setuid/setgid/mount/chown-to-other 代码。
- `edgeos-launcher-helper`（`targets/edgeos-launcher/helper_main.c`）只链接
  `helper_payload.c`、`sandbox.c`、`egress_broker.c`、`helper_request.c`、
  `cgroup_delegate.c`、`edge_launcher_spec.c` 与 OpenSSL SHA-256：不解析
  JSON、不验 Ed25519、不读 peers/pubkey，无任意路径或命令执行面。
  信任边界校准：**Ed25519 签名信任根在非特权 launcher**（`eapp_verify.c`
  验签并解析清单，script profile 的 UTF-8/大小/哈希校验同样在 launcher）；
  helper 只复验传递 payload 的 SHA-256 与 memfd 封条（`F_SEAL_FULL`），
  并负责权限/隔离/UID 池/egress 白名单/data_root 与 cgroup 约束。helper
  不信任调用方给出的路径、cgroup 或 data_dir：这些都在 helper 内从
  `app_id` 或启动参数重新派生/校验。
- `packaging/sysusers/edgec.conf` 新增 `u edge-launcher` 与
  `m edge-launcher edgec`；`packaging/tmpfiles/edgec.conf` 新增
  `/var/edgeos/data` 与 `/var/edgeos/data/apps`（0775 root:edgec，与 apps
  目录口径一致）。
- `cmake/EdgePackaging.cmake` 安装 helper unit；
  `targets/edgeos-launcher/CMakeLists.txt` 将两个二进制安装到
  `libexec/edgeos`（无 suid）。

## Helper 边界与协议

- **连接与鉴权**：`SOCK_SEQPACKET` UDS。helper 只接受一个授权 uid：
  `--allowed-uid` 显式给出，或 `getpwnam("edge-launcher")`；两者都无则
  fail-closed 拒绝启动。`--require-root` 时 `euid != 0` 拒绝启动。
  SO_PEERCRED uid 不符的连接在 accept 后被直接关闭。
- **固定请求**（`targets/edgeos-launcher/helper_request.h`）：
  `magic/version/op/flags/request_id/target_kind/payload_len/uid/gid/
  argv_count/env_count/egress_count/fd_count/exclude_fd/app_id/data_dir/
  sha256/spec`
  加有界尾部（argv/env/egress 字符串，逐项格式校验、计数与长度硬上限、
  总长 ≤ 64 KiB）。Ops 仅 `PING`、`PREPARE_DATA_DIR`、`QUERY_USAGE`、
  `SPAWN`、`TERMINATE`、`KILL`；未知 op/flag/version/magic、截断或超长
  帧一律拒绝并关闭该连接，helper 本体存活。
- **能力绑定**：每 app 一条 helper 连接；`SPAWN` 每连接至多一次，之后连接
  绑定该 app 槽位（上限 32）。`TERMINATE/KILL/QUERY_USAGE` 不接受调用方
  指定 pid；连接断开即 fail-closed 终止该 app。app 被回收后 helper 主动在
  绑定连接上推送 `EXIT{exit_status,term_signal}` 事件；launcher
  `helper_client.c` 在同步请求-响应期间先收到 `EXIT` 时会暂存，不丢弃。
- **SPAWN 输入**：完整 `launch_spec_t` 经 `edge_launcher_validate_spec`
  复验；`target_kind` 四选一：
  - `APP_HOST`：helper 自己在 `--apps-root` 下解析 `<app_id>/app-host`，
    要求 root 属主、无 suid、`realpath` 不逃逸，不接受调用方路径/fd。
  - `APP_HOST_SCRIPT`：app-host 目标加 sealed script memfd；script memfd 作为
    最后一个继承 fd 传入，`exclude_fd` 指定其子进程 fd（从
    `EDGEC_DEVICE_FDS` 排除，避免伪装成设备 fd），helper 校验其
    `F_SEAL_FULL` 封条与 `sha256[32]`（signature 与 script 格式校验在
    launcher）。`--script-fd`/`--script-grants`/`--heap-kb`/`--timeout-ms`
    argv 由 launcher 按签名清单生成，经 helper 原样传给 app-host。
  - `NATIVE_MEMFD`：SCM_RIGHTS 传 sealed memfd + `sha256[32]`；helper 校验
    seals 全集（`F_SEAL_SEAL|SHRINK|GROW|WRITE`）、ELF 头与 SHA-256。
  - `SIDECAR_PAYLOAD`：sealed memfd + `sha256`，仅 helper 带
    `--allow-sidecar-experimental` 时接受；helper 在 apps root 内用
    `O_EXCL|O_NOFOLLOW` 临时文件物化 root-owned `app.payload`、复验哈希与
    `proc/self/fd` 重开属性后 `fexecve`。
- **继承 fd 类型校验**：数量等于 `spec.fd_count`（有界 ≤16），另加
  `target_kind` 需要的 1 个 target fd。helper 逐 fd 校验：socket、字符
  设备、pipe、memfd（`/proc/self/fd` 指向 `/memfd:`）与匿名 inode
  （eventfd，point-shm wake 需要）允许；普通磁盘文件与目录拒绝。
- **data_dir**：必须为空，或恰为某个 helper `--data-root`（可重复，默认
  `/var/edgeos/data/apps`）下的 `<root>/<app_id>`——helper 对
  `PREPARE_DATA_DIR`、`QUERY_USAGE`、`SPAWN` 全部路径强制 leaf 与
  `req->app_id` `strcmp` 相等，跨应用 data_dir 劫持直接拒绝；helper 以
  `open(... O_DIRECTORY|O_NOFOLLOW)` + `openat(..., O_DIRECTORY|O_NOFOLLOW)`
  锚定，拒绝符号链接逃逸。`PREPARE_DATA_DIR` 做 `fchmod 0700` +
  `fchown(uid,gid)` 并复验属主/组/模式；`QUERY_USAGE` 做有界深度（≤16）
  用量遍历，符号链接、readdir/fstatat/openat 错误一律失败（沿用原
  `dir_usage` 语义）。launcher 启动参数 `--data-root` 仅用于预校验与转发
  自动拉起的 helper。
- **egress**：SPAWN 尾部携带 manifest egress host 有界列表（≤32）；helper
  逐项格式复验且必须为 helper 自己 `--allow-egress` 运营商白名单子集；
  broker/listener/app 子进程全部由 helper fork 并降到 app uid
  （`egress_broker.c` / `sandbox.c` 语义未改）。`--allow-egress-loopback`
  是 helper 启动参数，不来自请求。
- **cgroup**：`--cgroup-root` 是 helper 启动参数（生产指向 launcher 的
  Delegate 子树）。请求中的 `spec.cgroup_path` 只允许为空或严格等于
  helper 由 `req->app_id` 派生的 `edgeos/<app_id>`；其他值（如
  `edgeos/victim`、`daemon`）在请求校验与 spawn 前双层拒绝，槽位与
  `cgroup.kill` 始终使用派生 leaf。`KILL` 以
  `O_WRONLY|O_CLOEXEC|O_NOFOLLOW` 打开 `cgroup.kill`，做 `cgroup.kill` +
  SIGKILL 进程组 + 回收；`TERMINATE` 做 SIGTERM 进程组 + 停
  broker/listener；helper 对断开连接/超时同样 fail-closed 执行
  TERMINATE→KILL 宽限。
- **并发槽位**：同一 `app_id` 已有活跃且未请求终止的槽位时，后续 `SPAWN`
  直接拒绝（不能同时跑两个同 id 实例）；若旧槽位已自然退出（尚未回收）或
  已处于 `TERMINATE` 宽限期，则先回收/强杀旧槽位再启动新实例，保证升级
  stop→start 与崩溃重启复用同一 `app_id` 不被旧槽位误拒。launcher 事件
  循环先处理既有 slot 的断开/退出事件，再 accept 新请求，确保旧控制连接
  关闭先于同 `app_id` 新 `SPAWN` 送达 helper；连接绑定与断开 fail-closed
  终止语义不变。
- **launcher 侧**：`helper_client.{c,h}` 负责连接/PREPARE/QUERY/SPAWN/
  TERMINATE/KILL/读 EXIT 事件；slot 持 `helper_fd` 并纳入 poll；配额周期
  检查经 `QUERY_USAGE`；退出通知/peer SIGCHLD 语义不变。
  `--helper-socket` 给定时只连外部 helper，启动时 PING（重试 ≤5s）失败即
  退出 2，绝不自动回退；未给定时为开发/测试模式，自动拉起同目录 sibling
  `edgeos-launcher-helper`（`--helper-bin` 可覆盖，socket =
  `<launcher socket>.helper`，转发 apps/data/cgroup root、egress、
  loopback、sidecar、`--allowed-uid=geteuid()`），launcher 退出时终止
  helper 子进程。launcher socket 属主：组存在时 root 用
  `0:edge-launcher`、非 root 用 `geteuid():edge-launcher` 并 `0660`，失败
  fail-closed；组不存在的测试环境保持 0600。

## 验收清单（#652）

- [x] `edgeos-launcher.service` 以非 root 用户运行，
      `ci/scripts/check_systemd_units.py` 强制 launcher `User=edge-launcher`/
      `--helper-socket`/`--forbid-root`/空 `CapabilityBoundingSet`/无 apps
      写路径，helper 强制 root/`--require-root`/精确 capability 集/
      无 loopback/sidecar；`--selftest` 覆盖 launcher 改 root、去
      `--helper-socket`、加 capability、写 apps 路径、helper 改非 root/
      去 `--require-root`/加 capability 等变异夹具。
- [ ] 多 app 不同 uid/gid 隔离不回退、payload 防篡改锚点不弱于现状、
      mount/seccomp/egress/cgroup 行为与现状一致：由
      `tests/test_edge_launcher.c`（含 `--data-root` harness 与新增
      `test_unprivileged_launcher_via_root_helper`：root 独立 helper +
      nobody 身份 launcher + `--helper-socket` + `--forbid-root`，断言
      launcher euid!=0、app uid 在 20000-29999、EXIT 通知与 terminate
      生效）、`tests/test_launcher_helper_protocol.c`（原始 socket 负向与
      helper 存活）、`tests/test_launcher_helper_request.c`（协议字段/
      边界/路径/egress/argv/env 负向）覆盖；特权 E2E
      `app_platform_e2e` 仍需在具备 cgroup Delegate 的主机上复核。
- [ ] cgroup 限额与 `cgroup.kill` 在非 root 下经 Delegate 子树生效的运行时
      证据：launcher 以非 root 调用 `cgroup_delegate.c` 共享代码，helper
      以 root 在 `--cgroup-root` 内写限额与 `cgroup.kill`；本机单测覆盖
      委托顺序（`test_launcher_cgroup_delegate`）与 harness cgroup 文件
      断言（`test_sandbox_runtime_flags`），真实 systemd Delegate 运行时
      证据需在目标主机补跑。
- [ ] grant 设备 fd 逐设备权限审计完成（见下方残留）。
- [x] helper 接口有负向测试（`test_launcher_helper_request.c`、
      `test_launcher_helper_protocol.c`），请求字段白名单、路径规范化、
      fd 类型校验与路径逃逸由 helper 内复验 + 单测覆盖。

## 残留项：grant 设备 fd 审计

| 项 | 当前实现 / 责任划分 | 待办 |
| --- | --- | --- |
| fd 来源 | 产品按 manifest grant 打开设备/pipe/memfd 后经
  SCM_RIGHTS 交给 launcher，再转发 helper | 产品侧 grant 审批与设备节点映射审计表 |
| 类型校验 | helper 在 SPAWN 时逐 fd `fstat` + `/proc/self/fd` 校验：仅
  socket/字符设备/pipe/memfd/匿名 inode（eventfd）允许；普通磁盘文件与
  目录拒绝（负向测试：普通文件冒充 fd） | 按设备族补具体 major/minor 白名单
  与负向夹具 |
| 权限来源 | 设备节点打开发生在产品侧（非 root 产品需 udev 规则/设备组）；
  helper/launcher 不额外授予设备访问 | 逐设备核对 udev 规则与 `edge-iems`/
  `edge-dcu` 组权限，形成可复核清单 |

剩余风险：`CAP_SYS_ADMIN` 仍集中在 helper（mount namespace/bind mount 必需），
因此 helper 的请求解析面就是全部特权攻击面；它已缩到固定结构体协议、
无 JSON/验签/任意路径/命令执行，并由 `--require-root`、SO_PEERCRED 单一
授权 uid、每 app 连接绑定、fd 类型白名单与 data_dir 锚定约束。设备节点
权限与真实 Delegate 子树的运行时验证需要在目标主机/台架完成。
