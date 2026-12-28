"""Zigbee2MQTT converter 导入：external converter / herdsman-converters
设备定义 JS。文本解析（不执行 JS）：按 zigbeeModel 切分设备对象，
抽 model/vendor/description 与 exposes 属性。

exposes 两种真实写法都认：
- 预置 e.temperature() / e.switch()：属性名取预置名，unit=null
  （预置默认单位不在样本里明示，不臆造）；
- e.numeric('power', ea.STATE).withUnit('W')：unit 取 withUnit 明示值。
"""
import re

import common

_DEVICE_RE = re.compile(r"zigbeeModel\s*:\s*\[([^\]]*)\]")
_STR = r"""['"]([^'"]*)['"]"""
_PRESET_RE = re.compile(r"\be\.(\w+)\(\s*\)")
_TYPED_RE = re.compile(
    r"\be\.(numeric|binary|enum|text|composite|list)\(\s*" + _STR +
    r"(?:\s*,\s*ea\.(\w+))?[^)]*\)(?:\s*\.withUnit\(\s*" + _STR + r"\s*\))?")


def _field(chunk, key):
    m = re.search(r"\b%s\s*:\s*%s" % (key, _STR), chunk)
    return m.group(1) if m else None


def _properties(chunk):
    m = re.search(r"exposes\s*:\s*\[(.*?)\]\s*,\s*(?:fromZigbee|toZigbee|"
                  r"configure|meta|ota|\})", chunk, re.S)
    if not m:
        m = re.search(r"exposes\s*:\s*\[(.*)", chunk, re.S)
    if not m:
        return []
    body = m.group(1)
    props, seen = [], set()
    for name in _PRESET_RE.findall(body):
        if name not in seen:
            seen.add(name)
            props.append({"name": name, "unit": None, "access": None})
    for _kind, name, access, unit in _TYPED_RE.findall(body):
        if name not in seen:
            seen.add(name)
            props.append({"name": name, "unit": unit or None,
                          "access": access.lower() if access else None})
    return props


def parse(text):
    starts = [m.start() for m in _DEVICE_RE.finditer(text)]
    if not starts:
        raise ValueError("zigbee2mqtt: 未找到 zigbeeModel 设备定义")
    entries = []
    for i, start in enumerate(starts):
        chunk = text[start:starts[i + 1] if i + 1 < len(starts) else len(text)]
        models = re.findall(_STR, _DEVICE_RE.search(chunk).group(1))
        model = _field(chunk, "model") or (models[0] if models else None)
        vendor = _field(chunk, "vendor")
        if not model:
            raise ValueError("zigbee2mqtt: 设备缺 model: %r" % chunk[:80])
        entries.append(common.entry(
            "zigbee2mqtt", "zigbee-device",
            " ".join(x for x in (vendor, model) if x),
            vendor=vendor, model=model,
            description=_field(chunk, "description"),
            properties=_properties(chunk),
            attributes={"zigbee_models": models},
            source_ref="zigbeeModel=%s" % ",".join(models),
            slug_hint=model))
    return entries
