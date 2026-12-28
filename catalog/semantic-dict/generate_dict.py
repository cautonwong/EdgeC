#!/usr/bin/env python3
"""从仓内现有代码抽取中文协议语义字典 v1（不编造：抽不到的字段为 null）。

来源（均为仓内既有事实源，本脚本只读）：
- DL/T 698.45: targets/dcu/mappings/dcu_698_registry.yaml（对象表单一事实源，
  含 OI、接口类、ACL 属性/方法权限、doc 中文名/单位/换算）。注：历史文档
  中的「126 对象 ACL」已漂移，当前注册表 ACL 广告数为脚本实测值。
- DL/T 645-2007: targets/dcu/app/dcu_698_rules.c 种子表（DI、倍率、长度），
  中文名经 dcu_router.h 的 OAD 定义交叉引用 698 对象名；交叉不到则为 null。
- DLMS/COSEM: contracts/idl/dlms_cosem_objects.idl 与
  contracts/idl/dlms_bluebook_objects.idl 的 OBIS 矩阵。该矩阵为组合生成的
  英文条目、无中文名、未经设备验证，单独输出到 dlms-idl-unchecked.json，
  verification=UNCHECKED，不与已核条目混计。该 3.2MB 生成物不入库，
  仅 --with-dlms-unchecked 时按需生成到 --out-dir。

用法: python3 catalog/semantic-dict/generate_dict.py [--root .]
      python3 catalog/semantic-dict/generate_dict.py --root . --check
        # 漂移检查: dict.json/index.json 与 698/645 源码不一致即红
      python3 catalog/semantic-dict/generate_dict.py --with-dlms-unchecked --out-dir /tmp/d
依赖: PyYAML（requirements.txt 已声明）。
"""
import argparse
import json
import os
import re
import sys

SCHEMA_VERSION = 1
REGISTRY = "targets/dcu/mappings/dcu_698_registry.yaml"
RULES_C = "targets/dcu/app/dcu_698_rules.c"
ROUTER_H = "targets/dcu/app/dcu_router.h"
DLMS_IDLS = ("contracts/idl/dlms_cosem_objects.idl",
             "contracts/idl/dlms_bluebook_objects.idl")

_LABEL_TAILS = {"电能量", "最大需量值", "数值"}
_CUT_RE = re.compile(
    r"\s+属性\s*\d|\s+方法\s*\d|\s+数据类型|\s+统计周期|∷|；|;")


def parse_698_doc(doc):
    """从注册表 doc 串抽中文名/单位/换算指数/数据类型；抽不到返回 None。"""
    name = _CUT_RE.split(doc, maxsplit=1)[0].strip()
    toks = name.split()
    if len(toks) > 1 and (toks[-1] in _LABEL_TAILS or toks[-1] == toks[-2]
                          or toks[-1].endswith("事件单元")):
        name = " ".join(toks[:-1])
    unit = None
    m = re.search(r"单位[:：]\s*([^，；,;）)\s]+)", doc)
    if m and m.group(1).strip() not in ("", "无"):
        unit = m.group(1).strip()
    scale = None
    m = re.search(r"换算[:：]\s*(-?\d+)", doc)
    if m:
        scale = int(m.group(1))
    dtype = None
    m = re.search(r"(?:∷=|数据类型[:：])\s*([A-Za-z][A-Za-z0-9-]*)", doc)
    if m:
        dtype = m.group(1)
    return (name or None), unit, scale, dtype


def entry(**kw):
    base = {
        "protocol": None, "id": None, "name_zh": None, "name_en": None,
        "class_id": None, "unit": None, "scale_exp": None,
        "data_type": None, "range": None, "is_event": False,
        "access": {"read": None, "write": None, "acl_advertised": None,
                   "acl_attrs": [], "acl_methods": [],
                   "attr_mask": [], "method_mask": []},
        "status": None, "verification": "SOURCE_EXTRACTED",
        "source": {"file": None, "ref": None}, "doc_raw": None,
    }
    base.update(kw)
    return base


def gen_698(root):
    import yaml
    with open(os.path.join(root, REGISTRY), encoding="utf-8") as f:
        reg = yaml.safe_load(f)
    out = []
    for o in reg["objects"]:
        name, unit, scale, dtype = parse_698_doc(o.get("doc") or "")
        acl = o.get("acl") or {}
        attrs = acl.get("attrs") or []
        rights = {a.get("rights") for a in attrs}
        out.append(entry(
            protocol="DLT698.45", id="0x%04X" % o["oi"], name_zh=name,
            name_en=o.get("name"), class_id=o.get("class_id"), unit=unit,
            scale_exp=scale, data_type=dtype,
            # 接口类 7 的 doc 均为事件记录表（注册表实测）；其余类不标事件。
            is_event=(o.get("class_id") == 7),
            access={
                "read": bool(rights & {"R", "RW"}),
                "write": bool(rights & {"W", "RW"}),
                "acl_advertised": not acl.get("exclude", True),
                "acl_attrs": [{"id": a["id"], "rights": a["rights"]}
                              for a in attrs],
                "acl_methods": list(acl.get("methods") or []),
                "attr_mask": list(o.get("attr_mask") or []),
                "method_mask": list(o.get("method_mask") or []),
            },
            status=o.get("tier"),
            source={"file": REGISTRY, "ref": "oi=0x%04X scope=%s"
                    % (o["oi"], o.get("scope"))},
            doc_raw=o.get("doc"),
        ))
    return out


def gen_645(root, by_oi):
    with open(os.path.join(root, ROUTER_H), encoding="utf-8") as f:
        router = f.read()
    tag_oad = {m.group(1): int(m.group(2), 16) for m in re.finditer(
        r"#define\s+(\w+)\s+(0x[0-9A-Fa-f]+)", router)}
    with open(os.path.join(root, RULES_C), encoding="utf-8") as f:
        rules = f.read()
    out, seen = [], set()
    for m in re.finditer(
            r"\{(\w+),\s*(0x[0-9A-Fa-f]+),\s*([0-9.]+)f,\s*"
            r"DCU_RULE_DLT645_2007,\s*\w+,\s*(\d+)\}", rules):
        tag, di, scaler, length = m.group(1), int(m.group(2), 16), \
            float(m.group(3)), int(m.group(4))
        if di in seen:
            continue
        seen.add(di)
        oad = tag_oad.get(tag)
        oi = (oad >> 16) if oad else None
        ref = by_oi.get("0x%04X" % oi) if oi is not None else None
        import math
        scale = int(round(math.log10(scaler))) if scaler > 0 else None
        out.append(entry(
            protocol="DLT645-2007", id="0x%08X" % di,
            name_zh=(ref or {}).get("name_zh"), name_en=tag,
            unit=(ref or {}).get("unit"), scale_exp=scale,
            data_type=None, is_event=False,
            access={"read": True, "write": None, "acl_advertised": None,
                    "acl_attrs": [], "acl_methods": [],
                    "attr_mask": [], "method_mask": []},
            status="SEED_RULE",
            verification=("SOURCE_EXTRACTED" if ref else "UNCHECKED"),
            source={"file": RULES_C,
                    "ref": "tag=%s len=%d cross_ref_698_oi=%s"
                           % (tag, length,
                              ("0x%04X" % oi) if oi is not None else None)},
            doc_raw=None,
        ))
    return out


def gen_dlms_unchecked(root):
    by_obis = {}
    for rel in DLMS_IDLS:
        with open(os.path.join(root, rel), encoding="utf-8") as f:
            text = f.read()
        for m in re.finditer(
                r'const string (\w+) = "([\d.]+)";\s*//\s*(.*)', text):
            name, obis, comment = m.group(1), m.group(2), m.group(3).strip()
            e = by_obis.get(obis)
            if e is None:
                # 紧凑条目：未核矩阵不重复空字段，校验器按 UNCHECKED 子集查。
                e = {"protocol": "DLMS/COSEM", "id": obis, "name_zh": None,
                     "name_en": name, "unit": None, "scale_exp": None,
                     "is_event": False, "status": "IDL_MATRIX",
                     "verification": "UNCHECKED",
                     "source": {"file": rel}, "doc_raw": comment,
                     "also_in": []}
                by_obis[obis] = e
            elif e["source"]["file"] != rel:
                e["also_in"].append(rel)
    return [by_obis[k] for k in sorted(by_obis)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=".")
    ap.add_argument("--check", action="store_true",
                    help="fail if checked-in dict.json/index.json drifted")
    ap.add_argument("--with-dlms-unchecked", action="store_true",
                    help="also generate the UNCHECKED DLMS matrix (not in git)")
    ap.add_argument("--out-dir", default=None)
    args = ap.parse_args()
    here = os.path.dirname(os.path.abspath(__file__))

    e698 = gen_698(args.root)
    by_oi = {e["id"]: e for e in e698}
    e645 = gen_645(args.root, by_oi)
    dlms = gen_dlms_unchecked(args.root)

    main_doc = {
        "schema_version": SCHEMA_VERSION,
        "kind": "semantic_dict",
        "generated_by": "catalog/semantic-dict/generate_dict.py",
        "counts": {
            "DLT698.45": len(e698),
            "DLT698.45_acl_advertised": sum(
                1 for e in e698 if e["access"]["acl_advertised"]),
            "DLT645-2007": len(e645),
            "total": len(e698) + len(e645),
        },
        "entries": e698 + e645,
    }
    dlms_doc = {
        "schema_version": SCHEMA_VERSION,
        "kind": "semantic_dict_unchecked",
        "generated_by": "catalog/semantic-dict/generate_dict.py",
        "note": "IDL 组合矩阵抽取，英文名、无中文语义、未经设备/标准核对；"
                "verification=UNCHECKED，不得作为已核语义引用。",
        "counts": {"DLMS/COSEM": len(dlms)},
        "entries": dlms,
    }
    index = {
        "schema_version": SCHEMA_VERSION,
        "kind": "semantic_dict_index",
        "files": [
            {"file": "dict.json", "counts": main_doc["counts"]},
        ],
        "dlms_unchecked": {"counts": dlms_doc["counts"],
                           "note": "not checked in; generate on demand with "
                                   "--with-dlms-unchecked --out-dir <dir>"},
        "by_protocol_class": {},
        "search_hint": "按 protocol+id 精确查；中文名检索用 "
                       "validate_dict.py --search <关键词> 或直接 grep dict.json",
    }
    for e in e698 + e645:
        key = "%s/class-%s" % (e["protocol"], e["class_id"])
        index["by_protocol_class"][key] = \
            index["by_protocol_class"].get(key, 0) + 1

    def render(doc):
        return json.dumps(doc, ensure_ascii=False, indent=1) + "\n"

    if args.check:
        stale = []
        for name, doc in (("dict.json", main_doc), ("index.json", index)):
            try:
                current = open(os.path.join(here, name), encoding="utf-8").read()
            except OSError:
                current = None
            if current != render(doc):
                stale.append(name)
        if stale:
            print("generate_dict --check: stale %s; rerun generate_dict.py" % ", ".join(stale))
            return 1
        print("generate_dict --check: dict.json/index.json in sync with 698/645 sources")
        return 0

    out_dir = args.out_dir or here
    os.makedirs(out_dir, exist_ok=True)
    docs = [("dict.json", main_doc), ("index.json", index)]
    if args.with_dlms_unchecked:
        docs.append(("dlms-idl-unchecked.json", dlms_doc))
    for name, doc in docs:
        with open(os.path.join(out_dir, name), "w", encoding="utf-8") as f:
            if name.startswith("dlms"):
                json.dump(doc, f, ensure_ascii=False, indent=None)
                f.write("\n")
            else:
                f.write(render(doc))
        print("%s: %s" % (name, doc.get("counts", "index")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
