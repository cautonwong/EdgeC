#!/usr/bin/env python3
"""SoC 预认证台账校验（纯标准库）。

硬规则（防「无证据宣称支持」）:
- reference-designs.md 表格行 tier 须为 supported/community/wip；
- supported/community 行证据列须链接到 catalog/soc/evidence/<board>/
  且该目录含 summary.md + checklist.md；
- evidence/ 下每个板卡目录须含 summary.md + checklist.md；
- evidence-template/board-template/ 模板须含 summary.md + checklist.md。

用法:
  python3 catalog/soc/check_soc.py --root .
  python3 catalog/soc/check_soc.py --root . --selftest  # 变异负例 + 实测
退出码: 0=通过, 1=校验失败, 2=用法/文件错误。
"""
import argparse
import os
import re
import sys
import tempfile

TIERS = {"supported", "community", "wip"}
LINK_RE = re.compile(r"\((evidence/[^)\s]+)\)")


def parse_rows(text):
    """解析 reference-designs.md 的 SoC 表：6 列，tier 在第 4 列。"""
    rows = []
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith("|") or not line.endswith("|"):
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if len(cells) != 6 or cells[0] in ("SoC", "---") \
                or set(cells[0]) <= {"-", " "}:
            continue
        rows.append(cells)
    return rows


def check_tree(soc_dir):
    errors = []
    designs = os.path.join(soc_dir, "reference-designs.md")
    if not os.path.exists(designs):
        return ["缺 reference-designs.md: %s" % designs]
    with open(designs, encoding="utf-8") as f:
        rows = parse_rows(f.read())
    if not rows:
        errors.append("reference-designs.md 未解析到 SoC 表格行")
    for soc, _spec, _use, tier, evidence, _note in rows:
        if tier not in TIERS:
            errors.append("%s: tier %r 不合法（须 supported/community/wip）"
                          % (soc, tier))
            continue
        link = LINK_RE.search(evidence)
        if tier in ("supported", "community"):
            if not link:
                errors.append("%s: tier=%s 须在证据列链接 "
                              "evidence/<board>/，实得 %r" % (soc, tier, evidence))
                continue
            board_dir = os.path.join(soc_dir, link.group(1))
            for name in ("summary.md", "checklist.md"):
                if not os.path.exists(os.path.join(board_dir, name)):
                    errors.append("%s: 证据目录 %s 缺 %s"
                                  % (soc, link.group(1), name))
        elif link and not os.path.isdir(os.path.join(soc_dir, link.group(1))):
            errors.append("%s: 证据链接指向不存在的目录 %s"
                          % (soc, link.group(1)))

    evidence_root = os.path.join(soc_dir, "evidence")
    if os.path.isdir(evidence_root):
        for board in sorted(os.listdir(evidence_root)):
            board_dir = os.path.join(evidence_root, board)
            if not os.path.isdir(board_dir):
                continue
            for name in ("summary.md", "checklist.md"):
                if not os.path.exists(os.path.join(board_dir, name)):
                    errors.append("evidence/%s 缺 %s" % (board, name))

    template = os.path.join(soc_dir, "evidence-template", "board-template")
    for name in ("summary.md", "checklist.md"):
        if not os.path.exists(os.path.join(template, name)):
            errors.append("evidence-template/board-template 缺 %s" % name)
    return errors


HEADER = ("| SoC | 规格大类（UNCHECKED） | 典型用途 | tier | 证据 | 备注 |\n"
          "|---|---|---|---|---|---|\n")


def self_test(root):
    failures = []

    def expect(label, cond):
        print("  %s %s" % ("✅" if cond else "❌", label))
        if not cond:
            failures.append(label)

    def make_tree(tmp, row, boards=()):
        soc = os.path.join(tmp, "soc")
        template = os.path.join(soc, "evidence-template", "board-template")
        os.makedirs(template)
        for name in ("summary.md", "checklist.md"):
            open(os.path.join(template, name), "w").close()
        with open(os.path.join(soc, "reference-designs.md"), "w",
                  encoding="utf-8") as f:
            f.write(HEADER + row + "\n")
        for board, files in boards:
            board_dir = os.path.join(soc, "evidence", board)
            os.makedirs(board_dir)
            for name in files:
                open(os.path.join(board_dir, name), "w").close()
        return soc

    with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
        soc = make_tree(tmp, "| RK3568 | 大类 | 网关 | wip | — | |")
        expect("正例 wip 无证据通过", check_tree(soc) == [])

    with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
        soc = make_tree(
            tmp,
            "| RK3588 | 大类 | 网关 | supported | "
            "[证据](evidence/vendor-rk3588/) | |",
            boards=[("vendor-rk3588", ("summary.md", "checklist.md"))])
        expect("正例 supported 带齐全证据通过", check_tree(soc) == [])

    for label, row, boards, needle in (
        ("tier 不合法", "| RK3568 | 大类 | 网关 | stable | — | |",
         (), "tier"),
        ("supported 无证据链接", "| RK3568 | 大类 | 网关 | supported | — | |",
         (), "须在证据列链接"),
        ("community 证据目录缺 checklist",
         "| RK3568 | 大类 | 网关 | community | "
         "[证据](evidence/vendor-rk3568/) | |",
         (("vendor-rk3568", ("summary.md",)),), "缺 checklist.md"),
        ("wip 证据链接指向不存在目录",
         "| RK3568 | 大类 | 网关 | wip | [证据](evidence/nope/) | |",
         (), "不存在的目录"),
        ("evidence 板卡目录缺 summary",
         "| RK3568 | 大类 | 网关 | wip | — | |",
         (("vendor-x", ("checklist.md",)),), "缺 summary.md"),
    ):
        with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
            soc = make_tree(tmp, row, boards)
            errors = check_tree(soc)
            expect("负例 %s 被拒" % label,
                   any(needle in e for e in errors))

    live = os.path.join(root, "catalog", "soc")
    errors = check_tree(live)
    expect("仓内 catalog/soc 台账通过", errors == [])
    for e in errors:
        print("    " + e)

    if failures:
        print("❌ check_soc --selftest 失败 %d 项" % len(failures))
        return 1
    print("✅ check_soc --selftest 全部通过")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description="SoC 预认证台账校验")
    parser.add_argument("--root", default=".", help="仓库根")
    parser.add_argument("--selftest", action="store_true", help="自检后退出")
    args = parser.parse_args(argv)
    if args.selftest:
        return self_test(args.root)
    errors = check_tree(os.path.join(args.root, "catalog", "soc"))
    for e in errors:
        print("❌ " + e)
    if errors:
        print("check_soc 失败 %d 项" % len(errors))
        return 1
    print("✅ check_soc 台账校验通过（tier/证据纪律）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
