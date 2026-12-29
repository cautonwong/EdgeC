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
  仅 --with-dlms-unchecked 时按需生成到 --out-dir。例外：DLMS_VERIFIED*
  已核条目经仓内交叉核验（IDL 矩阵/手列清单 ∩ scripts/parse_full_pdf_schemas.py
  手列 obis_groups 英文名/单位 ∩ 698 字典中文名/单位，费率名另据
  docs/698_parsed.md）后迁入 dict.json，
  status=CROSS_VERIFIED_IN_REPO；批次 4 另对照仓内 Blue Book Ed.14
  原文（docs/Blue-Book-Ed14-V1.0.pdf Table 65/66/67）核验，
  status=BLUEBOOK_ED14_VERIFIED。流程与排除账见 DLMS_VERIFICATION.md。
  前者是仓内一致性核验，后者是标准原文核验，均非真机核验，不得夸大。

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
IEMS_ADAPTER = "targets/iems/app/iems_driver_adapter.c"
OBIS_GROUPS_PY = "scripts/parse_full_pdf_schemas.py"
# 698 标准解析文本（仓内）：电能量接口类「总及费率电能量数组…后面依次
# 排列费率 1…n 电能量」，是费率中文名的来源（批次 2 前置条件）。
DLT698_PARSED_MD = "docs/698_parsed.md"
RATE_NAME_SOURCE = "费率 1…n 电能量"
# DLMS Blue Book 原文（仓内，DLMS UA 1000-1 Ed.14, 2020-08-31）：
# 批次 4 的等级 2 核验来源（Table 65 C 值 / Table 66 D 值 /
# Table 67 E 费率）。生成器只断言原文在仓内，逐条语义对照记录在
# DLMS_VERIFIED_BLUEBOOK 注释与 DLMS_VERIFICATION.md。
BLUEBOOK_PDF = "docs/Blue-Book-Ed14-V1.0.pdf"

# DLMS 首批核验映射 OBIS -> 698 OI（中文名/单位交叉引用源）。
# 准入（机械可核，缺一即不入表，见 DLMS_VERIFICATION.md）：
# 1) OBIS 在 IDL 未核矩阵内；2) OBIS 在 parse_full_pdf_schemas.py
#    手列 obis_groups 内且英文名语义与 698 中文名精确对应；
# 3) 单位可核：英文名括注单位优先，无括注时用 698 单位，
#    两者仅差 SI 前缀（kW/W、kvar/var、kVA/VA）视为一致。
# scale_exp 不抄 698（DLMS scaler 是设备属性，仓内无来源）恒为 null。
DLMS_VERIFIED = {
    "1.0.1.8.0.255": "0x0010",    # Active Energy Import Total 正向有功电能
    "1.0.2.8.0.255": "0x0020",    # Active Energy Export Total 反向有功电能
    # 1.0.3/4/5/6.8.0.255 已移入 DLMS_VERIFIED_BLUEBOOK：obis_groups
    # 把 C=3..6 标成 Q1..Q4，与 Blue Book Table 65 冲突（C=3 无功+、
    # 4 无功-、5 QI、6 QII、7 QIII、8 QIV），批次 4 按原文更正。
    "1.0.9.8.0.255": "0x0090",    # Apparent Energy Import 正向视在电能
    "1.0.10.8.0.255": "0x00A0",   # Apparent Energy Export 反向视在电能
    "1.0.32.7.0.255": "0x2000",   # Voltage L1 电压 (V)
    "1.0.52.7.0.255": "0x2000",   # Voltage L2 电压 (V)
    "1.0.72.7.0.255": "0x2000",   # Voltage L3 电压 (V)
    "1.0.31.7.0.255": "0x2001",   # Current L1 电流 (A)
    "1.0.51.7.0.255": "0x2001",   # Current L2 电流 (A)
    "1.0.71.7.0.255": "0x2001",   # Current L3 电流 (A)
    "1.0.1.7.0.255": "0x2004",    # Active Power Total 有功功率 (kW)
    "1.0.3.7.0.255": "0x2005",    # Reactive Power Total 无功功率 (kvar)
    "1.0.9.7.0.255": "0x2006",    # Apparent Power Total 视在功率 (kVA)
    "1.0.13.7.0.255": "0x200A",   # Power Factor Total 功率因数
    "1.0.14.7.0.255": "0x200F",   # Supply Frequency 电网频率 (Hz)
}

# 批次 2（费率电能，OBIS -> (698 OI, 费率号)）：在 IDL 矩阵内（E=1/2），
# obis_groups 英文名含 Rate N，中文名 = 698 对象名 +「（费率 N）」，
# 费率命名来源为 docs/698_parsed.md 电能量接口类属性说明（生成器逐条
# 校验该原文仍在仓内、且英文 Rate 号与费率号一致）。698 侧费率是
# 属性 2 数组元素而非独立 OI，故交叉引用指向总电能 OI 并在 ref 标注。
DLMS_VERIFIED_RATE = {
    "1.0.1.8.1.255": ("0x0010", 1),  # Active Energy Import Rate 1 正向有功电能（费率 1）
    "1.0.1.8.2.255": ("0x0010", 2),  # Active Energy Import Rate 2 正向有功电能（费率 2）
    "1.0.2.8.1.255": ("0x0020", 1),  # Active Energy Export Rate 1 反向有功电能（费率 1）
    "1.0.2.8.2.255": ("0x0020", 2),  # Active Energy Export Rate 2 反向有功电能（费率 2）
}

# 批次 3（不在 IDL 矩阵的手列 OBIS，OBIS -> 698 OI）：不扩 IDL 矩阵，
# 单独建已核区来源。准入同首批（obis_groups 手列 ∩ 698 精确中文名 ∩
# 单位可核），另加生成器断言其确实不在 IDL 矩阵内（防与未核矩阵
# 双计/口径漂移）。相别区分保留在 name_en（同首批电压/电流先例）。
# 未入表（无精确 698 对应，不硬凑）：中性线电流（698 无零线电流对象）、
# 编程次数/事件计数/负荷曲线/断路控制（698 为事件记录非计数对象）、
# 费率 3/4（不在矩阵且 E 值域外，待矩阵口径裁决）。
DLMS_VERIFIED_EXTRA = {
    "1.0.1.6.0.255": "0x1010",    # Maximum Demand Active Import Total 正向有功最大需量
    "1.0.2.6.0.255": "0x1020",    # Maximum Demand Active Export Total 反向有功最大需量
    "1.0.21.7.0.255": "0x2004",   # Active Power L1 有功功率 (kW)
    "1.0.41.7.0.255": "0x2004",   # Active Power L2 有功功率 (kW)
    "1.0.61.7.0.255": "0x2004",   # Active Power L3 有功功率 (kW)
    "0.0.96.1.0.255": "0x4002",   # Meter Serial Number 表号
    "0.0.1.0.0.255": "0x4000",    # Real-Time Clock 日期时间（生产代码 clock_obis 佐证）
}

# 批次 4（Blue Book Ed.14 原文核验，等级 2；OBIS -> (698 OI, name_en,
# unit, 须在 IDL 矩阵内)）：C/D/E 语义逐条对照仓内原文
# docs/Blue-Book-Ed14-V1.0.pdf Table 65（C 值，p.530）/ Table 66
# （D=7 Instantaneous、D=8 Time integral 1，p.532）/ Table 67
# （E=0 Total、E=n Rate n，p.535），中文名/单位交叉引用 698 字典
# （单位仅差 SI 前缀视为一致，同首批规则）。方向/象限区分保留在
# name_en（同首批相别先例）。生成器机械校验：A=1/B=0/F=255、C 在
# 下表 BLUEBOOK_C 内、D/E 与费率标注一致、矩阵成员关系、698 中文名
# 与单位、Blue Book 原文在仓内。
# scale_exp 仍 null 且有原文依据：Blue Book 4.3.2 Register IC 的
# scaler_unit 是逐对象属性（Table 5 示例 scaler 随对象而异），
# 标准不给固定换算指数，不抄 698。
# 更正（4 条，原首批误标）：C=3/4 是无功+/无功-（QI+QII / QIII+QIV，
# 对应 698 组合无功 1/2），C=5/6 是 QI/QII；QIII/QIV 为 C=7/8，
# 不在 IDL 矩阵 C 值域内，未入表。
BLUEBOOK_C = {  # Table 65 行（本批用到的 C 值）
    1: "Active power+", 2: "Active power-", 3: "Reactive power+",
    4: "Reactive power-", 5: "Reactive power QI",
    6: "Reactive power QII", 9: "Apparent power+",
    10: "Apparent power-", 11: "Current: any phase",
    12: "Voltage: any phase",
}
DLMS_VERIFIED_BLUEBOOK = {
    # 更正后四象限/组合无功电能（D=8, E=0）
    "1.0.3.8.0.255": ("0x0030", "Reactive Energy Import (QI+QII) Total", "kvarh", True),
    "1.0.4.8.0.255": ("0x0040", "Reactive Energy Export (QIII+QIV) Total", "kvarh", True),
    "1.0.5.8.0.255": ("0x0050", "Reactive Energy QI Total", "kvarh", True),
    "1.0.6.8.0.255": ("0x0060", "Reactive Energy QII Total", "kvarh", True),
    # 瞬时量（D=7, E=0）
    "1.0.2.7.0.255": ("0x2004", "Active Power Export Total", "kW", True),
    "1.0.4.7.0.255": ("0x2005", "Reactive Power Export Total", "kvar", True),
    "1.0.5.7.0.255": ("0x2005", "Reactive Power QI", "kvar", True),
    "1.0.6.7.0.255": ("0x2005", "Reactive Power QII", "kvar", True),
    "1.0.10.7.0.255": ("0x2006", "Apparent Power Export Total", "kVA", True),
    "1.0.11.7.0.255": ("0x2001", "Current Any Phase", "A", True),
    "1.0.12.7.0.255": ("0x2000", "Voltage Any Phase", "V", True),
    # 费率电能（D=8, E=1/2，Table 67；中文名同批次 2 规则）
    "1.0.3.8.1.255": ("0x0030", "Reactive Energy Import Rate 1", "kvarh", True),
    "1.0.3.8.2.255": ("0x0030", "Reactive Energy Import Rate 2", "kvarh", True),
    "1.0.4.8.1.255": ("0x0040", "Reactive Energy Export Rate 1", "kvarh", True),
    "1.0.4.8.2.255": ("0x0040", "Reactive Energy Export Rate 2", "kvarh", True),
    "1.0.5.8.1.255": ("0x0050", "Reactive Energy QI Rate 1", "kvarh", True),
    "1.0.5.8.2.255": ("0x0050", "Reactive Energy QI Rate 2", "kvarh", True),
    "1.0.6.8.1.255": ("0x0060", "Reactive Energy QII Rate 1", "kvarh", True),
    "1.0.6.8.2.255": ("0x0060", "Reactive Energy QII Rate 2", "kvarh", True),
    "1.0.9.8.1.255": ("0x0090", "Apparent Energy Import Rate 1", "kVAh", True),
    "1.0.9.8.2.255": ("0x0090", "Apparent Energy Import Rate 2", "kVAh", True),
    "1.0.10.8.1.255": ("0x00A0", "Apparent Energy Export Rate 1", "kVAh", True),
    "1.0.10.8.2.255": ("0x00A0", "Apparent Energy Export Rate 2", "kVAh", True),
    # 费率 3/4（E=3/4，Table 67；矩阵 E 值域 0-2 故不在矩阵内，
    # 同批次 3 口径单独入已核区）
    "1.0.1.8.3.255": ("0x0010", "Active Energy Import Rate 3", "kWh", False),
    "1.0.1.8.4.255": ("0x0010", "Active Energy Import Rate 4", "kWh", False),
}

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
    # 第二生产来源：iems 点表 s_dlt645_points。已在种子表的 DI 记
    # also_in 佐证；新 DI 以 UNCHECKED 入表（无 698 交叉引用不标已核）。
    # 注：0x02030000 两源 scaler 不一致（iems 0.1 vs 种子表 0.0001），
    # 字典保留种子表值，冲突记录在 DLMS_VERIFICATION.md 同目录的
    # README 645 节，不静默选边。测试夹具里的 mock DI 不扫描。
    by_di = {e["id"]: e for e in out}
    with open(os.path.join(root, IEMS_ADAPTER), encoding="utf-8") as f:
        adapter = f.read()
    # 只扫 s_dlt645_points 数组块：同文件还有 CAN/Modbus 点表，
    # .key 是 CAN ID/寄存器号，不是 645 DI，全文件扫会污染字典。
    m_block = re.search(r"s_dlt645_points\[\] = \{(.*?)\n\};",
                        adapter, re.S)
    if not m_block:
        raise SystemExit("iems s_dlt645_points 数组未找到，645 第二来源失效")
    adapter = m_block.group(1)
    for m in re.finditer(
            r"\{\.key = (0x[0-9A-Fa-f]+),\s*\.tag_id = (\w+),"
            r"[^}]*\.scaler = ([0-9.]+)f,\s*\.length = (\d+)", adapter):
        di = int(m.group(1), 16)
        key = "0x%08X" % di
        if key in by_di:
            by_di[key]["source"].setdefault("also_in", []).append(
                IEMS_ADAPTER)
            continue
        import math
        scaler = float(m.group(3))
        out.append(entry(
            protocol="DLT645-2007", id=key, name_zh=None,
            name_en=m.group(2), unit=None,
            scale_exp=(int(round(math.log10(scaler)))
                       if scaler > 0 else None),
            data_type=None, is_event=False,
            access={"read": True, "write": None, "acl_advertised": None,
                    "acl_attrs": [], "acl_methods": [],
                    "attr_mask": [], "method_mask": []},
            status="IEMS_POINT", verification="UNCHECKED",
            source={"file": IEMS_ADAPTER,
                    "ref": "tag=%s len=%s no_698_cross_ref"
                           % (m.group(2), m.group(4))},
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


def gen_dlms_verified(root, by_oi, unchecked_ids):
    """已核映射表逐条机械核验；任一条件不满足直接报错（防映射表腐烂）。

    三批共用准入：obis_groups 手列 ∩ 698 中文名 ∩ 单位可核（英文括注
    优先，无括注用 698 单位，仅差 SI 前缀视为一致；两者皆无则 null）。
    差异：首批/批次 2 须在 IDL 矩阵内，批次 3 须不在矩阵内；批次 2
    另校验英文 Rate 号与费率号一致、且 698 费率命名原文仍在仓内。
    """
    with open(os.path.join(root, OBIS_GROUPS_PY), encoding="utf-8") as f:
        groups = {m.group(1): (m.group(2), m.group(3)) for m in re.finditer(
            r'\("([\d.]+)",\s*"(\w+)",\s*"([^"]+)"\)', f.read())}
    with open(os.path.join(root, DLT698_PARSED_MD), encoding="utf-8") as f:
        if RATE_NAME_SOURCE not in f.read():
            raise SystemExit("费率中文名来源 %r 不在 %s 内，批次 2 失效"
                             % (RATE_NAME_SOURCE, DLT698_PARSED_MD))
    # (obis, oi, rate 或 None, 须在矩阵内)
    rows = [(o, oi, None, True) for o, oi in DLMS_VERIFIED.items()]
    rows += [(o, oi, rate, True)
             for o, (oi, rate) in DLMS_VERIFIED_RATE.items()]
    rows += [(o, oi, None, False) for o, oi in DLMS_VERIFIED_EXTRA.items()]
    out = []
    for obis, oi, rate, in_matrix in sorted(rows):
        if in_matrix and obis not in unchecked_ids:
            raise SystemExit("DLMS 已核 %s 不在 IDL 未核矩阵内" % obis)
        if not in_matrix and obis in unchecked_ids:
            raise SystemExit("DLMS 批次 3 %s 已进入 IDL 矩阵，口径须重裁"
                             % obis)
        if obis not in groups:
            raise SystemExit("DLMS 已核 %s 不在 obis_groups 手列清单内"
                             % obis)
        ref = by_oi.get(oi)
        if not ref or not ref.get("name_zh"):
            raise SystemExit("DLMS 已核 %s 的 698 交叉引用 %s 无中文名"
                             % (obis, oi))
        name_en, desc = groups[obis]
        if rate is not None:
            m_rate = re.search(r"Rate (\d+)\s*$", desc)
            if not m_rate or int(m_rate.group(1)) != rate:
                raise SystemExit("DLMS 批次 2 %s 英文名费率号与映射不一致: %s"
                                 % (obis, desc))
        m = re.search(r"\(([^)]+)\)\s*$", desc)
        # 括注不全是单位（如 Real-Time Clock (RTC)）；只认已知单位串，
        # 其余括注忽略、回落 698 单位（无则 null，不编造）。
        unit_en = m.group(1) if m and m.group(1) in (
            "V", "A", "W", "kW", "var", "kvar", "VA", "kVA", "Hz",
            "Wh", "kWh", "varh", "kvarh", "VAh", "kVAh") else None
        unit_698 = ref.get("unit")
        if unit_en and unit_698 and unit_en != unit_698 and \
                unit_en.lstrip("k") != unit_698:
            raise SystemExit("DLMS 已核 %s 单位冲突: 英文 %s vs 698 %s"
                             % (obis, unit_en, unit_698))
        name_zh = ref["name_zh"]
        ref_note = "obis_groups cross_ref_698_oi=%s idl_matrix=%s" % (
            oi, "yes" if in_matrix else "no")
        if rate is not None:
            name_zh = "%s（费率 %d）" % (name_zh, rate)
            ref_note += " rate=%d rate_name_src=%s" % (rate,
                                                       DLT698_PARSED_MD)
        out.append(entry(
            protocol="DLMS/COSEM", id=obis, name_zh=name_zh,
            name_en=name_en, class_id=None,
            unit=unit_en or unit_698, scale_exp=None, data_type=None,
            is_event=False,
            access={"read": None, "write": None, "acl_advertised": None,
                    "acl_attrs": [], "acl_methods": [],
                    "attr_mask": [], "method_mask": []},
            status="CROSS_VERIFIED_IN_REPO",
            verification="SOURCE_EXTRACTED",
            source={"file": OBIS_GROUPS_PY, "ref": ref_note,
                    "also_in": list(DLMS_IDLS) if in_matrix else []},
            doc_raw=desc,
        ))
    # 批次 4：Blue Book Ed.14 原文核验（等级 2）。
    if not os.path.isfile(os.path.join(root, BLUEBOOK_PDF)):
        raise SystemExit("Blue Book 原文 %s 不在仓内，批次 4 失效"
                         % BLUEBOOK_PDF)
    for obis, (oi, name_en, unit, in_matrix) in sorted(
            DLMS_VERIFIED_BLUEBOOK.items()):
        a, b, c, d, e, f = (int(x) for x in obis.split("."))
        if (a, b, f) != (1, 0, 255) or c not in BLUEBOOK_C \
                or d not in (7, 8):
            raise SystemExit("DLMS 批次 4 %s 的 C/D 不在 Blue Book "
                             "Table 65/66 本批行内" % obis)
        rate = e if e else None
        if rate is not None and d != 8:
            raise SystemExit("DLMS 批次 4 %s 费率标注只用于电能 "
                             "(D=8)" % obis)
        if rate is not None and not name_en.endswith("Rate %d" % rate):
            raise SystemExit("DLMS 批次 4 %s 英文名费率号不一致: %s"
                             % (obis, name_en))
        if in_matrix and obis not in unchecked_ids:
            raise SystemExit("DLMS 批次 4 %s 不在 IDL 未核矩阵内" % obis)
        if not in_matrix and obis in unchecked_ids:
            raise SystemExit("DLMS 批次 4 %s 已进入 IDL 矩阵，口径须重裁"
                             % obis)
        ref = by_oi.get(oi)
        if not ref or not ref.get("name_zh"):
            raise SystemExit("DLMS 批次 4 %s 的 698 交叉引用 %s 无中文名"
                             % (obis, oi))
        unit_698 = ref.get("unit")
        if unit and unit_698 and unit != unit_698 and \
                unit.lstrip("k") != unit_698:
            raise SystemExit("DLMS 批次 4 %s 单位冲突: %s vs 698 %s"
                             % (obis, unit, unit_698))
        name_zh = ref["name_zh"]
        ref_note = ("bluebook_ed14 table65_c=%d table66_d=%d "
                    "cross_ref_698_oi=%s idl_matrix=%s"
                    % (c, d, oi, "yes" if in_matrix else "no"))
        if rate is not None:
            name_zh = "%s（费率 %d）" % (name_zh, rate)
            ref_note += " table67_e=%d rate_name_src=%s" % (
                rate, DLT698_PARSED_MD)
        out.append(entry(
            protocol="DLMS/COSEM", id=obis, name_zh=name_zh,
            name_en=name_en, class_id=None,
            unit=unit or unit_698, scale_exp=None, data_type=None,
            is_event=False,
            access={"read": None, "write": None, "acl_advertised": None,
                    "acl_attrs": [], "acl_methods": [],
                    "attr_mask": [], "method_mask": []},
            status="BLUEBOOK_ED14_VERIFIED",
            verification="SOURCE_EXTRACTED",
            source={"file": BLUEBOOK_PDF, "ref": ref_note,
                    "also_in": list(DLMS_IDLS) if in_matrix else []},
            doc_raw="%s (Table 65 C=%d, Table 66 D=%d, Table 67 E=%d)"
                    % (BLUEBOOK_C[c], c, d, e),
        ))
    return out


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
    dlms_all = gen_dlms_unchecked(args.root)
    edlms = gen_dlms_verified(args.root, by_oi,
                              {e["id"] for e in dlms_all})
    # 已核条目从未核矩阵中剔除，避免双计
    dlms = [e for e in dlms_all
            if e["id"] not in DLMS_VERIFIED
            and e["id"] not in DLMS_VERIFIED_RATE
            and e["id"] not in DLMS_VERIFIED_BLUEBOOK]

    main_doc = {
        "schema_version": SCHEMA_VERSION,
        "kind": "semantic_dict",
        "generated_by": "catalog/semantic-dict/generate_dict.py",
        "counts": {
            "DLT698.45": len(e698),
            "DLT698.45_acl_advertised": sum(
                1 for e in e698 if e["access"]["acl_advertised"]),
            "DLT645-2007": len(e645),
            "DLMS/COSEM": len(edlms),
            "total": len(e698) + len(e645) + len(edlms),
        },
        "entries": e698 + e645 + edlms,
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
    for e in e698 + e645 + edlms:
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
