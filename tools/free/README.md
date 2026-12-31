# 免费工具（tools/free）

给二次开发者/厂商的单文件免费工具：拷走单个 .py 即可运行，
不进固件构建、不改点表生成链。点表统一走 hx/eureka，本目录
不新造生成器。

| 工具 | 用途 | 依赖 |
|---|---|---|
| dict_search.py | 中文协议语义字典检索（698 OI / 645 DI / DLMS OBIS / 中文名 / 英文名） | 纯标准库；字典 catalog/semantic-dict/dict.json |
| profile_check.py | 厂商 Profile 点表结构校验（targets/*/mappings/profiles/*.yaml） | PyYAML（仓内 requirements.txt 已含） |

## dict_search.py

    python3 tools/free/dict_search.py 电压 --limit 3
    python3 tools/free/dict_search.py 0x2000        # OI，也可写 2000
    python3 tools/free/dict_search.py 02010100      # 645 DI
    python3 tools/free/dict_search.py 1.0.1.8.0.255 # DLMS OBIS
    python3 tools/free/dict_search.py 电能 --protocol 698 --json
    python3 tools/free/dict_search.py --self-test

实测输出（2026-12-30，字典 793 条）：

    $ python3 tools/free/dict_search.py 电压 --limit 3
    DLT698.45   0x2000     电压                       oi_2000                  单位=V      换算=x10^-1  类=3    REQUIRED_REAL/SOURCE_EXTRACTED
    DLT698.45   0x2002     电压相角                     oi_2002                  单位=度      换算=x10^-1  类=3    NOT_APPLICABLE_DAR5/SOURCE_EXTRACTED
    DLT698.45   0x2003     电压电流相角                   oi_2003                  单位=度      换算=x10^-1  类=3    NOT_APPLICABLE_DAR5/SOURCE_EXTRACTED
    命中 32 条，显示前 3 条，--limit 0 看全部（字典共 793 条）

    $ python3 tools/free/dict_search.py 02010100
    DLT645-2007 0x02010100 电压                       OAD_VOLTAGE              单位=V      换算=x10^-1  类=-    SEED_RULE/SOURCE_EXTRACTED
    命中 1 条（字典共 793 条）

无命中退出码 1；完整标识（带 0x 或 4/8 位十六进制）按等值匹配，
短片段按子串匹配。省前导零只在同位宽档内允许（2010100 = 0x02010100），
4 位 OI 与 8 位 DI 不互命中（0x0010 不命中 0x00000010，反之亦然）。
字典本身的生成/校验见 catalog/semantic-dict/。

## profile_check.py

校验结构子集：顶层字段、点位必填/唯一、量程与倍率、Modbus
地址范围与重叠、寄存器位宽与 count 一致。

与 hx 的关系：hx（cautonwong/eureka，外部工具）是点表权威校验
与生成器，出货前必须跑 `hx schema validate <profile>` 并以其
结果为准。本工具只在没有 hx 二进制的环境（CI、厂商预检）先拦
结构层错误；通过本工具 != 通过 hx。仓内未出现过的
value_type/access/reg_type/protocol 只警告不报错（不臆造 hx 枚举），
--strict-warnings 可升为失败。

    python3 tools/free/profile_check.py                  # 仓内全部 profiles
    python3 tools/free/profile_check.py targets/iems/mappings/profiles/example_bms.yaml
    python3 tools/free/profile_check.py --self-test      # 正例+变异负例+仓内实测

实测输出：

    $ python3 tools/free/profile_check.py targets/iems/mappings/profiles/example_bms.yaml
    ✅ targets/iems/mappings/profiles/example_bms.yaml 结构校验通过（警告 0）
    共 1 份 profile，错误 0，警告 0。注: 结构子集预检，出货以 hx schema validate 为准。

负例（scale=0、min>max、U32 的 count=1）实测退出码 1：

    ❌ /tmp/bad_profile.yaml: points[0] scale 须为非零数，实得 0
    ❌ /tmp/bad_profile.yaml: points[0] min 10 > max 0
    ❌ /tmp/bad_profile.yaml: points[0] reg_type U32 须 count=2，实得 1
    共 1 份 profile，错误 3，警告 0。注: 结构子集预检，出货以 hx schema validate 为准。

## CI

两工具的 --self-test 与 profile_check 仓内实测已接入
run_guard_selftest live 段、ci.yml 架构门禁步与 run_arch_gates.sh
（gate parity 同步），防止工具与字典/profile 漂移后静默失效。
