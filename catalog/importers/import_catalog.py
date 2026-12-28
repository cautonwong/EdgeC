#!/usr/bin/env python3
"""存量目录导入 CLI + 自检（Stage 4 路 A）。

用法:
  python3 catalog/importers/import_catalog.py --format openwrt \
      --input <file.mk> [--sample] [--out <entries.json>]
  python3 catalog/importers/import_catalog.py --selftest
      # 四种样本导入验证 + 负例（畸形输入/篡改条目必须被拒），CI 接入

--sample 明示输入为手工构造样本，输出 source.sample=true；
真实上游文件导入不得带此旗。输出为统一 catalog 条目 JSON（见 common.py）。
"""
import argparse
import copy
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common  # noqa: E402
import evcc  # noqa: E402
import home_assistant  # noqa: E402
import openwrt  # noqa: E402
import zigbee2mqtt  # noqa: E402

PARSERS = {
    "openwrt": openwrt.parse,
    "home-assistant": home_assistant.parse,
    "zigbee2mqtt": zigbee2mqtt.parse,
    "evcc": evcc.parse,
}
SAMPLES = {
    "openwrt": "openwrt-devices.mk",
    "home-assistant": "home-assistant-manifest.json",
    "zigbee2mqtt": "zigbee2mqtt-converter.js",
    "evcc": "evcc-meter-template.yaml",
}
# 样本期望条数（独立预期：样本文件里手工构造的条目数，改样本须同步改这里）
EXPECTED_SAMPLE_COUNTS = {"openwrt": 2, "home-assistant": 1,
                          "zigbee2mqtt": 2, "evcc": 1}
EXPECTED_LICENSES = {"openwrt": "GPL-2.0", "home-assistant": "Apache-2.0",
                     "zigbee2mqtt": "GPL-3.0", "evcc": "MIT"}


def import_text(system, text, sample, origin_file):
    doc = common.make_doc(system, PARSERS[system](text), sample, origin_file)
    errs = common.validate_doc(doc)
    if errs:
        raise ValueError("%s: 导入条目校验失败: %s" % (system, errs))
    return doc


def selftest():
    here = os.path.dirname(os.path.abspath(__file__))
    total = 0
    for system, fname in SAMPLES.items():
        with open(os.path.join(here, "samples", fname), encoding="utf-8") as f:
            doc = import_text(system, f.read(), sample=True, origin_file=fname)
        n = doc["counts"]["entries"]
        assert n == EXPECTED_SAMPLE_COUNTS[system], (system, n)
        assert doc["source"]["license"] == EXPECTED_LICENSES[system], system
        assert doc["source"]["sample"] is True
        assert doc["source"]["origin"] == "sample-handcrafted"
        total += n
        print("  ok %-14s sample entries=%d license=%s ids=%s"
              % (system, n, doc["source"]["license"],
                 [e["id"] for e in doc["entries"]]))

    # 属性抽取抽查（独立预期，来自样本构造意图）
    with open(os.path.join(here, "samples", SAMPLES["zigbee2mqtt"]),
              encoding="utf-8") as f:
        z = import_text("zigbee2mqtt", f.read(), True, "s")
    plug = z["entries"][1]
    units = {p["name"]: p["unit"] for p in plug["properties"]}
    assert units == {"switch": None, "power": "W", "energy": "kWh"}, units
    with open(os.path.join(here, "samples", SAMPLES["evcc"]),
              encoding="utf-8") as f:
        ev = import_text("evcc", f.read(), True, "s")
    assert [p["name"] for p in ev["entries"][0]["properties"]] == \
        ["power", "energy"]
    assert ev["entries"][0]["attributes"]["params"] == ["host", "port"]
    # OpenWrt += 拼接（样本 example_ap-y2 多行 +=）：不得覆盖已有值
    with open(os.path.join(here, "samples", SAMPLES["openwrt"]),
              encoding="utf-8") as f:
        ow = import_text("openwrt", f.read(), True, "s")
    ap = ow["entries"][1]["attributes"]
    assert ap["device_packages"] == \
        ["kmod-ath10k-ct", "ath10k-firmware-qca4019-ct"], ap
    assert ap["supported_devices"] == \
        ["example,ap-y2", "example,ap-y2-v2"], ap
    print("  ok openwrt += append: packages/supported_devices 拼接不覆盖")

    # 负例 1：四种畸形输入必须报错，不得产出条目
    bad_inputs = {
        "openwrt": "# no device blocks here\n",
        "home-assistant": '{"name": "no domain"}',
        "zigbee2mqtt": "module.exports = [];",
        "evcc": "product:\n  brand: Example\n",
    }
    for system, text in bad_inputs.items():
        try:
            import_text(system, text, sample=True, origin_file="bad")
        except ValueError:
            continue
        raise AssertionError("%s: 畸形输入未被拒绝" % system)
    print("  ok negative: 4 malformed inputs rejected")

    # 负例 2：篡改统一条目（许可缺失/重复 id/样本冒充上游）必须变红
    with open(os.path.join(here, "samples", SAMPLES["openwrt"]),
              encoding="utf-8") as f:
        good = import_text("openwrt", f.read(), True, "s")
    bad = copy.deepcopy(good)
    bad["source"]["license"] = "Proprietary"
    bad["entries"].append(copy.deepcopy(bad["entries"][0]))
    bad["counts"]["entries"] += 1
    bad["source"]["origin"] = "upstream-file"  # sample=true 却冒充上游
    errs = common.validate_doc(bad)
    assert len(errs) >= 3, errs
    print("  ok negative: doctored doc rejected with %d errors" % len(errs))
    print("importers selftest ok: 4 formats, %d sample entries" % total)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--format", choices=sorted(PARSERS))
    ap.add_argument("--input")
    ap.add_argument("--out")
    ap.add_argument("--sample", action="store_true",
                    help="输入为手工构造样本（输出明示 sample=true）")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if not args.format or not args.input:
        ap.error("--format 与 --input 必填（或 --selftest）")
    with open(args.input, encoding="utf-8") as f:
        text = f.read()
    try:
        doc = import_text(args.format, text, args.sample,
                          os.path.basename(args.input))
    except ValueError as exc:
        print("FAIL: %s" % exc)
        return 1
    out = json.dumps(doc, ensure_ascii=False, indent=1) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(out)
        print("%s: %d entries -> %s (license=%s sample=%s)"
              % (args.format, doc["counts"]["entries"], args.out,
                 doc["source"]["license"], doc["source"]["sample"]))
    else:
        sys.stdout.write(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
