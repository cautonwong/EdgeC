#!/usr/bin/env python3
"""厂商 Profile 点表结构校验（免费工具，单文件，需 PyYAML）。

校验 targets/*/mappings/profiles/*.yaml（kind: edge_point_mapping）的
结构子集: 顶层字段、点位必填/唯一、量程与倍率、Modbus 地址范围与重叠、
寄存器位宽与 count 一致。

与 hx 的关系（如实标注）: hx（cautonwong/eureka，外部工具，
.local/<arch>/bin/hx）是点表的权威校验与生成器——出货前必须跑
`hx schema validate <profile>` 并以其结果为准，生成走 `hx schema gen`。
本工具不新造生成器、不替代 hx；它只是在没有 hx 二进制的环境（CI、
厂商预检、二次开发者机器）里先拦住结构层错误。通过本工具 != 通过 hx：
hx 还校验本工具未覆盖的语义（如未知点位名、量纲合法性以 hx schema 为准）。
仓内未出现过的 value_type/access/reg_type/protocol 只警告不报错，
避免把 hx 的完整枚举臆造进本工具；--strict-warnings 可把警告升为失败。

用法:
  python3 tools/free/profile_check.py                 # 校验仓内全部 profiles
  python3 tools/free/profile_check.py targets/iems/mappings/profiles/example_bms.yaml
  python3 tools/free/profile_check.py --root . --strict-warnings
  python3 tools/free/profile_check.py --self-test     # 正例 + 变异负例 + 仓内实测

退出码: 0=通过, 1=校验失败, 2=用法/文件/依赖错误。
"""
import argparse
import copy
import glob
import os
import re
import sys
import tempfile

# 仓内 profiles 实测出现过的取值；之外的取值警告（以 hx schema 为准）。
KNOWN_VALUE_TYPES = {"F64", "U64"}
KNOWN_ACCESS = {"RO", "RW"}
REG_WIDTH = {"U16": 1, "I16": 1, "U32": 2, "I32": 2}  # reg_type -> 寄存器数
KNOWN_PROTOCOLS = {"modbus"}
TOP_KEYS = {"kind", "name", "prefix", "protocol", "schema_version", "points"}
POINT_KEYS = {"handle", "name", "value_type", "access", "scale", "unit",
              "min", "max", "address"}
ADDR_KEYS = {"unit_id", "fc", "addr", "reg_type", "count"}
NAME_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")


def is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def check_doc(doc, where):
    """返回 (errors, warnings) 两个字符串列表。"""
    errors, warnings = [], []

    def err(msg):
        errors.append("%s: %s" % (where, msg))

    def warn(msg):
        warnings.append("%s: %s" % (where, msg))

    if not isinstance(doc, dict):
        return ["%s: 顶层不是映射" % where], []
    for k in sorted(set(doc) - TOP_KEYS):
        warn("未知顶层字段 %r（hx 可能允许元数据，以 hx validate 为准）" % k)
    if doc.get("kind") != "edge_point_mapping":
        err("kind 须为 edge_point_mapping，实得 %r" % doc.get("kind"))
    for k in ("name", "prefix"):
        if not isinstance(doc.get(k), str) or not doc[k]:
            err("%s 须为非空字符串" % k)
    protocol = doc.get("protocol")
    if not isinstance(protocol, str) or not protocol:
        err("protocol 须为非空字符串")
    elif protocol not in KNOWN_PROTOCOLS:
        warn("protocol %r 未在仓内 profiles 出现，跳过协议专属地址检查，"
             "以 hx validate 为准" % protocol)
    if doc.get("schema_version") != 1:
        err("schema_version 须为 1，实得 %r" % doc.get("schema_version"))
    points = doc.get("points")
    if not isinstance(points, list) or not points:
        err("points 须为非空数组")
        return errors, warnings

    handles, names, spans = {}, {}, []
    for i, p in enumerate(points):
        at = "points[%d]" % i
        if not isinstance(p, dict):
            err("%s 不是映射" % at)
            continue
        for k in sorted(set(p) - POINT_KEYS):
            warn("%s 未知字段 %r（元数据以 hx validate 为准）" % (at, k))
        for k in sorted(POINT_KEYS - set(p)):
            err("%s 缺必填字段 %s" % (at, k))
        if POINT_KEYS - set(p):
            continue
        handle, name = p["handle"], p["name"]
        if not is_int(handle) or handle <= 0:
            err("%s handle 须为正整数，实得 %r" % (at, handle))
        elif handle in handles:
            err("%s handle %d 与 points[%d] 重复" % (at, handle, handles[handle]))
        else:
            handles[handle] = i
        if not isinstance(name, str) or not NAME_RE.match(name or ""):
            err("%s name 须为 UPPER_SNAKE，实得 %r" % (at, name))
        elif name in names:
            err("%s name %s 与 points[%d] 重复" % (at, name, names[name]))
        else:
            names[name] = i
        if not isinstance(p["value_type"], str) or not p["value_type"]:
            err("%s value_type 须为非空字符串" % at)
        elif p["value_type"] not in KNOWN_VALUE_TYPES:
            warn("%s value_type %r 未在仓内 profiles 出现，以 hx 为准"
                 % (at, p["value_type"]))
        if p["access"] not in KNOWN_ACCESS:
            if isinstance(p["access"], str) and p["access"]:
                warn("%s access %r 未在仓内 profiles 出现，以 hx 为准"
                     % (at, p["access"]))
            else:
                err("%s access 须为非空字符串" % at)
        if not is_num(p["scale"]) or p["scale"] == 0:
            err("%s scale 须为非零数，实得 %r" % (at, p["scale"]))
        if not isinstance(p["unit"], str):
            err("%s unit 须为字符串（无量纲写 \"\"）" % at)
        if not is_num(p["min"]) or not is_num(p["max"]):
            err("%s min/max 须为数" % at)
        elif p["min"] > p["max"]:
            err("%s min %r > max %r" % (at, p["min"], p["max"]))

        addr = p["address"]
        if not isinstance(addr, dict):
            err("%s address 须为映射（每点必须有协议地址）" % at)
            continue
        if protocol != "modbus":
            continue
        for k in sorted(ADDR_KEYS - set(addr)):
            err("%s address 缺字段 %s" % (at, k))
        if ADDR_KEYS - set(addr):
            continue
        unit_id, fc, reg_addr = addr["unit_id"], addr["fc"], addr["addr"]
        reg_type, count = addr["reg_type"], addr["count"]
        if not is_int(unit_id) or not 1 <= unit_id <= 247:
            err("%s unit_id 须为 1..247，实得 %r" % (at, unit_id))
        if not is_int(fc) or not 1 <= fc <= 127:
            err("%s fc 须为 1..127，实得 %r" % (at, fc))
        if not is_int(count) or count < 1:
            err("%s count 须为正整数，实得 %r" % (at, count))
            count = None
        if not is_int(reg_addr) or not 0 <= reg_addr <= 65535:
            err("%s addr 须为 0..65535，实得 %r" % (at, reg_addr))
            reg_addr = None
        if reg_addr is not None and count is not None \
                and reg_addr + count > 65536:
            err("%s addr+count 超出 65536" % at)
        if reg_type in REG_WIDTH:
            if count is not None and count != REG_WIDTH[reg_type]:
                err("%s reg_type %s 须 count=%d，实得 %r"
                    % (at, reg_type, REG_WIDTH[reg_type], count))
        else:
            warn("%s reg_type %r 未在仓内 profiles 出现，位宽未核，以 hx 为准"
                 % (at, reg_type))
        if is_int(unit_id) and is_int(fc) and reg_addr is not None \
                and count is not None:
            spans.append((unit_id, fc, reg_addr, reg_addr + count, i))

    spans.sort()
    widest = {}  # (unit_id, fc) -> (max_end, start, point_index)
    for unit_id, fc, start, end, i in spans:
        prev = widest.get((unit_id, fc))
        if prev is not None and start < prev[0]:
            err("points[%d] 与 points[%d] 地址重叠 (unit_id=%d fc=%d "
                "[%d,%d) vs [%d,%d))"
                % (prev[2], i, unit_id, fc, prev[1], prev[0], start, end))
        if prev is None or end > prev[0]:
            widest[(unit_id, fc)] = (end, start, i)
    return errors, warnings


def load_yaml(path):
    try:
        import yaml
    except ImportError:
        print("需要 PyYAML: pip install pyyaml（仓内 requirements.txt 已含）",
              file=sys.stderr)
        raise SystemExit(2)
    with open(path, encoding="utf-8") as f:
        return yaml.safe_load(f)


def check_file(path):
    try:
        doc = load_yaml(path)
    except SystemExit:
        raise
    except Exception as exc:  # yaml 解析错误等
        return ["%s: 解析失败 %s" % (path, exc)], []
    return check_doc(doc, path)


def default_root():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.normpath(os.path.join(here, "..", ".."))
    return root if os.path.isdir(os.path.join(root, "targets")) else "."


def find_profiles(root):
    return sorted(glob.glob(os.path.join(
        root, "targets", "*", "mappings", "profiles", "*.yaml")))


VALID = {
    "kind": "edge_point_mapping", "name": "demo_map", "prefix": "demo",
    "protocol": "modbus", "schema_version": 1,
    "points": [
        {"handle": 1, "name": "DEMO_VOLTAGE", "value_type": "F64",
         "access": "RO", "scale": 0.1, "unit": "V", "min": 0.0, "max": 1500.0,
         "address": {"unit_id": 1, "fc": 3, "addr": 0,
                     "reg_type": "U16", "count": 1}},
        {"handle": 2, "name": "DEMO_POWER", "value_type": "F64",
         "access": "RW", "scale": 0.1, "unit": "kW", "min": -100.0,
         "max": 100.0,
         "address": {"unit_id": 1, "fc": 3, "addr": 1,
                     "reg_type": "I32", "count": 2}},
    ],
}


def self_test(root):
    failures = []

    def expect(label, cond):
        print("  %s %s" % ("✅" if cond else "❌", label))
        if not cond:
            failures.append(label)

    errors, warnings = check_doc(copy.deepcopy(VALID), "fixture")
    expect("正例通过且无警告", errors == [] and warnings == [])

    def mutated(label, mutate, needle):
        doc = copy.deepcopy(VALID)
        mutate(doc)
        errors, _ = check_doc(doc, "fixture")
        expect("负例 %s 被拒" % label,
               any(needle in e for e in errors))

    mutated("kind 错误", lambda d: d.update(kind="other"), "kind")
    mutated("schema_version 错误", lambda d: d.update(schema_version=2),
            "schema_version")
    mutated("points 为空", lambda d: d.update(points=[]), "points")
    mutated("handle 重复",
            lambda d: d["points"][1].update(handle=1), "handle 1")
    mutated("name 重复",
            lambda d: d["points"][1].update(name="DEMO_VOLTAGE"), "重复")
    mutated("name 非 UPPER_SNAKE",
            lambda d: d["points"][0].update(name="demoVoltage"), "UPPER_SNAKE")
    mutated("scale 为 0", lambda d: d["points"][0].update(scale=0), "scale")
    mutated("min>max", lambda d: d["points"][0].update(min=2000.0), "min")
    mutated("缺 address 字段",
            lambda d: d["points"][0]["address"].pop("addr"), "缺字段 addr")
    mutated("unit_id 越界",
            lambda d: d["points"][0]["address"].update(unit_id=0), "unit_id")
    mutated("count 与位宽不符",
            lambda d: d["points"][1]["address"].update(count=1), "count=2")
    mutated("地址重叠",
            lambda d: d["points"][1]["address"].update(addr=0), "地址重叠")
    mutated("addr+count 越界",
            lambda d: d["points"][0]["address"].update(addr=65536), "addr")

    doc = copy.deepcopy(VALID)
    doc["points"][0]["value_type"] = "F32"
    errors, warnings = check_doc(doc, "fixture")
    expect("未见过的 value_type 只警告不报错",
           errors == [] and len(warnings) == 1)

    doc = copy.deepcopy(VALID)
    doc["protocol"] = "canopen"
    for p in doc["points"]:
        p["address"] = {"index": 0x6000, "subindex": 1}
    errors, warnings = check_doc(doc, "fixture")
    expect("非 Modbus 协议不查 Modbus 地址字段、只警告",
           errors == [] and any("protocol" in w for w in warnings))

    doc = copy.deepcopy(VALID)
    doc["points"].append(copy.deepcopy(doc["points"][0]))
    doc["points"][2].update(handle=3, name="DEMO_CURRENT")
    doc["points"][0]["address"].update(reg_type="U64", count=4)  # [0,4)
    doc["points"][1]["address"].update(
        addr=1, reg_type="U16", count=1)  # [1,2)
    doc["points"][2]["address"].update(addr=2)  # [2,3)
    errors, _ = check_doc(doc, "fixture")
    expect("宽区间与后续两区间重叠全部报告",
           sum("地址重叠" in e for e in errors) == 2)

    with tempfile.TemporaryDirectory(prefix="profile-check-") as tmp:
        bad = os.path.join(tmp, "bad.yaml")
        with open(bad, "w", encoding="utf-8") as f:
            f.write("kind: [unclosed\n")
        errors, _ = check_file(bad)
        expect("坏 YAML 被拒", len(errors) == 1 and "解析失败" in errors[0])

    profiles = find_profiles(root)
    expect("仓内 profiles 存在（实测 %d 份）" % len(profiles), bool(profiles))
    for path in profiles:
        errors, warnings = check_file(path)
        expect("仓内 %s 通过（警告 %d）"
               % (os.path.relpath(path, root), len(warnings)), errors == [])
        for e in errors:
            print("    " + e)

    if failures:
        print("❌ profile_check --self-test 失败 %d 项" % len(failures))
        return 1
    print("✅ profile_check --self-test 全部通过"
          "（结构子集；出货以 hx schema validate 为准）")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="厂商 Profile 点表结构校验（hx 的结构子集预检）")
    parser.add_argument("files", nargs="*", help="profile YAML（默认仓内全部）")
    parser.add_argument("--root", default=None, help="仓库根（默认按脚本位置推）")
    parser.add_argument("--strict-warnings", action="store_true",
                        help="警告也算失败")
    parser.add_argument("--self-test", action="store_true", help="自检后退出")
    args = parser.parse_args(argv)

    root = args.root or default_root()
    if args.self_test:
        return self_test(root)
    files = args.files or find_profiles(root)
    if not files:
        print("未找到 profile: %s/targets/*/mappings/profiles/*.yaml" % root,
              file=sys.stderr)
        return 2
    total_errors = total_warnings = 0
    for path in files:
        if not os.path.exists(path):
            print("文件不存在: %s" % path, file=sys.stderr)
            return 2
        errors, warnings = check_file(path)
        total_errors += len(errors)
        total_warnings += len(warnings)
        for w in warnings:
            print("⚠️ " + w)
        for e in errors:
            print("❌ " + e)
        if not errors:
            print("✅ %s 结构校验通过（警告 %d）" % (path, len(warnings)))
    print("共 %d 份 profile，错误 %d，警告 %d。"
          "注: 结构子集预检，出货以 hx schema validate 为准。"
          % (len(files), total_errors, total_warnings))
    if total_errors or (args.strict_warnings and total_warnings):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
