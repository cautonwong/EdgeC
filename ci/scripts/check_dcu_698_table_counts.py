#!/usr/bin/env python3
"""D-43：698 对象表、Class 20 ACL 与 Class 8 参数白名单共用一份被校验的期望。

三张 C 表仍是运行期真相；`tests/fixtures/dcu_698_table_counts.h` 只声明期望值：
C 测试把运行期表对照它，本脚本把 `DCU_698_PARAM_OIS`、`k_objects[]` 的计数与
5 份现行文档的计数陈述对照它。默认 `--check`；`--write` 从声明头重写文档数字。
"""

import argparse
import os
import re
import sys

TAG = "[DCU_698_TABLE_COUNTS]"
HEADER = "tests/fixtures/dcu_698_table_counts.h"
PARAM_H = "targets/dcu/app/dcu_698_param.h"
APPCONN_C = "targets/dcu/app/dcu_698_appconn.c"
OBJECT_MODEL_DOC = "docs/design/DCU_698_OBJECT_MODEL.md"

SCALARS = (
    "DCU_698_OBJECT_ROWS",
    "DCU_698_ACL_OBJECTS",
    "DCU_698_PARAM_OIS_COUNT",
    "DCU_698_ACL_ENCODED_BYTES",
)
PLACEHOLDER = re.compile(r"\{([a-z_]+)\}")
NUMBER = r"(-?\d+|0x[0-9A-Fa-f]+)"


def _read(root, rel):
    with open(os.path.join(root, rel), encoding="utf-8") as handle:
        return handle.read()


def _define_body(text, name):
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if not re.match(rf"#define\s+{re.escape(name)}\b", line):
            continue
        body = [line]
        cursor = index
        while body[-1].rstrip().endswith("\\") and cursor + 1 < len(lines):
            cursor += 1
            body.append(lines[cursor])
        return "\n".join(body)
    return None


def _macro_entries(body):
    return [int(value, 16) for value in re.findall(r"X\(0x([0-9A-Fa-f]+)\)", body)]


def _load_counts(root):
    errors = []
    header = _read(root, HEADER)
    counts = {}
    for name in SCALARS:
        body = _define_body(header, name)
        match = re.search(rf"#define\s+{name}\s+(\d+)\b", body or "")
        if match is None:
            errors.append(f"{TAG} {HEADER}: missing macro {name}")
        else:
            counts[name] = int(match.group(1))

    excluded_body = _define_body(header, "DCU_698_ACL_EXCLUDED_OIS")
    if excluded_body is None:
        errors.append(f"{TAG} {HEADER}: missing macro DCU_698_ACL_EXCLUDED_OIS")
        excluded = []
    else:
        excluded = _macro_entries(excluded_body)

    param_body = _define_body(_read(root, PARAM_H), "DCU_698_PARAM_OIS")
    if param_body is None:
        errors.append(f"{TAG} {PARAM_H}: missing macro DCU_698_PARAM_OIS")
        param_ois = []
    else:
        param_ois = _macro_entries(param_body)

    appconn_text = _read(root, APPCONN_C)
    table = re.search(r"static const acl_object_t k_objects\[\] = \{(.*?)\n\};",
                      appconn_text, re.S)
    if table is None:
        errors.append(f"{TAG} {APPCONN_C}: k_objects[] not found")
        handwritten = None
    else:
        body = re.sub(r"/\*.*?\*/", "", table.group(1), flags=re.S)
        handwritten = len(re.findall(r"\{0x[0-9A-Fa-f]{4},", body))

    return counts, excluded, param_ois, handwritten, errors


def _arithmetic_checks(counts, excluded, param_ois, handwritten):
    errors = []
    if len(excluded) != len(set(excluded)):
        errors.append(f"{TAG} {HEADER}: DCU_698_ACL_EXCLUDED_OIS has duplicate OIs")
    if len(param_ois) != len(set(param_ois)):
        errors.append(f"{TAG} {PARAM_H}: DCU_698_PARAM_OIS has duplicate OIs")
    if not errors and "DCU_698_PARAM_OIS_COUNT" in counts:
        if len(param_ois) != counts["DCU_698_PARAM_OIS_COUNT"]:
            errors.append(
                f"{TAG} {PARAM_H}: DCU_698_PARAM_OIS has {len(param_ois)} OIs, "
                f"declared {counts['DCU_698_PARAM_OIS_COUNT']}")
    if len(errors) == 0 and handwritten is not None:
        objects = counts["DCU_698_OBJECT_ROWS"]
        acl = counts["DCU_698_ACL_OBJECTS"]
        params = counts["DCU_698_PARAM_OIS_COUNT"]
        if objects != acl + len(excluded):
            errors.append(
                f"{TAG} arithmetic: object rows {objects} != ACL {acl} + "
                f"excluded {len(excluded)}")
        if acl != handwritten + params:
            errors.append(
                f"{TAG} arithmetic: ACL {acl} != handwritten {handwritten} + "
                f"param OIs {params}")
    return errors


def _statements(values):
    n = str(values["objects"])
    a = str(values["acl"])
    h = str(values["handwritten"])
    p = str(values["param"])
    e = str(values["excluded"])
    b = str(values["bytes"])
    f = str(values["frame"])
    written = str(values["acl_hex"])
    return [
        ("docs/design/DCU_698_OBJECT_MODEL.md",
         "表当前 {n} 行（`dcu_698_object_count()`）", {"n": n}),
        ("docs/design/DCU_698_OBJECT_MODEL.md",
         "对象表：**{n}** 行（`dcu_698_object_count()`）", {"n": n}),
        ("docs/design/DCU_698_OBJECT_MODEL.md",
         "Class 20 ACL：**{n}** 个对象（{h} 个手写行 + {p} 个 "
         "`DCU_698_PARAM_OIS` 生成行）", {"n": a, "h": h, "p": p}),
        ("docs/design/DCU_698_OBJECT_MODEL.md",
         "有对象行但**不进 ACL** 的 {n} 个 OI", {"n": e}),
        ("docs/design/DCU_698_OBJECT_MODEL.md",
         "{n} 项列表当前编码 {b} 字节（A-XDR 长格式头 `0x81 {len_hi}`，",
         {"n": a, "b": b, "len_hi": written}),
        ("docs/design/DCU_698_OBJECT_MODEL.md",
         "{n} 项对象列表 {b} B 加 22 B 帧是 {f} B", {"n": a, "b": b, "f": f}),
        ("targets/dcu/CONTEXT.md",
         "（**{n}** 行，含 {p} 个 Class 8 白名单参数 OI）", {"n": n, "p": p}),
        ("targets/dcu/CONTEXT.md", "广告 **{n}** 个对象", {"n": a}),
        ("docs/design/DOMAIN_CONTEXT_MAP.md",
         "`dcu_698_object_t`（{n} 行）、Class 20 ACL（{a} 对象）",
         {"n": n, "a": a}),
        ("docs/architecture/05-northbound.md", "当前 {n} 行，测试断言", {"n": n}),
        ("docs/architecture/05-northbound.md", "当前 {n} 项，测试断言", {"n": a}),
        ("docs/architecture/06-product-domains.md", "当前 {n} 行，测试断言", {"n": n}),
        ("docs/architecture/06-product-domains.md", "当前 {n} 项，测试断言", {"n": a}),
    ]


def _compile(template):
    names = []
    parts = []
    offset = 0
    for match in PLACEHOLDER.finditer(template):
        names.append(match.group(1))
        parts.append(re.escape(template[offset:match.start()]))
        parts.append(NUMBER)
        offset = match.end()
    parts.append(re.escape(template[offset:]))
    return re.compile("".join(parts)), names


def _check_documents(root, values, write):
    errors = []
    for rel, template, expected in _statements(values):
        try:
            text = _read(root, rel)
        except OSError:
            errors.append(f"{TAG} {rel}: missing file")
            continue
        pattern, names = _compile(template)
        matches = list(pattern.finditer(text))
        if len(matches) != 1:
            errors.append(
                f"{TAG} {rel}: statement appears {len(matches)} times, "
                f"expected once: {template}")
            continue
        match = matches[0]
        drift = [
            f"{name}={got} (want {expected[name]})"
            for name, got in zip(names, match.groups())
            if int(got, 0) != int(expected[name], 0)
        ]
        if not drift:
            continue
        if not write:
            errors.append(
                f"{TAG} {rel}: statement count mismatch: {', '.join(drift)}: {template}")
            continue
        with open(os.path.join(root, rel), "w", encoding="utf-8") as handle:
            handle.write(text[:match.start()] + template.format(**expected) +
                         text[match.end():])
        print(f"{TAG} {rel}: wrote {', '.join(drift)}")
    return errors


def _check_reference(root):
    text = _read(root, OBJECT_MODEL_DOC)
    errors = []
    if "没有脚本比对" in text:
        errors.append(f"{TAG} {OBJECT_MODEL_DOC}: still claims there is no "
                      f"k_objects/g_objects cross-check")
    if "check_dcu_698_table_counts.py" not in text:
        errors.append(f"{TAG} {OBJECT_MODEL_DOC}: does not reference "
                      f"check_dcu_698_table_counts.py")
    return errors


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="verify only (default)")
    mode.add_argument("--write", action="store_true",
                      help="rewrite the checked document numbers from the header")
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    counts, excluded, param_ois, handwritten, errors = _load_counts(root)
    errors.extend(_arithmetic_checks(counts, excluded, param_ois, handwritten))
    if errors:
        for error in errors:
            print(error)
        return 1

    values = {
        "objects": counts["DCU_698_OBJECT_ROWS"],
        "acl": counts["DCU_698_ACL_OBJECTS"],
        "param": counts["DCU_698_PARAM_OIS_COUNT"],
        "bytes": counts["DCU_698_ACL_ENCODED_BYTES"],
        "frame": counts["DCU_698_ACL_ENCODED_BYTES"] + 22,
        "handwritten": handwritten,
        "excluded": len(excluded),
    }
    if values["acl"] > 0xFF:
        print(f"{TAG} {HEADER}: the 0x81 long-format template only covers "
              f"< 256 ACL objects")
        return 1
    values["acl_hex"] = f"0x{values['acl']:02X}"

    errors = _check_documents(root, values, args.write)
    errors.extend(_check_reference(root))
    if errors:
        for error in errors:
            print(error)
        return 1
    if args.write:
        print(f"{TAG} documents match {HEADER}")
    else:
        print(f"{TAG} object rows {values['objects']}, ACL {values['acl']} "
              f"({values['handwritten']} handwritten + {values['param']} param), "
              f"encoded {values['bytes']} B; documents match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
