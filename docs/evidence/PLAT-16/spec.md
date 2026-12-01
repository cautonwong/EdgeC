# PLAT-16 规格：Python bootstrap 锁定安装

- 基线：`main@1ba70be8`
- 单元：`scripts/setup_env.sh` 的 Python 依赖安装改为可复现锁定安装。

## 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | `requirements.txt` 保持 15 个顶层包声明不变；新增 `requirements.lock` 由 `pip-compile --generate-hashes` 生成，锁定全部顶层包与传递依赖（`==` 版本 + sha256）；`setup_env.sh` 只从 `requirements.lock` 安装并带 `--require-hashes`；`check_python_lock.py` 校验锁的完整性。 |
| 不变量 | 顶层包集合与 `requirements.txt` 一致（15 个，名字不增不减）；锁中每个需求行都有固定版本和至少一个 sha256；不存在未哈希的需求行；安装路径不依赖未锁版本；除安装源外不改变 `setup_env.sh` 的其它行为。 |
| 可观测输出 | `pip-compile` 生成命令与退出码；`requirements.lock` 内容（`name==version` + `--hash=sha256:`）；`check_python_lock.py` 的 rc 与错误串；新 venv 安装 rc；guard selftest rc；`git status`。 |
| 验收判据 | 新 venv `pip install --require-hashes -r requirements.lock` rc=0；真实树 `check_python_lock.py --root .` rc=0；缺哈希/未固定/顶层缺失夹具 rc=1 且错误明确；`run_guard_selftest.py` rc=0；构建/安装后 `git status` 为空。 |
| 非目标 | 不改 15 个顶层包集合与版本选择策略（由 pip-compile 解析）；不 vendor wheel；不改 CI workflow 语义；不动 `.local`；不重新生成业务依赖。 |

## 实现要点

1. `requirements.lock` 用 `pip-compile --generate-hashes --output-file requirements.lock requirements.txt` 生成（pip-tools 装在临时 venv，不污染仓库 `.venv`）。
2. `scripts/setup_env.sh`：`pip install -q --require-hashes -r requirements.lock`；`requirements.lock` 缺失时明确报错。
3. `ci/scripts/check_python_lock.py --root <dir>`：
   - 解析 `requirements.txt` 顶层包名（忽略注释/空行，保留名字集合）；
   - 解析 `requirements.lock`：每个需求行必须是 `name==version`，且后续至少一个 `--hash=sha256:`；
   - 任何未哈希/未固定需求行报错；`requirements.txt` 的每个顶层包必须在锁中以固定版本+哈希出现；
   - 正例 = 仓库真实树；负例夹具覆盖：缺哈希、未固定、顶层缺失。
4. 夹具与门禁登记：`tests/guards/fixtures/{good,bad}_python_lock*`，在 `run_guard_selftest.py` 注册正反用例。

## 验收命令

```bash
cd /tmp/edgec-plat-16/wt
python3 ci/scripts/check_python_lock.py --root .
python3 ci/scripts/check_python_lock.py --root tests/guards/fixtures/good_python_lock
python3 ci/scripts/check_python_lock.py --root tests/guards/fixtures/bad_python_lock_missing_hash
python3 ci/scripts/run_guard_selftest.py
python3 -m venv /tmp/edgec-plat-16/test-venv
/tmp/edgec-plat-16/test-venv/bin/pip install --require-hashes -r requirements.lock
git status --porcelain
```
