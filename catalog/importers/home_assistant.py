"""Home Assistant 集成导入：homeassistant/components/<domain>/manifest.json。

真实格式为单个 manifest 对象；也接受 manifest 对象数组（批量导入时
由调用方拼装）。必填 domain/name，缺失即报错，不猜。
"""
import json

import common


def parse(text):
    try:
        data = json.loads(text)
    except json.JSONDecodeError as exc:
        raise ValueError("home-assistant: manifest 不是合法 JSON: %s" % exc)
    manifests = data if isinstance(data, list) else [data]
    entries = []
    for m in manifests:
        if not isinstance(m, dict) or not m.get("domain") or not m.get("name"):
            raise ValueError("home-assistant: manifest 缺 domain/name: %r"
                             % (m,))
        attrs = {k: m[k] for k in
                 ("iot_class", "integration_type", "config_flow", "version",
                  "requirements", "dependencies", "codeowners",
                  "documentation", "quality_scale") if k in m}
        entries.append(common.entry(
            "home-assistant", "integration", m["name"],
            description=m.get("documentation"), attributes=attrs,
            source_ref="components/%s/manifest.json" % m["domain"],
            slug_hint=m["domain"]))
    if not entries:
        raise ValueError("home-assistant: 无 manifest")
    return entries
