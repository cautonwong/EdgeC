# 中文协议语义字典 v1

从仓内现有代码抽取，不编造：抽不到的字段为 null，`verification=UNCHECKED`。

## 条目（2026-12-30 复核；计数以 index.json / dict.json 为准）

| 文件 | 内容 | 条数 |
|---|---|---|
| dict.json | DL/T 698.45 对象（OI/接口类/中文名/单位/换算/ACL 读写/事件） | 514（ACL 广告 150） |
| dict.json | DL/T 645-2007 数据标识（DI/倍率，中文名交叉引用 698） | 15 |
| dict.json | DLMS/COSEM OBIS 已核条目（等级 1 仓内交叉核验 24 + 等级 2 Blue Book Ed.14 原文核验 240，见 DLMS_VERIFICATION.md） | 264 |
| （不入库） | DLMS/COSEM OBIS 未核矩阵，`generate_dict.py --with-dlms-unchecked --out-dir <dir>` 按需生成 | 8595 |
| index.json | 计数与按协议/接口类索引 | — |
| schema.json | 条目 schema | — |

注：历史文档中的「126 对象 ACL」已漂移，当前注册表实测 ACL 广告 150、对象表 514，以 dict.json counts 为准。

## 来源与边界

- 698：targets/dcu/mappings/dcu_698_registry.yaml 的 doc 字段抽中文名/单位/换算/数据类型，ACL 属性权限抽读写；接口类 7 标事件。量程仓内无来源，range 全为 null。
- 645：targets/dcu/app/dcu_698_rules.c 种子表 15 条 DI；中文名经 targets/dcu/app/dcu_router.h 的 OAD 定义交叉引用 698 对象名（如三相电压同引 0x2000 电压，相别在 name_en 的 tag 中区分）。生成器另扫 iems s_dlt645_points 作第二来源（已有 DI 记 also_in、新 DI 以 UNCHECKED 入表；2026-12-28 新增 0 条）。645 驱动本身不查表、无 DI 语义表，字典不臆造其余 DI。0x02030000 scaler 已裁决：种子表 0.0001 为 kW 基准、iems 0.1 为 W 基准，同一物理量，字典统一 W/var 基准（功率类 scale_exp=-1），见 DLMS_VERIFICATION.md 批次 5 账。
- DLMS：contracts/idl 下两份 IDL 矩阵组合生成的英文 OBIS 条目，无中文名、未经标准/设备核对，单独成文件标 UNCHECKED，不得作为已核语义引用。已核 264 条迁入 dict.json：等级 1 仓内交叉核验 24 条（status=CROSS_VERIFIED_IN_REPO）+ 等级 2 Blue Book Ed.14 原文核验 240 条（status=BLUEBOOK_ED14_VERIFIED，批次 4+5+6）；均非真机核验。IDL 矩阵边界裁决为不扩矩阵、扩已核区，分批流程与计数账见 DLMS_VERIFICATION.md。

## 用法

    python3 catalog/semantic-dict/generate_dict.py     # 重新抽取（需 PyYAML）
    python3 catalog/semantic-dict/generate_dict.py --root . --check  # 漂移检查（CI）
    python3 catalog/semantic-dict/validate_dict.py     # schema/必填/重复标识/计数校验
    python3 catalog/semantic-dict/validate_dict.py --self-test
    python3 catalog/semantic-dict/validate_dict.py --search 电压
