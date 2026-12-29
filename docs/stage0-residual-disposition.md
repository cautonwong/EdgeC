# Stage 0 残留处置记录（2026-12-29）

基线 main `845cf571`。分类清单：67 issue（A 已迁移 21 / B 愿景 19 / C 真待办 6 / D Stage0/1 14 / E 待决策 7），另 #650/#652 与 dependabot PR #638/#641/#653。

## CodeQL #557（现值对账，非 11-21 快照）

处置时 open 46 条、critical 0（首轮 2 条 go/request-forgery 已消失）：
js/path-injection 18、cpp/integer-multiplication-cast-to-long 11、cpp/toctou-race-condition 7、cpp/overflowing-snprintf 2、cpp/wrong-type-format-argument 2、cpp/memset-may-be-deleted 2、js/insecure-randomness 1、go/allocation-size-overflow 1、py/clear-text-logging-sensitive-data 1、js/polynomial-redos 1。

- 真修复（本 PR）：linalg 乘法先拓宽 size_t（11）；ui_dashboard %llX 对 uint64 key（2）；test snprintf 边界断言（2 中 1，另一为固定小输入误报）；strategy_host 测试 volatile 清零（2）；AppStore 幂等键改 crypto.getRandomValues（1）；visibility 去尾斜杠改线性扫描（1）；edge-webd 分配长度已由 maxWSClientFrame=64KiB 上界约束、去掉 int 截断转换（1）；app_host_runtime 复制改 O_NOFOLLOW+O_EXCL、package_store restore 去 access-then-act（TOCTOU 7 中 5）。
- 误报标注（dismiss 带理由）：js/path-injection 18 全部在 web/tests 本地 E2E 脚本（静态服务只读 dist、路径来自本地测试参数，非生产面）；py/clear-text-logging 1 为迁移工具打印文件名/统计、无密钥；剩余 TOCTOU 2（edgeos-pack O_EXCL tmp+rename、launcher umask 0177 bind+rename）已有原子发布防护。

## Dependabot 3 中危

axios（web/core、web/products/iems 子锁文件 1.21.1，修复 1.22.0）+ picomatch（iems 子锁 2.3.1，修复 2.3.2）。根因：workspace 根 `web/package-lock.json` 已是 axios 1.22.0 / picomatch 2.3.2，core/iems 的陈旧子锁文件无人使用却持续产生告警。本 PR 删除两个子锁文件，根锁为唯一真理；dependabot 配置本就只盯 /web。

## launcher #652 纯软件推进

新增 `targets/edgeos-launcher/helper_request.{h,c}`：未来极小 root helper 的固定结构体请求校验（version/op 白名单、uid/gid 限专用区间 10000–60000、flags 白名单且 seccomp 模式互斥、app_id 单路径分量字符集、apps_root 绝对路径且无 `..`），负向测试 `tests/test_launcher_helper_request.c` 覆盖 root uid、越界 gid、未知 op/flag、路径穿越。未做（需 root/真机）：helper 执行体（setuid/mount/chown）、unit 降权、特权 E2E、cgroup Delegate 运行时证据、grant 设备审计——#652 保持 open。

## Issue 处置口径

- A 21：正文归档 `docs/migration/iems-v3-issues-archive.md` 后关闭，逐条留言代码/测试证据（targets/iems 240 文件、domain/iems_ess、tests/test_iems* 105 个）。
- B 19：打 `vision` 标签保留。
- C 6：保留并留言状态更新。
- D：#639 nightly 已转绿关闭；#520 test_wasm_sandbox 已不存在于树中关闭；#557 随本 PR+ dismiss 处置；#626 保留（P0-1 已转 #652，其余待拆）；Stage1 十条打 `stage-1` 保留。
- E 7（#545/#619/#627/#644/#645/#646/#647）：只列清单等 wong 拍板，未动。
