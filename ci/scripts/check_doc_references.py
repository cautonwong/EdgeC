#!/usr/bin/env python3
"""已实现态文档引用的文件与符号必须真实存在。

扫描核心文档：`ENDSTATE.md`、`README.md`、`QUALITY.md`、`CONTEXT.md`、
`CONTEXT-MAP.md`、`targets/dcu/CONTEXT.md`、`targets/iems/CONTEXT.md`、
`docs/design/DCU_698_OBJECT_MODEL.md`、`docs/design/DCU_RELEASE_CHECKLIST.md`、
`catalog/semantic-dict/README.md`、`formal/README.md`、`sdk/README.md`，
以及 `docs/adr/*.md`、`docs/architecture/*.md`、`docs/design/app-platform/*.md`。

- 文件引用（`path`，可带 `:line`）只校验路径存在；行号不参与校验，文档引用
  后源文件发生无害行偏移不会误报。
- 符号引用（`name(...)` 与反引号包裹的 `*_t` 类型）必须在第一方源码
  （.c/.h/.py/.go/.wit）中出现。
- 目标态/设计态/不存在/未实现/计划/旧稿/另立/后续 标记按行豁免。
- 状态为 Superseded 的 ADR 是历史记录，整篇跳过内容校验。

符号存在性检查取代了原先按行号锁定 SHA256 的
`doc_ref_content.tsv` 基线：行偏移不红，删改被引用的文件或符号才红。
"""
import argparse
import os
import re
import sys

TARGET_DOCS = (
    "ENDSTATE.md",
    "README.md",
    "QUALITY.md",
    "CONTEXT.md",
    "CONTEXT-MAP.md",
    "targets/dcu/CONTEXT.md",
    "targets/iems/CONTEXT.md",
    "docs/design/DCU_698_OBJECT_MODEL.md",
    "docs/design/DCU_RELEASE_CHECKLIST.md",
    "catalog/semantic-dict/README.md",
    "formal/README.md",
    "sdk/README.md",
)
TARGET_DIRS = (
    "docs/adr",
    "docs/architecture",
    "docs/design/app-platform",
)
EXEMPT = ("目标态", "设计态", "不存在", "未实现", "计划", "旧稿", "另立", "后续")
PATH_RE = re.compile(
    r"(?<![\w/])((?:cmd|adapters|foundation|modules|targets|products|components|domain|infra|tests|ci|scripts|acceptance|docs|go|web|"
    r"keys|contracts|sdk|formal|tools|config|cmake|\.github)/"
    r"[A-Za-z0-9_./-]+?\.(?:tsx|tsv|ts|c|h|md|py|txt|json|cmake|yaml|yml|sh|go|toml|conf|svg))"
    r"(?::(\d+)(?:-(\d+))?)?(?![\w])")
# A first-party call-like reference: at least one underscore keeps stdlib
# functions (malloc, printf) out of the symbol check.
SYM_RE = re.compile(r"(?<![\w.>/])([A-Za-z_][A-Za-z0-9_]*(?:_[A-Za-z0-9]+)+)\s*\(")
TYPE_RE = re.compile(r"`([a-z][a-z0-9]*(?:_[a-z0-9]+)+_t)\b")
CODE_EXT = (".c", ".h", ".py", ".go", ".wit")
CODE_ROOTS = ("cmd", "adapters", "foundation", "modules", "targets", "products",
              "components", "domain", "infra", "sdk", "include", "services", "tools",
              "contracts")
SKIP_DIRS = {"node_modules", ".git", "third-party", "build"}
# Build-tool commands and non-code identifiers that docs spell with call
# syntax (SQL schema names, the guest-side ABI export, demo app labels) are
# not first-party C symbols; everything else must exist in real code.
NON_CODE = {
    "find_package", "app_grant", "dcu_freeze_attr3", "app_settings",
    "app_secret", "app_on_event", "app_a", "app_b",
}
EXTERNAL_PREFIXES = ("JS_", "uv_", "zlog_", "sqlite3_", "cJSON_", "SSL_", "EVP_",
                     "pthread_", "mqtt_")


def _read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return ""


def _strip_noncode(text, suffix):
    """Remove comments and string/char literals so only real code tokens remain."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    if suffix == ".py":
        text = re.sub(r"#[^\n]*", " ", text)
    text = re.sub(r'"(?:\\.|[^"\\])*"', '""', text, flags=re.S)
    text = re.sub(r"'(?:\\.|[^'\\])*'", "''", text, flags=re.S)
    text = re.sub(r"`[^`]*`", "``", text, flags=re.S)
    return text


def _symbols(root):
    found = set()
    for base in CODE_ROOTS:
        for dirpath, dirs, files in os.walk(os.path.join(root, base)):
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
            for name in files:
                if name.endswith(CODE_EXT):
                    suffix = os.path.splitext(name)[1]
                    found.update(re.findall(
                        r"\b[A-Za-z_][A-Za-z0-9_]*\b",
                        _strip_noncode(_read(os.path.join(dirpath, name)), suffix)))
    return found


def _targets(root):
    targets = list(TARGET_DOCS)
    for rel_dir in TARGET_DIRS:
        path = os.path.join(root, rel_dir)
        if not os.path.isdir(path):
            continue
        targets.extend(sorted(
            os.path.join(rel_dir, name) for name in os.listdir(path)
            if name.endswith(".md")))
    return targets


def _superseded(lines):
    return any("Superseded" in line for line in lines[:15])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True)
    args = parser.parse_args()
    errors = []
    symbols = None
    for rel in _targets(args.root):
        lines = _read(os.path.join(args.root, rel)).splitlines()
        if _superseded(lines):
            continue
        for lineno, line in enumerate(lines, 1):
            if any(word in line for word in EXEMPT):
                continue
            for match in PATH_RE.finditer(line):
                token = match.group(1)
                if not os.path.exists(os.path.join(args.root, token)):
                    errors.append(f"{rel}:{lineno}: 文件不存在 `{token}`")
            if symbols is None:
                symbols = _symbols(args.root)
            for match in SYM_RE.finditer(line):
                name = match.group(1)
                if name in NON_CODE or name.startswith(EXTERNAL_PREFIXES):
                    continue
                if name not in symbols:
                    errors.append(f"{rel}:{lineno}: 函数/符号不存在 `{name}`")
            for match in TYPE_RE.finditer(line):
                name = match.group(1)
                if name not in symbols:
                    errors.append(f"{rel}:{lineno}: 类型不存在 `{name}`")
    for err in errors:
        print(f"❌ [DOC_REFERENCES] {err}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
