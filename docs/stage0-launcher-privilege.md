# Stage 0: launcher 降权阻塞记录

状态：**当前不能安全地把 `edgeos-launcher.service` 从 `User=root` 直接降为
非 root 用户**。本文记录阻塞原因、风险、候选方案与验收标准；降权须作为
独立安全改造立项（追踪 issue #652），不在 Stage 0 里硬改安全模型。

## 现状

- `deploy/systemd/edgeos-launcher.service`：`User=root`、`Group=edge-launcher`，
  已有 `NoNewPrivileges=yes`、`ProtectSystem=strict`、`ProtectHome=yes`、
  `PrivateTmp=yes`、`Delegate=yes`（委托 cgroup 子树）、
  `ReadWritePaths=/var/edgeos/apps`，UDS 管理面
  `/run/edgeos/launcher.sock`（0660、`edge-launcher` 组），
  `--peers-file` 做 SO_PEERCRED 白名单，`--pubkey` 做 Ed25519 验签。
- `ci/scripts/check_systemd_units.py` 只要求产品 unit 非 root；
  launcher 被刻意豁免，但要求 Delegate/cgroup-root/Group 等契约。

## 为何需要 root（代码证据）

1. **任意 per-app uid/gid 切换**：`targets/edgeos-launcher/sandbox.c`
   `drop_privileges()` 对子进程 `setgroups(0,NULL)` + `setgid(spec->gid)` +
   `setuid(spec->uid)`；egress broker 与 seccomp listener 同样 setuid 到
   app uid。非 root 进程只能切到自身 uid，无法实现多 app 身份隔离。
   代码里非 root 时要求 `spec->uid == geteuid()`，即降权后所有 app
   只能共用 launcher 的 uid，隔离模型失效。
2. **mount namespace 改造**：`setup_mounts()` 做 `unshare(CLONE_NEWNS)`、
   `mount(MS_REC|MS_PRIVATE)`、根目录 bind remount 只读、data_dir bind
   mount。无 user namespace 时这些需要 `CAP_SYS_ADMIN`。
3. **chown 到 app 身份**：`main.c` 对 data_dir `fchown(spec->uid, spec->gid)`
   并校验属主；socket 文件 `chown(0, edge-launcher)` + 0660。
   非 root 无法 chown 给其他 uid（代码对 EPERM 的容忍仅在属主已正确时）。
4. **root-owned payload 校验**：`eapp_verify.c` 物化 sidecar/native payload
   后要求文件为 root 所有（"payload is not a root-owned executable"），
   且 `launcher_resolve_target()` 要求 app-host root-owned、无 suid。
   非 root launcher 创建的文件属主不是 root，校验必然失败；
   放宽校验等于拆掉防篡改锚点。
5. **cgroup 子树管理**：`launcher_cgroup_delegate()` / `setup_cgroup()`
   写 `cgroup.procs`、`cgroup.subtree_control`、建 leaf、写限额与
   `cgroup.kill`。这一项在 `Delegate=yes` 且子树属主为 launcher 用户时
   可以非 root 完成，是唯一可先行拆出的部分。
6. **grant 设备 fd**：子进程 fd 4..15 为 granted device fds，打开设备
   节点通常需要 root 或设备组权限；降权需逐设备审计 udev 规则。

Ed25519 验签、SO_PEERCRED 白名单、seccomp filter 安装本身不需要 root
（seccomp 靠 `PR_SET_NO_NEW_PRIVS`），不是阻塞项。

## 风险（若硬降权）

- 用 `AmbientCapabilities=CAP_SETUID CAP_SETGID CAP_SYS_ADMIN CAP_CHOWN
  CAP_DAC_OVERRIDE` 替代 root：`CAP_SYS_ADMIN` 基本等价 root，
  且 ambient caps 会被子进程继承到 exec 前的窗口，攻击面不降反升，
  还与现有 `NoNewPrivileges=yes` 语义冲突需重新论证。
- 所有 app 共用一个 uid：app 间文件隔离、data_dir 属主校验、
  SO_PEERCRED 区分全部失效。
- 放宽 root-owned payload 校验：已验签 payload 落盘后可被同 uid 的
  app 篡改再执行，验签失去意义。

## 候选方案（按推荐序）

1. **拆分特权小助手（推荐）**：launcher 主体降为专用非 root 用户
   （验签、UDS 管理面、grant 治理、seccomp listener 协调），
   另设极小的 root helper 只做三件事：setuid/setgid 到 app 身份、
   mount namespace 改造、chown data_dir 与物化 payload。
   helper 接口为固定结构体的 SCM_RIGHTS/UDS 请求，逐字段白名单校验，
   不接受任意路径/命令。攻击面从整个 launcher 缩到 helper 的
   请求解析面。
2. **user namespace 方案**：launcher 非 root + `CLONE_NEWUSER` 映射
   app uid 范围（需 /etc/subuid 分配与 systemd `Delegate` 配合），
   mount 在 userns 内完成。需验证目标内核/发行版 userns 策略、
   cgroup delegation 与设备 fd grant 在 userns 下的语义，
   以及 root-owned 校验改为 userns 内 root（映射 uid）后的锚点强度。
3. **capabilities 替代 root（不推荐）**：见上，CAP_SYS_ADMIN 等价 root，
   仅作过渡且必须配 `CapabilityBoundingSet` 最小集 + 子进程 exec 前
   清 caps 的证明测试。

无论哪种方案，unit 侧目标形态为
`User=edge-launcher` + `Group=edge-launcher` + 保留现有 sandbox 指令，
并把 `check_systemd_units.py` 的非 root 要求扩展到 launcher。

## 验收标准

- [ ] `edgeos-launcher.service` 以非 root 用户运行，
      `check_systemd_units.py` 对 launcher 强制非 root 且自测夹具覆盖。
- [ ] 多 app 不同 uid/gid 隔离不回退：data_dir 属主、app 间不可读、
      SO_PEERCRED 白名单行为与现状一致（现有 launcher 测试全绿）。
- [ ] mount 只读根 + data_dir 可写、seccomp minimal/native、
      egress broker 降权行为与现状一致（特权 E2E `app_platform_e2e` 通过）。
- [ ] payload 防篡改锚点不弱于现状：验签后落盘文件不可被 app 身份改写，
      有负向测试证明篡改被拒。
- [ ] cgroup 限额与 `cgroup.kill` 在非 root 下经 Delegate 子树生效，
      有运行时证据（非仅 unit 静态检查）。
- [ ] grant 设备 fd 逐设备权限审计完成，udev/组权限有据可查。
- [ ] 若采用 helper：helper 接口有 fuzz/负向测试，
      请求字段白名单与路径规范化有守卫脚本或单测覆盖。
