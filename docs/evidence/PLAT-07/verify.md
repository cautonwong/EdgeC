# PLAT-07 / D-58 第 3 步验证证据：SBOM 补齐

- 基线：`main@bb8f81ae`
- 分支：`plat/plat-07-sbom`（worktree `/tmp/edgec-plat-07/wt`）
- 变更：新增 `ci/local-components.json`（.local 预构建件 + 系统 OpenSSL）；`check_sbom.py` 合并该清单；移除 `third-party.json` 的 zephyr 条目；新增 `check_sbom_links.py` 与正反夹具，证明链接了未声明组件会被拒绝。未删除 `.local`，未提交构建产物。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | SBOM 必须覆盖构建实际链接的第三方组件；每个组件要有 name/version/license/repository；链接集里出现未声明 artifact 时必须失败。 |
| 不变量 | `ci/dependencies.json` 的 40 字符 commit SHA 钉子不变；`third-party/` 目录声明检查不变；`--out` 生成的 sbom.json/NOTICE 包含新增组件；不再声明不存在的 zephyr 目录。 |
| 可观测输出 | `check_sbom.py` 的组件计数与 sbom.json 组件列表；`check_sbom_links.py` 对真实链接集的 rc；坏夹具错误串 `libmystery.a`；NOTICE 文本。 |
| 验收判据 | `check_sbom.py` rc=0 且输出 12 个组件（原 7 + curl/quickjs/iwasm/sqlite3/paho/openssl − zephyr）；真实链接集 10 个 artifact 全部已声明；`check_dependencies.py` 仍 rc=0；好/坏链接夹具分别 rc=0/1。 |
| 非目标 | 不删除 `.local` 或重建依赖；不改构建产物/CI workflow；不重新钉上游 commit SHA；不处理已声明组件的版本漂移（见第 5 节）。 |

## 2. 独立期望值推导

链接集来自已配置构建的 link 命令（`/tmp/edgec-plat-06/exp-build/build.ninja`，与 main 同一依赖配置）：

```text
$ grep -oE '\.local/[^ "]*/lib/[^ "]+\.(a|so(\.[0-9.]+)?)' build.ninja \
    | xargs -n1 basename | sort -u
libcjson.a
libcmocka.a
libcurl.a
libddsc.so
libiwasm.a
libpaho-mqtt3a.a
libquickjs.a
libsqlite3.a
libuv.a
libzlog.so
```

期望：这 10 个 artifact 都能在 `ci/dependencies.json` 或 `ci/local-components.json` 的 `artifacts` 中找到；系统 OpenSSL 通过 `-lssl/-lcrypto` 链接，不在 `.local` 路径清单中，但必须出现在 SBOM 组件里。

## 3. 变更

- `ci/local-components.json`（新增）：curl 8.18.0-DEV、quickjs（unversioned，artifact 无版本串）、iwasm 2.4.3、sqlite3 3.51.1、paho-mqtt-c 1.3.15、openssl 3.0.2（source=system）；每项含 repository/license/artifacts/note。
- `ci/dependencies.json`：为既有 5 项增加 `artifacts`（libcjson.a、libuv.a、libzlog.so、libcmocka.a、libddsc.so），版本与 SHA 未改。
- `ci/third-party.json`：删除无对应目录的 zephyr 条目。
- `ci/scripts/check_sbom.py:48-65,94-110`：新增 `--local-components`，校验并合并进 sbom.json/NOTICE；deps/local 组件携带 artifacts。
- `ci/scripts/check_sbom_links.py`（新增）：读取链接集与两份清单的 artifacts，未声明 artifact 报错。
- `ci/scripts/run_guard_selftest.py:494-502`：注册 `check_sbom_links.py` 正反夹具。
- 夹具：`tests/guards/fixtures/good_sbom_links`、`bad_sbom_links`。

## 4. 命令与原始输出

### 4.1 check_sbom 与依赖钉

```text
$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 12 third-party component(s) have license entries.
rc=0
$ python3 ci/scripts/check_dependencies.py --file ci/dependencies.json
✅ [DEPENDENCY_GUARD] All third-party dependencies are strictly locked with 40-char commit SHAs.
rc=0
```

### 4.2 真实链接集校验

```text
$ python3 ci/scripts/check_sbom_links.py --root . --linked-libs /tmp/edgec-plat-07/linked-libs.txt
✅ [SBOM_LINKS] 10 linked artifact(s) are declared in the SBOM manifests.
rc=0
```

### 4.3 夹具（缺失会被发现）

```text
$ python3 ci/scripts/check_sbom_links.py --root tests/guards/fixtures/good_sbom_links
✅ [SBOM_LINKS] 2 linked artifact(s) are declared in the SBOM manifests.
good_links_rc=0
$ python3 ci/scripts/check_sbom_links.py --root tests/guards/fixtures/bad_sbom_links
❌ [SBOM_LINKS] 1 linked artifact(s) missing from the SBOM manifests:
  - libmystery.a
bad_links_rc=1
```

### 4.4 生成的 SBOM/NOTICE

```text
$ python3 ci/scripts/check_sbom.py --root . --out /tmp/edgec-plat-07/sbom-out
✅ [SBOM_CHECK] 12 third-party component(s) have license entries.
```

sbom.json 组件（name/version/source/artifacts）：

```text
cjson 1.7.18 external ['libcjson.a']
libuv 1.48.0 external ['libuv.a']
zlog 1.2.16 external ['libzlog.so']
cmocka 1.1.7 external ['libcmocka.a']
cyclonedds 0.10.4 external ['libddsc.so']
curl 8.18.0-DEV local-prefix ['libcurl.a']
quickjs unversioned local-prefix ['libquickjs.a']
iwasm 2.4.3 local-prefix ['libiwasm.a']
sqlite3 3.51.1 local-prefix ['libsqlite3.a']
paho-mqtt-c 1.3.15 local-prefix ['libpaho-mqtt3a.a']
openssl 3.0.2 system ['libssl.so', 'libcrypto.so']
open62541 v1.5.10 vendored
```

NOTICE 中 zephyr 计数为 0（已移除）。

## 5. 新发现：既有声明版本与 .local 实际 artifact 漂移

本次只补缺，未改既有 5 项的版本与 commit SHA；实测 artifact 自报版本如下，建议后续单独 re-pin（重建 .local 或更新版本+commit SHA）：

| 组件 | 清单版本 | artifact 自报 | 证据 |
| --- | --- | --- | --- |
| cjson | 1.7.18 | 1.7.19 | `include/cjson/cJSON.h` `CJSON_VERSION_*` |
| libuv | 1.48.0 | 1.51.1-dev | `include/uv/version.h` |
| cmocka | 1.1.7 | 2.0.1 | `include/cmocka_version.h`（2.0.1） |
| cyclonedds | 0.10.4 | 11.0.1 | `lib/cmake/CycloneDDS/CycloneDDSConfigVersion.cmake`；`libddsc.so.11.0.1` |
| zlog | 1.2.16 | 1.2.12（`zlog_version()`）/ 构建路径 `/tmp/zlog-1.2.18` | 运行 `zlog_version()`；`strings libzlog.so` |

处理建议：下一轮把 `.local` 重建到清单钉住的版本，或按实际 artifact 更新版本并重新记录 commit SHA；本轮不动，避免伪造来源。QuickJS artifact 无任何版本串，清单以 `unversioned` + note 如实记录。

## 6. 残余

1. `check_sbom_links.py` 未接入 CI live 门禁（需要构建后的链接集）；当前以夹具自测与手工命令验证。
2. 链接集来自 `/tmp` 下已配置构建（同一依赖配置），未在新 build 目录重新 configure；不影响 artifact 集合。
3. 既有 5 个组件版本漂移（第 5 节）与 quickjs 无版本仍是 SBOM 准确性残余。
4. `libmodbus.a` 未被链接，未加入 SBOM；若后续接线需补声明。
5. 完整 `run_guard_selftest.py` 待 CPU 信号（iems 电池结束后）与 PLAT-06 全量验收一起跑；新夹具已单独验证。

## 7. 复现

```bash
cd /tmp/edgec-plat-07/wt
python3 ci/scripts/check_sbom.py --root .
python3 ci/scripts/check_sbom.py --root . --out /tmp/edgec-plat-07/sbom-out
python3 ci/scripts/check_dependencies.py --file ci/dependencies.json
grep -oE '\.local/[^ "]*/lib/[^ "]+\.(a|so(\.[0-9.]+)?)' /tmp/edgec-plat-06/exp-build/build.ninja \
  | xargs -n1 basename | sort -u > /tmp/edgec-plat-07/linked-libs.txt
python3 ci/scripts/check_sbom_links.py --root . --linked-libs /tmp/edgec-plat-07/linked-libs.txt
python3 ci/scripts/check_sbom_links.py --root tests/guards/fixtures/{good,bad}_sbom_links
```
