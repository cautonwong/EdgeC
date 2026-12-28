"""存量目录导入的统一条目格式与校验（Stage 4 路 A）。

四种上游格式（OpenWrt 设备表 / Home Assistant 集成 manifest /
Zigbee2MQTT converter / evcc 模板）各自解析后统一成 catalog 条目 JSON：

    {"schema_version": 1, "kind": "catalog_import",
     "source": {"system": ..., "license": ..., "license_note": ...,
                "url": <上游 canonical URL>, "sample": bool,
                "origin": "sample-handcrafted" | "upstream-file",
                "file": <输入文件名>},
     "counts": {"entries": N},
     "entries": [{"id": "<system>:<slug>", "kind": ..., "name": ...,
                  "vendor": ...|null, "model": ...|null,
                  "description": ...|null,
                  "properties": [{"name": ..., "unit": ...|null,
                                  "access": ...|null}],
                  "attributes": {...}, "source_ref": ...}]}

许可标注如实：license 为上游项目主仓许可证（2026-12-28 核对）；
拿不准时标 "UNCHECKED"，不得猜。sample=True 表示手工构造的真实
结构样本（厂商/型号为虚构 Example），不是上游数据，不得当目录引用。
"""
import re

# system -> (license, license_note, canonical upstream url)
SOURCES = {
    "openwrt": (
        "GPL-2.0",
        "OpenWrt 主仓 GPL-2.0；单个 target 文件头可能另有标注，"
        "真实导入时以文件头 SPDX 为准覆盖本标注",
        "https://github.com/openwrt/openwrt",
    ),
    "home-assistant": (
        "Apache-2.0",
        "Home Assistant core Apache-2.0；第三方集成各自许可，"
        "真实导入时须逐集成核对",
        "https://github.com/home-assistant/core",
    ),
    "zigbee2mqtt": (
        "GPL-3.0",
        "Zigbee2MQTT 主仓 GPL-3.0；设备定义所在的 "
        "zigbee-herdsman-converters 仓为 MIT，真实导入时按实际来源仓标注，"
        "样本保守按 GPL-3.0",
        "https://github.com/Koenkk/zigbee2mqtt",
    ),
    "evcc": (
        "MIT",
        "evcc 主仓 MIT；模板中引用的厂商文档不在此列",
        "https://github.com/evcc-io/evcc",
    ),
}

ALLOWED_LICENSES = {"GPL-2.0", "GPL-3.0", "Apache-2.0", "MIT", "UNCHECKED"}
ENTRY_KINDS = {"device", "integration", "zigbee-device", "meter-template",
               "charger-template", "vehicle-template", "template"}


def slug(text):
    s = re.sub(r"[^a-z0-9]+", "-", str(text).lower()).strip("-")
    return s or "unnamed"


def entry(system, kind, name, vendor=None, model=None, description=None,
          properties=None, attributes=None, source_ref=None, slug_hint=None):
    return {
        "id": "%s:%s" % (system, slug(slug_hint or model or name)),
        "kind": kind,
        "name": name,
        "vendor": vendor,
        "model": model,
        "description": description,
        "properties": properties or [],
        "attributes": attributes or {},
        "source_ref": source_ref,
    }


def make_doc(system, entries, sample, origin_file):
    license_, note, url = SOURCES[system]
    return {
        "schema_version": 1,
        "kind": "catalog_import",
        "source": {
            "system": system,
            "license": license_,
            "license_note": note,
            "url": url,
            "sample": bool(sample),
            "origin": "sample-handcrafted" if sample else "upstream-file",
            "file": origin_file,
        },
        "counts": {"entries": len(entries)},
        "entries": entries,
    }


def validate_doc(doc):
    """Return list of error strings (empty = valid)."""
    errs = []
    if doc.get("schema_version") != 1 or doc.get("kind") != "catalog_import":
        errs.append("schema_version/kind 不合 catalog_import v1")
    src = doc.get("source") or {}
    system = src.get("system")
    if system not in SOURCES:
        errs.append("source.system 未知: %r" % (system,))
    if src.get("license") not in ALLOWED_LICENSES:
        errs.append("source.license 非法或缺失: %r" % (src.get("license"),))
    if not src.get("url"):
        errs.append("source.url 必填（来源可追溯）")
    if not isinstance(src.get("sample"), bool):
        errs.append("source.sample 须为 bool（样本必须明示）")
    if src.get("sample") and src.get("origin") != "sample-handcrafted":
        errs.append("sample 条目的 origin 须为 sample-handcrafted")
    entries = doc.get("entries")
    if not isinstance(entries, list) or not entries:
        return errs + ["entries 须为非空数组"]
    if (doc.get("counts") or {}).get("entries") != len(entries):
        errs.append("counts.entries 与实测条数不符")
    seen = set()
    for e in entries:
        where = e.get("id", "<no-id>")
        if not str(e.get("id", "")).startswith(str(system) + ":"):
            errs.append("%s: id 前缀须为 %s:" % (where, system))
        if e.get("id") in seen:
            errs.append("%s: 重复 id" % where)
        seen.add(e.get("id"))
        if e.get("kind") not in ENTRY_KINDS:
            errs.append("%s: kind 未知 %r" % (where, e.get("kind")))
        if not e.get("name"):
            errs.append("%s: name 必填" % where)
        for p in e.get("properties") or []:
            if not p.get("name"):
                errs.append("%s: property 缺 name" % where)
    return errs
