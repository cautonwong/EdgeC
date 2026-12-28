#!/usr/bin/env python3
"""中文协议语义字典检索 CLI（免费工具，纯标准库，单文件）。

检索 catalog/semantic-dict/dict.json（DL/T 698.45 OI / DL/T 645-2007 DI /
DLMS/COSEM OBIS，字典共 548 条），按中文名子串、对象标识（OI/DI/OBIS）、
英文名检索。只读，不改字典；
字典的生成与校验见 catalog/semantic-dict/{generate,validate}_dict.py。

用法:
  python3 tools/free/dict_search.py 电压
  python3 tools/free/dict_search.py 0x2000          # OI 精确（也可写 2000）
  python3 tools/free/dict_search.py 02010100        # 645 DI（也可写 0x02010100）
  python3 tools/free/dict_search.py 1.0.1.8.0.255   # DLMS OBIS
  python3 tools/free/dict_search.py 电能 --protocol 698 --limit 5
  python3 tools/free/dict_search.py --exact 正向有功电能 --json
  python3 tools/free/dict_search.py --self-test     # 夹具 + 真字典冒烟自检

退出码: 0=有命中/自检通过, 1=无命中/自检失败, 2=用法或文件错误。
"""
import argparse
import json
import os
import re
import sys
import tempfile

PROTOCOL_ALIASES = {
    "698": "DLT698.45", "dlt698.45": "DLT698.45", "dlt698": "DLT698.45",
    "645": "DLT645-2007", "dlt645-2007": "DLT645-2007", "dlt645": "DLT645-2007",
    "dlms": "DLMS/COSEM", "dlms/cosem": "DLMS/COSEM",
}
ID_QUERY_RE = re.compile(r"^(?:0x)?[0-9a-fA-F]{1,8}$")
OBIS_QUERY_RE = re.compile(r"^\d+\.\d+\.\d+\.\d+\.\d+\.\d+$")


def default_dict_path():
    here = os.path.dirname(os.path.abspath(__file__))
    cand = os.path.join(here, "..", "..", "catalog", "semantic-dict", "dict.json")
    if os.path.exists(cand):
        return os.path.normpath(cand)
    return os.path.join("catalog", "semantic-dict", "dict.json")


def load_entries(path):
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    entries = doc.get("entries")
    if not isinstance(entries, list):
        raise ValueError("%s: entries 不是数组" % path)
    return entries


def norm_id(value):
    """0x2000 / 2000 / 0X02010100 -> 大写无前缀十六进制串。"""
    v = value.strip().lower()
    if v.startswith("0x"):
        v = v[2:]
    return v.upper()


def id_matches(entry_id, query, exact):
    if OBIS_QUERY_RE.match(query):
        return entry_id == query
    if not ID_QUERY_RE.match(query):
        return False
    eid, q = norm_id(entry_id), norm_id(query)
    if not ID_QUERY_RE.match(eid):
        return False  # OBIS 等非十六进制标识只走上面的 OBIS 精确匹配
    # 完整标识（带 0x 或 4/8 位十六进制）按等值匹配，避免 0x0010
    # 子串误命中 DI 0x00010000；短片段才做子串。省前导零只在同位宽
    # 档内允许：查询归一到其位宽档（<=4 位为 4 位 OI 档，5-8 位为
    # 8 位 DI 档），条目须同档才做 lstrip 比较。故 2000 == 0x2000、
    # 2010100 == 0x02010100，但 4 位 OI 0x0010 不得命中 8 位 DI
    # 0x00000010，反之亦然。
    if exact or query.lower().startswith("0x") or len(q) in (4, 8):
        width = 4 if len(q) <= 4 else 8
        return len(eid) == width and eid.lstrip("0") == q.lstrip("0")
    return q in eid


def search(entries, query, field="auto", protocol=None, exact=False):
    hits = []
    q_lower = query.lower()
    for e in entries:
        if protocol and e.get("protocol") != protocol:
            continue
        matched = False
        if field in ("auto", "zh") and e.get("name_zh"):
            matched = (e["name_zh"] == query) if exact else (query in e["name_zh"])
        if not matched and field in ("auto", "id"):
            matched = id_matches(str(e.get("id", "")), query, exact)
        if not matched and field in ("auto", "en") and e.get("name_en"):
            en = e["name_en"].lower()
            matched = (en == q_lower) if exact else (q_lower in en)
        if matched:
            hits.append(e)
    return hits


def format_entry(e):
    scale = e.get("scale_exp")
    scale_s = "x10^%d" % scale if isinstance(scale, int) else "-"
    return "%-11s %-10s %-24s %-24s 单位=%-6s 换算=%-7s 类=%-4s %s/%s" % (
        e.get("protocol"), e.get("id"), e.get("name_zh") or "(无中文名)",
        e.get("name_en") or "-", e.get("unit") or "-", scale_s,
        e.get("class_id") if e.get("class_id") is not None else "-",
        e.get("status") or "-", e.get("verification") or "-")


FIXTURE = {"entries": [
    {"protocol": "DLT698.45", "id": "0x2000", "name_zh": "电压",
     "name_en": "oi_2000", "class_id": 3, "unit": "V", "scale_exp": -1,
     "status": "REQUIRED_REAL", "verification": "SOURCE_EXTRACTED"},
    {"protocol": "DLT698.45", "id": "0x0010", "name_zh": "正向有功电能",
     "name_en": "oi_0010", "class_id": 1, "unit": "kWh", "scale_exp": -2,
     "status": "REQUIRED_REAL", "verification": "SOURCE_EXTRACTED"},
    {"protocol": "DLT645-2007", "id": "0x02010100", "name_zh": "电压",
     "name_en": "OAD_VOLTAGE", "class_id": None, "unit": "V", "scale_exp": -1,
     "status": "SEED_RULE", "verification": "SOURCE_EXTRACTED"},
    # 夹具条目（非真字典语义）：与 OI 0x0010 数值相同、位宽不同，
    # 专测 OI/DI 不得跨位宽误命中。
    {"protocol": "DLT645-2007", "id": "0x00000010", "name_zh": "夹具八位DI",
     "name_en": "fixture_di_00000010", "class_id": None, "unit": None,
     "scale_exp": None, "status": "SEED_RULE",
     "verification": "SOURCE_EXTRACTED"},
]}


def self_test(dict_path):
    failures = []

    def expect(label, cond):
        print("  %s %s" % ("✅" if cond else "❌", label))
        if not cond:
            failures.append(label)

    with tempfile.TemporaryDirectory(prefix="dict-search-") as tmp:
        fixture = os.path.join(tmp, "dict.json")
        with open(fixture, "w", encoding="utf-8") as f:
            json.dump(FIXTURE, f, ensure_ascii=False)
        entries = load_entries(fixture)
    expect("中文名子串 电压 命中 698+645 共 2 条",
           len(search(entries, "电压")) == 2)
    expect("OI 0x2000 精确命中 1 条",
           [e["id"] for e in search(entries, "0x2000", exact=True)] == ["0x2000"])
    expect("OI 省前缀 2000 精确命中 1 条",
           [e["id"] for e in search(entries, "2000", exact=True)] == ["0x2000"])
    expect("DI 02010100 精确命中 645 条目",
           [e["protocol"] for e in search(entries, "02010100", exact=True)]
           == ["DLT645-2007"])
    expect("DI 省前导零 2010100 精确命中",
           len(search(entries, "2010100", exact=True)) == 1)
    expect("0x0010 非精确也不误命中含 0010 的 DI",
           [e["id"] for e in search(entries, "0x0010")] == ["0x0010"])
    expect("4 位 OI 0x0010 精确不误命中 8 位 DI 0x00000010",
           [e["id"] for e in search(entries, "0x0010", exact=True)]
           == ["0x0010"]
           and not id_matches("0x00000010", "0x0010", exact=True))
    expect("8 位 DI 0x00000010 精确不误命中 4 位 OI 0x0010",
           [e["id"] for e in search(entries, "0x00000010", exact=True)]
           == ["0x00000010"]
           and [e["id"] for e in search(entries, "00000010")]
           == ["0x00000010"]
           and not id_matches("0x0010", "0x00000010", exact=True))
    expect("省前导零只在同位宽档内：10 精确只命中 OI 0x0010",
           [e["id"] for e in search(entries, "10", exact=True)] == ["0x0010"])
    expect("英文名 oad_voltage 大小写不敏感命中",
           len(search(entries, "oad_voltage")) == 1)
    expect("--protocol 698 过滤后 电压 只剩 1 条",
           len(search(entries, "电压", protocol="DLT698.45")) == 1)
    expect("不存在的词 无命中", search(entries, "不存在的量测词") == [])
    expect("--field zh 时 2000 不按标识命中",
           search(entries, "2000", field="zh") == [])

    if os.path.exists(dict_path):
        real = load_entries(dict_path)
        expect("真字典 %s 条目数 > 0（实测 %d）" % (dict_path, len(real)),
               len(real) > 0)
        expect("真字典检索 电压 有命中", len(search(real, "电压")) > 0)
        expect("真字典 0x0010 精确命中正向有功电能",
               any(e.get("name_zh") == "正向有功电能"
                   for e in search(real, "0x0010", exact=True)))
        expect("真字典 DLMS OBIS 1.0.1.8.0.255 命中正向有功电能",
               [(e.get("protocol"), e.get("name_zh"))
                for e in search(real, "1.0.1.8.0.255", exact=True)]
               == [("DLMS/COSEM", "正向有功电能")])
        expect("真字典 0x0010 精确不跨位宽命中 645 DI",
               all(e.get("protocol") != "DLT645-2007"
                   for e in search(real, "0x0010", exact=True)))
        expect("真字典 0x00000010 精确不跨位宽命中 698 OI 0x0010",
               all(e.get("id") != "0x0010"
                   for e in search(real, "0x00000010", exact=True)))
    else:
        print("  ⚠️ 真字典不存在，跳过冒烟: %s" % dict_path)

    if failures:
        print("❌ dict_search --self-test 失败 %d 项" % len(failures))
        return 1
    print("✅ dict_search --self-test 全部通过")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="中文协议语义字典检索（698 OI / 645 DI / DLMS OBIS / 中文名 / 英文名）")
    parser.add_argument("query", nargs="?", help="中文名子串 / OI / DI / OBIS / 英文名")
    parser.add_argument("--dict", default=None, help="dict.json 路径（默认仓内）")
    parser.add_argument("--field", choices=("auto", "zh", "id", "en"),
                        default="auto", help="限定检索字段（默认 auto 全查）")
    parser.add_argument("--protocol", default=None,
                        help="698 / 645 / dlms（或全名）")
    parser.add_argument("--exact", action="store_true", help="精确匹配")
    parser.add_argument("--limit", type=int, default=20,
                        help="最多显示条数（默认 20，0=不限）")
    parser.add_argument("--json", action="store_true", help="JSON 输出")
    parser.add_argument("--self-test", action="store_true", help="自检后退出")
    args = parser.parse_args(argv)

    dict_path = args.dict or default_dict_path()
    if args.self_test:
        return self_test(dict_path)
    if not args.query:
        parser.error("需要检索词，或用 --self-test")
    protocol = None
    if args.protocol:
        protocol = PROTOCOL_ALIASES.get(args.protocol.lower())
        if protocol is None:
            print("未知 protocol: %s（可用 698/645/dlms）" % args.protocol,
                  file=sys.stderr)
            return 2
    try:
        entries = load_entries(dict_path)
    except (OSError, ValueError) as exc:
        print("读字典失败: %s" % exc, file=sys.stderr)
        return 2

    hits = search(entries, args.query, field=args.field,
                  protocol=protocol, exact=args.exact)
    shown = hits if args.limit == 0 else hits[:args.limit]
    if args.json:
        print(json.dumps(shown, ensure_ascii=False, indent=1))
    else:
        for e in shown:
            print(format_entry(e))
        print("命中 %d 条%s（字典共 %d 条）" % (
            len(hits),
            "，显示前 %d 条，--limit 0 看全部" % len(shown)
            if len(shown) < len(hits) else "",
            len(entries)))
    return 0 if hits else 1


if __name__ == "__main__":
    sys.exit(main())
