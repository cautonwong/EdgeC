#!/usr/bin/env python3
"""SoC 预认证台账校验（纯标准库）。

硬规则（防「无证据宣称支持」）:
- reference-designs.md 表格行 tier 须为 supported/community/wip；
- supported/community 行证据列须链接到 catalog/soc/evidence/<board>/
  且该目录含 summary.md + checklist.md；
- supported/community 的 evidence/<board>/logs/ 须存在且至少含 1 个
  非 .gitkeep 文件（原始日志不得为空壳）；
- supported/community 的 summary.md 核心元信息（板卡/SoC/内核/
  EdgeC commit/维护人）须齐全且不得含 UNCHECKED（空白模板复制
  改 tier 不得过关）；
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
# summary.md 核心元信息：显示名 -> 行首标签须含的关键词（与模板行对应）
CORE_SUMMARY_FIELDS = ("板卡", "SoC", "内核", "EdgeC commit", "维护人")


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


def check_evidence_hard(soc, tier, link_path, board_dir):
    """supported/community 硬校验: logs 非空壳 + summary 核心元信息已填。"""
    errors = []
    logs_dir = os.path.join(board_dir, "logs")
    has_log = False
    if os.path.isdir(logs_dir):
        for dirpath, _dirnames, filenames in os.walk(logs_dir):
            if any(name != ".gitkeep" for name in filenames):
                has_log = True
                break
    if not has_log:
        errors.append("%s: tier=%s 证据目录 %s 的 logs/ 须存在且至少含 "
                      "1 个非 .gitkeep 文件" % (soc, tier, link_path))

    summary = os.path.join(board_dir, "summary.md")
    if os.path.exists(summary):
        with open(summary, encoding="utf-8") as f:
            text = f.read()
        rows = []
        for line in text.splitlines():
            line = line.strip()
            if not line.startswith("|") or not line.endswith("|"):
                continue
            cells = [c.strip() for c in line.strip("|").split("|")]
            if len(cells) >= 2 and cells[0] not in ("项", "---") \
                    and not set(cells[0]) <= {"-", " "}:
                rows.append((cells[0], "|".join(cells[1:])))
        for field in CORE_SUMMARY_FIELDS:
            values = [v for label, v in rows if field in label]
            if not values:
                errors.append("%s: tier=%s summary.md 缺核心元信息「%s」"
                              % (soc, tier, field))
            elif any("UNCHECKED" in v.upper() for v in values):
                errors.append("%s: tier=%s summary.md 核心元信息「%s」"
                              "含 UNCHECKED，未实测填写不得宣称 %s"
                              % (soc, tier, field, tier))
    return errors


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
            errors.extend(check_evidence_hard(soc, tier, link.group(1),
                                              board_dir))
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

# 已实测填写的 summary（核心元信息齐全、无 UNCHECKED）
VALID_SUMMARY = (
    "| 项 | 值 |\n|---|---|\n"
    "| 板卡（厂商/型号/版本） | Vendor RK3588 EVB v1.0 |\n"
    "| SoC | RK3588 |\n"
    "| 内核版本 | 6.1.0 |\n"
    "| EdgeC commit | 0123456789abcdef |\n"
    "| 执行人 / 维护人（GitHub ID） | someuser |\n")
# 空白模板原样复制（核心元信息全 UNCHECKED），与 board-template 同形
TEMPLATE_SUMMARY = (
    "| 项 | 值 |\n|---|---|\n"
    "| 板卡（厂商/型号/版本） | UNCHECKED |\n"
    "| SoC | UNCHECKED |\n"
    "| 镜像（发行版/版本/来源） | UNCHECKED |\n"
    "| 内核版本 | UNCHECKED |\n"
    "| EdgeC commit | UNCHECKED |\n"
    "| 测试日期 | UNCHECKED |\n"
    "| 执行人 / 维护人（GitHub ID） | UNCHECKED |\n"
    "| 申请 tier | wip / community / supported（三选一） |\n"
    "| 结论 | UNCHECKED（一句话） |\n")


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
            # files: 文件名序列（空文件）或 {相对路径: 内容}（可含 logs/）
            items = files.items() if isinstance(files, dict) \
                else [(name, "") for name in files]
            for name, content in items:
                path = os.path.join(board_dir, name)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w", encoding="utf-8") as f:
                    f.write(content)
        return soc

    with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
        soc = make_tree(tmp, "| RK3568 | 大类 | 网关 | wip | — | |")
        expect("正例 wip 无证据通过", check_tree(soc) == [])

    with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
        soc = make_tree(
            tmp,
            "| RK3588 | 大类 | 网关 | supported | "
            "[证据](evidence/vendor-rk3588/) | |",
            boards=[("vendor-rk3588", {
                "summary.md": VALID_SUMMARY,
                "checklist.md": "",
                "logs/boot.log": "boot ok\n",
            })])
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
        ("supported logs 只有 .gitkeep",
         "| RK3588 | 大类 | 网关 | supported | "
         "[证据](evidence/vendor-rk3588/) | |",
         (("vendor-rk3588", {"summary.md": VALID_SUMMARY,
                             "checklist.md": "",
                             "logs/.gitkeep": ""}),),
         "logs/ 须存在且至少含 1 个非 .gitkeep 文件"),
        ("community 无 logs 目录",
         "| RK3588 | 大类 | 网关 | community | "
         "[证据](evidence/vendor-rk3588/) | |",
         (("vendor-rk3588", {"summary.md": VALID_SUMMARY,
                             "checklist.md": ""}),),
         "logs/ 须存在且至少含 1 个非 .gitkeep 文件"),
        ("supported summary 核心元信息含 UNCHECKED",
         "| RK3588 | 大类 | 网关 | supported | "
         "[证据](evidence/vendor-rk3588/) | |",
         (("vendor-rk3588",
           {"summary.md": VALID_SUMMARY.replace("6.1.0", "UNCHECKED"),
            "checklist.md": "",
            "logs/boot.log": "boot ok\n"}),),
         "核心元信息「内核」含 UNCHECKED"),
        ("community summary 缺核心元信息行",
         "| RK3588 | 大类 | 网关 | community | "
         "[证据](evidence/vendor-rk3588/) | |",
         (("vendor-rk3588",
           {"summary.md": VALID_SUMMARY.replace(
               "| EdgeC commit | 0123456789abcdef |\n", ""),
            "checklist.md": "",
            "logs/boot.log": "boot ok\n"}),),
         "缺核心元信息「EdgeC commit」"),
    ):
        with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
            soc = make_tree(tmp, row, boards)
            errors = check_tree(soc)
            expect("负例 %s 被拒" % label,
                   any(needle in e for e in errors))

    # 负例: 空白模板原样复制（summary 全 UNCHECKED + logs 只有
    # .gitkeep）只改 tier 为 supported，必须被 logs 与 UNCHECKED
    # 两道硬校验同时拒绝。
    with tempfile.TemporaryDirectory(prefix="check-soc-") as tmp:
        soc = make_tree(
            tmp,
            "| RK3588 | 大类 | 网关 | supported | "
            "[证据](evidence/vendor-rk3588/) | |",
            boards=[("vendor-rk3588", {
                "summary.md": TEMPLATE_SUMMARY,
                "checklist.md": "",
                "logs/.gitkeep": "",
            })])
        errors = check_tree(soc)
        expect("负例 复制空白模板标 supported 被拒（logs+UNCHECKED）",
               any("非 .gitkeep" in e for e in errors)
               and sum("含 UNCHECKED" in e for e in errors)
               == len(CORE_SUMMARY_FIELDS))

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
