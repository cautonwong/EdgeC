#!/usr/bin/env python3
"""文档 `path:line` 引用的内容漂移守卫。

扫描 `docs/architecture/*.md` 中反引号包裹的 `path:line` / `path:a-b` 引用，
按 `ci/baseline/doc_ref_content.tsv`（path、line、规范化行内容 SHA256）检查：

- 目标行不存在/越界 -> 失败；
- 行内容哈希与基线不符 -> 失败（引用行漂移）；
- 基线条目对应的引用已不存在 -> 失败（基线陈旧）；
- 引用没有基线条目 -> 失败（需要先 --update-baseline 审阅并登记）。

`--update-baseline` 用当前引用重写排序后的基线。EXEMPT 行（目标态/计划等）与
check_doc_references.py 一致，整行跳过内容校验，但其引用必须登记在
`ci/baseline/doc_ref_content_exempt.tsv`（token、line），未登记或条目陈旧均失败；
`--update-exempt-baseline` 重写该白名单。引用路径归一化后必须仍位于仓库根内。
"""
import argparse
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from check_doc_references import EXEMPT, PATH_RE

ARCH_DOCS_DIR = "docs/architecture"
BASELINE = os.path.join("ci", "baseline", "doc_ref_content.tsv")
EXEMPT_BASELINE = os.path.join("ci", "baseline", "doc_ref_content_exempt.tsv")
CODE_SPAN_RE = re.compile(r"`([^`\n]+)`")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
PREFIX = "DOC_REF_CONTENT"


def _read(path):
    try:
        with open(path, encoding="utf-8") as handle:
            return handle.read()
    except OSError:
        return ""


def _sha256(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def _inside_root(root, token):
    """True when `token` is relative and its real target stays under `root`."""
    if os.path.isabs(token):
        return False
    root_real = os.path.realpath(root)
    target = os.path.realpath(os.path.join(root_real, token))
    try:
        return os.path.commonpath((root_real, target)) == root_real
    except ValueError:
        return False


def _references(root):
    """(normal, exempt) dicts keyed by (path, line) -> doc location."""
    refs = {}
    exempt_refs = {}
    arch_dir = os.path.join(root, ARCH_DOCS_DIR)
    if not os.path.isdir(arch_dir):
        return refs, exempt_refs
    for name in sorted(os.listdir(arch_dir)):
        if not name.endswith(".md"):
            continue
        rel = os.path.join(ARCH_DOCS_DIR, name)
        for doc_line, line in enumerate(_read(os.path.join(root, rel)).splitlines(), 1):
            target = exempt_refs if any(word in line for word in EXEMPT) else refs
            for span in CODE_SPAN_RE.findall(line):
                for match in PATH_RE.finditer(span):
                    token = os.path.normpath(match.group(1))
                    first = match.group(2)
                    if first is None:
                        continue
                    last = match.group(3)
                    numbers = (int(first), int(last)) if last is not None else (int(first),)
                    for number in dict.fromkeys(numbers):
                        target[(token, number)] = f"{rel}:{doc_line}"
    return refs, exempt_refs


def _line_content(root, token, number, cache):
    path = os.path.join(root, token)
    if not os.path.isfile(path):
        return None, "文件不存在"
    if path not in cache:
        cache[path] = _read(path).splitlines()
    lines = cache[path]
    if number < 1 or number > len(lines):
        return None, f"行号越界（1-{len(lines)}）"
    return lines[number - 1].strip(), None


def _load_baseline(path):
    entries = {}
    problems = []
    if not os.path.isfile(path):
        return entries, problems
    with open(path, encoding="utf-8") as handle:
        for lineno, raw in enumerate(handle, 1):
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) != 3:
                problems.append(f"{path}:{lineno}: expected 3 tab-separated columns")
                continue
            token, number, digest = fields
            try:
                number = int(number)
            except ValueError:
                problems.append(f"{path}:{lineno}: line is not an integer: {number!r}")
                continue
            if not SHA256_RE.match(digest):
                problems.append(f"{path}:{lineno}: invalid sha256: {digest!r}")
                continue
            key = (os.path.normpath(token), number)
            if key in entries:
                problems.append(f"{path}:{lineno}: duplicate entry {token}:{number}")
                continue
            entries[key] = digest
    return entries, problems


def _write_baseline(path, entries):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        for (token, number), digest in sorted(entries.items()):
            handle.write(f"{token}\t{number}\t{digest}\n")


def _load_exempt_baseline(path):
    entries = set()
    problems = []
    if not os.path.isfile(path):
        return entries, problems
    with open(path, encoding="utf-8") as handle:
        for lineno, raw in enumerate(handle, 1):
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) != 2:
                problems.append(f"{path}:{lineno}: expected 2 tab-separated columns")
                continue
            token, number = fields
            try:
                number = int(number)
            except ValueError:
                problems.append(f"{path}:{lineno}: line is not an integer: {number!r}")
                continue
            key = (os.path.normpath(token), number)
            if key in entries:
                problems.append(f"{path}:{lineno}: duplicate entry {token}:{number}")
                continue
            entries.add(key)
    return entries, problems


def _write_exempt_baseline(path, entries):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        for token, number in sorted(entries):
            handle.write(f"{token}\t{number}\n")


def main():
    parser = argparse.ArgumentParser(description="Doc path:line content drift guard")
    parser.add_argument("--root", required=True)
    parser.add_argument("--update-baseline", action="store_true")
    parser.add_argument("--update-exempt-baseline", action="store_true")
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    baseline_path = os.path.join(root, BASELINE)
    exempt_path = os.path.join(root, EXEMPT_BASELINE)
    refs, exempt_refs = _references(root)
    cache = {}
    problems = []
    baseline, baseline_problems = _load_baseline(baseline_path)
    problems.extend(baseline_problems)
    exempt_baseline, exempt_problems = _load_exempt_baseline(exempt_path)
    problems.extend(exempt_problems)

    if args.update_baseline or args.update_exempt_baseline:
        entries = {}
        if args.update_baseline:
            for (token, number), location in refs.items():
                if not _inside_root(root, token):
                    problems.append(
                        f"{location}: `{token}:{number}` escapes the repository root")
                    continue
                content, error = _line_content(root, token, number, cache)
                if error:
                    problems.append(f"{location}: `{token}:{number}` {error}")
                    continue
                entries[(token, number)] = _sha256(content)
        exempt_entries = set()
        if args.update_exempt_baseline:
            for (token, number), location in exempt_refs.items():
                if not _inside_root(root, token):
                    problems.append(
                        f"{location}: `{token}:{number}` escapes the repository root")
                    continue
                exempt_entries.add((token, number))
        if problems:
            for problem in problems:
                print(f"❌ [{PREFIX}] {problem}")
            return 1
        if args.update_baseline:
            _write_baseline(baseline_path, entries)
            print(f"✅ [{PREFIX}] baseline updated: {len(entries)} reference(s) -> {BASELINE}")
        if args.update_exempt_baseline:
            _write_exempt_baseline(exempt_path, exempt_entries)
            print(f"✅ [{PREFIX}] exempt whitelist updated: {len(exempt_entries)} "
                  f"reference(s) -> {EXEMPT_BASELINE}")
        return 0

    seen = set()
    for key, location in refs.items():
        token, number = key
        seen.add(key)
        if not _inside_root(root, token):
            problems.append(f"{location}: `{token}:{number}` escapes the repository root")
            continue
        content, error = _line_content(root, token, number, cache)
        if error:
            problems.append(f"{location}: `{token}:{number}` {error}")
            continue
        digest = _sha256(content)
        if key not in baseline:
            problems.append(
                f"{location}: `{token}:{number}` has no baseline entry; "
                "review the line and run --update-baseline")
        elif baseline[key] != digest:
            problems.append(
                f"{location}: `{token}:{number}` content changed since baseline "
                "and the citation was not reviewed")
    for key in sorted(set(baseline) - seen):
        token, number = key
        problems.append(
            f"{BASELINE}: stale baseline entry for `{token}:{number}` "
            "(reference no longer exists)")

    exempt_seen = set()
    for key, location in exempt_refs.items():
        token, number = key
        exempt_seen.add(key)
        if not _inside_root(root, token):
            problems.append(f"{location}: `{token}:{number}` escapes the repository root")
            continue
        if key not in exempt_baseline:
            problems.append(
                f"{location}: exempt reference `{token}:{number}` is not registered in "
                f"{EXEMPT_BASELINE}; review and run --update-exempt-baseline")
    for key in sorted(exempt_baseline - exempt_seen):
        token, number = key
        problems.append(
            f"{EXEMPT_BASELINE}: stale exempt whitelist entry for `{token}:{number}` "
            "(reference no longer exists)")

    if problems:
        print(f"❌ [{PREFIX}] {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"✅ [{PREFIX}] {len(refs)} reference(s) match the baseline content")
    return 0


if __name__ == "__main__":
    sys.exit(main())
