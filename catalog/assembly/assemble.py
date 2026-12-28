#!/usr/bin/env python3
"""工业网关一键装配：校验装配配置并生成装配计划。纯标准库。

配置格式（JSON）:
  {"schema_version":1, "gateway":"name", "channels":[
     {"id":"south-rtu","protocol":"ModbusRTU","direction":"south",
      "endpoint":{"serial":"/dev/ttyS1","baud":9600},"unit_id":1},
     {"id":"north-tcp","protocol":"ModbusTCP","direction":"north",
      "endpoint":{"listen":"0.0.0.0:502"}}]}

校验: 协议须在 inventory.json、方向须被该驱动支持、通道 id 唯一、
TCP 监听端口不冲突、串口设备不重复占用、南北向各至少一条、
OPCUA 通道须在 license-ledger.json 有 MPL-2.0 台账项。
生成: 装配计划 JSON（注册函数、许可证义务、warning），供产品组合根照单接线；
本工具不改 CMake、不下载依赖。

用法: python3 catalog/assembly/assemble.py <config.json> [--out plan.json]
      python3 catalog/assembly/assemble.py --self-test
退出码 0=通过，1=校验失败，2=用法/文件错误。
"""
import argparse
import copy
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    with open(os.path.join(HERE, name), encoding="utf-8") as f:
        return json.load(f)


def assemble(cfg, inventory, ledger):
    errs, warns = [], []
    if cfg.get("schema_version") != 1:
        errs.append("schema_version 须为 1")
    by_name = {p["name"]: p for p in inventory["protocols"]}
    channels = cfg.get("channels") or []
    if not channels:
        errs.append("channels 不能为空")
    ids, listens, serials = set(), {}, {}
    dirs = set()
    plan = []
    for ch in channels:
        cid, proto, direction = ch.get("id"), ch.get("protocol"), \
            ch.get("direction")
        where = "channel %r" % cid
        if not cid or cid in ids:
            errs.append("%s: id 缺失或重复" % where)
        ids.add(cid)
        inv = by_name.get(proto)
        if inv is None:
            errs.append("%s: 协议 %r 不在装配清单 inventory.json" % (where, proto))
            continue
        if direction not in ("south", "north"):
            errs.append("%s: direction 须为 south/north" % where)
            continue
        if direction not in inv["direction"]:
            errs.append("%s: %s 不支持 %s 向（支持 %s）"
                        % (where, proto, direction, inv["direction"]))
            continue
        dirs.add(direction)
        ep = ch.get("endpoint") or {}
        if "listen" in ep:
            if ep["listen"] in listens:
                errs.append("%s: listen %s 与 %s 冲突"
                            % (where, ep["listen"], listens[ep["listen"]]))
            listens[ep["listen"]] = cid
        if "serial" in ep:
            if ep["serial"] in serials:
                errs.append("%s: serial %s 与 %s 重复占用"
                            % (where, ep["serial"], serials[ep["serial"]]))
            serials[ep["serial"]] = cid
        if proto == "IEC101":
            warns.append("%s: IEC101 缺 req_priv_size 已知潜伏缺陷，"
                         "装配前须修复或豁免" % where)
        if proto == "OPCUA":
            mpl = [e for e in ledger["entries"]
                   if e["component"] == "open62541"
                   and "MPL-2.0" in e["license"]]
            if not mpl:
                errs.append("%s: OPCUA 缺 open62541 MPL-2.0 许可证台账" % where)
            warns.append("%s: OPCUA 服务层目前在 iems 目标内，"
                         "通用网关装配需先抽服务层（见 inventory note）" % where)
        plan.append({"id": cid, "protocol": proto, "direction": direction,
                     "endpoint": ep, "register_fn": inv["register_fn"],
                     "assembly": inv["assembly"], "license": inv["license"],
                     "source": inv["source"]})
    if channels and dirs != {"south", "north"}:
        errs.append("网关须南北向各至少一条通道，当前 %s" % sorted(dirs))
    return errs, warns, {
        "schema_version": 1, "kind": "gateway_assembly_plan",
        "gateway": cfg.get("gateway"), "channels": plan, "warnings": warns,
        "license_obligations": sorted({p["license"] for p in plan}),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("config", nargs="?")
    ap.add_argument("--out", default=None)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    try:
        inventory, ledger = load("inventory.json"), load("license-ledger.json")
    except (OSError, ValueError) as ex:
        print("FAIL: 读取装配清单失败: %s" % ex)
        return 2

    if args.self_test:
        good = {"schema_version": 1, "gateway": "self-test", "channels": [
            {"id": "s", "protocol": "ModbusRTU", "direction": "south",
             "endpoint": {"serial": "/dev/ttyS1", "baud": 9600}},
            {"id": "n", "protocol": "ModbusTCP", "direction": "north",
             "endpoint": {"listen": "0.0.0.0:502"}}]}
        errs, _, _ = assemble(good, inventory, ledger)
        bad = copy.deepcopy(good)
        bad["channels"][1]["direction"] = "south"      # 缺北向
        bad["channels"].append({"id": "x", "protocol": "NoSuchProto",
                                "direction": "north", "endpoint": {}})
        bad["channels"].append({"id": "y", "protocol": "CAN",
                                "direction": "north", "endpoint": {}})  # 方向不支持
        red, _, _ = assemble(bad, inventory, ledger)
        print("self-test 正例 errs=%s 变异检出=%d %s" % (errs, len(red), red))
        return 0 if not errs and len(red) >= 3 else 1

    if not args.config:
        ap.print_usage()
        return 2
    try:
        with open(args.config, encoding="utf-8") as f:
            cfg = json.load(f)
    except (OSError, ValueError) as ex:
        print("FAIL: 读取配置失败: %s" % ex)
        return 2
    errs, warns, plan = assemble(cfg, inventory, ledger)
    for w in warns:
        print("WARN: %s" % w)
    if errs:
        for e in errs:
            print("FAIL: %s" % e)
        return 1
    text = json.dumps(plan, ensure_ascii=False, indent=1)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    print("OK gateway=%s channels=%d licenses=%s"
          % (plan["gateway"], len(plan["channels"]),
             plan["license_obligations"]))
    if not args.out:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
