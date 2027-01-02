# TypeScript `.eapp` 二开快速上手（一条命令闭环）

本文对应的工具是 `tools/ts_eapp.py` 和 `tools/ts_eapp_sim_host.c`：从零生成脚手架、
strip、填 `entry_sha256`、本地生成签名密钥、签名打包、验签，再在本地 QuickJS 仿真
host 上跑**签名包内的 payload**，打印 publish/log/health 输出。

真机尚未验证；`local-sim` 是本地仿真，不是设备。详见文末“诚实边界”。

## 前置

- 已克隆本仓库，在仓库根目录执行命令。
- `python3`（3.10+，只用标准库）。
- `gcc`：编译本地仿真 host（`tools/ts_eapp_sim_host.c` + `script_eapp_host.c`）。
- `cmake` 与 OpenSSL 头文件：`edgeos-pack` 工具构建需要（仓库 `CMakeLists.txt`
  里 `find_package(OpenSSL REQUIRED)`）。缺 OpenSSL 头文件时 CMake 配置阶段报
  `Could NOT find OpenSSL`（或编译阶段 `fatal error: openssl/evp.h: No such file
  or directory`）；Debian/Ubuntu 可装 `libssl-dev`。
- QuickJS 静态库与头文件随仓库跟踪在 `.local/linux-x86_64/`，无需额外安装；缺失
  时 `ts_eapp.py` 会直接报 `QuickJS prerequisite missing ...` 并给出具体路径。

`edgeos-pack` 的发现顺序：`--pack-bin` > 环境变量 `EDGEC_PACK_BIN` >
`<repo>/build*/tools/edgeos-pack/edgeos-pack`（取最新 mtime）> `PATH`。
都找不到且未加 `--no-auto-build` 时，工具会在 `<repo>/build-ts-eapp` 自动配置并
构建它（输出打到 stderr，实测约 20–60 秒，视机器负载）：

```sh
cmake -S . -B build-ts-eapp -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
cmake --build build-ts-eapp --target edgeos-pack
```

## 一条命令跑通

```sh
python3 tools/ts_eapp.py all demo-app --out ~/demo-app
```

依次执行 init（脚手架）→ strip/build（填 `entry_sha256`）→ keygen（密钥缺失时
本地生成）→ sign（`edgeos-pack build`）→ verify → local-sim（先验签，再从签名
包提取 manifest/payload 运行）。真实输出样例（路径因机器而异，sha256 前缀每次
构建不同）：

```text
[init] scaffold -> /tmp/ts-eapp-doc/demo-app (main.ts, manifest.json, sim.json, .gitignore, README.md)
[build] strip main.ts -> dist/main.js (3239 bytes, sha256 e97edcee3d54)
[build] manifest -> dist/manifest.json (entry_sha256 e97edcee3d54...)
[build] keygen -> keys/edgec-eapp.seed (0600), keys/edgec-eapp.pub
[build] sign -> dist/demo-app-1.0.0.eapp (4005 bytes, sha256 785e401de8ea)
[build] verify ok: ok id=demo-app version=1.0.0 wasm=3239 bytes
[sim] verify ok: ok id=demo-app version=1.0.0 wasm=3239 bytes
[sim] extracted payload from signed package (3239 bytes, sha256 e97edcee3d54)
[sim] compile sim host -> /tmp/ts-eapp-doc/demo-app/dist/.sim/ts_eapp_sim_host
[sim] publish app.demo-app.value = 221 quality=good
[sim] log info: demo-app published 221.0 from 4 samples
[sim] health online errors=0
[sim] done reads=4 publishes=1 logs=1 health=1 denied=0
[sim] ok
[all] summary:
  package: /tmp/ts-eapp-doc/demo-app/dist/demo-app-1.0.0.eapp
  pubkey:  /tmp/ts-eapp-doc/demo-app/keys/edgec-eapp.pub
  sim output is above this summary
  after editing main.ts, re-run:
    python3 tools/ts_eapp.py build /tmp/ts-eapp-doc/demo-app
    python3 tools/ts_eapp.py sim /tmp/ts-eapp-doc/demo-app
```

模板读四次 `U_A`（`sim.json` 默认 `220.0, 221.0, 220.5, 222.5`），滑动平均为
`221.0`，clamp 后发布到 `app.demo-app.value`，因此输出 `publish ... = 221`。
`all` 在目录已是脚手架时会复用现有目录与密钥，不覆盖用户改动。

## 改成自己的业务

改完源文件后迭代只需要两条命令：

```sh
python3 tools/ts_eapp.py build ~/demo-app
python3 tools/ts_eapp.py sim ~/demo-app
```

### 1. 改 `main.ts`

业务逻辑都在 `run()` 里。host 只暴露全局 `edgeos` 对象的五个函数：

| JS 调用 | 语义 |
| --- | --- |
| `edgeos.point_resolve(name)` | 返回 `{handle, access}`，`access` 为 `read` 或 `publish` |
| `edgeos.point_read(handle)` | 返回 `{value, quality, source_ts}` |
| `edgeos.point_publish(handle, value, quality?, source_ts?)` | 发布点位值 |
| `edgeos.log(level, message)` | 写日志，`level` 为 `info`/`warn`/`error`/`debug` 等合法级别 |
| `edgeos.health_report(status, error_count, detail?)` | 上报健康状态 |

脚本是单文件、无 `import`/`export`，由 `tools/ts_eapp_strip.py` 在打包期去除
类型语法。strip 支持：类型标注、`interface`、`type` 别名、`import type`、`as`
断言、泛型参数/泛型调用、`readonly`/`public`/`private`/`protected` 修饰符、
可选参数 `?` 与非空断言 `!`。明确拒绝（带 `file:line` 非零退出）：`enum`、
`namespace`/`module`、构造器参数属性、装饰器、`declare`、裸 `import`/`export`、
`implements`、`abstract`、`satisfies`、索引签名、无函数体的重载声明等；完整
子集与拒绝列表见 `sdk/README.md` 的 “TypeScript `.eapp` (script profile)”
一节。

如果改了读点或发布点，记得同步修改 `manifest.json` 的 capabilities 与
`main.ts` 里的点位常量。

### 2. 改 `manifest.json` capabilities

- 读点写进 `capabilities.tags.read`；发布点写进
  `capabilities.points.publish`，且必须以 `app.<id>.` 开头（manifest id 即
  `main.ts` 中 `APP_NAME`，规则：小写字母开头，只含 `[a-z0-9-]`，最长 63 字符）。
- `capabilities.tags` 与 `capabilities.points` 都建议写 `reason` 说明用途；
  launcher 的 grants 口径是：`tags.read` → 可读点，`points.publish` → 可发布
  点，`log` 布尔值 → 是否允许 `edgeos.log`。
- `limits` 必须含 `storage_kb`（ABI 2 要求）；`heapKb` 与 `cpuMsPerSec` 传给
  sim host 前分别 clamp 到 `256..16384` KiB 与 `10..5000` ms（缺省 100）。
- `entry_sha256` 在源 `manifest.json` 里保持全零占位；`build` 把算好的哈希填入
  `dist/manifest.json`，不改源文件。不要手改 `dist/manifest.json`。

### 3. 改 `sim.json` 假数据

```json
{
  "points": {
    "U_A": [220.0, 221.0, 220.5, 222.5]
  }
}
```

`sim` 用这里的值喂 `edgeos.point_read`：每个点位按列表顺序返回值，**读完序列后
重复最后一个值**。未在 `sim.json` 配置值的读点会返回错误，脚本调用失败并如实
非零退出。

## 私钥与公钥

- `keys/edgec-eapp.seed` 是签名私钥（由 `edgeos-pack keygen` 本地生成，权限
  0600）。`ts_eapp.py` 只把路径传给 `edgeos-pack build`，绝不读取或打印内容。
  **绝不入库、不外发、不贴聊天记录**；脚手架 `.gitignore` 已忽略 `keys/` 和
  `dist/`。
- `keys/edgec-eapp.pub` 是公钥，需要按部署流程 provision 到设备信任环，设备上的
  `edgeos-launcher` 才能验签并接受这个包。当前产品路径是 launcher 验签；公钥
  如何进入设备属于部署流程，本文不假装真机链路已经打通。
- 换钥匙/密钥丢失后必须重新把新公钥 provision 到设备信任环，否则设备会拒绝旧
  公钥签出的包。已有密钥时 `build` 绝不覆盖（也不会重新生成）。

## 产物说明

| 路径 | 说明 |
| --- | --- |
| `dist/main.js` | `main.ts` 经 strip 后的单文件 JavaScript（payload） |
| `dist/manifest.json` | 填好 `entry_sha256 = SHA-256(dist/main.js)` 的 manifest |
| `dist/<id>-<version>.eapp` | Ed25519 签名的 `.eapp` 包（magic `EDGEAPP1\n` + key_id + manifest + payload + 签名） |
| `dist/.sim/ts_eapp_sim_host` | 本地仿真 host 的编译缓存（源文件 mtime/hash 未变不重编） |
| `keys/edgec-eapp.seed` / `.pub` | 本地签名私钥（0600）/ 公钥 |

`sim` 默认对 `dist/<id>-<version>.eapp` 与 `keys/edgec-eapp.pub` 先执行
`edgeos-pack verify`。验签失败（篡改 payload、manifest、签名或签名长度任意字节，
或公钥不匹配）时非零退出且**绝不运行脚本**；没有 `--no-verify` 之类的开关。
验签通过后从信封按严格 bounds 解析 manifest 与 payload（拒绝 trailing data），
再复核 `SHA-256(payload) == manifest.entry_sha256`，只运行从包里提取的 payload，
不运行 `dist/main.js` 文件本身。

## 故障排查

| 现象 / 报错 | 原因与处理 |
| --- | --- |
| `line N: enum declarations require transpilation`、`bare import is not supported` 等 strip 报错 | `main.ts` 用了 strip 拒绝的语法（`enum`、裸 `import`/`export`、`namespace`、装饰器等）；改写成受支持子集或单文件纯 JS 写法，见 `sdk/README.md` |
| `edgeos-pack build failed: ... entry_sha256 mismatch` 或 `ts_eapp.py: error: entry_sha256 mismatch` | 手改了 `dist/main.js` 或 `dist/manifest.json`，与 `entry_sha256` 不一致；删掉 `dist/` 或重跑 `build`（会重新 strip 并填哈希；源 `manifest.json` 保持占位不变） |
| `edgeos-pack verify` 报 `invalid: bad_signature`（sim 报 `verification failed`） | 包被改动过，或 `--pubkey` 不是签这个包的密钥；用 `build` 重新签名，或用与包匹配的公钥。`unknown_key` 表示 key_id 与公钥不匹配 |
| 脚本报 `denied_scope`，sim 非零退出且 `denied=N` | 读/发布/日志没在 `manifest.json` 声明：读点加到 `capabilities.tags.read`，发布点加到 `capabilities.points.publish`（须 `app.<id>.` 前缀），日志需 `capabilities.log: true`；改完重新 `build` |
| `[sim] error: no values configured for read point 'U_A' in sim.json` | `sim.json` 没给该读点配置值；在 `points` 里补上数字数组 |
| `ts_eapp.py: error: gcc not found` | 缺 C 编译器；安装 `gcc`（仿真 host 需要） |
| `ts_eapp.py: error: QuickJS prerequisite missing ...` | 仓库 `.local/linux-x86_64/` 不完整（缺 `include/quickjs/quickjs.h` 或 `lib/libquickjs.a`）；恢复仓库跟踪的 `.local/` 文件 |
| `edgeos-pack auto-build failed` / `cmake not found` | 自动构建失败会打印手动命令：`cmake -S . -B build-ts-eapp -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF && cmake --build build-ts-eapp --target edgeos-pack`；也可用 `--pack-bin` 或 `EDGEC_PACK_BIN` 指向已有二进制 |
| `sim` 报 `package signature/integrity verification failed` | 包被篡改、公钥不对或 `--package` 指错文件；该路径下脚本不会运行 |

## 诚实边界

- `local-sim` 使用真实 QuickJS host（`components/data_plane/script_eapp_host`）+
  假点位值，**不等于真机**：脚本真机未验证；脚本语义是 one-shot（tick 不重新
  eval）；manifest `heapKb` 会被 clamp 到最小 256 KiB（QuickJS 实测下限）到
  16384 KiB；`edgeos-launcher` 的沙箱/降权、sealed memfd 传参、设备信任环验签
  等产品路径行为不在 sim 内。
- 半小时口径：克隆仓库后，具备 `python3`/`gcc`/`cmake`/OpenSSL 头文件的环境里，
  一条 `all` 命令分钟级（首次自动构建 `edgeos-pack` 约 20–60 秒）就能产出签名包并
  在本地仿真看到 publish/log/health 输出。
