"""evcc 模板导入：templates/definition/{meter,charger,vehicle}/*.yaml。

真实结构：template / product{brand,description} / params[] / render。
render 是 Go 模板字符串，只抽顶层量测键名（power/energy/...）作
properties，unit=null（evcc 约定单位不在模板内明示，不臆造）。
依赖 PyYAML（requirements.txt 已声明）；缺失时明确报错，不静默跳过。
"""
import re

import common

_MEASURE_KEYS = ("power", "energy", "current", "voltage", "soc",
                 "capacity", "chargepower", "maxcurrent", "status",
                 "enabled", "remaining", "range")


def parse(text):
    try:
        import yaml
    except ImportError:
        raise ValueError("evcc: PyYAML 未安装（前置条件缺失）")
    try:
        data = yaml.safe_load(text)
    except Exception as exc:
        raise ValueError("evcc: 模板 YAML 解析失败: %s" % exc)
    if not isinstance(data, dict) or not data.get("template"):
        raise ValueError("evcc: 模板缺 template 字段")
    product = data.get("product") or {}
    brand = product.get("brand")
    desc = product.get("description")
    params = [p.get("name") for p in data.get("params") or []
              if isinstance(p, dict) and p.get("name")]
    render = data.get("render") or ""
    props = [{"name": k, "unit": None, "access": None}
             for k in _MEASURE_KEYS
             if re.search(r"^\s{0,4}%s\s*:" % k, render, re.M)]
    kind = ("meter-template" if props and
            any(p["name"] in ("power", "energy") for p in props)
            else "template")
    return [common.entry(
        "evcc", kind,
        " ".join(x for x in (brand, desc) if x) or data["template"],
        vendor=brand, model=data["template"], description=desc,
        properties=props, attributes={"params": params},
        source_ref="template=%s" % data["template"],
        slug_hint=data["template"])]
