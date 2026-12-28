"""OpenWrt 设备表导入：target/linux/<target>/image/*.mk 的 Device 定义。

解析 `define Device/<name> ... endef` 块中的 DEVICE_VENDOR /
DEVICE_MODEL / DEVICE_VARIANT / DEVICE_PACKAGES / SOC / IMAGE_SIZE。
赋值操作符按 make 语义处理：`:=`/`=` 覆盖，`+=` 在已有值后空格
拼接（多行 DEVICE_PACKAGES += / SUPPORTED_DEVICES += 不得互相覆盖）。
只做文本解析，不执行 make、不展开变量（$(...) 原样保留在 attributes）。
"""
import re

import common

_BLOCK_RE = re.compile(r"^define Device/(\S+)\s*\n(.*?)^endef\s*$",
                       re.M | re.S)
_FIELD_RE = re.compile(r"^\s*([A-Z0-9_]+)\s*(:=|\+=|=)\s*(.+?)\s*$", re.M)


def parse(text):
    entries = []
    for m in _BLOCK_RE.finditer(text):
        dev, body = m.group(1), m.group(2)
        fields = {}
        for key, op, value in _FIELD_RE.findall(body):
            if op == "+=" and fields.get(key):
                fields[key] = fields[key] + " " + value
            else:
                fields[key] = value
        vendor = fields.get("DEVICE_VENDOR")
        model = fields.get("DEVICE_MODEL")
        variant = fields.get("DEVICE_VARIANT")
        name = " ".join(x for x in (vendor, model, variant) if x) or dev
        attrs = {}
        if fields.get("SOC"):
            attrs["soc"] = fields["SOC"]
        if fields.get("IMAGE_SIZE"):
            attrs["image_size"] = fields["IMAGE_SIZE"]
        if fields.get("DEVICE_PACKAGES"):
            attrs["device_packages"] = fields["DEVICE_PACKAGES"].split()
        if fields.get("SUPPORTED_DEVICES"):
            attrs["supported_devices"] = fields["SUPPORTED_DEVICES"].split()
        entries.append(common.entry(
            "openwrt", "device", name, vendor=vendor, model=model,
            attributes=attrs, source_ref="Device/%s" % dev, slug_hint=dev))
    if not entries:
        raise ValueError("openwrt: 未找到 define Device/<name> 块")
    return entries
