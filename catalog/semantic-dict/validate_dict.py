#!/usr/bin/env python3
"""语义字典校验：schema/必填/类型/重复标识/计数一致。纯标准库。

用法:
  python3 catalog/semantic-dict/validate_dict.py [--dir catalog/semantic-dict]
  python3 catalog/semantic-dict/validate_dict.py --search 电压
  python3 catalog/semantic-dict/validate_dict.py --self-test   # 变异自检须变红
退出码 0=通过，1=校验失败，2=用法/文件错误。
"""
import argparse
import copy
import json
import os
import re
import sys

REQUIRED = ("protocol", "id", "name_zh", "name_en", "class_id", "unit",
            "scale_exp", "data_type", "range", "is_event", "access",
            "status", "verification", "source", "doc_raw")
PROTOCOLS = {"DLT698.45", "DLT645-2007", "DLMS/COSEM"}
ID_RE = {"DLT698.45": re.compile(r"^0x[0-9A-F]{4}$"),
         "DLT645-2007": re.compile(r"^0x[0-9A-F]{8}$"),
         "DLMS/COSEM": re.compile(r"^\d+\.\d+\.\d+\.\d+\.\d+\.\d+$")}
VERIFICATIONS = {"SOURCE_EXTRACTED", "UNCHECKED"}


def check_entry(e, where, errs):
    required = REQUIRED
    if e.get("verification") == "UNCHECKED" and e.get("protocol") == "DLMS/COSEM":
        required = ("protocol", "id", "name_zh", "name_en", "unit",
                    "scale_exp", "is_event", "status", "verification",
                    "source", "doc_raw")
    for k in required:
        if k not in e:
            errs.append("%s: 缺必填字段 %s" % (where, k))
    if errs:
        return
    p = e["protocol"]
    if p not in PROTOCOLS:
        errs.append("%s: 未知 protocol %r" % (where, p))
        return
    if not isinstance(e["id"], str) or not ID_RE[p].match(e["id"]):
        errs.append("%s: id 格式不合 %s: %r" % (where, p, e["id"]))
    if e["verification"] not in VERIFICATIONS:
        errs.append("%s: verification 非法 %r" % (where, e["verification"]))
    if e["verification"] == "SOURCE_EXTRACTED" and not e["name_zh"]:
        errs.append("%s: 已核条目必须有 name_zh" % where)
    if e["scale_exp"] is not None and not isinstance(e["scale_exp"], int):
        errs.append("%s: scale_exp 须为整数或 null" % where)
    if e["unit"] is not None and not isinstance(e["unit"], str):
        errs.append("%s: unit 须为字符串或 null" % where)
    if e.get("range") is not None:
        r = e["range"]
        if not isinstance(r, dict) or not {"min", "max"} <= set(r):
            errs.append("%s: range 须含 min/max 或为 null" % where)
    if not isinstance(e["is_event"], bool):
        errs.append("%s: is_event 须为 bool" % where)
    acc = e.get("access") or {}
    if not isinstance(acc, dict):
        errs.append("%s: access 须为对象" % where)
        return
    for k in ("read", "write", "acl_advertised"):
        if acc.get(k) not in (True, False, None):
            errs.append("%s: access.%s 须为 bool 或 null" % (where, k))
    for a in acc.get("acl_attrs") or []:
        if a.get("rights") not in ("R", "W", "RW"):
            errs.append("%s: acl rights 非法 %r" % (where, a))
    src = e["source"]
    if not isinstance(src, dict) or not src.get("file"):
        errs.append("%s: source.file 必填（可追溯）" % where)


def check_doc(doc, fname):
    errs = []
    if doc.get("schema_version") != 1:
        errs.append("%s: schema_version 须为 1" % fname)
    entries = doc.get("entries")
    if not isinstance(entries, list) or not entries:
        return ["%s: entries 须为非空数组" % fname]
    seen = set()
    for i, e in enumerate(entries):
        where = "%s[%d] %s/%s" % (fname, i, e.get("protocol"), e.get("id"))
        check_entry(e, where, errs)
        key = (e.get("protocol"), e.get("id"))
        if key in seen:
            errs.append("%s: 重复标识 %s" % (where, key))
        seen.add(key)
    counts = doc.get("counts") or {}
    for proto in PROTOCOLS:
        n = sum(1 for e in entries if e.get("protocol") == proto)
        if proto in counts and counts[proto] != n:
            errs.append("%s: counts[%s]=%s 与实测 %d 不符"
                        % (fname, proto, counts[proto], n))
    if "total" in counts and counts["total"] != len(entries):
        errs.append("%s: counts.total 与条目数不符" % fname)
    return errs


def load(d, name):
    with open(os.path.join(d, name), encoding="utf-8") as f:
        return json.load(f)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument("--search", default=None, help="中文名/id 关键词检索")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    try:
        docs = {n: load(args.dir, n) for n in ("dict.json", "index.json")}
        # DLMS unchecked matrix is generated on demand, not checked in;
        # validate it only when present next to dict.json.
        if os.path.exists(os.path.join(args.dir, "dlms-idl-unchecked.json")):
            docs["dlms-idl-unchecked.json"] = load(
                args.dir, "dlms-idl-unchecked.json")
    except (OSError, ValueError) as ex:
        print("FAIL: 读取字典失败: %s" % ex)
        return 2

    if args.search:
        hits = [e for e in docs["dict.json"]["entries"]
                if args.search in (e["name_zh"] or "")
                or args.search == e["id"]]
        for e in hits[:50]:
            print("%s %s %s unit=%s scale_exp=%s event=%s"
                  % (e["protocol"], e["id"], e["name_zh"], e["unit"],
                     e["scale_exp"], e["is_event"]))
        print("hits=%d" % len(hits))
        return 0 if hits else 1

    errs = []
    for name in docs:
        if name != "index.json":
            errs += check_doc(docs[name], name)
    # 索引计数与字典一致
    idx_counts = {f["file"]: f["counts"] for f in docs["index.json"]["files"]}
    if idx_counts.get("dict.json") != docs["dict.json"]["counts"]:
        errs.append("index.json: dict.json 计数与字典不一致")

    if args.self_test:
        bad = copy.deepcopy(docs["dict.json"])
        bad["entries"].append(copy.deepcopy(bad["entries"][0]))  # 重复标识
        del bad["entries"][1]["name_zh"]                          # 缺必填
        bad["counts"]["total"] += 1                               # 计数漂移
        red = check_doc(bad, "mutated")
        print("self-test 变异检出 %d 处: %s" % (len(red), red[:3]))
        if len(red) < 3:
            print("FAIL: 变异自检未全部变红")
            return 1

    if errs:
        for e in errs[:50]:
            print("FAIL: %s" % e)
        print("校验失败 %d 处" % len(errs))
        return 1
    print("OK dict.json counts=%s" % docs["dict.json"]["counts"])
    if "dlms-idl-unchecked.json" in docs:
        print("OK dlms-idl-unchecked.json counts=%s"
              % docs["dlms-idl-unchecked.json"]["counts"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
