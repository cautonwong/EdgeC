#!/usr/bin/env python3
"""已实现态设计文档引用的文件、行号与 dcu_* 符号必须真实存在。

检查 docs/design/DCU_698_OBJECT_MODEL.md 与 docs/architecture/*.md。
`path:line` 与 `path:a-b` 的行号必须在被引文件范围内，且起止行非空、
范围不倒置。目标态/设计态/不存在的列举行用同行的
“目标态/设计态/不存在/未实现/计划/旧稿/另立”标记豁免；豁免只针对该行，不针对整篇。
"""
import argparse
import os
import re
import sys

TARGET_DOCS = ("docs/design/DCU_698_OBJECT_MODEL.md",)
ARCH_DOCS_DIR = "docs/architecture"
EXEMPT = ("目标态", "设计态", "不存在", "未实现", "计划", "旧稿", "另立", "后续")
PATH_RE = re.compile(
    r"(?<![\w/])((?:cmd|adapters|foundation|modules|tests|ci|scripts|acceptance|docs|go|web|"
    r"keys|contracts|sdk|formal|tools|config|cmake|\.github)/"
    r"[A-Za-z0-9_./-]+?\.(?:tsx|tsv|ts|c|h|md|py|txt|json|cmake|yaml|yml|sh|go|toml|conf))"
    r"(?::(\d+)(?:-(\d+))?)?(?![\w])")
SYM_RE = re.compile(r"\b(dcu_[a-z0-9_]+)\s*\(")


def _line_ref_errors(rel, doc_lineno, token, first, last, root, cache):
    """Validate `path:line` / `path:a-b` against the referenced file's lines."""
    if first is None:
        return []
    path = os.path.join(root, token)
    if not os.path.isfile(path):
        return []  # the missing-file error is reported by the path check
    if path not in cache:
        cache[path] = _read(path).splitlines()
    lines = cache[path]
    begin = int(first)
    end = int(last) if last is not None else begin
    if begin > end:
        return [f"{rel}:{doc_lineno}: 行号范围倒置 `{token}:{begin}-{end}`"]
    ref = f"{token}:{begin}-{end}" if last is not None else f"{token}:{begin}"
    errors = []
    numbers = (begin, end) if last is not None else (begin,)
    for number in dict.fromkeys(numbers):
        if number < 1 or number > len(lines):
            errors.append(
                f"{rel}:{doc_lineno}: 行号 {number} 超出 `{ref}` 范围 1-{len(lines)}")
        elif not lines[number - 1].strip():
            errors.append(f"{rel}:{doc_lineno}: 行号 {number} 是空行 `{ref}`")
    return errors


def _read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return ""


def _symbols(root):
    found = set()
    for base in ("cmd", "adapters", "foundation", "modules", "tests"):
        for dirpath, _dirs, files in os.walk(os.path.join(root, base)):
            for name in files:
                if name.endswith((".c", ".h")):
                    found.update(
                        re.findall(r"\b(dcu_[a-z0-9_]+)\b", _read(os.path.join(dirpath, name))))
    return found


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True)
    args = parser.parse_args()
    errors = []
    symbols = None
    line_cache = {}
    targets = list(TARGET_DOCS)
    arch_dir = os.path.join(args.root, ARCH_DOCS_DIR)
    if os.path.isdir(arch_dir):
        targets.extend(
            sorted(
                os.path.join(ARCH_DOCS_DIR, name)
                for name in os.listdir(arch_dir)
                if name.endswith(".md")
            )
        )
    for rel in targets:
        path = os.path.join(args.root, rel)
        if not os.path.isfile(path):
            continue
        for lineno, line in enumerate(_read(path).splitlines(), 1):
            if any(word in line for word in EXEMPT):
                continue
            for match in PATH_RE.finditer(line):
                token = match.group(1)
                if not os.path.exists(os.path.join(args.root, token)):
                    errors.append(f"{rel}:{lineno}: 文件不存在 `{token}`")
                else:
                    errors.extend(
                        _line_ref_errors(
                            rel, lineno, token, match.group(2), match.group(3),
                            args.root, line_cache))
            if symbols is None:
                symbols = _symbols(args.root)
            for match in SYM_RE.finditer(line):
                name = match.group(1)
                if name not in symbols:
                    errors.append(f"{rel}:{lineno}: 函数/符号不存在 `{name}`")
    for err in errors:
        print(f"❌ [DOC_REFERENCES] {err}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
